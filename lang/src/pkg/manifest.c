#include "pkg/pkg_internal.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void pkg_err_set(char *err, size_t err_sz, const char *fmt, ...) {
  if (err == NULL || err_sz == 0) {
    return;
  }
  va_list ap;
  va_start(ap, fmt);
  (void)vsnprintf(err, err_sz, fmt, ap);
  va_end(ap);
  err[err_sz - 1] = '\0';
}

static char *pkg_strdup(const char *s) {
  if (s == NULL) {
    return NULL;
  }
  size_t n = strlen(s);
  char *p = (char *)malloc(n + 1);
  if (p == NULL) {
    return NULL;
  }
  memcpy(p, s, n + 1);
  return p;
}

static char *pkg_strndup(const char *s, size_t n) {
  char *p = (char *)malloc(n + 1);
  if (p == NULL) {
    return NULL;
  }
  memcpy(p, s, n);
  p[n] = '\0';
  return p;
}

/* ---- SemVer ----------------------------------------------------------- */

typedef struct {
  unsigned long major;
  unsigned long minor;
  unsigned long patch;
  int has_pre;
  char pre[128];
  int has_build;
} SemVerParts;

static int parse_num_id(const char *s, size_t n, unsigned long *out) {
  if (n == 0 || n > 18) {
    return 0;
  }
  if (n > 1 && s[0] == '0') {
    return 0;
  }
  unsigned long v = 0;
  for (size_t i = 0; i < n; i++) {
    if (!isdigit((unsigned char)s[i])) {
      return 0;
    }
    v = v * 10u + (unsigned long)(s[i] - '0');
  }
  *out = v;
  return 1;
}

static int parse_semver(const char *s, SemVerParts *out) {
  if (s == NULL || *s == '\0') {
    return 0;
  }
  memset(out, 0, sizeof(*out));
  const char *p = s;
  const char *parts[3];
  size_t lens[3];
  for (int i = 0; i < 3; i++) {
    parts[i] = p;
    while (*p != '\0' && *p != '.' && *p != '-' && *p != '+') {
      p++;
    }
    lens[i] = (size_t)(p - parts[i]);
    if (i < 2) {
      if (*p != '.') {
        return 0;
      }
      p++;
    }
  }
  unsigned long *dst[3] = {&out->major, &out->minor, &out->patch};
  for (int i = 0; i < 3; i++) {
    if (!parse_num_id(parts[i], lens[i], dst[i])) {
      return 0;
    }
  }
  if (*p == '-') {
    p++;
    const char *start = p;
    while (*p != '\0' && *p != '+') {
      if (!(isalnum((unsigned char)*p) || *p == '-' || *p == '.')) {
        return 0;
      }
      p++;
    }
    size_t n = (size_t)(p - start);
    if (n == 0 || n >= sizeof(out->pre)) {
      return 0;
    }
    /* Validate dot-separated prerelease identifiers. */
    size_t i = 0;
    while (i < n) {
      size_t j = i;
      int numeric = 1;
      while (j < n && start[j] != '.') {
        if (!(isalnum((unsigned char)start[j]) || start[j] == '-')) {
          return 0;
        }
        if (!isdigit((unsigned char)start[j])) {
          numeric = 0;
        }
        j++;
      }
      size_t idl = j - i;
      if (idl == 0) {
        return 0;
      }
      if (numeric && idl > 1 && start[i] == '0') {
        return 0;
      }
      i = (j < n) ? j + 1 : j;
      if (j < n && i == n) {
        return 0; /* trailing dot */
      }
    }
    memcpy(out->pre, start, n);
    out->pre[n] = '\0';
    out->has_pre = 1;
  }
  if (*p == '+') {
    p++;
    const char *start = p;
    while (*p != '\0') {
      if (!(isalnum((unsigned char)*p) || *p == '-' || *p == '.')) {
        return 0;
      }
      p++;
    }
    size_t n = (size_t)(p - start);
    if (n == 0 || start[0] == '.' || start[n - 1] == '.') {
      return 0;
    }
    int prev_dot = 0;
    for (size_t i = 0; i < n; i++) {
      if (start[i] == '.') {
        if (prev_dot) {
          return 0;
        }
        prev_dot = 1;
      } else {
        prev_dot = 0;
      }
    }
    out->has_build = 1;
  }
  return *p == '\0';
}

int pkg_semver_valid(const char *s) {
  SemVerParts p;
  return parse_semver(s, &p);
}

static int cmp_pre(const SemVerParts *a, const SemVerParts *b) {
  if (!a->has_pre && !b->has_pre) {
    return 0;
  }
  if (!a->has_pre) {
    return 1;
  }
  if (!b->has_pre) {
    return -1;
  }
  const char *pa = a->pre;
  const char *pb = b->pre;
  for (;;) {
    const char *ea = pa;
    while (*ea != '\0' && *ea != '.') {
      ea++;
    }
    const char *eb = pb;
    while (*eb != '\0' && *eb != '.') {
      eb++;
    }
    size_t la = (size_t)(ea - pa);
    size_t lb = (size_t)(eb - pb);
    int na = la > 0;
    int nb = lb > 0;
    for (size_t i = 0; i < la; i++) {
      if (!isdigit((unsigned char)pa[i])) {
        na = 0;
        break;
      }
    }
    for (size_t i = 0; i < lb; i++) {
      if (!isdigit((unsigned char)pb[i])) {
        nb = 0;
        break;
      }
    }
    if (na && nb) {
      if (la != lb) {
        return la < lb ? -1 : 1;
      }
      int c = memcmp(pa, pb, la);
      if (c != 0) {
        return c < 0 ? -1 : 1;
      }
    } else if (na != nb) {
      return na ? -1 : 1;
    } else {
      size_t m = la < lb ? la : lb;
      int c = memcmp(pa, pb, m);
      if (c != 0) {
        return c < 0 ? -1 : 1;
      }
      if (la != lb) {
        return la < lb ? -1 : 1;
      }
    }
    int enda = *ea == '\0';
    int endb = *eb == '\0';
    if (enda && endb) {
      return 0;
    }
    if (enda) {
      return -1;
    }
    if (endb) {
      return 1;
    }
    pa = ea + 1;
    pb = eb + 1;
  }
}

int pkg_semver_cmp(const char *a, const char *b) {
  SemVerParts pa;
  SemVerParts pb;
  if (!parse_semver(a, &pa) || !parse_semver(b, &pb)) {
    return 0;
  }
  if (pa.major != pb.major) {
    return pa.major < pb.major ? -1 : 1;
  }
  if (pa.minor != pb.minor) {
    return pa.minor < pb.minor ? -1 : 1;
  }
  if (pa.patch != pb.patch) {
    return pa.patch < pb.patch ? -1 : 1;
  }
  return cmp_pre(&pa, &pb);
}

int pkg_compiler_compatible(const char *constraint, const char *compiler) {
  SemVerParts target;
  if (!parse_semver(compiler, &target)) {
    return -1;
  }
  /* Loose check ignores prerelease/build of the scaffold target: compare
   * major.minor.patch only. */
  SemVerParts tbase = target;
  tbase.has_pre = 0;
  tbase.has_build = 0;
  if (constraint == NULL || *constraint == '\0') {
    return 1;
  }
  if (strlen(constraint) > 256) {
    return -1;
  }
  const char *p = constraint;
  int any = 0;
  for (;;) {
    while (*p == ' ' || *p == '\t' || *p == ',') {
      p++;
    }
    if (*p == '\0') {
      break;
    }
    const char *ts = p;
    while (*p != '\0' && *p != ',' && *p != ' ' && *p != '\t') {
      p++;
    }
    size_t tl = (size_t)(p - ts);
    if (tl == 0 || tl >= 128) {
      return -1;
    }
    char tok[128];
    memcpy(tok, ts, tl);
    tok[tl] = '\0';
    char op[3] = "=";
    const char *vs = tok;
    if (tok[0] == '>' && tok[1] == '=') {
      strcpy(op, ">=");
      vs = tok + 2;
    } else if (tok[0] == '<' && tok[1] == '=') {
      strcpy(op, "<=");
      vs = tok + 2;
    } else if (tok[0] == '>') {
      strcpy(op, ">");
      vs = tok + 1;
    } else if (tok[0] == '<') {
      strcpy(op, "<");
      vs = tok + 1;
    } else if (tok[0] == '^') {
      strcpy(op, "^");
      vs = tok + 1;
    } else if (tok[0] == '~') {
      strcpy(op, "~");
      vs = tok + 1;
    } else if (tok[0] == '=') {
      strcpy(op, "=");
      vs = tok + 1;
    }
    if (*vs == '\0' || *vs == '=') {
      return -1;
    }
    SemVerParts req;
    if (!parse_semver(vs, &req)) {
      return -1;
    }
    SemVerParts rbase = req;
    rbase.has_pre = 0;
    rbase.has_build = 0;
    /* compare bases */
    int cmp;
    if (tbase.major != rbase.major) {
      cmp = tbase.major < rbase.major ? -1 : 1;
    } else if (tbase.minor != rbase.minor) {
      cmp = tbase.minor < rbase.minor ? -1 : 1;
    } else if (tbase.patch != rbase.patch) {
      cmp = tbase.patch < rbase.patch ? -1 : 1;
    } else {
      cmp = 0;
    }
    int ok = 0;
    if (strcmp(op, "=") == 0) {
      ok = (cmp == 0);
    } else if (strcmp(op, ">=") == 0) {
      ok = (cmp >= 0);
    } else if (strcmp(op, "<=") == 0) {
      ok = (cmp <= 0);
    } else if (strcmp(op, ">") == 0) {
      ok = (cmp > 0);
    } else if (strcmp(op, "<") == 0) {
      ok = (cmp < 0);
    } else if (strcmp(op, "^") == 0) {
      unsigned long upper_major = req.major;
      unsigned long upper_minor = req.minor;
      unsigned long upper_patch = req.patch + 1u;
      if (req.major > 0) {
        upper_major = req.major + 1u;
        upper_minor = 0;
        upper_patch = 0;
      } else if (req.minor > 0) {
        upper_major = 0;
        upper_minor = req.minor + 1u;
        upper_patch = 0;
      }
      ok = (cmp >= 0) &&
           (tbase.major < upper_major ||
            (tbase.major == upper_major &&
             (tbase.minor < upper_minor ||
              (tbase.minor == upper_minor && tbase.patch < upper_patch))));
    } else if (strcmp(op, "~") == 0) {
      ok = (cmp >= 0) &&
           (tbase.major == req.major && tbase.minor == req.minor &&
            tbase.patch >= req.patch);
    }
    if (!ok) {
      return 0;
    }
    any = 1;
  }
  return any ? 1 : -1;
}

/* ---- TOML-subset manifest parser -------------------------------------- */

static void trim_span(const char *s, size_t *start, size_t *end) {
  size_t a = *start;
  size_t b = *end;
  while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r')) {
    a++;
  }
  while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r')) {
    b--;
  }
  *start = a;
  *end = b;
}

static int ident_valid(const char *s) {
  if (s == NULL || s[0] == '\0' || strlen(s) > 64) {
    return 0;
  }
  if (!(s[0] >= 'a' && s[0] <= 'z')) {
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

static int key_name_valid(const char *s) {
  if (s == NULL || s[0] == '\0') {
    return 0;
  }
  for (size_t i = 0; s[i] != '\0'; i++) {
    char c = s[i];
    if (!(isalnum((unsigned char)c) || c == '_' || c == '-')) {
      return 0;
    }
  }
  return 1;
}

static int forbidden_key(const char *s) {
  static const char *const kForbidden[] = {"build", "scripts", "hooks",
                                           "script", "post_build",
                                           "pre_build", "prebuild",
                                           "postbuild"};
  for (size_t i = 0; i < sizeof(kForbidden) / sizeof(kForbidden[0]); i++) {
    if (strcmp(s, kForbidden[i]) == 0) {
      return 1;
    }
  }
  return 0;
}

/* Remove an unquoted # comment from a line (handles quoted strings). */
static void strip_comment(char *s) {
  int in_str = 0;
  int esc = 0;
  for (size_t i = 0; s[i] != '\0'; i++) {
    char c = s[i];
    if (in_str) {
      if (esc) {
        esc = 0;
      } else if (c == '\\') {
        esc = 1;
      } else if (c == '"') {
        in_str = 0;
      }
    } else if (c == '"') {
      in_str = 1;
    } else if (c == '#') {
      s[i] = '\0';
      return;
    }
  }
}

static int parse_string_token(const char *s, size_t *pos, char **out,
                              char *err, size_t err_sz, int line) {
  size_t p = *pos;
  if (s[p] != '"') {
    pkg_err_set(err, err_sz, "lang.toml:%d: expected string", line);
    return 0;
  }
  p++;
  size_t cap = 64;
  size_t len = 0;
  char *buf = (char *)malloc(cap);
  if (buf == NULL) {
    pkg_err_set(err, err_sz, "lang.toml:%d: out of memory", line);
    return 0;
  }
  for (;;) {
    char c = s[p];
    if (c == '\0' || c == '\n') {
      free(buf);
      pkg_err_set(err, err_sz, "lang.toml:%d: unterminated string", line);
      return 0;
    }
    p++;
    if (c == '"') {
      break;
    }
    if (c == '\\') {
      char e = s[p];
      if (e == '\0') {
        free(buf);
        pkg_err_set(err, err_sz, "lang.toml:%d: bad escape", line);
        return 0;
      }
      p++;
      switch (e) {
      case '"': c = '"'; break;
      case '\\': c = '\\'; break;
      case 'n': c = '\n'; break;
      case 't': c = '\t'; break;
      case 'r': c = '\r'; break;
      default:
        free(buf);
        pkg_err_set(err, err_sz, "lang.toml:%d: unsupported escape '\\%c'",
                    line, e);
        return 0;
      }
    }
    if (len + 2 > cap) {
      cap *= 2;
      char *nb = (char *)realloc(buf, cap);
      if (nb == NULL) {
        free(buf);
        pkg_err_set(err, err_sz, "lang.toml:%d: out of memory", line);
        return 0;
      }
      buf = nb;
    }
    buf[len++] = c;
  }
  buf[len] = '\0';
  *out = buf;
  *pos = p;
  return 1;
}

static int parse_int_token(const char *s, size_t *pos, long *out, char *err,
                           size_t err_sz, int line) {
  size_t p = *pos;
  int neg = 0;
  if (s[p] == '-') {
    neg = 1;
    p++;
  }
  if (!isdigit((unsigned char)s[p])) {
    pkg_err_set(err, err_sz, "lang.toml:%d: expected integer", line);
    return 0;
  }
  long v = 0;
  int digits = 0;
  while (isdigit((unsigned char)s[p])) {
    if (digits > 9) {
      pkg_err_set(err, err_sz, "lang.toml:%d: integer too large", line);
      return 0;
    }
    v = v * 10 + (long)(s[p] - '0');
    p++;
    digits++;
  }
  if (s[p] == '.') {
    pkg_err_set(err, err_sz, "lang.toml:%d: expected integer, got float",
                line);
    return 0;
  }
  *out = neg ? -v : v;
  *pos = p;
  return 1;
}

static void strlist_free(char **v, size_t n) {
  for (size_t i = 0; i < n; i++) {
    free(v[i]);
  }
  free(v);
}

static int strlist_push(char ***v, size_t *n, char *s) {
  char **nv = (char **)realloc(*v, (*n + 1) * sizeof(char *));
  if (nv == NULL) {
    return 0;
  }
  nv[*n] = s;
  *v = nv;
  (*n)++;
  return 1;
}

static int parse_string_array(const char *s, size_t *pos, char ***out,
                              size_t *out_n, char *err, size_t err_sz,
                              int line) {
  size_t p = *pos;
  if (s[p] != '[') {
    pkg_err_set(err, err_sz, "lang.toml:%d: expected array of strings", line);
    return 0;
  }
  p++;
  char **arr = NULL;
  size_t n = 0;
  for (;;) {
    while (s[p] == ' ' || s[p] == '\t') {
      p++;
    }
    if (s[p] == ']') {
      p++;
      break;
    }
    char *item = NULL;
    if (!parse_string_token(s, &p, &item, err, err_sz, line)) {
      strlist_free(arr, n);
      return 0;
    }
    if (!ident_valid(item)) {
      pkg_err_set(err, err_sz,
                  "lang.toml:%d: invalid feature name '%s' "
                  "(expected [a-z][a-z0-9_-]*)",
                  line, item);
      free(item);
      strlist_free(arr, n);
      return 0;
    }
    if (!strlist_push(&arr, &n, item)) {
      free(item);
      strlist_free(arr, n);
      pkg_err_set(err, err_sz, "lang.toml:%d: out of memory", line);
      return 0;
    }
    while (s[p] == ' ' || s[p] == '\t') {
      p++;
    }
    if (s[p] == ',') {
      p++;
      continue;
    }
    if (s[p] != ']') {
      pkg_err_set(err, err_sz, "lang.toml:%d: expected ',' or ']' in array",
                  line);
      strlist_free(arr, n);
      return 0;
    }
  }
  *out = arr;
  *out_n = n;
  *pos = p;
  return 1;
}

/* Parse `{ path = "../x" }` dependency inline table. */
static int parse_dep_table(const char *s, size_t *pos, const char *dep_name,
                           LangPkgDep *dep, char *err, size_t err_sz,
                           int line) {
  size_t p = *pos;
  if (s[p] != '{') {
    pkg_err_set(err, err_sz,
                "lang.toml:%d: dependency '%s' must be an inline table "
                "like { path = \"../x\" }",
                line, dep_name);
    return 0;
  }
  p++;
  char *path = NULL;
  for (;;) {
    while (s[p] == ' ' || s[p] == '\t') {
      p++;
    }
    if (s[p] == '}') {
      p++;
      break;
    }
    size_t ks = p;
    while (isalnum((unsigned char)s[p]) || s[p] == '_' || s[p] == '-') {
      p++;
    }
    size_t ke = p;
    while (s[p] == ' ' || s[p] == '\t') {
      p++;
    }
    if (ke == ks || s[p] != '=') {
      free(path);
      pkg_err_set(err, err_sz, "lang.toml:%d: malformed dependency table",
                  line);
      return 0;
    }
    char *k = pkg_strndup(s + ks, ke - ks);
    if (k == NULL) {
      free(path);
      pkg_err_set(err, err_sz, "lang.toml:%d: out of memory", line);
      return 0;
    }
    p++;
    while (s[p] == ' ' || s[p] == '\t') {
      p++;
    }
    char *val = NULL;
    if (s[p] == '"') {
      if (!parse_string_token(s, &p, &val, err, err_sz, line)) {
        free(k);
        free(path);
        return 0;
      }
    } else {
      free(k);
      free(path);
      pkg_err_set(err, err_sz,
                  "lang.toml:%d: unsupported value for dependency key", line);
      return 0;
    }
    if (forbidden_key(k)) {
      pkg_err_set(err, err_sz,
                  "E0345: forbidden manifest key '%s' (no build scripts, "
                  "plugins, or hooks allowed)",
                  k);
      free(k);
      free(val);
      free(path);
      return 0;
    }
    if (strcmp(k, "path") == 0) {
      if (path != NULL) {
        pkg_err_set(err, err_sz, "lang.toml:%d: duplicate dependency key "
                    "'path'", line);
        free(k);
        free(val);
        free(path);
        return 0;
      }
      path = val;
    } else if (strcmp(k, "version") == 0 || strcmp(k, "registry") == 0 ||
               strcmp(k, "git") == 0 || strcmp(k, "rev") == 0 ||
               strcmp(k, "tag") == 0 || strcmp(k, "branch") == 0 ||
               strcmp(k, "url") == 0) {
      pkg_err_set(err, err_sz,
                  "lang.toml:%d: unsupported dependency source for '%s' "
                  "(key '%s'): only path dependencies are supported in this "
                  "scaffold (git/registry deferred)",
                  line, dep_name, k);
      free(k);
      free(val);
      free(path);
      return 0;
    } else {
      pkg_err_set(err, err_sz,
                  "lang.toml:%d: unknown dependency key '%s' for '%s'",
                  line, k, dep_name);
      free(k);
      free(val);
      free(path);
      return 0;
    }
    free(k);
    while (s[p] == ' ' || s[p] == '\t') {
      p++;
    }
    if (s[p] == ',') {
      p++;
      continue;
    }
    if (s[p] != '}') {
      pkg_err_set(err, err_sz,
                  "lang.toml:%d: expected ',' or '}' in dependency table",
                  line);
      free(path);
      return 0;
    }
  }
  if (path == NULL || path[0] == '\0') {
    pkg_err_set(err, err_sz,
                "lang.toml:%d: dependency '%s' missing 'path'", line,
                dep_name);
    free(path);
    return 0;
  }
  char norm[PKG_PATH_MAX];
  if (!pkg_normalize_rel(path, norm, sizeof(norm), 0)) {
    pkg_err_set(err, err_sz,
                "lang.toml:%d: invalid dependency path '%s' for '%s' "
                "(must be a relative path without escaping root)",
                line, path, dep_name);
    free(path);
    return 0;
  }
  if (strcmp(norm, ".") == 0) {
    pkg_err_set(err, err_sz, "lang.toml:%d: dependency '%s' path must not "
                "be '.'", line, dep_name);
    free(path);
    return 0;
  }
  free(path);
  dep->path = pkg_strdup(norm);
  if (dep->path == NULL) {
    pkg_err_set(err, err_sz, "lang.toml:%d: out of memory", line);
    return 0;
  }
  *pos = p;
  return 1;
}

static int dep_exists(const LangManifest *m, const char *name) {
  for (size_t i = 0; i < m->n_deps; i++) {
    if (strcmp(m->deps[i].name, name) == 0) {
      return 1;
    }
  }
  return 0;
}

static int cmp_dep(const void *a, const void *b) {
  const LangPkgDep *da = (const LangPkgDep *)a;
  const LangPkgDep *db = (const LangPkgDep *)b;
  return strcmp(da->name, db->name);
}

static int cmp_str(const void *a, const void *b) {
  const char *const *sa = (const char *const *)a;
  const char *const *sb = (const char *const *)b;
  return strcmp(*sa, *sb);
}

void lang_manifest_free(LangManifest *m) {
  if (m == NULL) {
    return;
  }
  free(m->name);
  free(m->version);
  free(m->entry);
  free(m->compiler);
  strlist_free(m->features, m->n_features);
  for (size_t i = 0; i < m->n_deps; i++) {
    free(m->deps[i].name);
    free(m->deps[i].path);
  }
  free(m->deps);
  strlist_free(m->keys, m->n_keys);
  memset(m, 0, sizeof(*m));
}

int lang_manifest_load(const char *dir, LangManifest *out, char *err,
                       size_t err_sz) {
  if (dir == NULL || out == NULL) {
    pkg_err_set(err, err_sz, "internal: null manifest argument");
    return -1;
  }
  if (err != NULL && err_sz > 0) {
    err[0] = '\0';
  }
  memset(out, 0, sizeof(*out));
  char path[PKG_PATH_MAX];
  if (!pkg_path_join(path, sizeof(path), dir, "lang.toml")) {
    pkg_err_set(err, err_sz, "path too long: %s/lang.toml", dir);
    return -1;
  }
  char *content = NULL;
  size_t len = 0;
  char rerr[PKG_ERR_MAX];
  rerr[0] = '\0';
  if (!pkg_read_file(path, PKG_MAX_MANIFEST_BYTES, &content, &len, rerr,
                     sizeof(rerr))) {
    pkg_err_set(err, err_sz, "cannot read %s: %s", path,
                rerr[0] != '\0' ? rerr : "read failed");
    return -1;
  }
  (void)len;

  enum { SEC_ROOT, SEC_PACKAGE, SEC_DEPS } sec = SEC_ROOT;
  int seen_name = 0, seen_version = 0, seen_entry = 0, seen_compiler = 0;
  int seen_features = 0, seen_schema = 0;
  int line = 0;
  char *p = content;
  int rc = -1;
  while (*p != '\0') {
    line++;
    char *nl = strchr(p, '\n');
    size_t ll = nl != NULL ? (size_t)(nl - p) : strlen(p);
    char *raw = pkg_strndup(p, ll);
    if (raw == NULL) {
      pkg_err_set(err, err_sz, "lang.toml:%d: out of memory", line);
      goto done;
    }
    p = nl != NULL ? nl + 1 : p + ll;
    if (ll > 0 && raw[ll - 1] == '\r') {
      raw[ll - 1] = '\0';
    }
    strip_comment(raw);
    size_t st = 0;
    size_t en = strlen(raw);
    trim_span(raw, &st, &en);
    if (st == en) {
      free(raw);
      continue;
    }
    if (raw[st] == '[') {
      if (raw[st + 1] == '[') {
        pkg_err_set(err, err_sz,
                    "lang.toml:%d: array-of-tables syntax not supported",
                    line);
        free(raw);
        goto done;
      }
      size_t close = st + 1;
      while (close < en && raw[close] != ']') {
        close++;
      }
      if (close >= en) {
        pkg_err_set(err, err_sz, "lang.toml:%d: unterminated table header",
                    line);
        free(raw);
        goto done;
      }
      size_t ts = st + 1;
      size_t te = close;
      trim_span(raw, &ts, &te);
      char *tn = pkg_strndup(raw + ts, te - ts);
      if (tn == NULL) {
        pkg_err_set(err, err_sz, "lang.toml:%d: out of memory", line);
        free(raw);
        goto done;
      }
      size_t rest_s = close + 1;
      size_t rest_e = en;
      trim_span(raw, &rest_s, &rest_e);
      if (rest_s != rest_e) {
        pkg_err_set(err, err_sz,
                    "lang.toml:%d: trailing characters after table header",
                    line);
        free(tn);
        free(raw);
        goto done;
      }
      if (forbidden_key(tn)) {
        pkg_err_set(err, err_sz,
                    "E0345: forbidden manifest table '[%s]' (no build "
                    "scripts, plugins, or hooks allowed)",
                    tn);
        free(tn);
        free(raw);
        goto done;
      }
      if (strcmp(tn, "package") == 0) {
        sec = SEC_PACKAGE;
      } else if (strcmp(tn, "dependencies") == 0) {
        sec = SEC_DEPS;
      } else {
        pkg_err_set(err, err_sz, "lang.toml:%d: unknown table '[%s]'", line,
                    tn);
        free(tn);
        free(raw);
        goto done;
      }
      free(tn);
      free(raw);
      continue;
    }
    /* key = value */
    size_t eq = st;
    int in_str = 0;
    int esc = 0;
    while (eq < en) {
      char c = raw[eq];
      if (in_str) {
        if (esc) {
          esc = 0;
        } else if (c == '\\') {
          esc = 1;
        } else if (c == '"') {
          in_str = 0;
        }
      } else if (c == '"') {
        in_str = 1;
      } else if (c == '=') {
        break;
      }
      eq++;
    }
    if (eq >= en) {
      pkg_err_set(err, err_sz, "lang.toml:%d: expected 'key = value'", line);
      free(raw);
      goto done;
    }
    size_t ks = st;
    size_t ke = eq;
    trim_span(raw, &ks, &ke);
    char *key = pkg_strndup(raw + ks, ke - ks);
    if (key == NULL) {
      pkg_err_set(err, err_sz, "lang.toml:%d: out of memory", line);
      free(raw);
      goto done;
    }
    if (!key_name_valid(key)) {
      pkg_err_set(err, err_sz, "lang.toml:%d: invalid key '%s'", line, key);
      free(key);
      free(raw);
      goto done;
    }
    if (forbidden_key(key)) {
      pkg_err_set(err, err_sz,
                  "E0345: forbidden manifest key '%s' (no build scripts, "
                  "plugins, or hooks allowed)",
                  key);
      free(key);
      free(raw);
      goto done;
    }
    size_t vp = eq + 1;
    while (vp < en && (raw[vp] == ' ' || raw[vp] == '\t')) {
      vp++;
    }
    if (sec == SEC_DEPS) {
      if (!ident_valid(key)) {
        pkg_err_set(err, err_sz,
                    "lang.toml:%d: invalid dependency name '%s' "
                    "(expected [a-z][a-z0-9_-]*)",
                    line, key);
        free(key);
        free(raw);
        goto done;
      }
      if (dep_exists(out, key)) {
        pkg_err_set(err, err_sz,
                    "lang.toml:%d: duplicate dependency '%s'", line, key);
        free(key);
        free(raw);
        goto done;
      }
      LangPkgDep dep;
      memset(&dep, 0, sizeof(dep));
      char *name_copy = pkg_strdup(key);
      if (name_copy == NULL) {
        pkg_err_set(err, err_sz, "lang.toml:%d: out of memory", line);
        free(key);
        free(raw);
        goto done;
      }
      dep.name = name_copy;
      if (!parse_dep_table(raw, &vp, key, &dep, err, err_sz, line)) {
        free(dep.name);
        free(dep.path);
        free(key);
        free(raw);
        goto done;
      }
      size_t tr = vp;
      trim_span(raw, &tr, &en);
      if (tr != en) {
        pkg_err_set(err, err_sz,
                    "lang.toml:%d: trailing characters after dependency "
                    "table", line);
        free(dep.name);
        free(dep.path);
        free(key);
        free(raw);
        goto done;
      }
      LangPkgDep *nd = (LangPkgDep *)realloc(
          out->deps, (out->n_deps + 1) * sizeof(LangPkgDep));
      if (nd == NULL) {
        pkg_err_set(err, err_sz, "lang.toml:%d: out of memory", line);
        free(dep.name);
        free(dep.path);
        free(key);
        free(raw);
        goto done;
      }
      out->deps = nd;
      out->deps[out->n_deps++] = dep;
      char kq[512];
      (void)snprintf(kq, sizeof(kq), "dependencies.%s", key);
      char *kd = pkg_strdup(kq);
      if (kd == NULL || !strlist_push(&out->keys, &out->n_keys, kd)) {
        free(kd);
        pkg_err_set(err, err_sz, "lang.toml:%d: out of memory", line);
        free(key);
        free(raw);
        goto done;
      }
      free(key);
      free(raw);
      continue;
    }
    /* root or [package] scalar/list keys */
    const char *prefix = sec == SEC_PACKAGE ? "package." : "";
    if (strcmp(key, "schema_version") == 0) {
      long v = 0;
      size_t p2 = vp;
      if (!parse_int_token(raw, &p2, &v, err, err_sz, line)) {
        free(key);
        free(raw);
        goto done;
      }
      trim_span(raw, &p2, &en);
      if (p2 != en) {
        pkg_err_set(err, err_sz,
                    "lang.toml:%d: trailing characters after value", line);
        free(key);
        free(raw);
        goto done;
      }
      if (v != 1) {
        pkg_err_set(err, err_sz,
                    "lang.toml:%d: unsupported manifest schema_version %ld "
                    "(supported: 1)",
                    line, v);
        free(key);
        free(raw);
        goto done;
      }
      if (seen_schema) {
        free(key);
        free(raw);
        pkg_err_set(err, err_sz, "lang.toml:%d: duplicate key '%s'", line,
                    "schema_version");
        goto done;
      }
      seen_schema = 1;
      char kq[64];
      (void)snprintf(kq, sizeof(kq), "%sschema_version", prefix);
      char *kd = pkg_strdup(kq);
      if (kd == NULL || !strlist_push(&out->keys, &out->n_keys, kd)) {
        free(kd);
        pkg_err_set(err, err_sz, "lang.toml:%d: out of memory", line);
        free(key);
        free(raw);
        goto done;
      }
      free(key);
      free(raw);
      continue;
    }
    if (strcmp(key, "name") == 0) {
      if (seen_name) {
        pkg_err_set(err, err_sz, "lang.toml:%d: duplicate key 'name'", line);
        free(key);
        free(raw);
        goto done;
      }
      char *val = NULL;
      if (!parse_string_token(raw, &vp, &val, err, err_sz, line)) {
        free(key);
        free(raw);
        goto done;
      }
      size_t tr = vp;
      trim_span(raw, &tr, &en);
      if (tr != en) {
        pkg_err_set(err, err_sz,
                    "lang.toml:%d: trailing characters after string", line);
        free(val);
        free(key);
        free(raw);
        goto done;
      }
      if (!ident_valid(val)) {
        pkg_err_set(err, err_sz,
                    "lang.toml:%d: invalid package name '%s' "
                    "(expected [a-z][a-z0-9_-]*)",
                    line, val);
        free(val);
        free(key);
        free(raw);
        goto done;
      }
      out->name = val;
      seen_name = 1;
      char kq[128];
      (void)snprintf(kq, sizeof(kq), "%sname", prefix);
      char *kd = pkg_strdup(kq);
      if (kd == NULL || !strlist_push(&out->keys, &out->n_keys, kd)) {
        free(kd);
        pkg_err_set(err, err_sz, "lang.toml:%d: out of memory", line);
        free(key);
        free(raw);
        goto done;
      }
    } else if (strcmp(key, "version") == 0) {
      if (seen_version) {
        pkg_err_set(err, err_sz, "lang.toml:%d: duplicate key 'version'",
                    line);
        free(key);
        free(raw);
        goto done;
      }
      char *val = NULL;
      if (!parse_string_token(raw, &vp, &val, err, err_sz, line)) {
        free(key);
        free(raw);
        goto done;
      }
      size_t tr = vp;
      trim_span(raw, &tr, &en);
      if (tr != en) {
        pkg_err_set(err, err_sz,
                    "lang.toml:%d: trailing characters after string", line);
        free(val);
        free(key);
        free(raw);
        goto done;
      }
      if (strlen(val) > 128 || !pkg_semver_valid(val)) {
        pkg_err_set(err, err_sz,
                    "lang.toml:%d: invalid SemVer version '%s'", line, val);
        free(val);
        free(key);
        free(raw);
        goto done;
      }
      out->version = val;
      seen_version = 1;
      char kq[128];
      (void)snprintf(kq, sizeof(kq), "%sversion", prefix);
      char *kd = pkg_strdup(kq);
      if (kd == NULL || !strlist_push(&out->keys, &out->n_keys, kd)) {
        free(kd);
        pkg_err_set(err, err_sz, "lang.toml:%d: out of memory", line);
        free(key);
        free(raw);
        goto done;
      }
    } else if (strcmp(key, "entry") == 0) {
      if (seen_entry) {
        pkg_err_set(err, err_sz, "lang.toml:%d: duplicate key 'entry'", line);
        free(key);
        free(raw);
        goto done;
      }
      char *val = NULL;
      if (!parse_string_token(raw, &vp, &val, err, err_sz, line)) {
        free(key);
        free(raw);
        goto done;
      }
      size_t tr = vp;
      trim_span(raw, &tr, &en);
      if (tr != en) {
        pkg_err_set(err, err_sz,
                    "lang.toml:%d: trailing characters after string", line);
        free(val);
        free(key);
        free(raw);
        goto done;
      }
      char norm[PKG_PATH_MAX];
      if (!pkg_normalize_rel(val, norm, sizeof(norm), 1)) {
        pkg_err_set(err, err_sz,
                    "lang.toml:%d: invalid entry path '%s' "
                    "(must be relative and stay inside the package)",
                    line, val);
        free(val);
        free(key);
        free(raw);
        goto done;
      }
      free(val);
      out->entry = pkg_strdup(norm);
      if (out->entry == NULL) {
        pkg_err_set(err, err_sz, "lang.toml:%d: out of memory", line);
        free(key);
        free(raw);
        goto done;
      }
      seen_entry = 1;
      char kq[128];
      (void)snprintf(kq, sizeof(kq), "%sentry", prefix);
      char *kd = pkg_strdup(kq);
      if (kd == NULL || !strlist_push(&out->keys, &out->n_keys, kd)) {
        free(kd);
        pkg_err_set(err, err_sz, "lang.toml:%d: out of memory", line);
        free(key);
        free(raw);
        goto done;
      }
    } else if (strcmp(key, "compiler") == 0) {
      if (seen_compiler) {
        pkg_err_set(err, err_sz, "lang.toml:%d: duplicate key 'compiler'",
                    line);
        free(key);
        free(raw);
        goto done;
      }
      char *val = NULL;
      if (!parse_string_token(raw, &vp, &val, err, err_sz, line)) {
        free(key);
        free(raw);
        goto done;
      }
      size_t tr = vp;
      trim_span(raw, &tr, &en);
      if (tr != en) {
        pkg_err_set(err, err_sz,
                    "lang.toml:%d: trailing characters after string", line);
        free(val);
        free(key);
        free(raw);
        goto done;
      }
      out->compiler = val;
      seen_compiler = 1;
      char kq[128];
      (void)snprintf(kq, sizeof(kq), "%scompiler", prefix);
      char *kd = pkg_strdup(kq);
      if (kd == NULL || !strlist_push(&out->keys, &out->n_keys, kd)) {
        free(kd);
        pkg_err_set(err, err_sz, "lang.toml:%d: out of memory", line);
        free(key);
        free(raw);
        goto done;
      }
    } else if (strcmp(key, "features") == 0) {
      if (seen_features) {
        pkg_err_set(err, err_sz, "lang.toml:%d: duplicate key 'features'",
                    line);
        free(key);
        free(raw);
        goto done;
      }
      char **arr = NULL;
      size_t n = 0;
      if (!parse_string_array(raw, &vp, &arr, &n, err, err_sz, line)) {
        free(key);
        free(raw);
        goto done;
      }
      size_t tr = vp;
      trim_span(raw, &tr, &en);
      if (tr != en) {
        pkg_err_set(err, err_sz,
                    "lang.toml:%d: trailing characters after array", line);
        strlist_free(arr, n);
        free(key);
        free(raw);
        goto done;
      }
      out->features = arr;
      out->n_features = n;
      seen_features = 1;
      char kq[128];
      (void)snprintf(kq, sizeof(kq), "%sfeatures", prefix);
      char *kd = pkg_strdup(kq);
      if (kd == NULL || !strlist_push(&out->keys, &out->n_keys, kd)) {
        free(kd);
        pkg_err_set(err, err_sz, "lang.toml:%d: out of memory", line);
        free(key);
        free(raw);
        goto done;
      }
    } else if (strcmp(key, "edition") == 0 && sec == SEC_PACKAGE) {
      char *val = NULL;
      if (!parse_string_token(raw, &vp, &val, err, err_sz, line)) {
        free(key);
        free(raw);
        goto done;
      }
      size_t tr = vp;
      trim_span(raw, &tr, &en);
      if (tr != en) {
        pkg_err_set(err, err_sz,
                    "lang.toml:%d: trailing characters after string", line);
        free(val);
        free(key);
        free(raw);
        goto done;
      }
      free(val);
      char *kd = pkg_strdup("package.edition");
      if (kd == NULL || !strlist_push(&out->keys, &out->n_keys, kd)) {
        free(kd);
        pkg_err_set(err, err_sz, "lang.toml:%d: out of memory", line);
        free(key);
        free(raw);
        goto done;
      }
    } else {
      pkg_err_set(err, err_sz, "lang.toml:%d: unknown manifest key '%s'",
                  line, key);
      free(key);
      free(raw);
      goto done;
    }
    free(key);
    free(raw);
  }

  if (!seen_name) {
    pkg_err_set(err, err_sz, "lang.toml: missing required key 'name'");
    goto done;
  }
  if (!seen_version) {
    pkg_err_set(err, err_sz, "lang.toml: missing required key 'version'");
    goto done;
  }
  if (!seen_entry) {
    out->entry = pkg_strdup("src/mod_00.lore");
    if (out->entry == NULL) {
      pkg_err_set(err, err_sz, "lang.toml: out of memory");
      goto done;
    }
  }
  if (out->compiler != NULL) {
    int cc = pkg_compiler_compatible(out->compiler, "0.0.1-scaffold");
    if (cc < 0) {
      pkg_err_set(err, err_sz,
                  "lang.toml: invalid compiler constraint '%s' "
                  "(scaffold supports =, ^, ~, >, >=, <, <= and bare "
                  "versions)",
                  out->compiler);
      goto done;
    }
    if (cc == 0) {
      pkg_err_set(err, err_sz,
                  "lang.toml: compiler constraint '%s' does not match "
                  "scaffold compiler 0.0.1-scaffold",
                  out->compiler);
      goto done;
    }
  }
  if (out->n_deps > 1) {
    qsort(out->deps, out->n_deps, sizeof(LangPkgDep), cmp_dep);
  }
  if (out->n_keys > 1) {
    qsort(out->keys, out->n_keys, sizeof(char *), cmp_str);
  }
  rc = 0;
done:
  free(content);
  if (rc != 0) {
    lang_manifest_free(out);
  }
  return rc;
}
