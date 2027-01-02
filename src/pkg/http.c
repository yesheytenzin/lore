#include "pkg/pkg_internal.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#define PKG_HTTP_MAX_HEADER_BYTES (64u * 1024u)
#define PKG_HTTP_MAX_LINE 4096u
#define PKG_HTTP_MAX_REDIRECTS 5
#define PKG_HTTP_CONNECT_TIMEOUT_MS 2000
#define PKG_HTTP_IO_TIMEOUT_MS 2000
#define PKG_HTTP_TOTAL_TIMEOUT_MS 30000

typedef struct {
  char host[256];
  char port[8];
  char path[2048];
  struct in_addr addr;
} PkgHttpUrl;

typedef struct {
  int fd;
  unsigned char buf[16384];
  size_t pos;
  size_t len;
  int timeout_ms;
  int total_ms;
  char url[PKG_PATH_MAX];
} PkgHttpConn;

static int64_t http_now_ms(void) {
  struct timespec ts;
  if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
    return 0;
  }
  return (int64_t)ts.tv_sec * 1000 + (int64_t)(ts.tv_nsec / 1000000);
}

static int http_timeout_override(void) {
  const char *s = getenv("LANG_PKG_HTTP_TIMEOUT_MS");
  if (s == NULL || s[0] == '\0') {
    return 0;
  }
  long v = 0;
  for (const char *p = s; *p != '\0'; p++) {
    if (*p < '0' || *p > '9') {
      return 0;
    }
    v = v * 10 + (*p - '0');
    if (v > 120000) {
      return 0;
    }
  }
  return v > 0 ? (int)v : 0;
}

static int http_wait(int fd, short events, int timeout_ms) {
  struct pollfd pfd;
  pfd.fd = fd;
  pfd.events = events;
  pfd.revents = 0;
  for (;;) {
    int r = poll(&pfd, 1, timeout_ms);
    if (r < 0 && errno == EINTR) {
      continue;
    }
    if (r <= 0) {
      return r == 0 ? 0 : -1;
    }
    if ((pfd.revents & (POLLERR | POLLNVAL)) != 0) {
      return -2;
    }
    return 1;
  }
}

static int http_parse_url(const char *url, PkgHttpUrl *out, char *err,
                          size_t err_sz) {
  if (url == NULL || strncmp(url, "http://", 7) != 0) {
    if (url != NULL && strncmp(url, "https://", 8) == 0) {
      pkg_err_set(err, err_sz,
                  "HTTPS registry transport is not supported (no TLS in this "
                  "build): %s", url);
    } else {
      pkg_err_set(err, err_sz, "unsupported http registry URL '%s'",
                  url != NULL ? url : "(null)");
    }
    return 0;
  }
  for (const unsigned char *p = (const unsigned char *)url; *p != '\0'; p++) {
    if (*p <= 0x20u || *p == 0x7fu) {
      pkg_err_set(err, err_sz, "invalid character in http registry URL");
      return 0;
    }
  }
  const char *auth = url + 7;
  const char *slash = strchr(auth, '/');
  size_t auth_len = slash != NULL ? (size_t)(slash - auth) : strlen(auth);
  if (auth_len == 0 || auth_len > 300) {
    pkg_err_set(err, err_sz, "invalid http registry URL host");
    return 0;
  }
  char authority[320];
  memcpy(authority, auth, auth_len);
  authority[auth_len] = '\0';
  if (strchr(authority, '@') != NULL || strchr(authority, '\\') != NULL ||
      strchr(authority, '?') != NULL || strchr(authority, '#') != NULL) {
    pkg_err_set(err, err_sz,
                "http registry URL must not contain credentials, query, or "
                "fragment");
    return 0;
  }
  if (authority[0] == '[' || strchr(authority, '[') != NULL ||
      strchr(authority, ']') != NULL) {
    pkg_err_set(err, err_sz,
                "invalid http registry URL '%s': IPv6 and bracketed hosts are "
                "not supported (numeric IPv4 required)", url);
    return 0;
  }
  const char *colon = strchr(authority, ':');
  if (colon != NULL && strchr(colon + 1, ':') != NULL) {
    pkg_err_set(err, err_sz,
                "invalid http registry URL '%s': numeric IPv4 host required",
                url);
    return 0;
  }
  size_t hl = colon != NULL ? (size_t)(colon - authority) : strlen(authority);
  if (hl == 0 || hl >= 256) {
    pkg_err_set(err, err_sz, "invalid http registry URL host");
    return 0;
  }
  char host[256];
  memcpy(host, authority, hl);
  host[hl] = '\0';
  struct in_addr addr;
  if (inet_pton(AF_INET, host, &addr) != 1) {
    pkg_err_set(err, err_sz,
                "invalid http registry URL '%s': host '%s' must be a numeric "
                "IPv4 address (DNS names and IPv6 are not supported)", url,
                host);
    return 0;
  }
  char canonical[INET_ADDRSTRLEN];
  if (inet_ntop(AF_INET, &addr, canonical, sizeof(canonical)) == NULL) {
    pkg_err_set(err, err_sz, "invalid http registry URL host");
    return 0;
  }
  const char *port_start = colon != NULL ? colon + 1 : NULL;
  char port[8];
  if (port_start != NULL) {
    if (port_start[0] == '\0') {
      pkg_err_set(err, err_sz, "missing port in http registry URL");
      return 0;
    }
    size_t pl = strlen(port_start);
    if (pl >= sizeof(port)) {
      pkg_err_set(err, err_sz, "invalid http registry port");
      return 0;
    }
    for (size_t i = 0; i < pl; i++) {
      if (!isdigit((unsigned char)port_start[i])) {
        pkg_err_set(err, err_sz, "invalid http registry port");
        return 0;
      }
    }
    long pv = strtol(port_start, NULL, 10);
    if (pv < 1 || pv > 65535) {
      pkg_err_set(err, err_sz, "http registry port out of range");
      return 0;
    }
    memcpy(port, port_start, pl + 1);
  } else {
    strcpy(port, "80");
  }
  const char *path = slash != NULL ? slash : "/";
  if (strchr(path, '?') != NULL || strchr(path, '#') != NULL ||
      strchr(path, '\\') != NULL) {
    pkg_err_set(err, err_sz,
                "http registry URL must not contain query, fragment, or "
                "backslash");
    return 0;
  }
  if (strlen(path) >= sizeof(out->path)) {
    pkg_err_set(err, err_sz, "http registry URL path too long");
    return 0;
  }
  memset(out, 0, sizeof(*out));
  strcpy(out->host, canonical);
  strcpy(out->port, port);
  strcpy(out->path, path);
  out->addr = addr;
  return 1;
}

static void http_format_url(const PkgHttpUrl *u, char *out, size_t out_sz) {
  (void)snprintf(out, out_sz, "http://%s:%s%s", u->host, u->port, u->path);
}

static int http_conn_write(PkgHttpConn *c, const unsigned char *data,
                           size_t len, int64_t deadline, char *err,
                           size_t err_sz) {
  size_t off = 0;
  while (off < len) {
    ssize_t n = send(c->fd, data + off, len - off, MSG_NOSIGNAL);
    if (n > 0) {
      off += (size_t)n;
      continue;
    }
    if (n < 0 && errno == EINTR) {
      continue;
    }
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
      int64_t now = http_now_ms();
      int64_t rem = deadline - now;
      if (rem <= 0) {
        pkg_err_set(err, err_sz, "http registry request timed out for %s",
                    c->url);
        return 0;
      }
      int wait_ms = c->timeout_ms;
      if ((int64_t)wait_ms > rem) {
        wait_ms = (int)rem;
      }
      int w = http_wait(c->fd, POLLOUT, wait_ms);
      if (w == 0) {
        pkg_err_set(err, err_sz, "http registry request timed out for %s",
                    c->url);
        return 0;
      }
      if (w < 0) {
        pkg_err_set(err, err_sz, "http registry connection failed for %s: %s",
                    c->url, w == -2 ? "socket error" : strerror(errno));
        return 0;
      }
      continue;
    }
    pkg_err_set(err, err_sz, "http registry connection failed for %s: %s",
                c->url, strerror(errno));
    return 0;
  }
  return 1;
}

static int http_conn_fill(PkgHttpConn *c, int64_t deadline, char *err,
                          size_t err_sz) {
  if (c->pos < c->len) {
    return 1;
  }
  c->pos = 0;
  c->len = 0;
  for (;;) {
    ssize_t n = recv(c->fd, c->buf, sizeof(c->buf), 0);
    if (n > 0) {
      c->len = (size_t)n;
      return 1;
    }
    if (n == 0) {
      return 0;
    }
    if (errno == EINTR) {
      continue;
    }
    if (errno == EAGAIN || errno == EWOULDBLOCK) {
      int64_t now = http_now_ms();
      int64_t rem = deadline - now;
      if (rem <= 0) {
        pkg_err_set(err, err_sz, "http registry request timed out for %s",
                    c->url);
        return -1;
      }
      int wait_ms = c->timeout_ms;
      if ((int64_t)wait_ms > rem) {
        wait_ms = (int)rem;
      }
      int w = http_wait(c->fd, POLLIN, wait_ms);
      if (w == 0) {
        pkg_err_set(err, err_sz, "http registry request timed out for %s",
                    c->url);
        return -1;
      }
      if (w < 0) {
        pkg_err_set(err, err_sz, "http registry connection failed for %s: %s",
                    c->url, w == -2 ? "socket error" : strerror(errno));
        return -1;
      }
      continue;
    }
    pkg_err_set(err, err_sz, "http registry connection failed for %s: %s",
                c->url, strerror(errno));
    return -1;
  }
}

static int http_conn_getc(PkgHttpConn *c, int64_t deadline, int *out,
                          char *err, size_t err_sz) {
  if (c->pos >= c->len) {
    int r = http_conn_fill(c, deadline, err, err_sz);
    if (r <= 0) {
      return r;
    }
  }
  *out = c->buf[c->pos++];
  return 1;
}

static int http_conn_read_exact(PkgHttpConn *c, unsigned char *out, size_t n,
                                int64_t deadline, char *err, size_t err_sz) {
  size_t got = 0;
  while (got < n) {
    if (c->pos >= c->len) {
      int r = http_conn_fill(c, deadline, err, err_sz);
      if (r == 0) {
        pkg_err_set(err, err_sz, "http registry response truncated for %s",
                    c->url);
        return 0;
      }
      if (r < 0) {
        return 0;
      }
    }
    size_t avail = c->len - c->pos;
    size_t take = n - got < avail ? n - got : avail;
    memcpy(out + got, c->buf + c->pos, take);
    c->pos += take;
    got += take;
  }
  return 1;
}

static int http_read_line(PkgHttpConn *c, char *out, size_t out_sz,
                          int64_t deadline, char *err, size_t err_sz) {
  size_t n = 0;
  for (;;) {
    int ch = 0;
    int r = http_conn_getc(c, deadline, &ch, err, err_sz);
    if (r == 0) {
      pkg_err_set(err, err_sz, "http registry response truncated for %s",
                  c->url);
      return 0;
    }
    if (r < 0) {
      return 0;
    }
    if (ch == '\0') {
      pkg_err_set(err, err_sz,
                  "http registry response contains NUL byte for %s", c->url);
      return 0;
    }
    if (ch == '\n') {
      if (n > 0 && out[n - 1] == '\r') {
        n--;
      }
      out[n] = '\0';
      return 1;
    }
    if (n + 1 >= out_sz) {
      pkg_err_set(err, err_sz,
                  "http registry response line too long for %s", c->url);
      return 0;
    }
    out[n++] = (char)ch;
  }
}

static int http_read_headers(PkgHttpConn *c, char *hdr, size_t hdr_sz,
                             int64_t deadline, char *err, size_t err_sz) {
  size_t n = 0;
  while (n + 1 < hdr_sz) {
    int ch = 0;
    int r = http_conn_getc(c, deadline, &ch, err, err_sz);
    if (r == 0) {
      pkg_err_set(err, err_sz, "http registry response truncated for %s",
                  c->url);
      return 0;
    }
    if (r < 0) {
      return 0;
    }
    if (ch == '\0') {
      pkg_err_set(err, err_sz,
                  "http registry response contains NUL byte for %s", c->url);
      return 0;
    }
    hdr[n++] = (char)ch;
    if (n >= 4 && memcmp(hdr + n - 4, "\r\n\r\n", 4) == 0) {
      hdr[n] = '\0';
      return 1;
    }
  }
  pkg_err_set(err, err_sz, "http registry response headers too large for %s",
              c->url);
  return 0;
}

static char *http_trim(char *s) {
  while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') {
    s++;
  }
  size_t n = strlen(s);
  while (n > 0) {
    char ch = s[n - 1];
    if (ch != ' ' && ch != '\t' && ch != '\r' && ch != '\n') {
      break;
    }
    s[--n] = '\0';
  }
  return s;
}
static int http_token_char(unsigned char c) {
  if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') ||
      (c >= 'a' && c <= 'z')) {
    return 1;
  }
  switch (c) {
  case '!': case '#': case '$': case '%': case '&': case '\'':
  case '*': case '+': case '-': case '.': case '^': case '_':
  case '`': case '|': case '~':
    return 1;
  default:
    return 0;
  }
}

static int http_header_name_valid(const char *s) {
  if (s == NULL || s[0] == '\0') {
    return 0;
  }
  for (const unsigned char *p = (const unsigned char *)s; *p != '\0'; p++) {
    if (!http_token_char(*p)) {
      return 0;
    }
  }
  return 1;
}

static int http_header_value_valid(const char *s) {
  for (const unsigned char *p = (const unsigned char *)s; *p != '\0'; p++) {
    if (*p == '\t') {
      continue;
    }
    if (*p < 0x20u || *p == 0x7fu) {
      return 0;
    }
  }
  return 1;
}

static int http_resolve_location(const PkgHttpUrl *cur, const char *loc,
                                 PkgHttpUrl *out, char *err, size_t err_sz) {
  if (loc == NULL || loc[0] == '\0') {
    pkg_err_set(err, err_sz, "http registry redirect missing Location");
    return 0;
  }
  if (strncmp(loc, "https://", 8) == 0) {
    pkg_err_set(err, err_sz,
                "http registry redirect rejected: HTTPS redirect is not "
                "supported");
    return 0;
  }
  if (strncmp(loc, "http://", 7) == 0) {
    PkgHttpUrl next;
    if (!http_parse_url(loc, &next, err, err_sz)) {
      return 0;
    }
    if (strcasecmp(next.host, cur->host) != 0 ||
        strcmp(next.port, cur->port) != 0) {
      pkg_err_set(err, err_sz,
                  "http registry redirect rejected: cross-host redirect to "
                  "%s:%s", next.host, next.port);
      return 0;
    }
    *out = next;
    return 1;
  }
  if (loc[0] == '/' && loc[1] == '/') {
    pkg_err_set(err, err_sz,
                "http registry redirect rejected: protocol-relative redirect");
    return 0;
  }
  char rel[2048];
  if (strlen(loc) >= sizeof(rel) || strchr(loc, '\\') != NULL ||
      strchr(loc, '?') != NULL || strchr(loc, '#') != NULL) {
    pkg_err_set(err, err_sz, "http registry redirect has invalid Location");
    return 0;
  }
  for (const unsigned char *p = (const unsigned char *)loc; *p != '\0'; p++) {
    if (*p <= 0x20u || *p >= 0x7fu) {
      pkg_err_set(err, err_sz, "http registry redirect has invalid Location");
      return 0;
    }
  }
  if (loc[0] == '/') {
    strcpy(rel, loc);
  } else {
    const char *base = cur->path;
    const char *last = strrchr(base, '/');
    size_t dir_len = last != NULL ? (size_t)(last - base) + 1 : 1;
    if (dir_len + strlen(loc) >= sizeof(rel)) {
      pkg_err_set(err, err_sz, "http registry redirect path too long");
      return 0;
    }
    memcpy(rel, base, dir_len);
    strcpy(rel + dir_len, loc);
  }
  /* Normalize dot segments without allowing escape above root. */
  char norm[2048];
  size_t nlen = 0;
  const char *p = rel;
  norm[nlen++] = '/';
  while (*p != '\0') {
    while (*p == '/') {
      p++;
    }
    if (*p == '\0') {
      break;
    }
    const char *seg = p;
    while (*p != '\0' && *p != '/') {
      p++;
    }
    size_t sl = (size_t)(p - seg);
    if (sl == 1 && seg[0] == '.') {
      continue;
    }
    if (sl == 2 && seg[0] == '.' && seg[1] == '.') {
      if (nlen > 1) {
        nlen--;
        while (nlen > 1 && norm[nlen - 1] != '/') {
          nlen--;
        }
      }
      continue;
    }
    size_t need = sl + (nlen > 1 ? 1u : 0u);
    if (nlen + need >= sizeof(norm)) {
      pkg_err_set(err, err_sz, "http registry redirect path too long");
      return 0;
    }
    if (nlen > 1) {
      norm[nlen++] = '/';
    }
    memcpy(norm + nlen, seg, sl);
    nlen += sl;
  }
  if (nlen == 1) {
    norm[nlen++] = '/';
  }
  if (nlen > 1 && norm[nlen - 1] == '/') {
    nlen--;
  }
  norm[nlen] = '\0';
  *out = *cur;
  if (nlen >= sizeof(out->path)) {
    pkg_err_set(err, err_sz, "http registry redirect path too long");
    return 0;
  }
  strcpy(out->path, norm);
  return 1;
}

static void http_close(PkgHttpConn *c) {
  if (c->fd >= 0) {
    close(c->fd);
    c->fd = -1;
  }
}

static int http_connect(PkgHttpConn *c, const PkgHttpUrl *u, int connect_ms,
                        char *err, size_t err_sz) {
  struct sockaddr_in sa;
  memset(&sa, 0, sizeof(sa));
  sa.sin_family = AF_INET;
  sa.sin_port = htons((uint16_t)strtoul(u->port, NULL, 10));
  sa.sin_addr = u->addr;
  int s = socket(AF_INET, SOCK_STREAM, 0);
  if (s < 0) {
    pkg_err_set(err, err_sz, "http registry connection failed for %s: %s",
                c->url, strerror(errno));
    return 0;
  }
  int flags = fcntl(s, F_GETFL, 0);
  if (flags < 0 || fcntl(s, F_SETFL, flags | O_NONBLOCK) != 0) {
    int saved = errno;
    close(s);
    pkg_err_set(err, err_sz, "http registry connection failed for %s: %s",
                c->url, strerror(saved));
    return 0;
  }
  int rc = connect(s, (struct sockaddr *)&sa, sizeof(sa));
  if (rc != 0) {
    if (errno != EINPROGRESS) {
      int saved = errno;
      close(s);
      pkg_err_set(err, err_sz, "http registry connection failed for %s: %s",
                  c->url, strerror(saved));
      return 0;
    }
    int w = http_wait(s, POLLOUT, connect_ms);
    if (w == 0) {
      close(s);
      pkg_err_set(err, err_sz, "http registry request timed out for %s",
                  c->url);
      return 0;
    }
    if (w < 0) {
      int saved = errno;
      close(s);
      pkg_err_set(err, err_sz, "http registry connection failed for %s: %s",
                  c->url, w == -2 ? "socket error" : strerror(saved));
      return 0;
    }
    int soerr = 0;
    socklen_t sl = sizeof(soerr);
    if (getsockopt(s, SOL_SOCKET, SO_ERROR, &soerr, &sl) != 0 ||
        soerr != 0) {
      int saved = soerr != 0 ? soerr : errno;
      close(s);
      pkg_err_set(err, err_sz, "http registry connection failed for %s: %s",
                  c->url, strerror(saved));
      return 0;
    }
  }
  int fl = fcntl(s, F_GETFD, 0);
  if (fl >= 0) {
    (void)fcntl(s, F_SETFD, fl | FD_CLOEXEC);
  }
  c->fd = s;
  return 1;
}

static int http_parse_int(const char *s, long long *out) {
  if (s == NULL || s[0] == '\0') {
    return 0;
  }
  for (const char *p = s; *p != '\0'; p++) {
    if (!isdigit((unsigned char)*p)) {
      return 0;
    }
  }
  errno = 0;
  char *end = NULL;
  long long v = strtoll(s, &end, 10);
  if (errno != 0 || end == s || *end != '\0' || v < 0) {
    return 0;
  }
  *out = v;
  return 1;
}

static int http_read_chunked(PkgHttpConn *c, size_t max_bytes, int64_t deadline,
                             unsigned char **out, size_t *out_len, char *err,
                             size_t err_sz) {
  unsigned char *buf = NULL;
  size_t len = 0;
  size_t cap = 0;
  for (;;) {
    char line[PKG_HTTP_MAX_LINE];
    if (!http_read_line(c, line, sizeof(line), deadline, err, err_sz)) {
      free(buf);
      return 0;
    }
    char *semi = strchr(line, ';');
    if (semi != NULL) {
      *semi = '\0';
    }
    char *p = http_trim(line);
    if (*p == '\0') {
      pkg_err_set(err, err_sz, "http registry malformed chunked response for %s",
                  c->url);
      free(buf);
      return 0;
    }
    for (const char *q = p; *q != '\0'; q++) {
      if (!isxdigit((unsigned char)*q)) {
        pkg_err_set(err, err_sz,
                    "http registry malformed chunked response for %s",
                    c->url);
        free(buf);
        return 0;
      }
    }
    errno = 0;
    char *end = NULL;
    unsigned long long chunk = strtoull(p, &end, 16);
    if (errno != 0 || end == p || *end != '\0' ||
        chunk > (unsigned long long)max_bytes) {
      pkg_err_set(err, err_sz, "http registry response too large for %s "
                  "(limit %zu bytes)", c->url, max_bytes);
      free(buf);
      return 0;
    }
    if (chunk == 0) {
      for (;;) {
        if (!http_read_line(c, line, sizeof(line), deadline, err, err_sz)) {
          free(buf);
          return 0;
        }
        if (line[0] == '\0') {
          break;
        }
      }
      break;
    }
    if (chunk > (unsigned long long)(max_bytes - len)) {
      pkg_err_set(err, err_sz, "http registry response too large for %s "
                  "(limit %zu bytes)", c->url, max_bytes);
      free(buf);
      return 0;
    }
    size_t cl = (size_t)chunk;
    if (len + cl + 1 > cap) {
      size_t ncap = cap == 0 ? 1024u : cap;
      while (ncap < len + cl + 1) {
        if (ncap > max_bytes / 2) {
          ncap = max_bytes + 1;
          break;
        }
        ncap *= 2;
      }
      if (ncap > max_bytes + 1) {
        ncap = max_bytes + 1;
      }
      unsigned char *nb = (unsigned char *)realloc(buf, ncap);
      if (nb == NULL) {
        pkg_err_set(err, err_sz, "out of memory");
        free(buf);
        return 0;
      }
      buf = nb;
      cap = ncap;
    }
    if (!http_conn_read_exact(c, buf + len, cl, deadline, err, err_sz)) {
      free(buf);
      return 0;
    }
    len += cl;
    unsigned char crlf[2];
    if (!http_conn_read_exact(c, crlf, 2, deadline, err, err_sz)) {
      free(buf);
      return 0;
    }
    if (crlf[0] != '\r' || crlf[1] != '\n') {
      pkg_err_set(err, err_sz,
                  "http registry malformed chunk framing for %s", c->url);
      free(buf);
      return 0;
    }
  }
  if (buf == NULL) {
    buf = (unsigned char *)malloc(1);
    if (buf == NULL) {
      pkg_err_set(err, err_sz, "out of memory");
      return 0;
    }
  }
  buf[len] = '\0';
  *out = buf;
  *out_len = len;
  return 1;
}

static int http_fetch_once_deadline(const char *url, size_t max_bytes,
                                    int accept_not_found, int *redirects_left,
                                    int64_t deadline_in, int have_deadline,
                                    char **out, size_t *out_len,
                                    int *out_status, char *err, size_t err_sz) {
  *out = NULL;
  *out_len = 0;
  *out_status = 0;
  PkgHttpUrl parsed;
  if (!http_parse_url(url, &parsed, err, err_sz)) {
    return 0;
  }
  PkgHttpConn c;
  memset(&c, 0, sizeof(c));
  c.fd = -1;
  int override = http_timeout_override();
  c.timeout_ms = override > 0 ? override : PKG_HTTP_IO_TIMEOUT_MS;
  c.total_ms = override > 0 ? override : PKG_HTTP_TOTAL_TIMEOUT_MS;
  if (c.total_ms < c.timeout_ms) {
    c.total_ms = c.timeout_ms;
  }
  if (strlen(url) >= sizeof(c.url)) {
    pkg_err_set(err, err_sz, "http registry URL too long");
    return 0;
  }
  strcpy(c.url, url);
  int connect_ms = override > 0 ? override : PKG_HTTP_CONNECT_TIMEOUT_MS;
  int64_t now = http_now_ms();
  int64_t deadline = have_deadline ? deadline_in : now + c.total_ms;
  int64_t rem = deadline - now;
  if (rem <= 0) {
    pkg_err_set(err, err_sz, "http registry request timed out for %s",
                c.url);
    return 0;
  }
  if ((int64_t)connect_ms > rem) {
    connect_ms = (int)rem;
  }
  if (!http_connect(&c, &parsed, connect_ms, err, err_sz)) {
    return 0;
  }
  char req[PKG_PATH_MAX + 512];
  char host_header[300];
  if (strcmp(parsed.port, "80") == 0) {
    snprintf(host_header, sizeof(host_header), "%s", parsed.host);
  } else {
    snprintf(host_header, sizeof(host_header), "%s:%s", parsed.host,
             parsed.port);
  }
  int rn = snprintf(req, sizeof(req),
                    "GET %s HTTP/1.1\r\nHost: %s\r\n"
                    "User-Agent: lang-pkg/1\r\nAccept: */*\r\n"
                    "Connection: close\r\n\r\n",
                    parsed.path, host_header);
  if (rn < 0 || (size_t)rn >= sizeof(req)) {
    http_close(&c);
    pkg_err_set(err, err_sz, "http registry request too long");
    return 0;
  }
  if (!http_conn_write(&c, (const unsigned char *)req, (size_t)rn, deadline,
                       err, err_sz)) {
    http_close(&c);
    return 0;
  }
  char *hdr = (char *)malloc(PKG_HTTP_MAX_HEADER_BYTES);
  if (hdr == NULL) {
    http_close(&c);
    pkg_err_set(err, err_sz, "out of memory");
    return 0;
  }
  if (!http_read_headers(&c, hdr, PKG_HTTP_MAX_HEADER_BYTES, deadline, err,
                         err_sz)) {
    free(hdr);
    http_close(&c);
    return 0;
  }
  char *line_end = strstr(hdr, "\r\n");
  if (line_end == NULL) {
    pkg_err_set(err, err_sz, "http registry malformed status line for %s",
                c.url);
    free(hdr);
    http_close(&c);
    return 0;
  }
  *line_end = '\0';
  size_t status_len = strlen(hdr);
  if (status_len < 12 || memcmp(hdr, "HTTP/1.", 7) != 0 ||
      (hdr[7] != '0' && hdr[7] != '1') || hdr[8] != ' ' ||
      !isdigit((unsigned char)hdr[9]) ||
      !isdigit((unsigned char)hdr[10]) ||
      !isdigit((unsigned char)hdr[11]) ||
      (status_len > 12 && hdr[12] != ' ')) {
    pkg_err_set(err, err_sz, "http registry malformed status line for %s",
                c.url);
    free(hdr);
    http_close(&c);
    return 0;
  }
  int status = (hdr[9] - '0') * 100 + (hdr[10] - '0') * 10 +
               (hdr[11] - '0');
  if (status < 100 || status > 599) {
    pkg_err_set(err, err_sz, "http registry malformed status line for %s",
                c.url);
    free(hdr);
    http_close(&c);
    return 0;
  }
  char reason[128];
  const char *rp = status_len > 12 ? hdr + 13 : "";
  snprintf(reason, sizeof(reason), "%s", rp);
  for (char *r = reason; *r != '\0'; r++) {
    if ((unsigned char)*r < 0x20u || (unsigned char)*r >= 0x7fu) {
      *r = '\0';
      break;
    }
  }
  *out_status = status;
  char *loc = NULL;
  long long content_length = -1;
  int have_length = 0;
  int chunked = 0;
  int have_te = 0;
  int have_encoding = 0;
  int header_count = 0;
  char *p = line_end + 2;
  while (*p != '\0') {
    char *eol = strstr(p, "\r\n");
    if (eol == NULL) {
      eol = p + strlen(p);
    }
    if (eol == p) {
      break;
    }
    *eol = '\0';
    header_count++;
    if (header_count > 256) {
      pkg_err_set(err, err_sz, "http registry response has too many headers "
                  "for %s", c.url);
      free(hdr);
      http_close(&c);
      return 0;
    }
    if (p[0] == ' ' || p[0] == '\t') {
      pkg_err_set(err, err_sz,
                  "http registry obsolete folded header rejected for %s",
                  c.url);
      free(hdr);
      http_close(&c);
      return 0;
    }
    char *colon = strchr(p, ':');
    if (colon == NULL) {
      pkg_err_set(err, err_sz, "http registry malformed response header for "
                  "%s", c.url);
      free(hdr);
      http_close(&c);
      return 0;
    }
    *colon = '\0';
    char *name = http_trim(p);
    char *val = http_trim(colon + 1);
    if (!http_header_name_valid(name) || !http_header_value_valid(val)) {
      pkg_err_set(err, err_sz,
                  "http registry invalid response header for %s", c.url);
      free(hdr);
      http_close(&c);
      return 0;
    }
    if (strcasecmp(name, "Content-Length") == 0) {
      long long v = 0;
      if (!http_parse_int(val, &v)) {
        pkg_err_set(err, err_sz, "http registry invalid Content-Length for %s",
                    c.url);
        free(hdr);
        http_close(&c);
        return 0;
      }
      if (have_length && content_length != v) {
        pkg_err_set(err, err_sz,
                    "http registry conflicting Content-Length for %s", c.url);
        free(hdr);
        http_close(&c);
        return 0;
      }
      content_length = v;
      have_length = 1;
    } else if (strcasecmp(name, "Transfer-Encoding") == 0) {
      if (have_te || strcasecmp(val, "chunked") != 0) {
        pkg_err_set(err, err_sz,
                    "http registry unsupported or duplicate "
                    "Transfer-Encoding '%s' for %s", val, c.url);
        free(hdr);
        http_close(&c);
        return 0;
      }
      chunked = 1;
      have_te = 1;
    } else if (strcasecmp(name, "Content-Encoding") == 0) {
      if (have_encoding || strcasecmp(val, "identity") != 0) {
        pkg_err_set(err, err_sz,
                    "http registry unsupported or duplicate "
                    "Content-Encoding '%s' for %s", val, c.url);
        free(hdr);
        http_close(&c);
        return 0;
      }
      have_encoding = 1;
    } else if (strcasecmp(name, "Location") == 0) {
      if (loc != NULL) {
        pkg_err_set(err, err_sz,
                    "http registry duplicate Location header for %s", c.url);
        free(hdr);
        http_close(&c);
        return 0;
      }
      loc = val;
    }
    p = eol + 2;
  }
  (void)have_encoding;
  if (have_te && have_length) {
    pkg_err_set(err, err_sz,
                "http registry response has both Transfer-Encoding and "
                "Content-Length for %s", c.url);
    free(hdr);
    http_close(&c);
    return 0;
  }
  if (status == 301 || status == 302 || status == 303 || status == 307 ||
      status == 308) {
    if (loc == NULL || loc[0] == '\0') {
      pkg_err_set(err, err_sz, "http registry redirect missing Location for %s",
                  c.url);
      free(hdr);
      http_close(&c);
      return 0;
    }
    if (*redirects_left <= 0) {
      pkg_err_set(err, err_sz, "http registry redirect limit exceeded for %s",
                  c.url);
      free(hdr);
      http_close(&c);
      return 0;
    }
    char *loc_copy = strdup(loc);
    if (loc_copy == NULL) {
      pkg_err_set(err, err_sz, "out of memory");
      free(hdr);
      http_close(&c);
      return 0;
    }
    PkgHttpUrl next;
    if (!http_resolve_location(&parsed, loc_copy, &next, err, err_sz)) {
      free(loc_copy);
      free(hdr);
      http_close(&c);
      return 0;
    }
    free(loc_copy);
    free(hdr);
    http_close(&c);
    (*redirects_left)--;
    char next_url[PKG_PATH_MAX];
    http_format_url(&next, next_url, sizeof(next_url));
    return http_fetch_once_deadline(next_url, max_bytes, accept_not_found,
                                    redirects_left, deadline, 1, out, out_len,
                                    out_status, err, err_sz);
  }
  if (status == 404 && accept_not_found) {
    free(hdr);
    http_close(&c);
    *out = NULL;
    *out_len = 0;
    *out_status = 404;
    return 1;
  }
  if (status != 200) {
    pkg_err_set(err, err_sz, "http registry response error for %s: HTTP %d %s",
                c.url, status, reason);
    free(hdr);
    http_close(&c);
    return 0;
  }
  unsigned char *body = NULL;
  size_t body_len = 0;
  if (chunked) {
    int ok = http_read_chunked(&c, max_bytes, deadline, &body, &body_len, err,
                               err_sz);
    free(hdr);
    http_close(&c);
    if (!ok) {
      return 0;
    }
  } else if (have_length) {
    if (content_length < 0 || (unsigned long long)content_length > max_bytes) {
      pkg_err_set(err, err_sz, "http registry response too large for %s "
                  "(limit %zu bytes)", c.url, max_bytes);
      free(hdr);
      http_close(&c);
      return 0;
    }
    body_len = (size_t)content_length;
    body = (unsigned char *)malloc(body_len + 1);
    if (body == NULL) {
      pkg_err_set(err, err_sz, "out of memory");
      free(hdr);
      http_close(&c);
      return 0;
    }
    if (!http_conn_read_exact(&c, body, body_len, deadline, err, err_sz)) {
      free(body);
      free(hdr);
      http_close(&c);
      return 0;
    }
    body[body_len] = '\0';
    free(hdr);
    http_close(&c);
  } else {
    size_t cap = 1024;
    body = (unsigned char *)malloc(cap + 1);
    if (body == NULL) {
      pkg_err_set(err, err_sz, "out of memory");
      free(hdr);
      http_close(&c);
      return 0;
    }
    for (;;) {
      if (c.pos >= c.len) {
        int r = http_conn_fill(&c, deadline, err, err_sz);
        if (r < 0) {
          free(body);
          free(hdr);
          http_close(&c);
          return 0;
        }
        if (r == 0) {
          break;
        }
      }
      size_t avail = c.len - c.pos;
      if (avail > max_bytes - body_len) {
        pkg_err_set(err, err_sz, "http registry response too large for %s "
                    "(limit %zu bytes)", c.url, max_bytes);
        free(body);
        free(hdr);
        http_close(&c);
        return 0;
      }
      if (body_len + avail + 1 > cap) {
        size_t ncap = cap;
        while (ncap < body_len + avail + 1) {
          if (ncap > max_bytes / 2) {
            ncap = max_bytes + 1;
            break;
          }
          ncap *= 2;
        }
        if (ncap > max_bytes + 1) {
          ncap = max_bytes + 1;
        }
        unsigned char *nb = (unsigned char *)realloc(body, ncap);
        if (nb == NULL) {
          pkg_err_set(err, err_sz, "out of memory");
          free(body);
          free(hdr);
          http_close(&c);
          return 0;
        }
        body = nb;
        cap = ncap;
      }
      memcpy(body + body_len, c.buf + c.pos, avail);
      body_len += avail;
      c.pos += avail;
    }
    body[body_len] = '\0';
    free(hdr);
    http_close(&c);
  }
  *out = (char *)body;
  *out_len = body_len;
  return 1;
}

int pkg_http_get(const char *url, size_t max_bytes, int accept_not_found,
                 char **out, size_t *out_len, int *out_status, char *err,
                 size_t err_sz) {
  if (out != NULL) {
    *out = NULL;
  }
  if (out_len != NULL) {
    *out_len = 0;
  }
  if (out_status != NULL) {
    *out_status = 0;
  }
  if (url == NULL) {
    pkg_err_set(err, err_sz, "missing http registry URL");
    return 0;
  }
  int redirects_left = PKG_HTTP_MAX_REDIRECTS;
  return http_fetch_once_deadline(url, max_bytes, accept_not_found,
                                  &redirects_left, 0, 0, out, out_len,
                                  out_status, err, err_sz);
}

int pkg_url_join(const char *base, const char *rel, char *out, size_t out_sz,
                 char *err, size_t err_sz) {
  if (base == NULL || rel == NULL) {
    pkg_err_set(err, err_sz, "missing URL path");
    return 0;
  }
  for (const unsigned char *p = (const unsigned char *)rel; *p != '\0'; p++) {
    if (*p < 0x20u || *p == 0x7fu) {
      pkg_err_set(err, err_sz, "invalid control byte in URL path");
      return 0;
    }
  }
  size_t bl = strlen(base);
  while (bl > 0 && base[bl - 1] == '/') {
    bl--;
  }
  size_t rl = strlen(rel);
  while (rl > 0 && rel[0] == '/') {
    rel++;
    rl--;
  }
  size_t pos = 0;
  if (bl >= out_sz) {
    pkg_err_set(err, err_sz, "http registry URL too long");
    return 0;
  }
  memcpy(out, base, bl);
  pos = bl;
  if (rel[0] != '\0') {
    if (pos + 1 >= out_sz) {
      pkg_err_set(err, err_sz, "http registry URL too long");
      return 0;
    }
    out[pos++] = '/';
    static const char hex[] = "0123456789ABCDEF";
    for (size_t i = 0; i < rl; i++) {
      unsigned char ch = (unsigned char)rel[i];
      int keep = (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
                 (ch >= '0' && ch <= '9') || ch == '-' || ch == '.' ||
                 ch == '_' || ch == '~' || ch == '/';
      if (keep) {
        if (pos + 1 >= out_sz) {
          pkg_err_set(err, err_sz, "http registry URL too long");
          return 0;
        }
        out[pos++] = (char)ch;
      } else {
        if (pos + 3 >= out_sz) {
          pkg_err_set(err, err_sz, "http registry URL too long");
          return 0;
        }
        out[pos++] = '%';
        out[pos++] = hex[ch >> 4];
        out[pos++] = hex[ch & 0x0fu];
      }
    }
  }
  out[pos] = '\0';
  return 1;
}

int pkg_http_validate_url(const char *url, char *err, size_t err_sz) {
  PkgHttpUrl parsed;
  return http_parse_url(url, &parsed, err, err_sz);
}
