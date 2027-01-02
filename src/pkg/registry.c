#include "pkg/pkg_internal.h"

#include <ctype.h>
#include <dirent.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef struct {
  char *name;
  char *version;
  char *path;
  char tree_sha[65];
  int yanked;
  int have_version;
  int have_path;
  int have_tree;
} RegIndexEntry;

static char *reg_strdup(const char *s) {
  if (s == NULL) {
    return NULL;
  }
  size_t n = strlen(s);
  char *p = (char *)malloc(n + 1);
  if (p != NULL) {
    memcpy(p, s, n + 1);
  }
  return p;
}

static char *reg_trim(char *s) {
  while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') {
    s++;
  }
  size_t n = strlen(s);
  while (n > 0) {
    char c = s[n - 1];
    if (c != ' ' && c != '\t' && c != '\r' && c != '\n') {
      break;
    }
    s[--n] = '\0';
  }
  return s;
}

/* Parse a double-quoted TOML-style string at s[*pos]. */
static int reg_parse_string(const char *s, size_t *pos, char *out,
                            size_t out_sz, int line, const char *file,
                            char *err, size_t err_sz) {
  size_t p = *pos;
  if (s[p] != '"') {
    pkg_err_set(err, err_sz, "%s:%d: expected quoted string", file, line);
    return 0;
  }
  p++;
  size_t n = 0;
  for (;;) {
    char c = s[p];
    if (c == '\0' || c == '\n') {
      pkg_err_set(err, err_sz, "%s:%d: unterminated string", file, line);
      return 0;
    }
    p++;
    if (c == '"') {
      break;
    }
    if (c == '\\') {
      char e = s[p];
      p++;
      switch (e) {
      case '"': c = '"'; break;
      case '\\': c = '\\'; break;
      case 'n': c = '\n'; break;
      case 't': c = '\t'; break;
      case 'r': c = '\r'; break;
      default:
        pkg_err_set(err, err_sz, "%s:%d: bad escape", file, line);
        return 0;
      }
    }
    if (n + 1 >= out_sz) {
      pkg_err_set(err, err_sz, "%s:%d: string too long", file, line);
      return 0;
    }
    out[n++] = c;
  }
  out[n] = '\0';
  while (s[p] == ' ' || s[p] == '\t') {
    p++;
  }
  if (s[p] != '\0') {
    pkg_err_set(err, err_sz, "%s:%d: trailing characters after string", file,
                line);
    return 0;
  }
  *pos = p;
  return 1;
}

static int reg_ident_valid(const char *s) {
  if (s == NULL || s[0] == '\0' || !(s[0] >= 'a' && s[0] <= 'z')) {
    return 0;
  }
  for (size_t i = 1; s[i] != '\0'; i++) {
    char c = s[i];
    if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' ||
          c == '-')) {
      return 0;
    }
  }
  return 1;
}

static int reg_sha_valid(const char *s) {
  if (s == NULL || strlen(s) != 64) {
    return 0;
  }
  for (size_t i = 0; i < 64; i++) {
    char c = s[i];
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
          (c >= 'A' && c <= 'F'))) {
      return 0;
    }
  }
  return 1;
}

static void reg_lower(char *s) {
  for (size_t i = 0; s[i] != '\0'; i++) {
    if (s[i] >= 'A' && s[i] <= 'F') {
      s[i] = (char)(s[i] - 'A' + 'a');
    }
  }
}

/* Decode RFC 3986 percent escapes in a file:// URL path. Rejects malformed
 * escapes, encoded NUL, and control bytes. Literal '%' must be written %25. */
static int reg_url_decode_path(const char *in, char *out, size_t out_sz,
                               char *err, size_t err_sz) {
  size_t pos = 0;
  for (const char *p = in; *p != '\0'; p++) {
    unsigned char c = (unsigned char)*p;
    if (c == '%') {
      int hi = -1;
      int lo = -1;
      if (p[1] != '\0' && p[2] != '\0') {
        hi = (p[1] >= '0' && p[1] <= '9')   ? p[1] - '0'
             : (p[1] >= 'a' && p[1] <= 'f') ? p[1] - 'a' + 10
             : (p[1] >= 'A' && p[1] <= 'F') ? p[1] - 'A' + 10
                                            : -1;
        lo = (p[2] >= '0' && p[2] <= '9')   ? p[2] - '0'
             : (p[2] >= 'a' && p[2] <= 'f') ? p[2] - 'a' + 10
             : (p[2] >= 'A' && p[2] <= 'F') ? p[2] - 'A' + 10
                                            : -1;
      }
      if (hi < 0 || lo < 0) {
        pkg_err_set(err, err_sz,
                    "malformed percent escape in registry url path");
        return 0;
      }
      c = (unsigned char)((hi << 4) | lo);
      p += 2;
    }
    if (c == 0 || c < 0x20u || c == 0x7fu) {
      pkg_err_set(err, err_sz,
                  "invalid control byte in registry url path");
      return 0;
    }
    if (pos + 1 >= out_sz) {
      pkg_err_set(err, err_sz, "registry url path too long");
      return 0;
    }
    out[pos++] = (char)c;
  }
  out[pos] = '\0';
  return 1;
}

void pkg_registry_config_free(PkgRegistryConfig *regs, size_t n) {
  if (regs == NULL) {
    return;
  }
  for (size_t i = 0; i < n; i++) {
    free(regs[i].name);
    free(regs[i].url);
    free(regs[i].public_key);
    free(regs[i].base_path);
  }
  free(regs);
}

int pkg_registry_config_load(const char *root_dir, PkgRegistryConfig **out,
                             size_t *out_n, char *err, size_t err_sz) {
  if (out != NULL) {
    *out = NULL;
  }
  if (out_n != NULL) {
    *out_n = 0;
  }
  if (root_dir == NULL) {
    pkg_err_set(err, err_sz, "missing package root for registry config");
    return 0;
  }
  char path[PKG_PATH_MAX];
  if (!pkg_path_join(path, sizeof(path), root_dir,
                     ".lang/registries.toml")) {
    pkg_err_set(err, err_sz, "registry config path too long");
    return 0;
  }
  if (!pkg_file_exists(path)) {
    pkg_err_set(err, err_sz,
                "registry configuration missing: expected .lang/registries.toml "
                "declaring [registry.<name>] url and optional public_key");
    return 0;
  }
  char *content = NULL;
  size_t len = 0;
  char rerr[PKG_ERR_MAX];
  rerr[0] = '\0';
  if (!pkg_read_file(path, PKG_MAX_LOCK_BYTES, &content, &len, rerr,
                     sizeof(rerr))) {
    pkg_err_set(err, err_sz, "cannot read .lang/registries.toml: %s", rerr);
    return 0;
  }
  PkgRegistryConfig *regs = NULL;
  size_t n = 0;
  int cur = -1;
  int have_ver = 0;
  int have_schema = 0;
  int ok = 0;
  int line = 0;
  char *p = content;
  while (*p != '\0') {
    line++;
    char *nl = strchr(p, '\n');
    size_t ll = nl != NULL ? (size_t)(nl - p) : strlen(p);
    char *raw = (char *)malloc(ll + 1);
    if (raw == NULL) {
      pkg_err_set(err, err_sz, "out of memory");
      goto done;
    }
    memcpy(raw, p, ll);
    raw[ll] = '\0';
    p = nl != NULL ? nl + 1 : p + ll;
    char *s = reg_trim(raw);
    if (s[0] == '\0' || s[0] == '#') {
      free(raw);
      continue;
    }
    if (s[0] == '[') {
      size_t sl = strlen(s);
      if (sl < 12 || s[sl - 1] != ']' || strncmp(s, "[registry.", 10) != 0) {
        pkg_err_set(err, err_sz,
                    ".lang/registries.toml:%d: malformed table header", line);
        free(raw);
        goto done;
      }
      char name[128];
      size_t nlen = sl - 1 - 10;
      if (nlen == 0 || nlen >= sizeof(name)) {
        pkg_err_set(err, err_sz,
                    ".lang/registries.toml:%d: invalid registry name", line);
        free(raw);
        goto done;
      }
      memcpy(name, s + 10, nlen);
      name[nlen] = '\0';
      if (!reg_ident_valid(name)) {
        pkg_err_set(err, err_sz,
                    ".lang/registries.toml:%d: invalid registry name '%s'",
                    line, name);
        free(raw);
        goto done;
      }
      for (size_t i = 0; i < n; i++) {
        if (strcmp(regs[i].name, name) == 0) {
          pkg_err_set(err, err_sz,
                      ".lang/registries.toml:%d: duplicate registry '%s'",
                      line, name);
          free(raw);
          goto done;
        }
      }
      PkgRegistryConfig *nr =
          (PkgRegistryConfig *)realloc(regs, (n + 1) * sizeof(*regs));
      if (nr == NULL) {
        pkg_err_set(err, err_sz, "out of memory");
        free(raw);
        goto done;
      }
      regs = nr;
      memset(&regs[n], 0, sizeof(regs[n]));
      regs[n].name = reg_strdup(name);
      if (regs[n].name == NULL) {
        pkg_err_set(err, err_sz, "out of memory");
        free(raw);
        goto done;
      }
      cur = (int)n;
      n++;
      free(raw);
      continue;
    }
    char *eq = strchr(s, '=');
    if (eq == NULL) {
      pkg_err_set(err, err_sz,
                  ".lang/registries.toml:%d: expected key = value", line);
      free(raw);
      goto done;
    }
    *eq = '\0';
    char *key = reg_trim(s);
    char *val = eq + 1;
    while (*val == ' ' || *val == '\t') {
      val++;
    }
    if (cur < 0) {
      if (strcmp(key, "registry_version") == 0) {
        if (strcmp(val, "1") != 0) {
          pkg_err_set(err, err_sz,
                      "unsupported registry config version '%s' "
                      "(supported: 1)", val);
          free(raw);
          goto done;
        }
        have_ver = 1;
      } else if (strcmp(key, "schema_version") == 0) {
        if (strcmp(val, "1") != 0) {
          pkg_err_set(err, err_sz,
                      "unsupported registry config schema_version '%s' "
                      "(supported: 1)", val);
          free(raw);
          goto done;
        }
        have_schema = 1;
      } else {
        pkg_err_set(err, err_sz,
                    ".lang/registries.toml:%d: key '%s' outside registry "
                    "table", line, key);
        free(raw);
        goto done;
      }
    } else if (strcmp(key, "url") == 0) {
      if (regs[cur].url != NULL) {
        pkg_err_set(err, err_sz,
                    ".lang/registries.toml:%d: duplicate url", line);
        free(raw);
        goto done;
      }
      char buf[PKG_PATH_MAX];
      size_t pos = (size_t)(val - raw);
      if (!reg_parse_string(raw, &pos, buf, sizeof(buf), line,
                            ".lang/registries.toml", err, err_sz)) {
        free(raw);
        goto done;
      }
      if (buf[0] == '\0') {
        pkg_err_set(err, err_sz,
                    ".lang/registries.toml:%d: empty registry url", line);
        free(raw);
        goto done;
      }
      regs[cur].url = reg_strdup(buf);
      if (regs[cur].url == NULL) {
        pkg_err_set(err, err_sz, "out of memory");
        free(raw);
        goto done;
      }
    } else if (strcmp(key, "public_key") == 0) {
      if (regs[cur].public_key != NULL) {
        pkg_err_set(err, err_sz,
                    ".lang/registries.toml:%d: duplicate public_key", line);
        free(raw);
        goto done;
      }
      char buf[256];
      size_t pos = (size_t)(val - raw);
      if (!reg_parse_string(raw, &pos, buf, sizeof(buf), line,
                            ".lang/registries.toml", err, err_sz)) {
        free(raw);
        goto done;
      }
      if (strlen(buf) != 64) {
        pkg_err_set(err, err_sz,
                    ".lang/registries.toml:%d: public_key must be 64 hex "
                    "characters (Ed25519)", line);
        free(raw);
        goto done;
      }
      for (size_t i = 0; i < 64; i++) {
        if (!isxdigit((unsigned char)buf[i])) {
          pkg_err_set(err, err_sz,
                      ".lang/registries.toml:%d: public_key must be hex",
                      line);
          free(raw);
          goto done;
        }
      }
      regs[cur].public_key = reg_strdup(buf);
      if (regs[cur].public_key == NULL) {
        pkg_err_set(err, err_sz, "out of memory");
        free(raw);
        goto done;
      }
    } else {
      pkg_err_set(err, err_sz,
                  ".lang/registries.toml:%d: unknown key '%s'", line, key);
      free(raw);
      goto done;
    }
    free(raw);
  }
  if (!have_ver || !have_schema) {
    pkg_err_set(err, err_sz,
                ".lang/registries.toml: missing registry_version or "
                "schema_version");
    goto done;
  }
  for (size_t i = 0; i < n; i++) {
    if (regs[i].url == NULL) {
      pkg_err_set(err, err_sz,
                  ".lang/registries.toml: registry '%s' missing url",
                  regs[i].name);
      goto done;
    }
    const char *url = regs[i].url;
    if (strncmp(url, "http://", 7) == 0 || strncmp(url, "https://", 8) == 0) {
      regs[i].remote = 1;
      if (strncmp(url, "http://", 7) == 0) {
        char uerr[PKG_ERR_MAX];
        uerr[0] = '\0';
        if (!pkg_http_validate_url(url, uerr, sizeof(uerr))) {
          pkg_err_set(err, err_sz, ".lang/registries.toml: %s", uerr);
          goto done;
        }
      }
    } else if (strncmp(url, "file://", 7) == 0) {
      const char *lp = url + 7;
      if (strncmp(lp, "localhost/", 10) == 0) {
        lp += 9;
      }
      if (*lp != '/') {
        pkg_err_set(err, err_sz,
                    ".lang/registries.toml: unsupported file:// registry url "
                    "'%s'", url);
        goto done;
      }
      char decoded[PKG_PATH_MAX];
      if (!reg_url_decode_path(lp, decoded, sizeof(decoded), err, err_sz)) {
        goto done;
      }
      regs[i].base_path = reg_strdup(decoded);
    } else if (strstr(url, "://") != NULL) {
      pkg_err_set(err, err_sz,
                  ".lang/registries.toml: unsupported registry URL scheme "
                  "'%s'", url);
      goto done;
    } else {
      char joined[PKG_PATH_MAX];
      if (url[0] == '/') {
        if (strlen(url) >= sizeof(joined)) {
          pkg_err_set(err, err_sz, "registry path too long");
          goto done;
        }
        strcpy(joined, url);
      } else if (!pkg_path_join(joined, sizeof(joined), root_dir, url)) {
        pkg_err_set(err, err_sz, "registry path too long");
        goto done;
      }
      char real[PATH_MAX];
      if (realpath(joined, real) != NULL) {
        regs[i].base_path = reg_strdup(real);
      } else {
        regs[i].base_path = reg_strdup(joined);
      }
    }
    if (!regs[i].remote && regs[i].base_path == NULL) {
      pkg_err_set(err, err_sz, "out of memory");
      goto done;
    }
  }
  ok = 1;
done:
  free(content);
  if (!ok) {
    pkg_registry_config_free(regs, n);
    return 0;
  }
  if (out != NULL) {
    *out = regs;
  } else {
    pkg_registry_config_free(regs, n);
  }
  if (out_n != NULL) {
    *out_n = n;
  }
  return 1;
}

const PkgRegistryConfig *pkg_registry_config_find(const PkgRegistryConfig *regs,
                                                  size_t n, const char *name) {
  for (size_t i = 0; i < n; i++) {
    if (strcmp(regs[i].name, name) == 0) {
      return &regs[i];
    }
  }
  return NULL;
}

static void reg_index_free(RegIndexEntry *entries, size_t n) {
  if (entries == NULL) {
    return;
  }
  for (size_t i = 0; i < n; i++) {
    free(entries[i].name);
    free(entries[i].version);
    free(entries[i].path);
  }
  free(entries);
}

static int reg_index_parse(const PkgRegistryConfig *reg, const char *content,
                           RegIndexEntry **out, size_t *out_n, char *err,
                           size_t err_sz) {
  RegIndexEntry *entries = NULL;
  size_t n = 0;
  int cur = -1;
  int have_ver = 0;
  int have_schema = 0;
  int ok = 0;
  int line = 0;
  const char *p = content;
  while (*p != '\0') {
    line++;
    const char *nl = strchr(p, '\n');
    size_t ll = nl != NULL ? (size_t)(nl - p) : strlen(p);
    char *raw = (char *)malloc(ll + 1);
    if (raw == NULL) {
      pkg_err_set(err, err_sz, "out of memory");
      goto done;
    }
    memcpy(raw, p, ll);
    raw[ll] = '\0';
    p = nl != NULL ? nl + 1 : p + ll;
    char *s = reg_trim(raw);
    if (s[0] == '\0' || s[0] == '#') {
      free(raw);
      continue;
    }
    if (s[0] == '[') {
      size_t sl = strlen(s);
      if (sl < 15 || strncmp(s, "[[package.", 10) != 0 ||
          s[sl - 2] != ']' || s[sl - 1] != ']') {
        pkg_err_set(err, err_sz,
                    "registry '%s' index.toml:%d: malformed section header",
                    reg->name, line);
        free(raw);
        goto done;
      }
      char name[128];
      size_t nlen = sl - 2 - 10;
      if (nlen == 0 || nlen >= sizeof(name)) {
        pkg_err_set(err, err_sz,
                    "registry '%s' index.toml:%d: invalid package name",
                    reg->name, line);
        free(raw);
        goto done;
      }
      memcpy(name, s + 10, nlen);
      name[nlen] = '\0';
      if (!reg_ident_valid(name)) {
        pkg_err_set(err, err_sz,
                    "registry '%s' index.toml:%d: invalid package name '%s'",
                    reg->name, line, name);
        free(raw);
        goto done;
      }
      RegIndexEntry *ne =
          (RegIndexEntry *)realloc(entries, (n + 1) * sizeof(*entries));
      if (ne == NULL) {
        pkg_err_set(err, err_sz, "out of memory");
        free(raw);
        goto done;
      }
      entries = ne;
      memset(&entries[n], 0, sizeof(entries[n]));
      entries[n].name = reg_strdup(name);
      if (entries[n].name == NULL) {
        pkg_err_set(err, err_sz, "out of memory");
        free(raw);
        goto done;
      }
      cur = (int)n;
      n++;
      free(raw);
      continue;
    }
    char *eq = strchr(s, '=');
    if (eq == NULL) {
      pkg_err_set(err, err_sz,
                  "registry '%s' index.toml:%d: expected key = value",
                  reg->name, line);
      free(raw);
      goto done;
    }
    *eq = '\0';
    char *key = reg_trim(s);
    char *val = eq + 1;
    while (*val == ' ' || *val == '\t') {
      val++;
    }
    if (cur < 0) {
      if (strcmp(key, "index_version") == 0) {
        if (strcmp(val, "1") != 0) {
          pkg_err_set(err, err_sz,
                      "registry '%s': unsupported index_version '%s' "
                      "(supported: 1)", reg->name, val);
          free(raw);
          goto done;
        }
        have_ver = 1;
      } else if (strcmp(key, "schema_version") == 0) {
        if (strcmp(val, "1") != 0) {
          pkg_err_set(err, err_sz,
                      "registry '%s': unsupported index schema_version '%s' "
                      "(supported: 1)", reg->name, val);
          free(raw);
          goto done;
        }
        have_schema = 1;
      } else {
        pkg_err_set(err, err_sz,
                    "registry '%s' index.toml:%d: unknown key '%s'",
                    reg->name, line, key);
        free(raw);
        goto done;
      }
    } else if (strcmp(key, "version") == 0 ||
               strcmp(key, "path") == 0 ||
               strcmp(key, "tree_sha256") == 0) {
      char buf[PKG_PATH_MAX];
      size_t pos = (size_t)(val - raw);
      if (!reg_parse_string(raw, &pos, buf, sizeof(buf), line, "index.toml",
                            err, err_sz)) {
        free(raw);
        goto done;
      }
      if (strcmp(key, "version") == 0) {
        if (entries[cur].have_version || !pkg_semver_valid(buf)) {
          pkg_err_set(err, err_sz,
                      "registry '%s' index.toml:%d: invalid or duplicate "
                      "version '%s'", reg->name, line, buf);
          free(raw);
          goto done;
        }
        entries[cur].version = reg_strdup(buf);
        if (entries[cur].version == NULL) {
          pkg_err_set(err, err_sz, "out of memory");
          free(raw);
          goto done;
        }
        entries[cur].have_version = 1;
      } else if (strcmp(key, "path") == 0) {
        char norm[PKG_PATH_MAX];
        if (entries[cur].have_path ||
            !pkg_normalize_rel(buf, norm, sizeof(norm), 1) ||
            strcmp(norm, ".") == 0) {
          pkg_err_set(err, err_sz,
                      "registry '%s' index.toml:%d: invalid or duplicate "
                      "package path '%s'", reg->name, line, buf);
          free(raw);
          goto done;
        }
        entries[cur].path = reg_strdup(norm);
        if (entries[cur].path == NULL) {
          pkg_err_set(err, err_sz, "out of memory");
          free(raw);
          goto done;
        }
        entries[cur].have_path = 1;
      } else {
        if (entries[cur].have_tree || !reg_sha_valid(buf)) {
          pkg_err_set(err, err_sz,
                      "registry '%s' index.toml:%d: invalid tree_sha256",
                      reg->name, line);
          free(raw);
          goto done;
        }
        strcpy(entries[cur].tree_sha, buf);
        reg_lower(entries[cur].tree_sha);
        entries[cur].have_tree = 1;
      }
    } else if (strcmp(key, "yanked") == 0) {
      if (strcmp(val, "true") == 0) {
        entries[cur].yanked = 1;
      } else if (strcmp(val, "false") == 0) {
        entries[cur].yanked = 0;
      } else {
        pkg_err_set(err, err_sz,
                    "registry '%s' index.toml:%d: yanked must be true or "
                    "false", reg->name, line);
        free(raw);
        goto done;
      }
    } else {
      pkg_err_set(err, err_sz,
                  "registry '%s' index.toml:%d: unknown key '%s'",
                  reg->name, line, key);
      free(raw);
      goto done;
    }
    free(raw);
  }
  if (!have_ver || !have_schema) {
    pkg_err_set(err, err_sz,
                "registry '%s': index.toml missing index_version or "
                "schema_version", reg->name);
    goto done;
  }
  for (size_t i = 0; i < n; i++) {
    if (!entries[i].have_version || !entries[i].have_path ||
        !entries[i].have_tree) {
      pkg_err_set(err, err_sz,
                  "registry '%s' index.toml: package '%s' missing version, "
                  "path, or tree_sha256", reg->name, entries[i].name);
      goto done;
    }
    for (size_t j = 0; j < i; j++) {
      if (strcmp(entries[i].name, entries[j].name) == 0 &&
          strcmp(entries[i].version, entries[j].version) == 0) {
        pkg_err_set(err, err_sz,
                    "registry '%s' index.toml: duplicate package %s@%s",
                    reg->name, entries[i].name, entries[i].version);
        goto done;
      }
    }
  }
  ok = 1;
done:
  if (!ok) {
    reg_index_free(entries, n);
    return 0;
  }
  *out = entries;
  *out_n = n;
  return 1;
}

static int reg_index_select(const RegIndexEntry *entries, size_t n,
                            const char *package, const char *constraint,
                            const char *locked_version, const char *reg_name,
                            int *best_out, char *err, size_t err_sz) {
  int best = -1;
  int saw_yanked = 0;
  for (size_t i = 0; i < n; i++) {
    const RegIndexEntry *e = &entries[i];
    if (strcmp(e->name, package) != 0) {
      continue;
    }
    if (locked_version != NULL) {
      if (strcmp(e->version, locked_version) == 0) {
        best = (int)i;
        break;
      }
      continue;
    }
    if (e->yanked) {
      if (pkg_semver_satisfies(e->version, constraint) == 1) {
        saw_yanked = 1;
      }
      continue;
    }
    if (pkg_semver_satisfies(e->version, constraint) == 1) {
      if (best < 0 ||
          pkg_semver_cmp(e->version, entries[best].version) > 0) {
        best = (int)i;
      }
    }
  }
  if (best < 0) {
    if (locked_version != NULL) {
      pkg_err_set(err, err_sz,
                  "locked version '%s' of registry dependency '%s' was not "
                  "found in registry '%s'", locked_version, package,
                  reg_name);
    } else if (saw_yanked) {
      pkg_err_set(err, err_sz,
                  "no non-yanked version of '%s' satisfies '%s' in registry "
                  "'%s' (matching versions are yanked)", package, constraint,
                  reg_name);
    } else {
      pkg_err_set(err, err_sz,
                  "no version of '%s' satisfies '%s' in registry '%s'",
                  package, constraint, reg_name);
    }
    return 0;
  }
  *best_out = best;
  return 1;
}

static int reg_http_get_wrap(const PkgRegistryConfig *reg, const char *url,
                             size_t max_bytes, int accept_not_found,
                             char **out, size_t *out_len, int *out_status,
                             char *err, size_t err_sz) {
  char herr[PKG_ERR_MAX];
  herr[0] = '\0';
  if (!pkg_http_get(url, max_bytes, accept_not_found, out, out_len,
                    out_status, herr, sizeof(herr))) {
    pkg_err_set(err, err_sz, "registry '%s': %s", reg->name, herr);
    return 0;
  }
  return 1;
}

static int reg_archive_package_root(const char *work, char *out,
                                    size_t out_sz, char *err, size_t err_sz) {
  char manifest[PKG_PATH_MAX];
  if (!pkg_path_join(manifest, sizeof(manifest), work, "lang.toml")) {
    pkg_err_set(err, err_sz, "archive package path too long");
    return 0;
  }
  if (pkg_file_exists(manifest)) {
    if (strlen(work) + 1 > out_sz) {
      pkg_err_set(err, err_sz, "archive package path too long");
      return 0;
    }
    strcpy(out, work);
    return 1;
  }
  DIR *d = opendir(work);
  if (d == NULL) {
    pkg_err_set(err, err_sz, "cannot inspect extracted archive");
    return 0;
  }
  char *only = NULL;
  int count = 0;
  struct dirent *ent;
  while ((ent = readdir(d)) != NULL) {
    if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) {
      continue;
    }
    count++;
    if (count == 1) {
      only = reg_strdup(ent->d_name);
      if (only == NULL) {
        closedir(d);
        pkg_err_set(err, err_sz, "out of memory");
        return 0;
      }
    }
  }
  closedir(d);
  if (count != 1 || only == NULL) {
    free(only);
    pkg_err_set(err, err_sz,
                "registry package archive contains no lang.toml at root");
    return 0;
  }
  char child[PKG_PATH_MAX];
  if (!pkg_path_join(child, sizeof(child), work, only) ||
      !pkg_dir_exists(child)) {
    free(only);
    pkg_err_set(err, err_sz,
                "registry package archive contains no lang.toml at root");
    return 0;
  }
  free(only);
  if (!pkg_path_join(manifest, sizeof(manifest), child, "lang.toml") ||
      !pkg_file_exists(manifest)) {
    pkg_err_set(err, err_sz,
                "registry package archive contains no lang.toml at root");
    return 0;
  }
  if (strlen(child) + 1 > out_sz) {
    pkg_err_set(err, err_sz, "archive package path too long");
    return 0;
  }
  strcpy(out, child);
  return 1;
}

static int reg_select_remote(const PkgRegistryConfig *reg, const char *package,
                             const char *constraint,
                             const char *locked_version, int symlink_policy,
                             char *version_out, size_t version_sz,
                             char *tree_out, char *store_path_out,
                             size_t store_path_sz, int *owned_out, char *err,
                             size_t err_sz) {
  if (err != NULL && err_sz > 0) {
    err[0] = '\0';
  }
  if (strncmp(reg->url, "https://", 8) == 0) {
    pkg_err_set(err, err_sz,
                "HTTPS registry transport is not supported for '%s' (%s); "
                "no TLS backend is available (use an explicit http:// "
                "loopback/local registry or a file:// registry)",
                reg->name, reg->url);
    return 0;
  }
  char index_url[PKG_PATH_MAX];
  if (!pkg_url_join(reg->url, "index.toml", index_url, sizeof(index_url),
                    err, err_sz)) {
    return 0;
  }
  char *content = NULL;
  size_t len = 0;
  int status = 0;
  if (!reg_http_get_wrap(reg, index_url, PKG_HTTP_MAX_INDEX_BYTES, 0,
                         &content, &len, &status, err, err_sz)) {
    return 0;
  }
  char sig_url[PKG_PATH_MAX];
  char *sig_raw = NULL;
  size_t sig_len = 0;
  int sig_status = 0;
  if (!pkg_url_join(reg->url, "index.toml.sig", sig_url, sizeof(sig_url),
                    err, err_sz)) {
    free(content);
    return 0;
  }
  if (!reg_http_get_wrap(reg, sig_url, PKG_HTTP_MAX_SIG_BYTES, 1, &sig_raw,
                         &sig_len, &sig_status, err, err_sz)) {
    free(content);
    return 0;
  }
  int have_sig = sig_status == 200 && sig_raw != NULL;
  if (reg->public_key != NULL) {
    if (!have_sig) {
      free(sig_raw);
      free(content);
      pkg_err_set(err, err_sz,
                  "registry signature verification failed for '%s': missing "
                  "index.toml.sig", reg->name);
      return 0;
    }
    char *sig = reg_trim(sig_raw);
    char verr[PKG_ERR_MAX];
    verr[0] = '\0';
    if (!pkg_ed25519_verify_hex(reg->public_key,
                                (const unsigned char *)content, len, sig,
                                verr, sizeof(verr))) {
      free(sig_raw);
      free(content);
      pkg_err_set(err, err_sz,
                  "registry signature verification failed for '%s': %s",
                  reg->name, verr);
      return 0;
    }
    free(sig_raw);
  } else if (have_sig) {
    free(sig_raw);
    free(content);
    pkg_err_set(err, err_sz,
                "registry '%s' provides signed metadata (index.toml.sig) but "
                "no public_key is configured; refusing unverified metadata",
                reg->name);
    return 0;
  } else {
    free(sig_raw);
  }
  RegIndexEntry *entries = NULL;
  size_t n = 0;
  if (!reg_index_parse(reg, content, &entries, &n, err, err_sz)) {
    free(content);
    return 0;
  }
  free(content);
  int best = -1;
  if (!reg_index_select(entries, n, package, constraint, locked_version,
                        reg->name, &best, err, err_sz)) {
    reg_index_free(entries, n);
    return 0;
  }
  RegIndexEntry *sel = &entries[best];
  char archive_url[PKG_PATH_MAX];
  char candidate_rel[PKG_PATH_MAX];
  candidate_rel[0] = '\0';
  int direct_archive = 0;
  size_t pl = strlen(sel->path);
  if ((pl >= 7 && strcmp(sel->path + pl - 7, ".tar.gz") == 0) ||
      (pl >= 4 && strcmp(sel->path + pl - 4, ".tar") == 0)) {
    direct_archive = 1;
  }
  unsigned char *archive = NULL;
  size_t archive_len = 0;
  int got_archive = 0;
  for (int attempt = 0; attempt < 2 && !got_archive; attempt++) {
    if (direct_archive) {
      if (attempt > 0) {
        break;
      }
      if (strlen(sel->path) >= sizeof(candidate_rel)) {
        pkg_err_set(err, err_sz, "registry package archive path too long");
        break;
      }
      strcpy(candidate_rel, sel->path);
    } else {
      if (attempt == 0) {
        int cn = snprintf(candidate_rel, sizeof(candidate_rel), "%s.tar.gz",
                          sel->path);
        if (cn < 0 || (size_t)cn >= sizeof(candidate_rel)) {
          pkg_err_set(err, err_sz, "registry package archive path too long");
          break;
        }
      } else {
        int cn = snprintf(candidate_rel, sizeof(candidate_rel), "%s.tar",
                          sel->path);
        if (cn < 0 || (size_t)cn >= sizeof(candidate_rel)) {
          pkg_err_set(err, err_sz, "registry package archive path too long");
          break;
        }
      }
    }
    if (!pkg_url_join(reg->url, candidate_rel, archive_url,
                      sizeof(archive_url), err, err_sz)) {
      break;
    }
    char *body = NULL;
    size_t body_len = 0;
    int astatus = 0;
    if (!reg_http_get_wrap(reg, archive_url, PKG_HTTP_MAX_PACKAGE_BYTES, 1,
                           &body, &body_len, &astatus, err, err_sz)) {
      break;
    }
    if (astatus == 200 && body != NULL) {
      archive = (unsigned char *)body;
      archive_len = body_len;
      got_archive = 1;
    } else {
      free(body);
      if (astatus != 404) {
        break;
      }
    }
  }
  if (!got_archive) {
    if (err[0] == '\0') {
      pkg_err_set(err, err_sz,
                  "registry integrity error for '%s@%s': package archive not "
                  "found (HTTP 404 for %s/%s)", package, sel->version,
                  reg->url, candidate_rel);
    }
    reg_index_free(entries, n);
    return 0;
  }
  char tmpl[PKG_PATH_MAX];
  const char *tmpbase = getenv("TMPDIR");
  if (tmpbase == NULL || tmpbase[0] == '\0') {
    tmpbase = "/tmp";
  }
  if (snprintf(tmpl, sizeof(tmpl), "%s/lang-pkg-registry-XXXXXX",
               tmpbase) < 0 ||
      mkdtemp(tmpl) == NULL) {
    free(archive);
    reg_index_free(entries, n);
    pkg_err_set(err, err_sz,
                "cannot create temporary registry package directory");
    return 0;
  }
  char aerr[PKG_ERR_MAX];
  aerr[0] = '\0';
  if (!pkg_archive_extract(archive, archive_len, tmpl, aerr, sizeof(aerr))) {
    free(archive);
    (void)pkg_rm_rf(tmpl);
    pkg_err_set(err, err_sz, "registry archive error for '%s@%s': %s",
                package, sel->version, aerr);
    reg_index_free(entries, n);
    return 0;
  }
  free(archive);
  char pkg_root[PKG_PATH_MAX];
  if (!reg_archive_package_root(tmpl, pkg_root, sizeof(pkg_root), aerr,
                                sizeof(aerr))) {
    (void)pkg_rm_rf(tmpl);
    pkg_err_set(err, err_sz, "registry archive error for '%s@%s': %s",
                package, sel->version, aerr);
    reg_index_free(entries, n);
    return 0;
  }
  PkgTree tree;
  char terr[PKG_ERR_MAX];
  terr[0] = '\0';
  if (!pkg_tree_hash_policy(pkg_root, symlink_policy, &tree, terr,
                            sizeof(terr))) {
    (void)pkg_rm_rf(tmpl);
    pkg_err_set(err, err_sz, "registry integrity error for '%s@%s': %s",
                package, sel->version, terr);
    reg_index_free(entries, n);
    return 0;
  }
  if (strcmp(tree.tree_sha, sel->tree_sha) != 0) {
    pkg_err_set(err, err_sz,
                "registry integrity error for '%s@%s': tree hash mismatch "
                "(index %s, got %s)", package, sel->version, sel->tree_sha,
                tree.tree_sha);
    pkg_tree_free(&tree);
    (void)pkg_rm_rf(tmpl);
    reg_index_free(entries, n);
    return 0;
  }
  pkg_tree_free(&tree);
  char final_path[PKG_PATH_MAX];
  final_path[0] = '\0';
  if (strcmp(pkg_root, tmpl) != 0) {
    int made = 0;
    if (snprintf(final_path, sizeof(final_path),
                 "%s/lang-pkg-registry-XXXXXX", tmpbase) >= 0 &&
        mkdtemp(final_path) != NULL) {
      made = 1;
      if (pkg_copy_tree_policy(pkg_root, final_path, symlink_policy, terr,
                               sizeof(terr))) {
        (void)pkg_rm_rf(tmpl);
      } else {
        made = 2;
      }
    }
    if (made != 1) {
      (void)pkg_rm_rf(tmpl);
      if (made == 2) {
        (void)pkg_rm_rf(final_path);
      }
      reg_index_free(entries, n);
      pkg_err_set(err, err_sz,
                  "cannot materialize registry package archive for '%s@%s'",
                  package, sel->version);
      return 0;
    }
  } else {
    if (strlen(tmpl) >= sizeof(final_path)) {
      (void)pkg_rm_rf(tmpl);
      reg_index_free(entries, n);
      pkg_err_set(err, err_sz, "registry package path too long");
      return 0;
    }
    strcpy(final_path, tmpl);
  }
  if (version_out == NULL || version_sz <= strlen(sel->version)) {
    pkg_err_set(err, err_sz, "registry version output buffer too small");
    (void)pkg_rm_rf(final_path);
    reg_index_free(entries, n);
    return 0;
  }
  strcpy(version_out, sel->version);
  if (tree_out != NULL) {
    strcpy(tree_out, sel->tree_sha);
  }
  if (store_path_out == NULL || strlen(final_path) + 1 > store_path_sz) {
    pkg_err_set(err, err_sz, "registry store path buffer too small");
    (void)pkg_rm_rf(final_path);
    reg_index_free(entries, n);
    return 0;
  }
  strcpy(store_path_out, final_path);
  if (owned_out != NULL) {
    *owned_out = 1;
  }
  reg_index_free(entries, n);
  return 1;
}

int pkg_registry_select_version(
    const PkgRegistryConfig *reg, const char *package,
    const char *constraint, const char *locked_version, int allow_network,
    int symlink_policy, char *version_out, size_t version_sz, char *tree_out,
    char *store_path_out, size_t store_path_sz, int *owned_out, char *err,
    size_t err_sz) {
  if (owned_out != NULL) {
    *owned_out = 0;
  }
  if (reg == NULL) {
    pkg_err_set(err, err_sz, "missing registry configuration");
    return 0;
  }
  if (reg->remote) {
    if (!allow_network) {
      pkg_err_set(err, err_sz,
                  "remote registry '%s' (%s) requires explicit network "
                  "fetch (use `lang pkg fetch` or `lang pkg update`; build/"
                  "check/test never access the network)", reg->name, reg->url);
      return 0;
    }
    return reg_select_remote(reg, package, constraint, locked_version,
                             symlink_policy, version_out, version_sz,
                             tree_out, store_path_out, store_path_sz,
                             owned_out, err, err_sz);
  }
  char index_path[PKG_PATH_MAX];
  if (!pkg_path_join(index_path, sizeof(index_path), reg->base_path,
                     "index.toml")) {
    pkg_err_set(err, err_sz, "registry index path too long");
    return 0;
  }
  char *content = NULL;
  size_t len = 0;
  char rerr[PKG_ERR_MAX];
  rerr[0] = '\0';
  if (!pkg_read_file(index_path, PKG_MAX_LOCK_BYTES, &content, &len, rerr,
                     sizeof(rerr))) {
    pkg_err_set(err, err_sz, "cannot read registry index '%s': %s",
                index_path, rerr[0] != '\0' ? rerr : "read failed");
    return 0;
  }
  char sig_path[PKG_PATH_MAX];
  if (!pkg_path_join(sig_path, sizeof(sig_path), reg->base_path,
                     "index.toml.sig")) {
    free(content);
    pkg_err_set(err, err_sz, "registry signature path too long");
    return 0;
  }
  int have_sig = pkg_file_exists(sig_path);
  if (reg->public_key != NULL) {
    if (!have_sig) {
      free(content);
      pkg_err_set(err, err_sz,
                  "registry signature verification failed for '%s': missing "
                  "index.toml.sig", reg->name);
      return 0;
    }
    char *sig_raw = NULL;
    size_t sig_len = 0;
    char serr[PKG_ERR_MAX];
    serr[0] = '\0';
    if (!pkg_read_file(sig_path, 4096, &sig_raw, &sig_len, serr,
                       sizeof(serr))) {
      free(content);
      pkg_err_set(err, err_sz,
                  "cannot read registry signature '%s': %s", sig_path, serr);
      return 0;
    }
    char *sig = reg_trim(sig_raw);
    char verr[PKG_ERR_MAX];
    verr[0] = '\0';
    if (!pkg_ed25519_verify_hex(reg->public_key,
                                (const unsigned char *)content, len, sig,
                                verr, sizeof(verr))) {
      free(sig_raw);
      free(content);
      pkg_err_set(err, err_sz,
                  "registry signature verification failed for '%s': %s",
                  reg->name, verr);
      return 0;
    }
    free(sig_raw);
  } else if (have_sig) {
    free(content);
    pkg_err_set(err, err_sz,
                "registry '%s' provides signed metadata (index.toml.sig) but "
                "no public_key is configured; refusing unverified metadata",
                reg->name);
    return 0;
  }
  RegIndexEntry *entries = NULL;
  size_t n = 0;
  if (!reg_index_parse(reg, content, &entries, &n, err, err_sz)) {
    free(content);
    return 0;
  }
  free(content);
  int best = -1;
  if (!reg_index_select(entries, n, package, constraint, locked_version,
                        reg->name, &best, err, err_sz)) {
    reg_index_free(entries, n);
    return 0;
  }
  RegIndexEntry *sel = &entries[best];
  char store[PKG_PATH_MAX];
  if (!pkg_path_join(store, sizeof(store), reg->base_path, sel->path)) {
    pkg_err_set(err, err_sz, "registry package path too long");
    reg_index_free(entries, n);
    return 0;
  }
  char real[PATH_MAX];
  if (realpath(store, real) == NULL || !pkg_dir_exists(real)) {
    pkg_err_set(err, err_sz,
                "registry integrity error for '%s@%s': package directory '%s' "
                "is missing", package, sel->version, sel->path);
    reg_index_free(entries, n);
    return 0;
  }
  size_t bl = strlen(reg->base_path);
  if (strncmp(real, reg->base_path, bl) != 0 ||
      (real[bl] != '\0' && real[bl] != '/')) {
    pkg_err_set(err, err_sz,
                "registry integrity error for '%s@%s': package path escapes "
                "registry root", package, sel->version);
    reg_index_free(entries, n);
    return 0;
  }
  PkgTree tree;
  char terr[PKG_ERR_MAX];
  terr[0] = '\0';
  if (!pkg_tree_hash_policy(real, symlink_policy, &tree, terr,
                            sizeof(terr))) {
    pkg_err_set(err, err_sz,
                "registry integrity error for '%s@%s': %s", package,
                sel->version, terr);
    reg_index_free(entries, n);
    return 0;
  }
  if (strcmp(tree.tree_sha, sel->tree_sha) != 0) {
    pkg_err_set(err, err_sz,
                "registry integrity error for '%s@%s': tree hash mismatch "
                "(index %s, got %s)", package, sel->version, sel->tree_sha,
                tree.tree_sha);
    pkg_tree_free(&tree);
    reg_index_free(entries, n);
    return 0;
  }
  pkg_tree_free(&tree);
  if (version_out == NULL || version_sz <= strlen(sel->version)) {
    pkg_err_set(err, err_sz, "registry version output buffer too small");
    reg_index_free(entries, n);
    return 0;
  }
  strcpy(version_out, sel->version);
  if (tree_out != NULL) {
    strcpy(tree_out, sel->tree_sha);
  }
  if (store_path_out == NULL || strlen(real) + 1 > store_path_sz) {
    pkg_err_set(err, err_sz, "registry store path buffer too small");
    reg_index_free(entries, n);
    return 0;
  }
  strcpy(store_path_out, real);
  reg_index_free(entries, n);
  return 1;
}


/* ---- local registry publish ------------------------------------------- */

static void reg_append_quoted(char **buf, size_t *len, size_t *cap,
                              const char *s, int *oom) {
  size_t need = strlen(s) * 6 + 3;
  if (*len + need + 1 > *cap) {
    size_t ncap = *cap == 0 ? 512 : *cap;
    while (ncap < *len + need + 1) {
      ncap *= 2;
    }
    char *nb = (char *)realloc(*buf, ncap);
    if (nb == NULL) {
      *oom = 1;
      return;
    }
    *buf = nb;
    *cap = ncap;
  }
  char *b = *buf;
  size_t p = *len;
  b[p++] = '"';
  for (const unsigned char *q = (const unsigned char *)s; *q != '\0'; q++) {
    unsigned char c = *q;
    if (c == '"' || c == '\\') {
      b[p++] = '\\';
      b[p++] = (char)c;
    } else if (c == '\n') {
      b[p++] = '\\';
      b[p++] = 'n';
    } else if (c == '\t') {
      b[p++] = '\\';
      b[p++] = 't';
    } else if (c == '\r') {
      b[p++] = '\\';
      b[p++] = 'r';
    } else if (c < 0x20u) {
      p += (size_t)snprintf(b + p, *cap - p, "\\u%04x", (unsigned)c);
    } else {
      b[p++] = (char)c;
    }
  }
  b[p++] = '"';
  b[p] = '\0';
  *len = p;
}

static void reg_append_raw(char **buf, size_t *len, size_t *cap,
                           const char *s, int *oom) {
  size_t n = strlen(s);
  if (*len + n + 1 > *cap) {
    size_t ncap = *cap == 0 ? 512 : *cap;
    while (ncap < *len + n + 1) {
      ncap *= 2;
    }
    char *nb = (char *)realloc(*buf, ncap);
    if (nb == NULL) {
      *oom = 1;
      return;
    }
    *buf = nb;
    *cap = ncap;
  }
  memcpy(*buf + *len, s, n);
  *len += n;
  (*buf)[*len] = '\0';
}

static int reg_entry_cmp(const void *a, const void *b) {
  const RegIndexEntry *ea = (const RegIndexEntry *)a;
  const RegIndexEntry *eb = (const RegIndexEntry *)b;
  int c = strcmp(ea->name, eb->name);
  if (c != 0) {
    return c;
  }
  c = pkg_semver_cmp(ea->version, eb->version);
  if (c != 0) {
    return c;
  }
  return strcmp(ea->path, eb->path);
}

static int reg_index_verify_existing(const PkgRegistryConfig *reg,
                                     const char *content, size_t len,
                                     char *err, size_t err_sz) {
  char sig_path[PKG_PATH_MAX];
  if (!pkg_path_join(sig_path, sizeof(sig_path), reg->base_path,
                     "index.toml.sig")) {
    pkg_err_set(err, err_sz, "registry signature path too long");
    return 0;
  }
  int have_sig = pkg_file_exists(sig_path);
  if (reg->public_key == NULL) {
    if (have_sig) {
      pkg_err_set(err, err_sz,
                  "registry '%s' has signed index metadata but no public_key "
                  "is configured; refusing to modify unverified metadata",
                  reg->name);
      return 0;
    }
    return 1;
  }
  if (!have_sig) {
    pkg_err_set(err, err_sz,
                "registry signature verification failed for '%s': missing "
                "index.toml.sig", reg->name);
    return 0;
  }
  char *sig_raw = NULL;
  size_t sig_len = 0;
  char serr[PKG_ERR_MAX];
  serr[0] = '\0';
  if (!pkg_read_file(sig_path, 4096, &sig_raw, &sig_len, serr,
                     sizeof(serr))) {
    pkg_err_set(err, err_sz, "cannot read registry signature '%s': %s",
                sig_path, serr);
    return 0;
  }
  char *sig = reg_trim(sig_raw);
  char verr[PKG_ERR_MAX];
  verr[0] = '\0';
  int ok = pkg_ed25519_verify_hex(reg->public_key,
                                  (const unsigned char *)content, len, sig,
                                  verr, sizeof(verr));
  free(sig_raw);
  if (!ok) {
    pkg_err_set(err, err_sz,
                "registry signature verification failed for '%s': %s",
                reg->name, verr);
    return 0;
  }
  return 1;
}

int lang_pkg_publish_opts(const char *dir, const char *registry,
                          const char *key_path, int json,
                          const LangPkgOptions *options) {
  char err[PKG_ERR_MAX];
  err[0] = '\0';
  if (dir == NULL) {
    fprintf(stderr, "lang: error: pkg publish requires <dir>\n");
    return LANG_PKG_FAIL;
  }
  const char *reg_name = registry != NULL ? registry : "default";
  if (!reg_ident_valid(reg_name)) {
    fprintf(stderr, "lang: error: invalid registry name '%s'\n", reg_name);
    return LANG_PKG_FAIL;
  }
  char root[PKG_PATH_MAX];
  int in_workspace = 0;
  char werr[PKG_ERR_MAX];
  werr[0] = '\0';
  if (!pkg_find_workspace_root(dir, root, sizeof(root), &in_workspace, werr,
                               sizeof(werr))) {
    fprintf(stderr, "lang: error: %s\n", werr);
    return LANG_PKG_FAIL;
  }
  LangManifest m;
  if (lang_manifest_load(dir, &m, err, sizeof(err)) != 0) {
    fprintf(stderr, "lang: error: %s\n", err);
    return LANG_PKG_FAIL;
  }
  if (!m.has_package) {
    fprintf(stderr,
            "lang: error: pkg publish requires a package with [package] "
            "name and version (workspace root has none)\n");
    lang_manifest_free(&m);
    return LANG_PKG_FAIL;
  }
  int symlink_policy =
      options != NULL ? options->symlink_policy : LANG_PKG_SYMLINK_DEFAULT;
  if (symlink_policy == LANG_PKG_SYMLINK_DEFAULT) {
    symlink_policy = m.symlink_policy;
  }
  PkgRegistryConfig *regs = NULL;
  size_t n_regs = 0;
  char rcfg_err[PKG_ERR_MAX];
  rcfg_err[0] = '\0';
  if (!pkg_registry_config_load(root, &regs, &n_regs, rcfg_err,
                                sizeof(rcfg_err))) {
    fprintf(stderr, "lang: error: %s\n", rcfg_err);
    lang_manifest_free(&m);
    return LANG_PKG_FAIL;
  }
  const PkgRegistryConfig *reg =
      pkg_registry_config_find(regs, n_regs, reg_name);
  if (reg == NULL) {
    fprintf(stderr,
            "lang: error: registry '%s' is not configured in "
            ".lang/registries.toml\n", reg_name);
    pkg_registry_config_free(regs, n_regs);
    lang_manifest_free(&m);
    return LANG_PKG_FAIL;
  }
  if (reg->remote) {
    fprintf(stderr,
            "lang: error: remote registry transport is not supported for "
            "publish to '%s' (%s); only local/file:// registries can be "
            "published to\n", reg->name, reg->url);
    pkg_registry_config_free(regs, n_regs);
    lang_manifest_free(&m);
    return LANG_PKG_FAIL;
  }
  if (key_path == NULL && reg->public_key != NULL) {
    fprintf(stderr,
            "lang: error: registry '%s' has a configured public_key; signing "
            "metadata requires --key PEM\n", reg->name);
    pkg_registry_config_free(regs, n_regs);
    lang_manifest_free(&m);
    return LANG_PKG_FAIL;
  }
  if (key_path != NULL) {
    char test_sig[129];
    if (!pkg_ed25519_sign_hex(key_path, (const unsigned char *)"", 0,
                              test_sig, sizeof(test_sig), err,
                              sizeof(err))) {
      fprintf(stderr, "lang: error: %s\n", err);
      pkg_registry_config_free(regs, n_regs);
      lang_manifest_free(&m);
      return LANG_PKG_FAIL;
    }
    if (reg->public_key != NULL) {
      char verr[PKG_ERR_MAX];
      verr[0] = '\0';
      if (!pkg_ed25519_verify_hex(reg->public_key,
                                  (const unsigned char *)"", 0, test_sig,
                                  verr, sizeof(verr))) {
        fprintf(stderr,
                "lang: error: signing key does not match registry '%s' "
                "public_key: %s\n", reg->name, verr);
        pkg_registry_config_free(regs, n_regs);
        lang_manifest_free(&m);
        return LANG_PKG_FAIL;
      }
    }
  }
  char src_real[PATH_MAX];
  if (realpath(dir, src_real) == NULL || !pkg_dir_exists(src_real)) {
    fprintf(stderr, "lang: error: package directory '%s' does not exist\n",
            dir);
    pkg_registry_config_free(regs, n_regs);
    lang_manifest_free(&m);
    return LANG_PKG_FAIL;
  }
  PkgTree src_tree;
  char terr[PKG_ERR_MAX];
  terr[0] = '\0';
  if (!pkg_tree_hash_policy(src_real, symlink_policy, &src_tree, terr,
                            sizeof(terr))) {
    fprintf(stderr, "lang: error: cannot hash package for publish: %s\n",
            terr);
    pkg_registry_config_free(regs, n_regs);
    lang_manifest_free(&m);
    return LANG_PKG_FAIL;
  }
  char rel_path[PKG_PATH_MAX];
  int rp_n = snprintf(rel_path, sizeof(rel_path), "packages/%s/%s", m.name,
                      m.version);
  if (rp_n < 0 || (size_t)rp_n >= sizeof(rel_path)) {
    fprintf(stderr, "lang: error: registry package path too long\n");
    pkg_tree_free(&src_tree);
    pkg_registry_config_free(regs, n_regs);
    lang_manifest_free(&m);
    return LANG_PKG_FAIL;
  }
  if (!pkg_dir_exists(reg->base_path) && !pkg_mkdir_p(reg->base_path)) {
    fprintf(stderr, "lang: error: cannot create registry directory '%s'\n",
            reg->base_path);
    pkg_tree_free(&src_tree);
    pkg_registry_config_free(regs, n_regs);
    lang_manifest_free(&m);
    return LANG_PKG_FAIL;
  }
  char index_path[PKG_PATH_MAX];
  if (!pkg_path_join(index_path, sizeof(index_path), reg->base_path,
                     "index.toml")) {
    fprintf(stderr, "lang: error: registry index path too long\n");
    pkg_tree_free(&src_tree);
    pkg_registry_config_free(regs, n_regs);
    lang_manifest_free(&m);
    return LANG_PKG_FAIL;
  }
  char *old_index = NULL;
  size_t old_len = 0;
  int had_index = 0;
  if (pkg_file_exists(index_path)) {
    char ierr[PKG_ERR_MAX];
    ierr[0] = '\0';
    if (!pkg_read_file(index_path, PKG_MAX_LOCK_BYTES, &old_index, &old_len,
                       ierr, sizeof(ierr))) {
      fprintf(stderr, "lang: error: cannot read registry index '%s': %s\n",
              index_path, ierr);
      pkg_tree_free(&src_tree);
      pkg_registry_config_free(regs, n_regs);
      lang_manifest_free(&m);
      return LANG_PKG_FAIL;
    }
    had_index = 1;
    if (!reg_index_verify_existing(reg, old_index, old_len, err,
                                   sizeof(err))) {
      fprintf(stderr, "lang: error: %s\n", err);
      free(old_index);
      pkg_tree_free(&src_tree);
      pkg_registry_config_free(regs, n_regs);
      lang_manifest_free(&m);
      return LANG_PKG_FAIL;
    }
  }
  if (!had_index) {
    char stale_sig[PKG_PATH_MAX];
    if (pkg_path_join(stale_sig, sizeof(stale_sig), reg->base_path,
                      "index.toml.sig") &&
        pkg_file_exists(stale_sig)) {
      fprintf(stderr,
              "lang: error: registry '%s' has index.toml.sig but no "
              "index.toml\n", reg->name);
      pkg_tree_free(&src_tree);
      pkg_registry_config_free(regs, n_regs);
      lang_manifest_free(&m);
      return LANG_PKG_FAIL;
    }
  }
  RegIndexEntry *entries = NULL;
  size_t n_entries = 0;
  if (had_index) {
    if (!reg_index_parse(reg, old_index, &entries, &n_entries, err,
                         sizeof(err))) {
      fprintf(stderr, "lang: error: %s\n", err);
      free(old_index);
      pkg_tree_free(&src_tree);
      pkg_registry_config_free(regs, n_regs);
      lang_manifest_free(&m);
      return LANG_PKG_FAIL;
    }
  }
  int existing = -1;
  for (size_t i = 0; i < n_entries; i++) {
    if (strcmp(entries[i].name, m.name) == 0 &&
        strcmp(entries[i].version, m.version) == 0) {
      existing = (int)i;
      break;
    }
  }
  int changed = 1;
  if (existing >= 0) {
    if (strcmp(entries[existing].path, rel_path) != 0 ||
        strcmp(entries[existing].tree_sha, src_tree.tree_sha) != 0) {
      fprintf(stderr,
              "lang: error: immutable registry package %s@%s already exists "
              "(index path %s, tree %s)\n", m.name, m.version,
              entries[existing].path, entries[existing].tree_sha);
      reg_index_free(entries, n_entries);
      free(old_index);
      pkg_tree_free(&src_tree);
      pkg_registry_config_free(regs, n_regs);
      lang_manifest_free(&m);
      return LANG_PKG_FAIL;
    }
    changed = 0;
  }
  char dest[PKG_PATH_MAX];
  if (!pkg_path_join(dest, sizeof(dest), reg->base_path, rel_path)) {
    fprintf(stderr, "lang: error: registry package path too long\n");
    reg_index_free(entries, n_entries);
    free(old_index);
    pkg_tree_free(&src_tree);
    pkg_registry_config_free(regs, n_regs);
    lang_manifest_free(&m);
    return LANG_PKG_FAIL;
  }
  int created_dest = 0;
  if (existing >= 0) {
    int intact = 0;
    if (pkg_dir_exists(dest)) {
      PkgTree dt;
      char derr[PKG_ERR_MAX];
      derr[0] = '\0';
      if (pkg_tree_hash_policy(dest, symlink_policy, &dt, derr,
                               sizeof(derr))) {
        intact = strcmp(dt.tree_sha, src_tree.tree_sha) == 0;
        pkg_tree_free(&dt);
      }
      if (!intact) {
        fprintf(stderr,
                "lang: error: registry integrity error: existing package "
                "%s@%s at %s does not match the index/tree hash\n", m.name,
                m.version, rel_path);
        reg_index_free(entries, n_entries);
        free(old_index);
        pkg_tree_free(&src_tree);
        pkg_registry_config_free(regs, n_regs);
        lang_manifest_free(&m);
        return LANG_PKG_FAIL;
      }
    } else {
      fprintf(stderr,
              "lang: error: registry integrity error: indexed package "
              "%s@%s is missing at %s\n", m.name, m.version, rel_path);
      reg_index_free(entries, n_entries);
      free(old_index);
      pkg_tree_free(&src_tree);
      pkg_registry_config_free(regs, n_regs);
      lang_manifest_free(&m);
      return LANG_PKG_FAIL;
    }
  }
  if (existing < 0) {
    int dest_matches = 0;
    if (pkg_dir_exists(dest)) {
      PkgTree dt;
      char derr[PKG_ERR_MAX];
      derr[0] = '\0';
      if (!pkg_tree_hash_policy(dest, symlink_policy, &dt, derr,
                                sizeof(derr))) {
        fprintf(stderr,
                "lang: error: registry integrity error for %s@%s: %s\n",
                m.name, m.version, derr);
        reg_index_free(entries, n_entries);
        free(old_index);
        pkg_tree_free(&src_tree);
        pkg_registry_config_free(regs, n_regs);
        lang_manifest_free(&m);
        return LANG_PKG_FAIL;
      }
      dest_matches = strcmp(dt.tree_sha, src_tree.tree_sha) == 0;
      pkg_tree_free(&dt);
      if (!dest_matches) {
        fprintf(stderr,
                "lang: error: immutable registry package %s@%s already has "
                "different content at %s\n", m.name, m.version, rel_path);
        reg_index_free(entries, n_entries);
        free(old_index);
        pkg_tree_free(&src_tree);
        pkg_registry_config_free(regs, n_regs);
        lang_manifest_free(&m);
        return LANG_PKG_FAIL;
      }
    } else {
      char parent[PKG_PATH_MAX];
      if (!pkg_path_join(parent, sizeof(parent), reg->base_path, "packages") ||
          !pkg_path_join(parent, sizeof(parent), parent, m.name)) {
        fprintf(stderr, "lang: error: registry package path too long\n");
        reg_index_free(entries, n_entries);
        free(old_index);
        pkg_tree_free(&src_tree);
        pkg_registry_config_free(regs, n_regs);
        lang_manifest_free(&m);
        return LANG_PKG_FAIL;
      }
      if (!pkg_mkdir_p(parent)) {
        fprintf(stderr, "lang: error: cannot create registry package "
                        "directory '%s'\n", parent);
        reg_index_free(entries, n_entries);
        free(old_index);
        pkg_tree_free(&src_tree);
        pkg_registry_config_free(regs, n_regs);
        lang_manifest_free(&m);
        return LANG_PKG_FAIL;
      }
      char tmpl[PKG_PATH_MAX];
      if (snprintf(tmpl, sizeof(tmpl), "%s/.publish-%s", parent,
                   m.version) < 0 ||
          strlen(tmpl) >= sizeof(tmpl)) {
        fprintf(stderr, "lang: error: registry package temp path too long\n");
        reg_index_free(entries, n_entries);
        free(old_index);
        pkg_tree_free(&src_tree);
        pkg_registry_config_free(regs, n_regs);
        lang_manifest_free(&m);
        return LANG_PKG_FAIL;
      }
      if (!pkg_rm_rf(tmpl) ||
          !pkg_copy_tree_policy(src_real, tmpl, symlink_policy, terr,
                                sizeof(terr))) {
        fprintf(stderr, "lang: error: cannot copy package for publish: %s\n",
                terr[0] != '\0' ? terr : tmpl);
        reg_index_free(entries, n_entries);
        free(old_index);
        pkg_tree_free(&src_tree);
        pkg_registry_config_free(regs, n_regs);
        lang_manifest_free(&m);
        return LANG_PKG_FAIL;
      }
      PkgTree copy_tree;
      memset(&copy_tree, 0, sizeof(copy_tree));
      int copy_hashed = pkg_tree_hash_policy(tmpl, symlink_policy,
                                             &copy_tree, terr, sizeof(terr));
      if (!copy_hashed ||
          strcmp(copy_tree.tree_sha, src_tree.tree_sha) != 0) {
        fprintf(stderr,
                "lang: error: registry publish integrity error for %s@%s: "
                "copied tree hash mismatch\n", m.name, m.version);
        if (copy_hashed) {
          pkg_tree_free(&copy_tree);
        }
        (void)pkg_rm_rf(tmpl);
        reg_index_free(entries, n_entries);
        free(old_index);
        pkg_tree_free(&src_tree);
        pkg_registry_config_free(regs, n_regs);
        lang_manifest_free(&m);
        return LANG_PKG_FAIL;
      }
      pkg_tree_free(&copy_tree);
      if (rename(tmpl, dest) != 0) {
        fprintf(stderr,
                "lang: error: cannot install registry package %s@%s at %s\n",
                m.name, m.version, dest);
        (void)pkg_rm_rf(tmpl);
        reg_index_free(entries, n_entries);
        free(old_index);
        pkg_tree_free(&src_tree);
        pkg_registry_config_free(regs, n_regs);
        lang_manifest_free(&m);
        return LANG_PKG_FAIL;
      }
      created_dest = 1;
    }
    RegIndexEntry *ne =
        (RegIndexEntry *)realloc(entries, (n_entries + 1) * sizeof(*entries));
    if (ne == NULL) {
      fprintf(stderr, "lang: error: out of memory\n");
      if (created_dest) {
        (void)pkg_rm_rf(dest);
      }
      reg_index_free(entries, n_entries);
      free(old_index);
      pkg_tree_free(&src_tree);
      pkg_registry_config_free(regs, n_regs);
      lang_manifest_free(&m);
      return LANG_PKG_FAIL;
    }
    entries = ne;
    memset(&entries[n_entries], 0, sizeof(entries[n_entries]));
    entries[n_entries].name = reg_strdup(m.name);
    entries[n_entries].version = reg_strdup(m.version);
    entries[n_entries].path = reg_strdup(rel_path);
    if (entries[n_entries].name == NULL ||
        entries[n_entries].version == NULL ||
        entries[n_entries].path == NULL) {
      fprintf(stderr, "lang: error: out of memory\n");
      free(entries[n_entries].name);
      free(entries[n_entries].version);
      free(entries[n_entries].path);
      if (created_dest) {
        (void)pkg_rm_rf(dest);
      }
      reg_index_free(entries, n_entries);
      free(old_index);
      pkg_tree_free(&src_tree);
      pkg_registry_config_free(regs, n_regs);
      lang_manifest_free(&m);
      return LANG_PKG_FAIL;
    }
    strcpy(entries[n_entries].tree_sha, src_tree.tree_sha);
    entries[n_entries].have_version = 1;
    entries[n_entries].have_path = 1;
    entries[n_entries].have_tree = 1;
    n_entries++;
  }
  char *text = NULL;
  size_t tlen = 0;
  size_t tcap = 0;
  int oom = 0;
  if (n_entries > 1) {
    qsort(entries, n_entries, sizeof(*entries), reg_entry_cmp);
  }
  reg_append_raw(&text, &tlen, &tcap,
                 "index_version = 1\nschema_version = 1\n", &oom);
  for (size_t i = 0; i < n_entries; i++) {
    RegIndexEntry *e = &entries[i];
    reg_append_raw(&text, &tlen, &tcap, "\n[[package.", &oom);
    reg_append_raw(&text, &tlen, &tcap, e->name, &oom);
    reg_append_raw(&text, &tlen, &tcap, "]]\nversion = ", &oom);
    reg_append_quoted(&text, &tlen, &tcap, e->version, &oom);
    reg_append_raw(&text, &tlen, &tcap, "\npath = ", &oom);
    reg_append_quoted(&text, &tlen, &tcap, e->path, &oom);
    reg_append_raw(&text, &tlen, &tcap, "\ntree_sha256 = ", &oom);
    reg_append_quoted(&text, &tlen, &tcap, e->tree_sha, &oom);
    if (e->yanked) {
      reg_append_raw(&text, &tlen, &tcap, "\nyanked = true", &oom);
    }
    reg_append_raw(&text, &tlen, &tcap, "\n", &oom);
  }
  if (oom || text == NULL) {
    free(text);
    fprintf(stderr, "lang: error: out of memory\n");
    if (created_dest) {
      (void)pkg_rm_rf(dest);
    }
    reg_index_free(entries, n_entries);
    free(old_index);
    pkg_tree_free(&src_tree);
    pkg_registry_config_free(regs, n_regs);
    lang_manifest_free(&m);
    return LANG_PKG_FAIL;
  }
  char sig_hex[129];
  sig_hex[0] = '\0';
  int signed_index = 0;
  if (key_path != NULL) {
    if (!pkg_ed25519_sign_hex(key_path, (const unsigned char *)text, tlen,
                              sig_hex, sizeof(sig_hex), err, sizeof(err))) {
      fprintf(stderr, "lang: error: %s\n", err);
      if (created_dest) {
        (void)pkg_rm_rf(dest);
      }
      free(text);
      reg_index_free(entries, n_entries);
      free(old_index);
      pkg_tree_free(&src_tree);
      pkg_registry_config_free(regs, n_regs);
      lang_manifest_free(&m);
      return LANG_PKG_FAIL;
    }
    if (reg->public_key != NULL) {
      char verr[PKG_ERR_MAX];
      verr[0] = '\0';
      if (!pkg_ed25519_verify_hex(
              reg->public_key, (const unsigned char *)text, tlen, sig_hex,
              verr, sizeof(verr))) {
        fprintf(stderr,
                "lang: error: signing key does not match registry '%s' "
                "public_key: %s\n", reg->name, verr);
        if (created_dest) {
          (void)pkg_rm_rf(dest);
        }
        free(text);
        reg_index_free(entries, n_entries);
        free(old_index);
        pkg_tree_free(&src_tree);
        pkg_registry_config_free(regs, n_regs);
        lang_manifest_free(&m);
        return LANG_PKG_FAIL;
      }
    }
    signed_index = 1;
  } else if (reg->public_key != NULL) {
    fprintf(stderr,
            "lang: error: registry '%s' has a configured public_key; signing "
            "metadata requires --key PEM\n", reg->name);
    if (created_dest) {
      (void)pkg_rm_rf(dest);
    }
    free(text);
    reg_index_free(entries, n_entries);
    free(old_index);
    pkg_tree_free(&src_tree);
    pkg_registry_config_free(regs, n_regs);
    lang_manifest_free(&m);
    return LANG_PKG_FAIL;
  }
  unsigned char *archive_data = NULL;
  size_t archive_len = 0;
  if (!pkg_tar_write_tree(src_real, symlink_policy, 1, &archive_data,
                          &archive_len, err, sizeof(err)) ||
      archive_len > PKG_HTTP_MAX_PACKAGE_BYTES) {
    if (archive_len > PKG_HTTP_MAX_PACKAGE_BYTES) {
      fprintf(stderr,
              "lang: error: registry package archive exceeds %u byte limit\n",
              PKG_HTTP_MAX_PACKAGE_BYTES);
    } else {
      fprintf(stderr,
              "lang: error: cannot build registry package archive: %s\n",
              err);
    }
    free(archive_data);
    if (created_dest) {
      (void)pkg_rm_rf(dest);
    }
    free(text);
    reg_index_free(entries, n_entries);
    free(old_index);
    pkg_tree_free(&src_tree);
    pkg_registry_config_free(regs, n_regs);
    lang_manifest_free(&m);
    return LANG_PKG_FAIL;
  }
  char archive_path[PKG_PATH_MAX];
  int ap_n = snprintf(archive_path, sizeof(archive_path), "%s.tar.gz", dest);
  if (ap_n < 0 || (size_t)ap_n >= sizeof(archive_path)) {
    fprintf(stderr, "lang: error: registry archive path too long\n");
    free(archive_data);
    if (created_dest) {
      (void)pkg_rm_rf(dest);
    }
    free(text);
    reg_index_free(entries, n_entries);
    free(old_index);
    pkg_tree_free(&src_tree);
    pkg_registry_config_free(regs, n_regs);
    lang_manifest_free(&m);
    return LANG_PKG_FAIL;
  }
  int archive_written = 0;
  if (pkg_file_exists(archive_path)) {
    char *existing_archive = NULL;
    size_t existing_len = 0;
    char aerr[PKG_ERR_MAX];
    aerr[0] = '\0';
    if (!pkg_read_file(archive_path, PKG_HTTP_MAX_PACKAGE_BYTES,
                       &existing_archive, &existing_len, aerr, sizeof(aerr)) ||
        existing_len != archive_len ||
        memcmp(existing_archive, archive_data, archive_len) != 0) {
      free(existing_archive);
      fprintf(stderr,
              "lang: error: registry archive integrity error: existing "
              "archive for %s@%s does not match package content\n", m.name,
              m.version);
      free(archive_data);
      if (created_dest) {
        (void)pkg_rm_rf(dest);
      }
      free(text);
      reg_index_free(entries, n_entries);
      free(old_index);
      pkg_tree_free(&src_tree);
      pkg_registry_config_free(regs, n_regs);
      lang_manifest_free(&m);
      return LANG_PKG_FAIL;
    }
    free(existing_archive);
  } else {
    if (!pkg_write_file_atomic(archive_path, (const char *)archive_data,
                               archive_len, err, sizeof(err))) {
      fprintf(stderr, "lang: error: cannot write registry package archive: "
                      "%s\n", err);
      free(archive_data);
      if (created_dest) {
        (void)pkg_rm_rf(dest);
      }
      free(text);
      reg_index_free(entries, n_entries);
      free(old_index);
      pkg_tree_free(&src_tree);
      pkg_registry_config_free(regs, n_regs);
      lang_manifest_free(&m);
      return LANG_PKG_FAIL;
    }
    archive_written = 1;
  }
  free(archive_data);
  int wrote_index = 0;
  if (changed ||
      (had_index && old_len != tlen) ||
      (had_index && memcmp(old_index, text, tlen) != 0)) {
    if (!pkg_write_file_atomic(index_path, text, tlen, err, sizeof(err))) {
      fprintf(stderr, "lang: error: cannot write registry index: %s\n", err);
      if (archive_written) {
        (void)unlink(archive_path);
      }
      if (created_dest) {
        (void)pkg_rm_rf(dest);
      }
      free(text);
      reg_index_free(entries, n_entries);
      free(old_index);
      pkg_tree_free(&src_tree);
      pkg_registry_config_free(regs, n_regs);
      lang_manifest_free(&m);
      return LANG_PKG_FAIL;
    }
    wrote_index = 1;
    changed = 1;
  } else {
    changed = 0;
  }
  if (signed_index) {
    char sig_path[PKG_PATH_MAX];
    char sig_line[256];
    int sl = snprintf(sig_line, sizeof(sig_line), "%s\n", sig_hex);
    if (!pkg_path_join(sig_path, sizeof(sig_path), reg->base_path,
                       "index.toml.sig") ||
        sl < 0 || (size_t)sl >= sizeof(sig_line) ||
        !pkg_write_file_atomic(sig_path, sig_line, (size_t)sl, err,
                               sizeof(err))) {
      fprintf(stderr, "lang: error: cannot write registry signature: %s\n",
              err[0] != '\0' ? err : "path too long");
      if (wrote_index) {
        if (had_index) {
          char rerr[PKG_ERR_MAX];
          rerr[0] = '\0';
          (void)pkg_write_file_atomic(index_path, old_index, old_len, rerr,
                                      sizeof(rerr));
        } else {
          (void)unlink(index_path);
        }
      }
      if (archive_written) {
        (void)unlink(archive_path);
      }
      if (created_dest) {
        (void)pkg_rm_rf(dest);
      }
      free(text);
      reg_index_free(entries, n_entries);
      free(old_index);
      pkg_tree_free(&src_tree);
      pkg_registry_config_free(regs, n_regs);
      lang_manifest_free(&m);
      return LANG_PKG_FAIL;
    }
  }
  if (json) {
    printf("{\"schema_version\":1,\"command\":\"pkg publish\",\"ok\":true,"
           "\"package\":");
    pkg_json_string(stdout, m.name);
    printf(",\"version\":");
    pkg_json_string(stdout, m.version);
    printf(",\"registry\":");
    pkg_json_string(stdout, reg_name);
    printf(",\"path\":");
    pkg_json_string(stdout, rel_path);
    printf(",\"tree_sha256\":");
    pkg_json_string(stdout, src_tree.tree_sha);
    printf(",\"signed\":%s,\"workspace\":%s,\"changed\":%s}\n",
           signed_index ? "true" : "false",
           in_workspace ? "true" : "false", changed ? "true" : "false");
  } else if (changed) {
    printf("pkg publish: published %s@%s to registry '%s' (%s%s)\n", m.name,
           m.version, reg_name, rel_path,
           signed_index ? ", signed" : "");
  } else {
    printf("pkg publish: %s@%s is already present in registry '%s'\n", m.name,
           m.version, reg_name);
  }
  free(text);
  reg_index_free(entries, n_entries);
  free(old_index);
  pkg_tree_free(&src_tree);
  pkg_registry_config_free(regs, n_regs);
  lang_manifest_free(&m);
  return LANG_PKG_OK;
}

int lang_pkg_publish(const char *dir, const char *registry,
                     const char *key_path, int json) {
  return lang_pkg_publish_opts(dir, registry, key_path, json, NULL);
}
