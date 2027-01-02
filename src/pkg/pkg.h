/* Package manager for the Lang scaffold: manifest, lockfile, vendor, fetch,
 * and audit.
 *
 * Scope: path, git, and local/file registry dependencies with SemVer
 * resolution and content hashes, optional Ed25519 registry metadata
 * verification (OpenSSL libcrypto), deterministic lockfile pinning, offline
 * fetch/vendor, and add/remove/update manifest commands. Git sources support
 * local `file://` URLs and local repository paths offline; remote URLs are only
 * contacted by explicit fetch/update/add commands and require network opt-in.
 * Remote registry fetch supports opt-in numeric-IPv4 `http://a.b.c.d` URLs
 * with bounded POSIX-socket transport (no DNS/IPv6), strict HTTP parsing,
 * timeouts, same-origin redirect restrictions, tar.gz package archives,
 * lock/signature/hash verification, and atomic cache staging/swap; `https://`
 * fails loudly (no TLS backend) and remote publish is refused.
 *
 * Manifest (`lang.toml`) accepted subset (strict schema, unknown keys are
 * errors):
 *
 *   schema_version = 1              # optional here; must be 1 if present
 *   name = "example"                # [a-z][a-z0-9_-]* (required)
 *   version = "0.1.0"               # SemVer 2.0.0 (required)
 *   entry = "src/mod_00.lore"       # optional, relative, default shown
 *   compiler = ">=0.0.0"            # optional loose constraint checked
 *                                   # against 0.0.1-scaffold (see below)
 *   features = ["a", "b"]           # optional list of feature names
 *
 *   [dependencies]
 *   util = { path = "../util" }     # relative path only
 *   lib = { git = "file:///repo", branch = "main" }  # rev/tag/branch optional
 *
 * `schema_version`, `name`, `version`, `entry`, `compiler`, `features` may
 * also be placed in a `[package]` table (spec/packages.md layout); the flat
 * top-level form used by benchmarks/scale/gen.py is accepted too. The two
 * forms must not be mixed for the same field.
 *
 * Forbidden keys/tables `build`, `scripts`, `hooks` (and `script`, `pre_build`,
 * `post_build`, `prebuild`, `postbuild`) are rejected with an error string
 * beginning `E0345:` and a non-zero return. `E0345` is registered as
 * `forbidden_package_key` in spec/diagnostics.md; because manifest failures
 * are package-tool diagnostics (no `.lore` span), its test coverage lives in
 * tests/unit/test_pkg.c (which carries the registry directive), not in a
 * `tests/conformance/` source fixture.
 *
 * Compiler constraint checking is deliberately loose: supported operators
 * are `=`, `^`, `~`, `>`, `>=`, `<`, `<=` (comma/space separated) and bare
 * versions, compared by major.minor.patch against the scaffold version
 * 0.0.1 (prerelease `-scaffold` ignored except for exact strings). Unsupported
 * syntax is a manifest error. This is documented as a scaffold limitation
 * until spec/version.md constraint semantics are frozen.
 *
 * Lockfile (`lang.lock`) format is canonical TOML-ish text, LF endings,
 * packages sorted by name:
 *
 *   lock_version = 1
 *   schema_version = 1
 *
 *   [package.<name>]
 *   version = "0.1.0"
 *   source = "path"
 *   path = "../util"          # normalized path relative to root package
 *   tree_sha256 = "<64 hex>"
 *   dependencies = ["a", "b"]
 *
 * Git entries use `source = "git"`, `git = "<url>"`, `ref = "branch:main"`
 * (or `tag:...`/`rev:...`/`head`), and `commit = "<40-hex>"` instead of
 * `path = ...`; the locked commit is authoritative for locked builds.
 *
 * The root package is not listed as a package entry; every path/git dependency
 * reachable from it is. `tree_sha256` is SHA-256 over the canonical stream
 *   "lang-tree-v1\n" then, for each regular file sorted by relative path,
 *   relpath || "\0" || sha256_hex(file bytes) || "\n"
 * excluding `.lang`, `build`, and `.git` directories. Symlinks and special
 * files inside package trees are rejected.
 */
#ifndef LANG_PKG_H
#define LANG_PKG_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Return codes shared by command helpers: 0 success, 1 failure, 2 usage. */
#define LANG_PKG_OK 0
#define LANG_PKG_FAIL 1
#define LANG_PKG_USAGE 2

typedef enum {
  LANG_PKG_DEP_PATH = 0,
  LANG_PKG_DEP_GIT = 1,
  LANG_PKG_DEP_REGISTRY = 2
} LangPkgDepSource;

/* Symlink policy for package trees. `reject` is the fail-closed default:
 * any symlink encountered in a package/workspace tree is an error. `follow`
 * follows symlinks whose canonical target remains inside the package/workspace
 * tree, rejecting escapes, dangling links, loops, and special files. */
#define LANG_PKG_SYMLINK_DEFAULT (-1)
#define LANG_PKG_SYMLINK_REJECT 0
#define LANG_PKG_SYMLINK_FOLLOW 1

typedef struct {
  /* -1 (LANG_PKG_SYMLINK_DEFAULT) uses the root/workspace manifest value
   * (defaulting to reject); 0/1 explicitly overrides it. */
  int symlink_policy;
} LangPkgOptions;

typedef struct {
  char *name;
  char *path; /* normalized relative path for path dependencies */
  int source; /* LangPkgDepSource */
  char *git;      /* git URL or local repository path for git dependencies */
  char *git_ref_kind; /* NULL for default HEAD, or "rev"/"tag"/"branch" */
  char *git_ref;      /* requested ref value for git dependencies */
  char *subpath;      /* optional package subpath within git repository */
  char *version_req;  /* SemVer requirement for registry dependencies */
  char *registry;     /* registry name; defaults to "default" */
  int workspace;      /* `{ workspace = true }` resolves a workspace member */
} LangPkgDep;

typedef struct {
  int has_package; /* name/version/entry package fields present */
  int is_workspace;
  char *name;
  char *version;
  char *entry;
  char *compiler; /* NULL when absent */
  char **features;
  size_t n_features;
  LangPkgDep *deps;
  size_t n_deps;
  char **keys; /* section-qualified manifest keys present, for audit */
  size_t n_keys;
  char **workspace_members;
  size_t n_workspace_members;
  char **workspace_exclude;
  size_t n_workspace_exclude;
  int symlink_policy; /* LANG_PKG_SYMLINK_REJECT/FOLLOW */
  int symlink_policy_set;
} LangManifest;

/* Load and validate `<dir>/lang.toml`. On success fills `out` (caller must
 * release with lang_manifest_free) and returns 0. On error returns non-zero
 * and writes a human-readable diagnostic into `err` when non-NULL
 * (`err_sz` bytes). Error strings for forbidden keys begin with `E0345:`.
 * `dir` may be the package root or the manifest file path? Only directory. */
int lang_manifest_load(const char *dir, LangManifest *out, char *err,
                       size_t err_sz);
void lang_manifest_free(LangManifest *m);

/* `lang pkg tree <dir> [--json]`: list the resolved dependency graph and
 * whether lang.lock is current/missing/stale. Deterministic; JSON output has
 * `schema_version: 1`. Returns 0 on success, 1 on resolution/IO error. */
int lang_pkg_tree(const char *dir, int json);

/* `lang pkg lock <dir>` when write != 0: resolve and atomically write a
 * deterministic lang.lock. When write == 0 (check mode): verify the existing
 * lang.lock matches resolution without writing; returns 1 and prints a stale/
 * missing/version error on mismatch. */
int lang_pkg_lock(const char *dir, int write);

/* `lang pkg vendor <dir> --out <out_dir>`: materialize every path dependency
 * under `<out_dir>/vendor/<name>` plus `<out_dir>/vendor/lang-vendor.toml`
 * with hashes, verified against the resolved tree hashes. Deterministic and
 * byte-identical for the same inputs. Returns 0/1. */
int lang_pkg_vendor(const char *dir, const char *out_dir);

/* Verify a vendor tree produced by lang_pkg_vendor: reads
 * `<out_dir>/vendor/lang-vendor.toml` and checks each vendored package's
 * tree hash (detects modified, missing, or extra files). Returns 0 if intact,
 * 1 on mismatch/corruption/IO error (diagnostic on stderr). */
int lang_pkg_vendor_verify(const char *out_dir);
/* Same, writing any diagnostic into err (when non-NULL). */
int lang_pkg_vendor_verify_err(const char *out_dir, char *err, size_t err_sz);

/* `lang pkg fetch <dir> [--offline] [--locked] [--json]`.
 * Resolves the graph, verifies hashes and the lockfile when present (or
 * requires a current lockfile with `locked`). Online (offline == 0)
 * materializes verified snapshots under `<dir>/.lang/pkg/`; offline performs
 * no writes and fails with a "needs fetch" error if a dependency is missing.
 * Git dependencies support local `file://` URLs and local repository paths
 * deterministically; remote URLs are only contacted by explicit fetch/update
 * commands and pinned commits are always verified. JSON output has
 * `schema_version: 1`. Returns 0/1. */
int lang_pkg_fetch(const char *dir, int offline, int locked, int json);

/* `lang pkg add <dir> <name> --path REL | --git URL [--rev|--tag|--branch REF]
 * [--subpath REL]`. Updates `lang.toml` deterministically, resolves the
 * dependency graph, and rewrites `lang.lock`. On failure the original
 * manifest is restored. With json != 0 prints a schema_version 1 receipt.
 * Returns 0/1. */
int lang_pkg_add(const char *dir, const char *name, const char *path,
                 const char *git, const char *ref_kind, const char *ref,
                 int json);
/* `lang pkg add <dir> <name>@<version> [--registry NAME]` /
 * `lang pkg add <dir> <name> --version <req> [--registry NAME]`: add a
 * registry dependency with a SemVer requirement and rewrite the lock. */
int lang_pkg_add_registry(const char *dir, const char *name,
                          const char *version_req, const char *registry,
                          int json);
/* `lang pkg publish <dir> [--registry NAME] [--key PEM] [--json]`: publish a
 * package into a local/file:// registry at packages/<name>/<version>,
 * updating index.toml deterministically and optionally signing it with an
 * Ed25519 PEM key written to index.toml.sig. Remote registries are refused. */
int lang_pkg_publish(const char *dir, const char *registry,
                     const char *key_path, int json);

/* `lang pkg remove <dir> <name> [--json]`: removes a dependency from
 * `lang.toml`, resolves the remaining graph, and rewrites `lang.lock`. */
int lang_pkg_remove(const char *dir, const char *name, int json);

/* `lang pkg update <dir> [--json]`: re-resolves moving git refs and rewrites
 * `lang.lock` deterministically. */
int lang_pkg_update(const char *dir, int json);

/* `lang pkg audit <dir> [--json]`: report manifest keys and dependency
 * summary. Manifest schema violations (including forbidden build/scripts/
 * hooks keys, reported as E0345 with exit 1) fail. JSON has
 * `schema_version: 1`. */
int lang_pkg_audit(const char *dir, int json);

/* Preflight offline dependency availability for non-mutating commands
 * (build/check/test/run): locate the enclosing package/workspace manifest and
 * fail loudly if any git or registry dependency is absent from .lang/pkg or
 * vendor. Never accesses the network. Returns 1 when okay (or no package
 * context), 0 with err set when a dependency needs fetch. */
int lang_pkg_preflight_path(const char *input_path, char *err, size_t err_sz);

/* Workspace member discovery for callers such as the compiler driver.
 * When `dir` is a workspace root or a member of an enclosing workspace,
 * returns the canonical workspace root, whether `dir` is a workspace root
 * (`out_is_workspace_root` if non-NULL), and the discovered member packages
 * (including the root package as "." when the workspace root has a [package]
 * table). For an ordinary non-workspace package `*out_members` is NULL and
 * `*out_n_members` is 0. Release with lang_pkg_workspace_info_free(). */
typedef struct {
  char *name;
  char *rel_path;
  char *abs_path;
} LangPkgMember;

int lang_pkg_workspace_info(const char *dir, char **out_root,
                            int *out_is_workspace_root,
                            LangPkgMember **out_members, size_t *out_n_members,
                            char *err, size_t err_sz);
void lang_pkg_workspace_info_free(char *root, LangPkgMember *members,
                                  size_t n_members);

/* CLI helper usable by src/main.c (optional integration):
 *   lang_pkg_cli(argc, argv) where argv[0] is the subcommand ("tree", "lock",
 *   "vendor", "fetch", "audit", "add", "remove", "update", "publish")
 *   followed by
 *   `<dir>` and flags. Returns 0/1/2. */
int lang_pkg_cli(int argc, char **argv);

#ifdef __cplusplus
}
#endif

#endif /* LANG_PKG_H */
