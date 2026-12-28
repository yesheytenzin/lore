/* Package manager for the Lang scaffold: manifest, lockfile, vendor, fetch,
 * and audit.
 *
 * Scope (wave 1): path dependencies only. Registry and git sources, network
 * access, and package add/remove/update are intentionally deferred; manifests
 * requesting them fail with a clear "unsupported dependency source" error.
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
 * The root package is not listed as a package entry; every path dependency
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

typedef struct {
  char *name;
  char *path; /* normalized relative path as written in the manifest */
} LangPkgDep;

typedef struct {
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
 * Network/git fetching is deferred: missing path dependencies always fail.
 * JSON output has `schema_version: 1`. Returns 0/1. */
int lang_pkg_fetch(const char *dir, int offline, int locked, int json);

/* `lang pkg audit <dir> [--json]`: report manifest keys and dependency
 * summary. Manifest schema violations (including forbidden build/scripts/
 * hooks keys, reported as E0345 with exit 1) fail. JSON has
 * `schema_version: 1`. */
int lang_pkg_audit(const char *dir, int json);

/* CLI helper usable by src/main.c (optional integration):
 *   lang_pkg_cli(argc, argv) where argv[0] is the subcommand ("tree", "lock",
 *   "vendor", "fetch", "audit") followed by `<dir>` and flags. Parses
 *   --json, --check, --offline, --locked, --out DIR. Returns 0/1/2. */
int lang_pkg_cli(int argc, char **argv);

#ifdef __cplusplus
}
#endif

#endif /* LANG_PKG_H */
