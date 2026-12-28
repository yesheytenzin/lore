#ifndef LANG_PKG_INTERNAL_H
#define LANG_PKG_INTERNAL_H

#include "pkg/pkg.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#define PKG_PATH_MAX 4096
#define PKG_ERR_MAX 512
#define PKG_MAX_MANIFEST_BYTES (1024u * 1024u)
#define PKG_MAX_LOCK_BYTES (4u * 1024u * 1024u)
#define PKG_MAX_FILES 100000u
#define PKG_MAX_DEPTH 256u
#define PKG_MAX_DEPS 4096u

/* Error buffer helper. */
void pkg_err_set(char *err, size_t err_sz, const char *fmt, ...);

/* SemVer validation and comparison (tree.c or manifest.c). */
int pkg_semver_valid(const char *s);
int pkg_semver_cmp(const char *a, const char *b);
int pkg_compiler_compatible(const char *constraint, const char *compiler);

/* Path / filesystem helpers (tree.c). */
int pkg_normalize_rel(const char *in, char *out, size_t out_sz,
                      int forbid_escape);
int pkg_path_join(char *out, size_t out_sz, const char *a, const char *b);
int pkg_dir_exists(const char *path);
int pkg_file_exists(const char *path);
int pkg_mkdir_p(const char *path);
int pkg_rm_rf(const char *path);
int pkg_copy_file(const char *src, const char *dst);
int pkg_write_file_atomic(const char *path, const char *data, size_t len,
                          char *err, size_t err_sz);
int pkg_read_file(const char *path, size_t max_bytes, char **out,
                  size_t *out_len, char *err, size_t err_sz);

/* File entry list for a package tree. */
typedef struct {
  char *rel;
  char *abs;
  unsigned char digest[32];
  char hex[65];
  uint64_t size;
} PkgFile;

typedef struct {
  PkgFile *files;
  size_t n_files;
  size_t cap;
  char tree_sha[65];
} PkgTree;

int pkg_tree_hash(const char *dir, PkgTree *out, char *err, size_t err_sz);
void pkg_tree_free(PkgTree *t);
int pkg_copy_tree(const char *src, const char *dst, char *err, size_t err_sz);

/* Resolved graph. */
typedef struct {
  char *name;
  char *version;
  char *entry;
  char *compiler;
  char **features;
  size_t n_features;
  char **dep_names; /* sorted */
  size_t n_deps;
  char *abs_path;
  char *rel_path;
  char tree_sha[65];
  int is_root;
  int visiting;
  int visited;
} PkgNode;

typedef struct {
  char *root_dir;  /* canonical absolute root */
  char *root_input; /* caller's dir (for display/diagnostics) */
  PkgNode *nodes;
  size_t n_nodes;
  size_t cap;
  PkgNode *root;
} PkgGraph;

int pkg_graph_resolve(const char *dir, PkgGraph *g, char *err, size_t err_sz);
void pkg_graph_free(PkgGraph *g);
PkgNode *pkg_graph_find(const PkgGraph *g, const char *name);

/* Build canonical lock text from graph (all non-root nodes sorted by name). */
int pkg_lock_text(const PkgGraph *g, char **out, size_t *out_len, char *err,
                  size_t err_sz);
int pkg_lock_check_file(const char *dir, const PkgGraph *g, int require_present,
                        char *status, size_t status_sz, char *err,
                        size_t err_sz);

/* JSON output helper. */
void pkg_json_string(FILE *out, const char *s);

#endif /* LANG_PKG_INTERNAL_H */
