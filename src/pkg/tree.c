#include "pkg/pkg_internal.h"

#include "store/sha256.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

/* ---- paths ------------------------------------------------------------ */

int pkg_normalize_rel(const char *in, char *out, size_t out_sz,
                      int forbid_escape) {
  if (in == NULL || out == NULL || out_sz == 0 || in[0] == '\0') {
    return 0;
  }
  if (in[0] == '/') {
    return 0;
  }
  const char *starts[512];
  size_t lens[512];
  size_t n = 0;
  const char *p = in;
  while (*p != '\0') {
    while (*p == '/') {
      p++;
    }
    if (*p == '\0') {
      break;
    }
    const char *s = p;
    while (*p != '\0' && *p != '/') {
      unsigned char c = (unsigned char)*p;
      if (c < 0x20u || c == '\\') {
        return 0;
      }
      p++;
    }
    size_t len = (size_t)(p - s);
    if (len == 1 && s[0] == '.') {
      continue;
    }
    if (len == 2 && s[0] == '.' && s[1] == '.') {
      if (n > 0 && !(lens[n - 1] == 2 && starts[n - 1][0] == '.' &&
                     starts[n - 1][1] == '.')) {
        n--;
      } else if (forbid_escape) {
        return 0;
      } else {
        if (n >= 512) {
          return 0;
        }
        starts[n] = s;
        lens[n] = len;
        n++;
      }
      continue;
    }
    if (n >= 512) {
      return 0;
    }
    starts[n] = s;
    lens[n] = len;
    n++;
  }
  if (n == 0) {
    if (out_sz < 2) {
      return 0;
    }
    out[0] = '.';
    out[1] = '\0';
    return 1;
  }
  size_t pos = 0;
  for (size_t i = 0; i < n; i++) {
    size_t need = lens[i] + (i + 1 < n ? 1u : 0u);
    if (pos + need >= out_sz) {
      return 0;
    }
    memcpy(out + pos, starts[i], lens[i]);
    pos += lens[i];
    if (i + 1 < n) {
      out[pos++] = '/';
    }
  }
  out[pos] = '\0';
  return 1;
}

int pkg_normalize_member_pattern(const char *in, char *out, size_t out_sz) {
  if (in == NULL || out == NULL || out_sz == 0 || in[0] == '\0' ||
      in[0] == '/') {
    return 0;
  }
  const char *starts[512];
  size_t lens[512];
  size_t n = 0;
  const char *p = in;
  while (*p != '\0') {
    while (*p == '/') {
      p++;
    }
    if (*p == '\0') {
      break;
    }
    const char *s0 = p;
    while (*p != '\0' && *p != '/') {
      unsigned char c = (unsigned char)*p;
      if (c < 0x20u || c == '\\') {
        return 0;
      }
      p++;
    }
    size_t len = (size_t)(p - s0);
    if (len == 1 && s0[0] == '.') {
      continue;
    }
    if (len == 2 && s0[0] == '.' && s0[1] == '.') {
      if (n == 0) {
        return 0;
      }
      if (lens[n - 1] == 2 && starts[n - 1][0] == '.' &&
          starts[n - 1][1] == '.') {
        if (n >= 512) {
          return 0;
        }
        starts[n] = s0;
        lens[n] = len;
        n++;
      } else {
        n--;
      }
      continue;
    }
    if (n >= 512) {
      return 0;
    }
    starts[n] = s0;
    lens[n] = len;
    n++;
  }
  if (n == 0) {
    if (out_sz < 2) {
      return 0;
    }
    out[0] = '.';
    out[1] = '\0';
    return 1;
  }
  size_t pos = 0;
  for (size_t i = 0; i < n; i++) {
    size_t need = lens[i] + (i + 1 < n ? 1u : 0u);
    if (pos + need >= out_sz) {
      return 0;
    }
    memcpy(out + pos, starts[i], lens[i]);
    pos += lens[i];
    if (i + 1 < n) {
      out[pos++] = '/';
    }
  }
  out[pos] = '\0';
  return 1;
}

int pkg_path_join(char *out, size_t out_sz, const char *a, const char *b) {
  if (out == NULL || out_sz == 0 || a == NULL || b == NULL) {
    return 0;
  }
  size_t al = strlen(a);
  while (al > 1 && a[al - 1] == '/') {
    al--;
  }
  size_t bl = strlen(b);
  while (bl > 0 && b[0] == '/') {
    b++;
    bl--;
  }
  if (al == 0) {
    if (bl + 1 > out_sz) {
      return 0;
    }
    memcpy(out, b, bl + 1);
    return 1;
  }
  size_t need = al + 1 + bl + 1;
  if (need > out_sz) {
    return 0;
  }
  memcpy(out, a, al);
  out[al] = '/';
  memcpy(out + al + 1, b, bl + 1);
  return 1;
}

int pkg_dir_exists(const char *path) {
  struct stat st;
  if (stat(path, &st) != 0) {
    return 0;
  }
  return S_ISDIR(st.st_mode) ? 1 : 0;
}

int pkg_file_exists(const char *path) {
  struct stat st;
  if (stat(path, &st) != 0) {
    return 0;
  }
  return S_ISREG(st.st_mode) ? 1 : 0;
}

int pkg_mkdir_p(const char *path) {
  if (path == NULL || path[0] == '\0') {
    return 0;
  }
  char buf[PKG_PATH_MAX];
  size_t len = strlen(path);
  if (len >= sizeof(buf)) {
    return 0;
  }
  memcpy(buf, path, len + 1);
  while (len > 1 && buf[len - 1] == '/') {
    buf[--len] = '\0';
  }
  for (size_t i = 1; i <= len; i++) {
    if (buf[i] == '/' || buf[i] == '\0') {
      char saved = buf[i];
      buf[i] = '\0';
      if (buf[0] != '\0') {
        if (mkdir(buf, 0775) != 0 && errno != EEXIST) {
          return 0;
        }
      }
      buf[i] = saved;
    }
  }
  return pkg_dir_exists(path);
}

int pkg_rm_rf(const char *path) {
  struct stat st;
  if (lstat(path, &st) != 0) {
    return errno == ENOENT ? 1 : 0;
  }
  if (S_ISDIR(st.st_mode)) {
    DIR *d = opendir(path);
    if (d == NULL) {
      return 0;
    }
    struct dirent *ent;
    int ok = 1;
    while ((ent = readdir(d)) != NULL) {
      if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) {
        continue;
      }
      char child[PKG_PATH_MAX];
      if (!pkg_path_join(child, sizeof(child), path, ent->d_name)) {
        ok = 0;
        continue;
      }
      if (!pkg_rm_rf(child)) {
        ok = 0;
      }
    }
    closedir(d);
    if (rmdir(path) != 0) {
      ok = 0;
    }
    return ok;
  }
  return unlink(path) == 0 ? 1 : 0;
}

int pkg_copy_file(const char *src, const char *dst) {
  int in = open(src, O_RDONLY);
  if (in < 0) {
    return 0;
  }
  int out = open(dst, O_WRONLY | O_CREAT | O_TRUNC, 0644);
  if (out < 0) {
    close(in);
    return 0;
  }
  unsigned char buf[16384];
  int ok = 1;
  for (;;) {
    ssize_t n = read(in, buf, sizeof(buf));
    if (n < 0) {
      if (errno == EINTR) {
        continue;
      }
      ok = 0;
      break;
    }
    if (n == 0) {
      break;
    }
    size_t off = 0;
    size_t want = (size_t)n;
    while (off < want) {
      ssize_t w = write(out, buf + off, want - off);
      if (w < 0) {
        if (errno == EINTR) {
          continue;
        }
        ok = 0;
        break;
      }
      off += (size_t)w;
    }
    if (!ok) {
      break;
    }
  }
  if (close(out) != 0) {
    ok = 0;
  }
  close(in);
  if (!ok) {
    (void)unlink(dst);
  }
  return ok;
}

int pkg_write_file_atomic(const char *path, const char *data, size_t len,
                          char *err, size_t err_sz) {
  char tmp[PKG_PATH_MAX];
  int n = snprintf(tmp, sizeof(tmp), "%s.tmp.%ld", path, (long)getpid());
  if (n < 0 || (size_t)n >= sizeof(tmp)) {
    pkg_err_set(err, err_sz, "path too long: %s", path);
    return 0;
  }
  int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
  if (fd < 0) {
    pkg_err_set(err, err_sz, "cannot create %s: %s", tmp, strerror(errno));
    return 0;
  }
  size_t off = 0;
  int ok = 1;
  while (off < len) {
    ssize_t w = write(fd, data + off, len - off);
    if (w < 0) {
      if (errno == EINTR) {
        continue;
      }
      pkg_err_set(err, err_sz, "cannot write %s: %s", tmp, strerror(errno));
      ok = 0;
      break;
    }
    off += (size_t)w;
  }
  if (ok && fsync(fd) != 0) {
    pkg_err_set(err, err_sz, "cannot fsync %s: %s", tmp, strerror(errno));
    ok = 0;
  }
  if (close(fd) != 0) {
    if (ok) {
      pkg_err_set(err, err_sz, "cannot close %s: %s", tmp, strerror(errno));
    }
    ok = 0;
  }
  if (ok && rename(tmp, path) != 0) {
    pkg_err_set(err, err_sz, "cannot rename %s: %s", tmp, strerror(errno));
    ok = 0;
  }
  if (!ok) {
    (void)unlink(tmp);
  }
  return ok;
}

int pkg_read_file(const char *path, size_t max_bytes, char **out,
                  size_t *out_len, char *err, size_t err_sz) {
  *out = NULL;
  if (out_len != NULL) {
    *out_len = 0;
  }
  int fd = open(path, O_RDONLY);
  if (fd < 0) {
    pkg_err_set(err, err_sz, "%s", strerror(errno));
    return 0;
  }
  struct stat st;
  if (fstat(fd, &st) != 0) {
    pkg_err_set(err, err_sz, "%s", strerror(errno));
    close(fd);
    return 0;
  }
  if (!S_ISREG(st.st_mode)) {
    pkg_err_set(err, err_sz, "not a regular file");
    close(fd);
    return 0;
  }
  if (st.st_size < 0 || (unsigned long long)st.st_size > (unsigned long long)max_bytes) {
    pkg_err_set(err, err_sz, "file exceeds %lu byte limit",
                (unsigned long)max_bytes);
    close(fd);
    return 0;
  }
  size_t cap = (size_t)st.st_size + 1;
  if (cap < 64) {
    cap = 64;
  }
  char *buf = (char *)malloc(cap);
  if (buf == NULL) {
    pkg_err_set(err, err_sz, "out of memory");
    close(fd);
    return 0;
  }
  size_t len = 0;
  for (;;) {
    if (len + 1 >= cap) {
      if (cap > max_bytes) {
        pkg_err_set(err, err_sz, "file exceeds %lu byte limit",
                    (unsigned long)max_bytes);
        free(buf);
        close(fd);
        return 0;
      }
      size_t ncap = cap * 2;
      if (ncap > max_bytes + 1) {
        ncap = max_bytes + 1;
      }
      if (ncap <= cap) {
        ncap = cap + 1;
      }
      char *nb = (char *)realloc(buf, ncap);
      if (nb == NULL) {
        pkg_err_set(err, err_sz, "out of memory");
        free(buf);
        close(fd);
        return 0;
      }
      buf = nb;
      cap = ncap;
    }
    ssize_t r = read(fd, buf + len, cap - 1 - len);
    if (r < 0) {
      if (errno == EINTR) {
        continue;
      }
      pkg_err_set(err, err_sz, "%s", strerror(errno));
      free(buf);
      close(fd);
      return 0;
    }
    if (r == 0) {
      break;
    }
    len += (size_t)r;
    if (len > max_bytes) {
      pkg_err_set(err, err_sz, "file exceeds %lu byte limit",
                  (unsigned long)max_bytes);
      free(buf);
      close(fd);
      return 0;
    }
  }
  close(fd);
  buf[len] = '\0';
  *out = buf;
  if (out_len != NULL) {
    *out_len = len;
  }
  return 1;
}

/* ---- tree hashing and copying ---------------------------------------- */

static int excluded_name(const char *name) {
  return strcmp(name, ".lang") == 0 || strcmp(name, "build") == 0 ||
         strcmp(name, ".git") == 0;
}

void pkg_tree_free(PkgTree *t) {
  if (t == NULL) {
    return;
  }
  for (size_t i = 0; i < t->n_files; i++) {
    free(t->files[i].rel);
    free(t->files[i].abs);
  }
  free(t->files);
  memset(t, 0, sizeof(*t));
}

static int tree_add_file(PkgTree *t, const char *rel, const char *abs,
                         char *err, size_t err_sz) {
  if (t->n_files >= PKG_MAX_FILES) {
    pkg_err_set(err, err_sz, "package tree exceeds %u files", PKG_MAX_FILES);
    return 0;
  }
  if (t->n_files == t->cap) {
    size_t ncap = t->cap == 0 ? 16 : t->cap * 2;
    PkgFile *nf = (PkgFile *)realloc(t->files, ncap * sizeof(PkgFile));
    if (nf == NULL) {
      pkg_err_set(err, err_sz, "out of memory");
      return 0;
    }
    t->files = nf;
    t->cap = ncap;
  }
  PkgFile *f = &t->files[t->n_files];
  memset(f, 0, sizeof(*f));
  f->rel = strdup(rel);
  f->abs = strdup(abs);
  if (f->rel == NULL || f->abs == NULL) {
    free(f->rel);
    free(f->abs);
    pkg_err_set(err, err_sz, "out of memory");
    return 0;
  }
  int fd = open(abs, O_RDONLY);
  if (fd < 0) {
    pkg_err_set(err, err_sz, "cannot read %s: %s", abs, strerror(errno));
    free(f->rel);
    free(f->abs);
    return 0;
  }
  Sha256 ctx;
  sha256_init(&ctx);
  unsigned char buf[16384];
  uint64_t total = 0;
  for (;;) {
    ssize_t r = read(fd, buf, sizeof(buf));
    if (r < 0) {
      if (errno == EINTR) {
        continue;
      }
      pkg_err_set(err, err_sz, "cannot read %s: %s", abs, strerror(errno));
      close(fd);
      free(f->rel);
      free(f->abs);
      return 0;
    }
    if (r == 0) {
      break;
    }
    sha256_update(&ctx, buf, (size_t)r);
    total += (uint64_t)r;
  }
  close(fd);
  sha256_final(&ctx, f->digest);
  static const char kHex[] = "0123456789abcdef";
  for (int i = 0; i < 32; i++) {
    f->hex[i * 2] = kHex[f->digest[i] >> 4];
    f->hex[i * 2 + 1] = kHex[f->digest[i] & 0x0f];
  }
  f->hex[64] = '\0';
  f->size = total;
  t->n_files++;
  return 1;
}

typedef struct {
  const char *root; /* canonical package root */
  int policy;
  size_t depth;
  char *ancestors[64];
} WalkCtx;

static int path_within_root(const char *root, const char *target) {
  size_t rl = strlen(root);
  if (strncmp(root, target, rl) != 0) {
    return 0;
  }
  return target[rl] == '\0' || target[rl] == '/';
}

static int ancestor_push(WalkCtx *ctx, const char *dirpath, const char *rel,
                         char *err, size_t err_sz) {
  if (ctx->depth >= 64) {
    pkg_err_set(err, err_sz, "package tree exceeds depth limit %u",
                (unsigned)64);
    return 0;
  }
  char canon[PATH_MAX];
  if (realpath(dirpath, canon) == NULL) {
    pkg_err_set(err, err_sz, "cannot resolve directory %s: %s", dirpath,
                strerror(errno));
    return 0;
  }
  for (size_t i = 0; i < ctx->depth; i++) {
    if (strcmp(ctx->ancestors[i], canon) == 0) {
      pkg_err_set(err, err_sz, "symlink cycle detected in package tree: %s",
                  rel[0] != '\0' ? rel : ".");
      return 0;
    }
  }
  ctx->ancestors[ctx->depth] = strdup(canon);
  if (ctx->ancestors[ctx->depth] == NULL) {
    pkg_err_set(err, err_sz, "out of memory");
    return 0;
  }
  ctx->depth++;
  return 1;
}

static void ancestor_pop(WalkCtx *ctx) {
  if (ctx->depth > 0) {
    ctx->depth--;
    free(ctx->ancestors[ctx->depth]);
    ctx->ancestors[ctx->depth] = NULL;
  }
}

static int tree_walk(PkgTree *t, WalkCtx *wctx, const char *root,
                     const char *relprefix, char *err, size_t err_sz) {
  char dirpath[PKG_PATH_MAX];
  if (relprefix[0] == '\0') {
    if (strlen(root) >= sizeof(dirpath)) {
      pkg_err_set(err, err_sz, "path too long: %s", root);
      return 0;
    }
    strcpy(dirpath, root);
  } else if (!pkg_path_join(dirpath, sizeof(dirpath), root, relprefix)) {
    pkg_err_set(err, err_sz, "path too long under %s", root);
    return 0;
  }
  if (!ancestor_push(wctx, dirpath, relprefix, err, err_sz)) {
    return 0;
  }
  DIR *d = opendir(dirpath);
  if (d == NULL) {
    pkg_err_set(err, err_sz, "cannot open directory %s: %s", dirpath,
                strerror(errno));
    ancestor_pop(wctx);
    return 0;
  }
  char **names = NULL;
  size_t n = 0;
  size_t cap = 0;
  int ok = 1;
  struct dirent *ent;
  while ((ent = readdir(d)) != NULL) {
    if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) {
      continue;
    }
    if (n == cap) {
      size_t ncap = cap == 0 ? 16 : cap * 2;
      char **nn = (char **)realloc(names, ncap * sizeof(char *));
      if (nn == NULL) {
        ok = 0;
        break;
      }
      names = nn;
      cap = ncap;
    }
    char *dup = strdup(ent->d_name);
    if (dup == NULL) {
      ok = 0;
      break;
    }
    names[n++] = dup;
  }
  closedir(d);
  if (!ok) {
    pkg_err_set(err, err_sz, "out of memory");
    goto done;
  }
  for (size_t i = 1; i < n; i++) {
    char *key = names[i];
    size_t j = i;
    while (j > 0 && strcmp(names[j - 1], key) > 0) {
      names[j] = names[j - 1];
      j--;
    }
    names[j] = key;
  }
  for (size_t i = 0; i < n && ok; i++) {
    const char *nm = names[i];
    if (excluded_name(nm)) {
      continue;
    }
    char rel[PKG_PATH_MAX];
    if (relprefix[0] == '\0') {
      if (strlen(nm) >= sizeof(rel)) {
        pkg_err_set(err, err_sz, "path too long");
        ok = 0;
        break;
      }
      strcpy(rel, nm);
    } else if (!pkg_path_join(rel, sizeof(rel), relprefix, nm)) {
      pkg_err_set(err, err_sz, "path too long");
      ok = 0;
      break;
    }
    char abs[PKG_PATH_MAX];
    if (!pkg_path_join(abs, sizeof(abs), root, rel)) {
      pkg_err_set(err, err_sz, "path too long");
      ok = 0;
      break;
    }
    struct stat lst;
    if (lstat(abs, &lst) != 0) {
      pkg_err_set(err, err_sz, "cannot stat %s: %s", abs, strerror(errno));
      ok = 0;
      break;
    }
    int is_link = S_ISLNK(lst.st_mode) ? 1 : 0;
    char target[PATH_MAX];
    struct stat st;
    if (is_link) {
      if (wctx->policy != LANG_PKG_SYMLINK_FOLLOW) {
        pkg_err_set(err, err_sz,
                    "symlinks are not supported in package trees: %s", rel);
        ok = 0;
        break;
      }
      if (realpath(abs, target) == NULL) {
        pkg_err_set(err, err_sz,
                    "broken symlink or symlink loop in package tree: %s",
                    rel);
        ok = 0;
        break;
      }
      if (!path_within_root(wctx->root, target)) {
        pkg_err_set(err, err_sz,
                    "symlink escapes package tree: %s -> %s", rel, target);
        ok = 0;
        break;
      }
      if (lstat(target, &st) != 0) {
        pkg_err_set(err, err_sz, "cannot stat symlink target %s: %s", rel,
                    strerror(errno));
        ok = 0;
        break;
      }
    } else {
      st = lst;
    }
    if (S_ISDIR(st.st_mode)) {
      if (!tree_walk(t, wctx, root, rel, err, err_sz)) {
        ok = 0;
        break;
      }
    } else if (S_ISREG(st.st_mode)) {
      const char *read_from = is_link ? target : abs;
      if (!tree_add_file(t, rel, read_from, err, err_sz)) {
        ok = 0;
        break;
      }
    } else {
      pkg_err_set(err, err_sz, "unsupported file type in package tree: %s",
                  rel);
      ok = 0;
      break;
    }
  }
done:
  for (size_t i = 0; i < n; i++) {
    free(names[i]);
  }
  free(names);
  ancestor_pop(wctx);
  return ok;
}

int pkg_tree_hash_policy(const char *dir, int symlink_policy, PkgTree *out,
                         char *err, size_t err_sz) {
  memset(out, 0, sizeof(*out));
  if (!pkg_dir_exists(dir)) {
    pkg_err_set(err, err_sz, "not a directory: %s", dir);
    return 0;
  }
  char canon[PATH_MAX];
  if (realpath(dir, canon) == NULL) {
    pkg_err_set(err, err_sz, "cannot resolve package directory %s: %s", dir,
                strerror(errno));
    return 0;
  }
  WalkCtx wctx;
  memset(&wctx, 0, sizeof(wctx));
  wctx.root = canon;
  wctx.policy = symlink_policy;
  if (!tree_walk(out, &wctx, canon, "", err, err_sz)) {
    while (wctx.depth > 0) {
      ancestor_pop(&wctx);
    }
    pkg_tree_free(out);
    return 0;
  }
  while (wctx.depth > 0) {
    ancestor_pop(&wctx);
  }
  for (size_t i = 0; i < out->n_files; i++) {
    for (size_t j = i + 1; j < out->n_files; j++) {
      if (strcmp(out->files[j].rel, out->files[i].rel) < 0) {
        PkgFile tmp = out->files[i];
        out->files[i] = out->files[j];
        out->files[j] = tmp;
      }
    }
  }
  Sha256 ctx;
  sha256_init(&ctx);
  const char *tag = "lang-tree-v1\n";
  sha256_update(&ctx, tag, strlen(tag));
  for (size_t i = 0; i < out->n_files; i++) {
    const char *rel = out->files[i].rel;
    sha256_update(&ctx, rel, strlen(rel));
    sha256_update(&ctx, "\0", 1);
    sha256_update(&ctx, out->files[i].hex, 64);
    sha256_update(&ctx, "\n", 1);
  }
  unsigned char d[32];
  sha256_final(&ctx, d);
  static const char kHex[] = "0123456789abcdef";
  for (int i = 0; i < 32; i++) {
    out->tree_sha[i * 2] = kHex[d[i] >> 4];
    out->tree_sha[i * 2 + 1] = kHex[d[i] & 0x0f];
  }
  out->tree_sha[64] = '\0';
  return 1;
}

int pkg_tree_hash(const char *dir, PkgTree *out, char *err, size_t err_sz) {
  return pkg_tree_hash_policy(dir, LANG_PKG_SYMLINK_REJECT, out, err, err_sz);
}

static int copy_walk(WalkCtx *wctx, const char *src, const char *dst,
                     char *err, size_t err_sz) {
  if (!ancestor_push(wctx, src, src, err, err_sz)) {
    return 0;
  }
  if (!pkg_mkdir_p(dst)) {
    pkg_err_set(err, err_sz, "cannot create directory %s: %s", dst,
                strerror(errno));
    ancestor_pop(wctx);
    return 0;
  }
  DIR *d = opendir(src);
  if (d == NULL) {
    pkg_err_set(err, err_sz, "cannot open directory %s: %s", src,
                strerror(errno));
    ancestor_pop(wctx);
    return 0;
  }
  char **names = NULL;
  size_t n = 0;
  size_t cap = 0;
  int ok = 1;
  struct dirent *ent;
  while ((ent = readdir(d)) != NULL) {
    if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) {
      continue;
    }
    if (n == cap) {
      size_t ncap = cap == 0 ? 16 : cap * 2;
      char **nn = (char **)realloc(names, ncap * sizeof(char *));
      if (nn == NULL) {
        ok = 0;
        break;
      }
      names = nn;
      cap = ncap;
    }
    char *dup = strdup(ent->d_name);
    if (dup == NULL) {
      ok = 0;
      break;
    }
    names[n++] = dup;
  }
  closedir(d);
  if (!ok) {
    pkg_err_set(err, err_sz, "out of memory");
    goto done;
  }
  for (size_t i = 1; i < n; i++) {
    char *key = names[i];
    size_t j = i;
    while (j > 0 && strcmp(names[j - 1], key) > 0) {
      names[j] = names[j - 1];
      j--;
    }
    names[j] = key;
  }
  for (size_t i = 0; i < n && ok; i++) {
    const char *nm = names[i];
    if (excluded_name(nm)) {
      continue;
    }
    char sp[PKG_PATH_MAX];
    char dp[PKG_PATH_MAX];
    if (!pkg_path_join(sp, sizeof(sp), src, nm) ||
        !pkg_path_join(dp, sizeof(dp), dst, nm)) {
      pkg_err_set(err, err_sz, "path too long");
      ok = 0;
      break;
    }
    struct stat lst;
    if (lstat(sp, &lst) != 0) {
      pkg_err_set(err, err_sz, "cannot stat %s: %s", sp, strerror(errno));
      ok = 0;
      break;
    }
    int is_link = S_ISLNK(lst.st_mode) ? 1 : 0;
    char target[PATH_MAX];
    struct stat st;
    if (is_link) {
      if (wctx->policy != LANG_PKG_SYMLINK_FOLLOW) {
        pkg_err_set(err, err_sz,
                    "symlinks are not supported in package trees: %s", sp);
        ok = 0;
        break;
      }
      if (realpath(sp, target) == NULL) {
        pkg_err_set(err, err_sz,
                    "broken symlink or symlink loop in package tree: %s",
                    sp);
        ok = 0;
        break;
      }
      if (!path_within_root(wctx->root, target)) {
        pkg_err_set(err, err_sz,
                    "symlink escapes package tree: %s -> %s", sp, target);
        ok = 0;
        break;
      }
      if (lstat(target, &st) != 0) {
        pkg_err_set(err, err_sz, "cannot stat symlink target %s: %s", sp,
                    strerror(errno));
        ok = 0;
        break;
      }
    } else {
      st = lst;
    }
    if (S_ISDIR(st.st_mode)) {
      if (!copy_walk(wctx, is_link ? target : sp, dp, err, err_sz)) {
        ok = 0;
        break;
      }
    } else if (S_ISREG(st.st_mode)) {
      if (!pkg_copy_file(is_link ? target : sp, dp)) {
        pkg_err_set(err, err_sz, "cannot copy %s to %s: %s", sp, dp,
                    strerror(errno));
        ok = 0;
        break;
      }
    } else {
      pkg_err_set(err, err_sz, "unsupported file type in package tree: %s",
                  sp);
      ok = 0;
      break;
    }
  }
done:
  for (size_t i = 0; i < n; i++) {
    free(names[i]);
  }
  free(names);
  ancestor_pop(wctx);
  return ok;
}

int pkg_copy_tree_policy(const char *src, const char *dst, int symlink_policy,
                         char *err, size_t err_sz) {
  if (!pkg_rm_rf(dst)) {
    pkg_err_set(err, err_sz, "cannot remove old tree %s: %s", dst,
                strerror(errno));
    return 0;
  }
  char canon[PATH_MAX];
  if (realpath(src, canon) == NULL) {
    pkg_err_set(err, err_sz, "cannot resolve package directory %s: %s", src,
                strerror(errno));
    return 0;
  }
  WalkCtx wctx;
  memset(&wctx, 0, sizeof(wctx));
  wctx.root = canon;
  wctx.policy = symlink_policy;
  int ok = copy_walk(&wctx, canon, dst, err, err_sz);
  while (wctx.depth > 0) {
    ancestor_pop(&wctx);
  }
  return ok;
}

int pkg_copy_tree(const char *src, const char *dst, char *err,
                  size_t err_sz) {
  return pkg_copy_tree_policy(src, dst, LANG_PKG_SYMLINK_REJECT, err, err_sz);
}

/* ---- JSON ------------------------------------------------------------- */

void pkg_json_string(FILE *out, const char *s) {
  fputc('"', out);
  if (s != NULL) {
    for (const unsigned char *p = (const unsigned char *)s; *p != '\0'; p++) {
      unsigned char c = *p;
      switch (c) {
      case '"': fputs("\\\"", out); break;
      case '\\': fputs("\\\\", out); break;
      case '\b': fputs("\\b", out); break;
      case '\f': fputs("\\f", out); break;
      case '\n': fputs("\\n", out); break;
      case '\r': fputs("\\r", out); break;
      case '\t': fputs("\\t", out); break;
      default:
        if (c < 0x20u) {
          fprintf(out, "\\u%04x", (unsigned)c);
        } else {
          fputc((int)c, out);
        }
      }
    }
  }
  fputc('"', out);
}
