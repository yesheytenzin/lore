#include "pkg/pkg_internal.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#include <zlib.h>

#define PKG_ARCHIVE_MAX_FILES 100000u
#define PKG_ARCHIVE_MAX_ENTRY_BYTES PKG_HTTP_MAX_PACKAGE_BYTES
#define PKG_ARCHIVE_MAX_PATH 4096u

typedef struct {
  unsigned char *buf;
  size_t len;
  size_t cap;
  int oom;
} ByteBuf;

static void bb_append(ByteBuf *b, const void *data, size_t len) {
  if (b->oom || len == 0) {
    return;
  }
  if (b->len + len > b->cap) {
    size_t ncap = b->cap == 0 ? 1024u : b->cap;
    while (ncap < b->len + len) {
      if (ncap > SIZE_MAX / 2) {
        b->oom = 1;
        return;
      }
      ncap *= 2;
    }
    unsigned char *nb = (unsigned char *)realloc(b->buf, ncap);
    if (nb == NULL) {
      b->oom = 1;
      return;
    }
    b->buf = nb;
    b->cap = ncap;
  }
  memcpy(b->buf + b->len, data, len);
  b->len += len;
}

static void bb_zeros(ByteBuf *b, size_t len) {
  if (b->oom || len == 0) {
    return;
  }
  if (b->len + len > b->cap) {
    size_t ncap = b->cap == 0 ? 1024u : b->cap;
    while (ncap < b->len + len) {
      if (ncap > SIZE_MAX / 2) {
        b->oom = 1;
        return;
      }
      ncap *= 2;
    }
    unsigned char *nb = (unsigned char *)realloc(b->buf, ncap);
    if (nb == NULL) {
      b->oom = 1;
      return;
    }
    b->buf = nb;
    b->cap = ncap;
  }
  memset(b->buf + b->len, 0, len);
  b->len += len;
}

static int tar_octal(char *out, size_t width, uint64_t value) {
  /* width includes trailing NUL; use width-1 octal digits. */
  if (width < 2) {
    return 0;
  }
  size_t digits = width - 1;
  for (size_t i = 0; i < digits; i++) {
    out[digits - 1 - i] = (char)('0' + (value & 7u));
    value >>= 3;
  }
  if (value != 0) {
    return 0;
  }
  out[digits] = '\0';
  return 1;
}

static int tar_split_path(const char *path, char *name, char *prefix,
                          char *err, size_t err_sz) {
  size_t pl = strlen(path);
  if (pl == 0 || pl > 255) {
    pkg_err_set(err, err_sz, "archive path too long for deterministic tar: %s",
                path);
    return 0;
  }
  if (pl <= 100) {
    memcpy(name, path, pl + 1);
    prefix[0] = '\0';
    return 1;
  }
  size_t split = pl;
  while (split > 0) {
    split--;
    if (path[split] != '/') {
      continue;
    }
    size_t pre_len = split;
    size_t suf_len = pl - split - 1;
    if (pre_len > 0 && pre_len <= 155 && suf_len > 0 && suf_len <= 100) {
      memcpy(prefix, path, pre_len);
      prefix[pre_len] = '\0';
      memcpy(name, path + split + 1, suf_len + 1);
      return 1;
    }
  }
  pkg_err_set(err, err_sz, "archive path too long for deterministic tar: %s",
              path);
  return 0;
}

static int tar_append_file(ByteBuf *out, const char *rel,
                           const unsigned char *data, size_t len, char *err,
                           size_t err_sz) {
  unsigned char hdr[512];
  memset(hdr, 0, sizeof(hdr));
  char name[101];
  char prefix[156];
  if (!tar_split_path(rel, name, prefix, err, err_sz)) {
    return 0;
  }
  memcpy(hdr, name, strlen(name));
  if (!tar_octal((char *)hdr + 100, 8, 0644)) {
    pkg_err_set(err, err_sz, "archive mode encoding failed");
    return 0;
  }
  if (!tar_octal((char *)hdr + 108, 8, 0) ||
      !tar_octal((char *)hdr + 116, 8, 0) ||
      !tar_octal((char *)hdr + 124, 12, (uint64_t)len) ||
      !tar_octal((char *)hdr + 136, 12, 0)) {
    pkg_err_set(err, err_sz, "archive metadata encoding failed");
    return 0;
  }
  memset(hdr + 148, ' ', 8);
  hdr[156] = '0';
  memcpy(hdr + 257, "ustar", 6);
  memcpy(hdr + 263, "00", 2);
  if (prefix[0] != '\0') {
    memcpy(hdr + 345, prefix, strlen(prefix));
  }
  unsigned int sum = 0;
  for (size_t i = 0; i < sizeof(hdr); i++) {
    sum += hdr[i];
  }
  char chk[7];
  snprintf(chk, sizeof(chk), "%06o", sum & 0777777u);
  memcpy(hdr + 148, chk, 6);
  hdr[154] = '\0';
  hdr[155] = ' ';
  bb_append(out, hdr, sizeof(hdr));
  bb_append(out, data, len);
  size_t pad = (512u - (len % 512u)) % 512u;
  bb_zeros(out, pad);
  return !out->oom;
}

static int tar_gzip(unsigned char *in, size_t in_len,
                    unsigned char **out, size_t *out_len, char *err,
                    size_t err_sz) {
  z_stream zs;
  memset(&zs, 0, sizeof(zs));
  if (deflateInit2(&zs, Z_DEFAULT_COMPRESSION, Z_DEFLATED, 15 + 16, 8,
                   Z_DEFAULT_STRATEGY) != Z_OK) {
    pkg_err_set(err, err_sz, "cannot initialize gzip compressor");
    return 0;
  }
  gz_header gzh;
  memset(&gzh, 0, sizeof(gzh));
  gzh.time = 0;
  gzh.os = 3;
  (void)deflateSetHeader(&zs, &gzh);
  size_t bound = (size_t)deflateBound(&zs, (uLong)in_len) + 64u;
  unsigned char *buf = (unsigned char *)malloc(bound);
  if (buf == NULL) {
    deflateEnd(&zs);
    pkg_err_set(err, err_sz, "out of memory");
    return 0;
  }
  zs.next_in = (Bytef *)in;
  zs.avail_in = 0;
  zs.next_out = buf;
  zs.avail_out = (uInt)bound;
  size_t in_off = 0;
  size_t total = 0;
  int rc = Z_OK;
  while (rc != Z_STREAM_END) {
    if (zs.avail_in == 0 && in_off < in_len) {
      size_t chunk = in_len - in_off;
      if (chunk > 0x7fffffffu) {
        chunk = 0x7fffffffu;
      }
      zs.next_in = (Bytef *)(in + in_off);
      zs.avail_in = (uInt)chunk;
      in_off += chunk;
    }
    if (zs.avail_out == 0) {
      size_t ncap = bound * 2;
      unsigned char *nb = (unsigned char *)realloc(buf, ncap);
      if (nb == NULL) {
        free(buf);
        deflateEnd(&zs);
        pkg_err_set(err, err_sz, "out of memory");
        return 0;
      }
      buf = nb;
      zs.next_out = buf + total;
      zs.avail_out = (uInt)(ncap - total);
      bound = ncap;
    }
    uInt before_out = zs.avail_out;
    rc = deflate(&zs, in_off >= in_len ? Z_FINISH : Z_NO_FLUSH);
    total += (size_t)(before_out - zs.avail_out);
    if (rc == Z_STREAM_ERROR) {
      free(buf);
      deflateEnd(&zs);
      pkg_err_set(err, err_sz, "gzip compression failed");
      return 0;
    }
  }
  deflateEnd(&zs);
  *out = buf;
  *out_len = total;
  return 1;
}

int pkg_tar_write_tree(const char *dir, int symlink_policy, int gzip,
                       unsigned char **out, size_t *out_len, char *err,
                       size_t err_sz) {
  *out = NULL;
  *out_len = 0;
  PkgTree tree;
  char terr[PKG_ERR_MAX];
  terr[0] = '\0';
  if (!pkg_tree_hash_policy(dir, symlink_policy, &tree, terr, sizeof(terr))) {
    pkg_err_set(err, err_sz, "%s", terr);
    return 0;
  }
  ByteBuf tar;
  memset(&tar, 0, sizeof(tar));
  int ok = 1;
  for (size_t i = 0; i < tree.n_files; i++) {
    char *data = NULL;
    size_t len = 0;
    char rerr[PKG_ERR_MAX];
    rerr[0] = '\0';
    if (!pkg_read_file(tree.files[i].abs, PKG_ARCHIVE_MAX_ENTRY_BYTES, &data,
                       &len, rerr, sizeof(rerr))) {
      pkg_err_set(err, err_sz, "cannot read '%s' for archive: %s",
                  tree.files[i].rel, rerr);
      ok = 0;
      break;
    }
    int wr = tar_append_file(&tar, tree.files[i].rel, (unsigned char *)data,
                             len, err, err_sz);
    free(data);
    if (!wr) {
      ok = 0;
      break;
    }
  }
  pkg_tree_free(&tree);
  if (!ok) {
    free(tar.buf);
    return 0;
  }
  static const unsigned char zeros[1024];
  bb_append(&tar, zeros, sizeof(zeros));
  if (tar.oom) {
    free(tar.buf);
    pkg_err_set(err, err_sz, "out of memory");
    return 0;
  }
  if (!gzip) {
    *out = tar.buf;
    *out_len = tar.len;
    return 1;
  }
  unsigned char *gz = NULL;
  size_t gz_len = 0;
  int gr = tar_gzip(tar.buf, tar.len, &gz, &gz_len, err, err_sz);
  free(tar.buf);
  if (!gr) {
    return 0;
  }
  *out = gz;
  *out_len = gz_len;
  return 1;
}

static int archive_gunzip(unsigned char *in, size_t in_len,
                          unsigned char **out, size_t *out_len, char *err,
                          size_t err_sz) {
  if (in_len < 2 || in[0] != 0x1f || in[1] != 0x8b) {
    unsigned char *copy = (unsigned char *)malloc(in_len + 1);
    if (copy == NULL) {
      pkg_err_set(err, err_sz, "out of memory");
      return 0;
    }
    memcpy(copy, in, in_len);
    copy[in_len] = '\0';
    *out = copy;
    *out_len = in_len;
    return 1;
  }
  z_stream zs;
  memset(&zs, 0, sizeof(zs));
  if (inflateInit2(&zs, 15 + 16) != Z_OK) {
    pkg_err_set(err, err_sz, "cannot initialize gzip decompressor");
    return 0;
  }
  size_t cap = 1024u * 1024u;
  unsigned char *buf = (unsigned char *)malloc(cap);
  if (buf == NULL) {
    inflateEnd(&zs);
    pkg_err_set(err, err_sz, "out of memory");
    return 0;
  }
  size_t total = 0;
  size_t in_off = 0;
  int rc = Z_OK;
  while (rc != Z_STREAM_END) {
    if (zs.avail_in == 0 && in_off < in_len) {
      size_t chunk = in_len - in_off;
      if (chunk > 0x7fffffffu) {
        chunk = 0x7fffffffu;
      }
      zs.next_in = (Bytef *)(in + in_off);
      zs.avail_in = (uInt)chunk;
      in_off += chunk;
    }
    if (total >= PKG_ARCHIVE_MAX_ENTRY_BYTES) {
      free(buf);
      inflateEnd(&zs);
      pkg_err_set(err, err_sz, "archive exceeds %u byte decompressed limit",
                  PKG_ARCHIVE_MAX_ENTRY_BYTES);
      return 0;
    }
    if (total == cap) {
      size_t ncap = cap * 2;
      if (ncap > PKG_ARCHIVE_MAX_ENTRY_BYTES) {
        ncap = PKG_ARCHIVE_MAX_ENTRY_BYTES;
      }
      unsigned char *nb = (unsigned char *)realloc(buf, ncap);
      if (nb == NULL) {
        free(buf);
        inflateEnd(&zs);
        pkg_err_set(err, err_sz, "out of memory");
        return 0;
      }
      buf = nb;
      cap = ncap;
    }
    zs.next_out = buf + total;
    zs.avail_out = (uInt)(cap - total);
    uInt before_out = zs.avail_out;
    rc = inflate(&zs, Z_NO_FLUSH);
    total += (size_t)(before_out - zs.avail_out);
    if (rc == Z_STREAM_END) {
      break;
    }
    if (rc != Z_OK) {
      free(buf);
      inflateEnd(&zs);
      pkg_err_set(err, err_sz, rc == Z_BUF_ERROR
                                   ? "archive gzip stream truncated or exceeds "
                                     "size limit"
                                   : "archive gzip stream is corrupt");
      return 0;
    }
    if (zs.avail_in == 0 && zs.avail_out != 0 && in_off >= in_len) {
      free(buf);
      inflateEnd(&zs);
      pkg_err_set(err, err_sz, "archive gzip stream is truncated");
      return 0;
    }
  }
  inflateEnd(&zs);
  if (in_off < in_len || zs.avail_in != 0) {
    free(buf);
    pkg_err_set(err, err_sz, "archive has trailing data after gzip stream");
    return 0;
  }
  *out = buf;
  *out_len = total;
  return 1;
}

static int tar_parse_octal(const unsigned char *field, size_t len,
                           uint64_t *out) {
  size_t i = 0;
  while (i < len && (field[i] == ' ' || field[i] == '\0')) {
    i++;
  }
  if (i == len) {
    *out = 0;
    return 1;
  }
  uint64_t v = 0;
  int any = 0;
  while (i < len && field[i] != '\0' && field[i] != ' ') {
    unsigned char ch = field[i];
    if (ch < '0' || ch > '7') {
      return 0;
    }
    if (v > (UINT64_MAX >> 3)) {
      return 0;
    }
    v = (v << 3) + (uint64_t)(ch - '0');
    any = 1;
    i++;
  }
  if (!any) {
    return 0;
  }
  while (i < len) {
    if (field[i] != ' ' && field[i] != '\0') {
      return 0;
    }
    i++;
  }
  *out = v;
  return 1;
}

static int tar_block_is_zero(const unsigned char *b, size_t n) {
  for (size_t i = 0; i < n; i++) {
    if (b[i] != 0) {
      return 0;
    }
  }
  return 1;
}

static int archive_safe_path(const char *in, char *out, size_t out_sz,
                             int allow_dir_suffix, char *err, size_t err_sz) {
  if (in == NULL || in[0] == '\0') {
    pkg_err_set(err, err_sz, "archive contains empty path");
    return 0;
  }
  size_t len = strlen(in);
  while (len > 0 && in[len - 1] == '/') {
    if (!allow_dir_suffix) {
      pkg_err_set(err, err_sz, "archive file path has trailing slash");
      return 0;
    }
    len--;
  }
  if (len == 0) {
    pkg_err_set(err, err_sz, "archive contains empty path");
    return 0;
  }
  char tmp[PKG_ARCHIVE_MAX_PATH];
  if (len >= sizeof(tmp)) {
    pkg_err_set(err, err_sz, "archive path too long");
    return 0;
  }
  memcpy(tmp, in, len);
  tmp[len] = '\0';
  const char *p = tmp;
  while (p[0] == '.' && p[1] == '/') {
    p += 2;
  }
  if (p[0] == '/') {
    pkg_err_set(err, err_sz, "archive path traversal rejected: absolute path");
    return 0;
  }
  if (p[0] == '\0') {
    pkg_err_set(err, err_sz, "archive contains empty path");
    return 0;
  }
  size_t n = strlen(p);
  if (n >= out_sz) {
    pkg_err_set(err, err_sz, "archive path too long");
    return 0;
  }
  size_t pos = 0;
  const char *q = p;
  while (*q != '\0') {
    const char *seg = q;
    while (*q != '\0' && *q != '/') {
      unsigned char ch = (unsigned char)*q;
      if (ch == 0 || ch < 0x20u || ch == 0x7fu || ch == '\\') {
        pkg_err_set(err, err_sz, "archive path contains invalid character");
        return 0;
      }
      q++;
    }
    size_t sl = (size_t)(q - seg);
    if (sl == 0) {
      pkg_err_set(err, err_sz, "archive path contains empty component");
      return 0;
    }
    if (sl == 1 && seg[0] == '.') {
      pkg_err_set(err, err_sz, "archive path contains '.' component");
      return 0;
    }
    if (sl == 2 && seg[0] == '.' && seg[1] == '.') {
      pkg_err_set(err, err_sz,
                  "archive path traversal rejected: '..' component");
      return 0;
    }
    if (pos + sl + (pos > 0 ? 1u : 0u) >= out_sz) {
      pkg_err_set(err, err_sz, "archive path too long");
      return 0;
    }
    if (pos > 0) {
      out[pos++] = '/';
    }
    memcpy(out + pos, seg, sl);
    pos += sl;
    if (*q == '/') {
      q++;
      if (*q == '\0') {
        if (!allow_dir_suffix) {
          pkg_err_set(err, err_sz, "archive file path has trailing slash");
          return 0;
        }
      }
    }
  }
  out[pos] = '\0';
  return 1;
}

static int archive_mkdir_safe(const char *dest, const char *rel, char *err,
                              size_t err_sz) {
  char full[PKG_PATH_MAX];
  size_t dl = strlen(dest);
  size_t rl = strlen(rel);
  if (dl + 1 + rl >= sizeof(full)) {
    pkg_err_set(err, err_sz, "archive path too long");
    return 0;
  }
  memcpy(full, dest, dl);
  full[dl] = '/';
  memcpy(full + dl + 1, rel, rl + 1);
  size_t i = dl + 1;
  while (i <= dl + 1 + rl) {
    if (full[i] != '/' && full[i] != '\0') {
      i++;
      continue;
    }
    char saved = full[i];
    full[i] = '\0';
    struct stat st;
    if (lstat(full, &st) == 0) {
      if (!S_ISDIR(st.st_mode)) {
        pkg_err_set(err, err_sz, "archive path conflicts with existing file");
        return 0;
      }
    } else if (mkdir(full, 0775) != 0 && errno != EEXIST) {
      pkg_err_set(err, err_sz, "cannot create archive directory: %s",
                  strerror(errno));
      return 0;
    }
    full[i] = saved;
    i++;
  }
  return 1;
}

static int pax_next_record(const unsigned char *data, size_t len, size_t *off,
                           char **key, char **value, char *err, size_t err_sz) {
  if (*off >= len) {
    pkg_err_set(err, err_sz, "archive pax header is truncated");
    return 0;
  }
  size_t p = *off;
  size_t rec_len = 0;
  int any = 0;
  while (p < len && data[p] >= '0' && data[p] <= '9') {
    if (rec_len > 1000000u) {
      pkg_err_set(err, err_sz, "archive pax record is too large");
      return 0;
    }
    rec_len = rec_len * 10 + (size_t)(data[p] - '0');
    any = 1;
    p++;
  }
  if (!any || p >= len || data[p] != ' ') {
    pkg_err_set(err, err_sz, "archive pax header is malformed");
    return 0;
  }
  if (rec_len < 4 || *off + rec_len > len) {
    pkg_err_set(err, err_sz, "archive pax record length is invalid");
    return 0;
  }
  size_t end = *off + rec_len;
  if (end == 0 || data[end - 1] != '\n') {
    pkg_err_set(err, err_sz, "archive pax record is malformed");
    return 0;
  }
  p++;
  const unsigned char *eq = NULL;
  for (size_t i = p; i < end - 1; i++) {
    if (data[i] == '=') {
      eq = data + i;
      break;
    }
  }
  if (eq == NULL) {
    pkg_err_set(err, err_sz, "archive pax record is malformed");
    return 0;
  }
  size_t kl = (size_t)(eq - (data + p));
  size_t vl = (end - 1) - (size_t)(eq - data) - 1;
  char *k = (char *)malloc(kl + 1);
  char *v = (char *)malloc(vl + 1);
  if (k == NULL || v == NULL) {
    free(k);
    free(v);
    pkg_err_set(err, err_sz, "out of memory");
    return 0;
  }
  memcpy(k, data + p, kl);
  k[kl] = '\0';
  memcpy(v, eq + 1, vl);
  v[vl] = '\0';
  *key = k;
  *value = v;
  *off = end;
  return 1;
}

int pkg_archive_extract(unsigned char *data, size_t len,
                        const char *dest, char *err, size_t err_sz) {
  if (data == NULL || dest == NULL) {
    pkg_err_set(err, err_sz, "invalid archive extraction arguments");
    return 0;
  }
  unsigned char *decoded = NULL;
  size_t dlen = 0;
  if (!archive_gunzip(data, len, &decoded, &dlen, err, err_sz)) {
    return 0;
  }
  if (!pkg_mkdir_p(dest)) {
    free(decoded);
    pkg_err_set(err, err_sz, "cannot create archive extraction directory");
    return 0;
  }
  size_t off = 0;
  size_t file_count = 0;
  size_t entry_count = 0;
  char *pending_path = NULL;
  uint64_t pending_size = 0;
  int have_pending_size = 0;
  int ok = 1;
  while (off + 512 <= dlen) {
    const unsigned char *hdr = decoded + off;
    if (tar_block_is_zero(hdr, 512)) {
      break;
    }
    unsigned long stored_sum = 0;
    unsigned int sum = 0;
    for (size_t i = 0; i < 512; i++) {
      unsigned char ch = (i >= 148 && i < 156) ? (unsigned char)' ' : hdr[i];
      sum += ch;
    }
    char chk_field[9];
    memcpy(chk_field, hdr + 148, 8);
    chk_field[8] = '\0';
    uint64_t chk_val = 0;
    if (!tar_parse_octal((const unsigned char *)chk_field, 8, &chk_val) ||
        chk_val != sum) {
      pkg_err_set(err, err_sz, "archive tar header checksum mismatch");
      ok = 0;
      break;
    }
    stored_sum = (unsigned long)chk_val;
    (void)stored_sum;
    char name[101];
    memcpy(name, hdr, 100);
    name[100] = '\0';
    char prefix[156];
    char magic[7];
    memcpy(magic, hdr + 257, 6);
    magic[6] = '\0';
    if (strcmp(magic, "ustar") == 0) {
      memcpy(prefix, hdr + 345, 155);
      prefix[155] = '\0';
    } else {
      prefix[0] = '\0';
    }
    uint64_t size = 0;
    if (!tar_parse_octal(hdr + 124, 12, &size)) {
      pkg_err_set(err, err_sz, "archive tar entry has invalid size");
      ok = 0;
      break;
    }
    if (hdr[156] == 'x' || hdr[156] == 'L') {
      if (size > PKG_ARCHIVE_MAX_ENTRY_BYTES ||
          off + 512 + (size_t)size > dlen) {
        pkg_err_set(err, err_sz, "archive tar metadata entry is truncated");
        ok = 0;
        break;
      }
      const unsigned char *payload = decoded + off + 512;
      if (hdr[156] == 'L') {
        size_t n = (size_t)size;
        while (n > 0 && payload[n - 1] == '\0') {
          n--;
        }
        for (size_t i = 0; i < n; i++) {
          if (payload[i] == '\0') {
            pkg_err_set(err, err_sz, "archive GNU long path contains NUL");
            ok = 0;
            break;
          }
        }
        if (!ok) {
          break;
        }
        char *np = (char *)malloc(n + 1);
        if (np == NULL) {
          pkg_err_set(err, err_sz, "out of memory");
          ok = 0;
          break;
        }
        memcpy(np, payload, n);
        np[n] = '\0';
        free(pending_path);
        pending_path = np;
      } else {
        size_t poff = 0;
        while (poff < (size_t)size) {
          char *key = NULL;
          char *val = NULL;
          if (!pax_next_record(payload, (size_t)size, &poff, &key, &val, err,
                               err_sz)) {
            free(key);
            free(val);
            ok = 0;
            break;
          }
          if (strcmp(key, "path") == 0) {
            free(pending_path);
            pending_path = strdup(val);
            if (pending_path == NULL) {
              free(key);
              free(val);
              pkg_err_set(err, err_sz, "out of memory");
              ok = 0;
              break;
            }
          } else if (strcmp(key, "size") == 0) {
            uint64_t pv = 0;
            int good = val[0] != '\0';
            for (const char *vp = val; *vp != '\0' && good; vp++) {
              if (*vp < '0' || *vp > '9') {
                good = 0;
                break;
              }
              if (pv > UINT64_MAX / 10) {
                good = 0;
                break;
              }
              pv = pv * 10 + (uint64_t)(*vp - '0');
            }
            if (!good) {
              pkg_err_set(err, err_sz, "archive pax size is invalid");
              ok = 0;
            } else {
              pending_size = pv;
              have_pending_size = 1;
            }
          }
          free(key);
          free(val);
          if (!ok) {
            break;
          }
        }
        if (!ok) {
          break;
        }
      }
      size_t pad = (512u - ((size_t)size % 512u)) % 512u;
      off += 512u + (size_t)size + pad;
      continue;
    }
    if (hdr[156] == 'g') {
      if (size > PKG_ARCHIVE_MAX_ENTRY_BYTES ||
          off + 512 + (size_t)size > dlen) {
        pkg_err_set(err, err_sz, "archive tar global pax header is truncated");
        ok = 0;
        break;
      }
      size_t pad = (512u - ((size_t)size % 512u)) % 512u;
      off += 512u + (size_t)size + pad;
      continue;
    }
    if (hdr[156] != '0' && hdr[156] != '\0' && hdr[156] != '5') {
      pkg_err_set(err, err_sz,
                  "archive contains unsupported entry type (only regular "
                  "files and directories are allowed)");
      ok = 0;
      break;
    }
    uint64_t use_size = have_pending_size ? pending_size : size;
    if (use_size > PKG_ARCHIVE_MAX_ENTRY_BYTES ||
        off + 512 > dlen) {
      pkg_err_set(err, err_sz, "archive entry exceeds size limit");
      ok = 0;
      break;
    }
    if (use_size > (uint64_t)(dlen - off - 512)) {
      pkg_err_set(err, err_sz, "archive tar entry is truncated");
      ok = 0;
      break;
    }
    size_t pad = (512u - ((size_t)use_size % 512u)) % 512u;
    if ((size_t)use_size + pad > dlen - off - 512) {
      pkg_err_set(err, err_sz, "archive tar entry is truncated");
      ok = 0;
      break;
    }
    char combined[PKG_ARCHIVE_MAX_PATH];
    if (pending_path != NULL) {
      if (strlen(pending_path) >= sizeof(combined)) {
        pkg_err_set(err, err_sz, "archive path too long");
        ok = 0;
        break;
      }
      strcpy(combined, pending_path);
    } else if (prefix[0] != '\0') {
      int cn = snprintf(combined, sizeof(combined), "%s/%s", prefix, name);
      if (cn < 0 || (size_t)cn >= sizeof(combined)) {
        pkg_err_set(err, err_sz, "archive path too long");
        ok = 0;
        break;
      }
    } else {
      if (strlen(name) >= sizeof(combined)) {
        pkg_err_set(err, err_sz, "archive path too long");
        ok = 0;
        break;
      }
      strcpy(combined, name);
    }
    char clean[PKG_ARCHIVE_MAX_PATH];
    int is_dir = hdr[156] == '5';
    if (!archive_safe_path(combined, clean, sizeof(clean), is_dir, err,
                           err_sz)) {
      ok = 0;
      break;
    }
    if (is_dir) {
      if ((size_t)use_size != 0) {
        pkg_err_set(err, err_sz, "archive directory entry has data");
        ok = 0;
        break;
      }
      if (++entry_count > PKG_ARCHIVE_MAX_FILES ||
          !archive_mkdir_safe(dest, clean, err, err_sz)) {
        ok = 0;
        break;
      }
    } else {
      if (++file_count > PKG_ARCHIVE_MAX_FILES) {
        pkg_err_set(err, err_sz, "archive exceeds %u file limit",
                    PKG_ARCHIVE_MAX_FILES);
        ok = 0;
        break;
      }
      char parent[PKG_ARCHIVE_MAX_PATH];
      strcpy(parent, clean);
      char *slash = strrchr(parent, '/');
      if (slash != NULL) {
        *slash = '\0';
        if (!archive_mkdir_safe(dest, parent, err, err_sz)) {
          ok = 0;
          break;
        }
      }
      char full[PKG_PATH_MAX];
      int fn = snprintf(full, sizeof(full), "%s/%s", dest, clean);
      if (fn < 0 || (size_t)fn >= sizeof(full)) {
        pkg_err_set(err, err_sz, "archive path too long");
        ok = 0;
        break;
      }
      int fd = open(full, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0644);
      if (fd < 0) {
        pkg_err_set(err, err_sz,
                    "cannot create extracted archive file '%s': %s", clean,
                    strerror(errno));
        ok = 0;
        break;
      }
      const unsigned char *payload = decoded + off + 512;
      size_t left = (size_t)use_size;
      size_t poff = 0;
      while (left > 0) {
        ssize_t w = write(fd, payload + poff, left);
        if (w < 0) {
          if (errno == EINTR) {
            continue;
          }
          close(fd);
          pkg_err_set(err, err_sz, "cannot write extracted archive file: %s",
                      strerror(errno));
          ok = 0;
          break;
        }
        poff += (size_t)w;
        left -= (size_t)w;
      }
      if (!ok) {
        break;
      }
      if (close(fd) != 0) {
        pkg_err_set(err, err_sz, "cannot close extracted archive file: %s",
                    strerror(errno));
        ok = 0;
        break;
      }
    }
    free(pending_path);
    pending_path = NULL;
    pending_size = 0;
    have_pending_size = 0;
    off += 512u + (size_t)use_size + pad;
  }
  if (ok && pending_path != NULL) {
    pkg_err_set(err, err_sz, "archive has dangling pax/long-name metadata");
    ok = 0;
  }
  free(pending_path);
  free(decoded);
  return ok;
}
