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
#define PKG_HTTP_MAX_INDEX_BYTES PKG_MAX_LOCK_BYTES
#define PKG_HTTP_MAX_SIG_BYTES 4096u
#define PKG_HTTP_MAX_PACKAGE_BYTES (64u * 1024u * 1024u)

/* Error buffer helper. */
void pkg_err_set(char *err, size_t err_sz, const char *fmt, ...);

/* Manifest dependency name validation ([a-z][a-z0-9_-]*). */
int pkg_dep_name_valid(const char *s);

/* SemVer validation and comparison (manifest.c). */
int pkg_semver_valid(const char *s);
int pkg_semver_cmp(const char *a, const char *b);
/* Returns 1 if version satisfies constraint, 0 if not, -1 on invalid
 * constraint syntax. */
int pkg_semver_satisfies(const char *version, const char *constraint);
int pkg_compiler_compatible(const char *constraint, const char *compiler);

/* Ed25519 verification via OpenSSL libcrypto (crypto.c). Both keys and
 * signatures are lowercase/uppercase hex strings (32-byte public key, 64-byte
 * signature). Returns 1 verified, 0 invalid or unsupported (err set). */
int pkg_ed25519_verify_hex(const char *pub_hex, const unsigned char *msg,
                           size_t msg_len, const char *sig_hex, char *err,
                           size_t err_sz);
/* Sign msg with the Ed25519 private key stored as PEM at `key_path`; writes
 * 128 lowercase hex characters into sig_hex (must hold 129 bytes). */
int pkg_ed25519_sign_hex(const char *key_path, const unsigned char *msg,
                         size_t msg_len, char *sig_hex, size_t sig_sz,
                         char *err, size_t err_sz);
int pkg_hex_decode_exact(const char *hex, unsigned char *out, size_t want,
                         size_t *out_len);

/* Registry configuration and index helpers (registry.c). */
typedef struct {
  char *name;
  char *url;
  char *public_key; /* optional 64-hex Ed25519 public key */
  char *base_path;  /* resolved local registry directory, NULL if remote */
  int remote;
} PkgRegistryConfig;

int pkg_registry_config_load(const char *root_dir, PkgRegistryConfig **out,
                             size_t *out_n, char *err, size_t err_sz);
void pkg_registry_config_free(PkgRegistryConfig *regs, size_t n);
const PkgRegistryConfig *pkg_registry_config_find(const PkgRegistryConfig *regs,
                                                  size_t n, const char *name);
int pkg_registry_select_version(
    const PkgRegistryConfig *reg, const char *package,
    const char *constraint, const char *locked_version, int allow_network,
    int symlink_policy, char *version_out, size_t version_sz,
    char *tree_out, char *store_path_out, size_t store_path_sz, int *owned_out,
    char *err, size_t err_sz);

/* HTTP registry transport (http.c). Only numeric-IPv4 http:// URLs are
 * supported; https://, IPv6, and DNS hostnames fail loudly before any socket.
 * Response bodies are bounded by max_bytes; redirects are limited to the same
 * http origin. Accept_not_found returns 1 with out=NULL/status=404 for HTTP
 * 404. */
int pkg_http_validate_url(const char *url, char *err, size_t err_sz);
int pkg_http_get(const char *url, size_t max_bytes, int accept_not_found,
                 char **out, size_t *out_len, int *out_status, char *err,
                 size_t err_sz);
int pkg_url_join(const char *base, const char *rel, char *out, size_t out_sz,
                 char *err, size_t err_sz);

/* Deterministic tar/tar.gz archive writing and bounded safe extraction
 * (archive.c). Rejects traversal, links, special files, duplicate or oversized
 * entries. */
int pkg_tar_write_tree(const char *dir, int symlink_policy, int gzip,
                       unsigned char **out, size_t *out_len, char *err,
                       size_t err_sz);
int pkg_archive_extract(unsigned char *data, size_t len,
                        const char *dest, char *err, size_t err_sz);

/* Path / filesystem helpers (tree.c). */
int pkg_normalize_rel(const char *in, char *out, size_t out_sz,
                      int forbid_escape);
int pkg_normalize_member_pattern(const char *in, char *out, size_t out_sz);
int pkg_symlink_policy_parse(const char *s, int *out);
const char *pkg_symlink_policy_name(int policy);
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
int pkg_tree_hash_policy(const char *dir, int symlink_policy, PkgTree *out,
                         char *err, size_t err_sz);
void pkg_tree_free(PkgTree *t);
int pkg_copy_tree(const char *src, const char *dst, char *err, size_t err_sz);
int pkg_copy_tree_policy(const char *src, const char *dst, int symlink_policy,
                         char *err, size_t err_sz);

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
  char *rel_path; /* normalized relative path for path deps; NULL for git */
  int source_kind; /* LangPkgDepSource */
  char *git_url;
  char *git_ref_kind; /* normalized "rev"/"tag"/"branch" or NULL (head) */
  char *git_ref;
  char *git_commit; /* 40 lowercase hex for git deps */
  char *git_subpath; /* normalized package subpath within git checkout */
  char *temp_root; /* temp checkout root owned when abs_path is a subpath */
  char *registry_name; /* registry name for registry deps */
  char tree_sha[65];
  int is_root;
  int workspace_member; /* lock/tree member of a workspace graph */
  int owns_temp; /* abs_path is a temporary checkout owned by the graph */
  int visiting;
  int visited;
} PkgNode;

typedef struct {
  char *root_dir;  /* canonical absolute root (workspace root when applicable) */
  char *root_input; /* caller's dir (for display/diagnostics) */
  PkgNode *nodes;
  size_t n_nodes;
  size_t cap;
  PkgNode *root; /* root package node, or NULL for a virtual workspace */
  int is_workspace;
  int symlink_policy; /* effective policy for all tree hashes/copies */
} PkgGraph;

typedef struct {
  int refresh_git;   /* ignore lock pins and re-resolve git refs */
  int allow_network; /* explicit fetch/update may contact remote URLs */
  int offline;       /* never access git repositories or network */
  int symlink_policy; /* -1 manifest/default, or explicit policy mode */
} PkgResolveOpts;

int pkg_graph_resolve_ex(const char *dir, const PkgResolveOpts *opts,
                         PkgGraph *g, char *err, size_t err_sz);
int pkg_find_workspace_root(const char *dir, char *out_root,
                            size_t out_root_sz, int *out_is_workspace,
                            char *err, size_t err_sz);
int pkg_graph_resolve(const char *dir, PkgGraph *g, char *err, size_t err_sz);
void pkg_graph_free(PkgGraph *g);
PkgNode *pkg_graph_find(const PkgGraph *g, const char *name);

/* Locked git commit lookup (name/source match; returns 1 and fills commit,
 * tree_sha when a matching git entry exists in <dir>/lang.lock). */
int pkg_lock_lookup_git(const char *root_dir, const char *name,
                        const char *git_url, const char *ref_kind,
                        const char *ref, const char *subpath,
                        char *commit_out, char *tree_out, char *err,
                        size_t err_sz);
/* Locked registry lookup: finds [package.<name>] with source = "registry" and
 * matching registry name; returns 1 and fills version/tree when present. */
int pkg_lock_lookup_registry(const char *root_dir, const char *name,
                             const char *registry, char *version_out,
                             size_t version_sz, char *tree_out, char *err,
                             size_t err_sz);

/* Git source helpers (git.c). `git` is a URL/file:// URL or local path;
 * base_dir resolves relative local paths. No shell is involved and network
 * access is refused unless allow_network is set. */
int pkg_git_is_local(const char *git, const char *base_dir, char *path_out,
                     size_t path_out_sz);
int pkg_git_resolve_commit(const char *git, const char *base_dir,
                           const char *ref_kind, const char *ref,
                           int allow_network, char commit_out[41], char *err,
                           size_t err_sz);
int pkg_git_checkout(const char *git, const char *base_dir,
                     const char *commit, int allow_network, char *tmp_out,
                     size_t tmp_out_sz, char *err, size_t err_sz);
void pkg_git_norm_ref(const char *ref_kind, const char *ref, char *out,
                      size_t out_sz);

/* Internal option-bearing command entry points used by the CLI adapters. */
int lang_pkg_tree_opts(const char *dir, int json, const LangPkgOptions *opts);
int lang_pkg_lock_opts(const char *dir, int write, const LangPkgOptions *opts);
int lang_pkg_vendor_opts(const char *dir, const char *out_dir,
                         const LangPkgOptions *opts);
int lang_pkg_fetch_opts(const char *dir, int offline, int locked, int json,
                        const LangPkgOptions *opts);
typedef struct {
  const char *path;
  const char *git;
  const char *ref_kind;
  const char *ref;
  const char *subpath;
  const char *version;
  const char *registry;
} LangPkgAddSpec;
int lang_pkg_add_spec(const char *dir, const char *name,
                      const LangPkgAddSpec *spec, int json,
                      const LangPkgOptions *opts);
int lang_pkg_add_registry_opts(const char *dir, const char *name,
                               const char *version, const char *registry,
                               int json, const LangPkgOptions *opts);
int lang_pkg_publish_opts(const char *dir, const char *registry,
                          const char *key_path, int json,
                          const LangPkgOptions *opts);
int lang_pkg_remove_opts(const char *dir, const char *name, int json,
                         const LangPkgOptions *opts);
int lang_pkg_update_opts(const char *dir, int json,
                         const LangPkgOptions *opts);

/* Build canonical lock text from graph (all non-root nodes sorted by name). */
int pkg_lock_text(const PkgGraph *g, char **out, size_t *out_len, char *err,
                  size_t err_sz);
int pkg_graph_lock_write_opts(const char *dir, int refresh_git,
                              int allow_network, int quiet, int json,
                              int symlink_policy, char *err, size_t err_sz);
int pkg_graph_lock_write(const char *dir, int refresh_git, int allow_network,
                         int quiet, int json, char *err, size_t err_sz);
int pkg_lock_check_file(const char *dir, const PkgGraph *g, int require_present,
                        char *status, size_t status_sz, char *err,
                        size_t err_sz);

/* JSON output helper. */
void pkg_json_string(FILE *out, const char *s);

#endif /* LANG_PKG_INTERNAL_H */
