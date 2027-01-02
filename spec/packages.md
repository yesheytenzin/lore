# 15 — Packages, Manifest, Lockfile, and Offline Builds

Normative keywords follow RFC 2119. Packages are optional for single-file
programs; multi-file projects use a manifest and lockfile. There are NO
build scripts, compiler plugins, or arbitrary pre/post hooks inside packages
(`plan/03-language.md` §1, §6; `plan/03-language.md` §7 deferred list).

## §15.1 Manifest (`lang.toml`)

Implementation status: path and git dependencies (including pinned git
`subpath` package roots; submodules rejected), local/file registry resolution
with SemVer constraints, content hashes, relative/percent-encoded registry
paths and nested package subpaths, optional Ed25519 registry metadata
verification and local publishing (`pkg publish` with PEM signing key, OpenSSL
libcrypto), the strict manifest subset (`schema_version = 1`,
name/version/entry/compiler/features, dependencies, `[workspace]`,
`symlink_policy`), shorthand path dependencies, `{ workspace = true }` member
dependencies, forbidden-key `E0345` audit, deterministic `lang.lock`, `pkg
tree`, `pkg audit`, `pkg fetch --locked/--offline`, `pkg vendor --out DIR`,
`pkg add/remove/update` (including registry `name@version`/`--version` adds
with manifest rollback), workspace member discovery/single root lockfile, and
configurable fail-closed symlink policy are implemented and tested
(`tests/unit/test_pkg.c`, `tests/pkg/unit/test_pkg_workspace.c`,
`tests/pkg/test_pkg_cli.py`, `tests/pkg/test_pkg_registry_cli.py`,
`tests/pkg/cli/test_pkg_workspace_cli.py`, `tests/pkg/fixtures/`). Opt-in
numeric-IPv4 HTTP registry fetch, strict parsing, lock/hash/signature checks,
and atomic cache replacement/recovery are implemented. Remote publisher
authentication/tokens, multi-version registry coexistence (explicit fail-loud
limitation), and git submodule sources remain tracked under checklist #102; no
build/check/run/test/verify command uses the network (remote git and HTTP
registries are only contacted by explicit fetch/update/add commands, and HTTPS
registries, DNS hostnames, and IPv6 hosts fail closed).

- A package root contains `lang.toml`, a TOML document parsed by a bounded
  total parser with clear diagnostics for malformed TOML/schema errors;
  forbidden `build`/`scripts`/`hooks` keys or tables report registered code
  `E0345` (`forbidden_package_key` in `diagnostics.md`). Unknown keys are
  errors (strict schema) to catch typos; forward-compatible `[future]` tables
  are not silently ignored unless a schema version rule allows.
- Minimum schema (fields frozen with the package feature):
  ```toml
  schema_version = 1
  [package]
  name = "example"          # [a-z][a-z0-9_-]*, globally unique in registry
  version = "0.1.0"         # SemVer 2.0.0
  edition = "2026"          # language/compatibility edition
  [dependencies]
  util = { path = "../util" }             # or shorthand: util = "../util"
  gitlib = { git = "file:///srv/gitlib", branch = "main" } # rev|tag|branch
  nested = { git = "file:///srv/repo", branch = "main", subpath = "packages/util" }
  sibling = { workspace = true }          # workspace member by package name
  http = { version = "^1.2", registry = "default" }
  [workspace]                             # optional; virtual roots have no [package]
  members = ["apps/*", "libs/*"]          # sorted deterministic discovery
  exclude = ["apps/experimental"]
  symlink_policy = "reject"               # reject (default) | follow
  ```
  Implemented dependency forms are normalized relative `path` dependencies
  (both inline-table and string shorthand), `git`/`url` dependencies with
  optional single `rev`, `tag`, or `branch` and optional relative `subpath`
  selecting a package root inside the checkout, `{ workspace = true }` member
  dependencies, and registry dependencies (`version` SemVer requirement,
  optional `registry` name defaulting to `"default"`). Registry locations and
  optional Ed25519 public keys live in `.lang/registries.toml` at the package
  or workspace root (not in the manifest); see §15.4. Unknown keys, mixed
  sources, `subpath` without `git`, escaping subpaths, and invalid SemVer
  requirements are always rejected (strict schema).
- `schema_version` is required; unknown/newer versions are rejected with a
  clear "unsupported manifest version" error, never misparsed. The manifest
  itself describes package identity/version, dependencies, and declarative
  build settings (profiles/flags) only—no commands/scripts/arbitrary logic.
- Package names follow a restricted case/character rule to avoid path/escape
  issues; package version MUST be valid SemVer. Multiple packages per
  repository require an explicit `[workspace]` manifest with unambiguous
  ownership: member patterns are relative (no root escape), may use per-segment
  `*`/`?` wildcards, are expanded in deterministic byte order, filtered by
  `exclude`, and must resolve to directories with a package `lang.toml` and
  unique package names. A workspace root may itself be a package (`[package]`
  plus `[workspace]`, included as member `"."`) or virtual (no `[package]`;
  dependencies belong to members). Nested workspace manifests are rejected.
  Every member package's explicit `symlink_policy` must match the
  workspace root policy; the root package/workspace policy governs the whole dependency
  graph. `pkg add/remove/update` invoked on a member edit that member manifest
  but rewrite the single workspace-root `lang.lock`.
- Manifest edits invalidate only package-level resolution/interface
  queries; unchanged dependency interfaces do not invalidate module checking
  (`§12.7`, `plan/04-compiler.md` §2).

## §15.2 Lockfile (`lang.lock`)

- For any resolved dependency graph (path/git/registry), the toolchain
  writes a deterministic `lang.lock` recording each package: name, resolved
  version, source (registry/path/git URL with exact commit for git), content
  hash of package source, dependency edges, and manifest schema/edition.
  Implemented git entries record `source = "git"`, `git = "<url>"`,
  `ref = "branch:main"` / `"tag:v1"` / `"rev:..."` / `"head"`, `commit =
  "<40-hex>"`, optional `subpath = "<normalized relative>"`,
  `tree_sha256`, and sorted dependency names. Registry entries
  record `source = "registry"`, `registry = "<name>"`, the resolved `version`,
  `tree_sha256`, and sorted dependency names. Workspace member
  entries record `source = "path"`, a path relative to the workspace root
  (root member `"."`), `workspace_member = true`, `tree_sha256`, and sorted
  dependency names; external dependency paths are also normalized relative to
  the workspace root. A locked branch/tag/registry version
  stays pinned to its recorded commit/version/tree hash on `tree`, `lock
  --check`, `fetch --offline`, and `build`; only explicit `update` (or a
  manifest change/add) re-resolves moving refs or newer registry versions.
  Manifest `rev` commits, locked registry versions, and tree hashes are
  verified on fetch and mismatches fail closed. Locked yanked registry versions
  remain usable offline.
- The lockfile is authoritative for reproducible builds: a normal build/check
  MUST use locked versions/commits and content hashes and MUST NOT silently
  update the lock. Updating requires an explicit `lang pkg update` (or
  `add`/`remove`) command, which rewrites the lock deterministically (stable
  ordering by package name/source, normalized paths/line endings).
- Lockfile format is versioned (`lock_version`/`schema_version`); incompatible
  versions are rejected with an explicit error and instruction to update,
  never partially interpreted. A missing lockfile for a package with
  dependencies is created on first resolve/write command only (read-only
  `check` reports out-of-lock state as an error or uses `--locked`/policy;
  final behavior fixed in tooling feature with diagnostics registered).
- Lockfile content is hashed into build cache keys (`§15.6`); changing the
  lock invalidates affected package builds exactly. Manifests and lockfiles
  are fuzzed (`plan/06-safety.md` §6).

## §15.3 Versioning and SemVer resolution

- Package versions follow SemVer 2.0.0 (`major.minor.patch[-pre][+build]`);
  pre-release/build metadata semantics follow SemVer for ordering/selection.
  Versions are compared using SemVer rules, never lexicographically.
- Version requirements support caret (`^1.2.3`), tilde (`~1.2.3`), exact
  (`=1.2.3`), and comparator ranges (`>=`, `<`, etc.) as documented in the
  manifest reference; wildcard-only requirements are discouraged/limited.
  Resolution selects the highest compatible version satisfying all
  requirements in the dependency graph, deterministically with a stable tie-
  break (lowest source order/name) and fails with a clear unsatisfiable-
  constraints report when none exists. Implemented constraints support caret
  (`^1.2`/`^1.2.3`), tilde (`~1.2`/`~1.2.3`), exact (`=1.2.3`/bare version),
  and comparator ranges (`>=`, `>`, `<=`, `<`) joined by spaces/commas;
  prerelease candidates require an explicit prerelease requirement. Registry
  resolution currently allows one version per package name in a graph;
  conflicting version requirements fail closed with an explicit
  `incompatible registry versions ... multiple versions of one package name
  ... are not supported` error rather than silently unifying (multi-version
  coexistence remains planned; version-qualified lock/cache/vendor identities
  would be required).
- SemVer compatibility for this language: breaking changes to public API
  require a major bump pre-1.0 per documented 0.x policy (fixed in
  `spec/version.md` / compatibility phase); the toolchain warns when a
  requirement range crosses a compatibility tier it cannot verify from
  metadata alone.
- Duplicate package names from different sources are not allowed to satisfy
  the same dependency identity; source identity is part of the package key
  (registry name+version vs git URL+commit vs path). Multiple versions of a
  package MAY coexist only if dependencies require disjoint incompatible
  versions; their canonical identities include version and content hash so
  types from different copies are distinct (no silent unification).
- Yanked/deprecated versions are only metadata for registry commands; an
  already-locked yanked version stays buildable offline (reproducibility) and
  `update` reports yanked candidates without selecting them by default.

## §15.4 Dependency sources

- **Path dependencies** (`path = "../util"` or shorthand `util = "../util"`):
  local directory with a valid `lang.toml`; resolved relative to the declaring
  manifest, normalized for cache keys but paths are not embedded in binary
  artifacts. Within a workspace, a path dependency resolving to another
  discovered member is marked `workspace_member = true`; `{ workspace = true }`
  resolves a member by package name without a relative path. Lock paths are
  relative to the workspace root. Path deps are for local/workspace
  development; lock records their content hash.
- **Git dependencies** (url + optional `rev`/`tag`/`branch`): resolved to an
  exact commit recorded in the lock; a bare branch/tag is resolved once at
  lock/update time and then pinned (moving refs never silently change a
  locked build). Content is hashed after checkout; submodules/subpaths must
  be explicitly configured and pinned (or rejected if unsupported).
  Implemented: local `file://` URLs and local repository paths resolve and
  checkout with the `git` executable (no shell; bounded argv) without network
  access. Remote URLs are refused by `tree`, `lock`, `vendor`, and offline
  paths; only explicit `fetch`/`update`/`add` allow a network-capable git
  invocation, and all checkouts are detached at the exact commit with `.git`
  removed before hashing/copying. Submodules (`.gitmodules`) are rejected
  explicitly. An explicit relative `subpath` selects the package root inside
  the checkout (normalized, required to exist at the commit, and realpath
  confined to the checkout root); hashes, cache, and vendor content cover only
  that package subtree and lock entries record `subpath`.
  `build`/`check`/`run`/`test` perform an offline preflight and fail loudly
  ("needs fetch ... never access the network") if a git or registry dependency
  is absent from `.lang/pkg` or `vendor`.
- **Registry dependencies** (default/custom registry): immutable package
  stores keyed by name+version+content hash. Implemented local/file registry
  protocol (versioned `index_version = 1`, `schema_version = 1`):
  `.lang/registries.toml` at the package/workspace root declares
  `[registry.<name>]` with `url` (`file:///...` with RFC 3986 percent-encoded
  path decoding for spaces/special bytes, a local path relative to the root,
  or an explicit opt-in `http://` URL; `https://` fails loudly as unsupported
  because no TLS backend is available) and optional
  `public_key = "<64-hex Ed25519 key>"`.
  `<registry>/index.toml` contains `[[package.<name>]]` entries with
  `version`, relative nested `path` subpath, `tree_sha256`, and optional
  `yanked = true`; package content is the tree at `<registry>/<path>` with a
  matching `lang.toml`. Content hashes are verified against the index before
  caching or locking. When `public_key` is configured,
  `<registry>/index.toml.sig` (hex-encoded 64-byte Ed25519 signature over the
  exact index bytes) is verified with OpenSSL libcrypto and missing/invalid
  signatures fail closed; signed metadata without a configured key is also
  rejected. Local publishing is implemented as `pkg publish <dir> [--registry
  NAME] [--key PEM]`: it installs `packages/<name>/<version>`, rejects
  immutable re-publication conflicts, rewrites `index.toml` in deterministic
  name/SemVer/path order, and signs with the explicit PEM Ed25519 key
  (`index.toml.sig`); when `public_key` is configured the key is required and
  must match, and existing signed metadata is verified before modification.
  The signing key is never stored in manifests/locks/config. Implemented
  remote numeric-IPv4 `http://a.b.c.d[:port][/prefix]` registry fetch transport
  (explicit network commands only: `pkg fetch`, `pkg update`, registry
  `pkg add`) uses a bounded C/POSIX socket client (no shell/curl, no DNS):
  registry configuration validation rejects DNS hostnames, IPv6/bracketed
  hosts, invalid ports, credentials, queries, and fragments with explicit
  errors; the client connects directly to the parsed IPv4 address and emits a
  canonical Host header (omitting `:80`). It downloads `<url>/index.toml` and
  optional `index.toml.sig` (bounded 4 MiB/4 KiB) with strict HTTP/1.0/1.1
  status/header parsing (token names, no folded headers/NUL, 64 KiB/256-header
  caps), applies the same Ed25519 signature rules, downloads the selected
  package archive from `<url>/<path>.tar.gz` (or `.tar`), extracts it with a
  bounded tar/gzip reader rejecting absolute paths, `..`, links/special files,
  duplicate or oversized entries, verifies the extracted tree hash against the
  index and the pinned lock, and feeds the existing cache, lock, offline, and
  vendor verification paths. Connect/I/O/total timeouts (total shared across
  redirects), same-origin-only `http` redirect limits, bounded response sizes
  (64 MiB package limit), truncated body rejection, and explicit
  connection/HTTP/size/archive/hash/signature diagnostics apply; `https://`,
  cross-host/HTTPS redirects, and non-numeric hosts fail closed. `pkg fetch`
  stages the complete cache beside `.lang/pkg`, verifies every tree hash and
  the fetch manifest, and swaps directories by rename so failed fetches leave
  the prior cache intact and explicit fetches atomically replace corrupt cache
  content; JSON receipts report `offline`, `network`, `locked`, `fetched`, and
  per-package `cached`. Local `pkg publish` also writes a deterministic
  `<path>.tar.gz` archive and rejects conflicting archives. Remote publisher
  authentication tokens, remote publishing, and multi-version coexistence
  remain deferred.
- All dependency acquisition uses explicit commands (`pkg add/remove/update/
  fetch`); `check/build/run/test` do not perform network access and require
  dependencies to be present in the local cache or vendor directory
  (`--offline` is the default/hard rule for non-fetch commands; `plan/03-language.md`
  §6: "no network in toolchain" at build time).
- Dependency cycles (package A depends on B depending on A) are errors
  (cycle diagnostic reserved; register with feature) with the cycle path
  reported deterministically. Module import cycles within a package use
  `E0340` (`modules.md` §14.5).

## §15.5 Vendor and offline builds

- `lang pkg vendor` materializes the resolved dependency graph into a
  project `vendor/` directory (or configured path) with exact source content
  and an integrity manifest; `--offline`/vendored builds resolve exclusively
  from `vendor/` and the local cache without network access.
  Implemented: `pkg vendor --out DIR` writes `DIR/vendor/<name>` plus
  `DIR/vendor/lang-vendor.toml` with `source`/`path` or
  `source = "git"`/`git`/`ref`/`commit` metadata and `tree_sha256`;
  resolution checks `.lang/pkg/<name>` then project `vendor/<name>` against
  the lock-pinned tree hash and rejects corrupt cache/vendor content offline.
  Workspace resolution uses the workspace root for `.lang/pkg` and `vendor`
  regardless of whether the command is invoked on the root or a member;
  workspace members are not vendored (only external dependencies), and
  member-local path dependencies still resolve from their declaring member.
  The compiler driver resolves git dependency imports exclusively from the
  package or workspace `.lang/pkg/<name>` or `vendor/<name>` with no network
  access and resolves `{ workspace = true }` dependencies through discovered
  workspace members.
- Vendoring is deterministic: same lock -> byte-identical vendor tree
  (sorted files, normalized timestamps/metadata where applicable), verified
  by content hashes. Tampering with vendored files is detected and fails the
  build (integrity error, reserved diagnostic) rather than building modified
  code.
- Offline mode is the norm for check/build/test/run/verify: if a required
  dependency/version is absent from cache+vendor, the command fails with a
  clear "needs fetch" error (exit `1`, usage-independent) and never hangs on
  network. `pkg fetch` is the explicit online command (optional network use
  only by package commands, never during compilation/runtime). Implemented
  `pkg fetch --offline` and preflight checks treat `.lang/pkg` and `vendor`
  identically for path/git/registry dependency content and fail closed on
  missing or tampered content.
- No hidden toolchain downloads during compile; external backends (LLVM,
  linker) are explicit prerequisites discovered by versioned tool resolution
  (`tooling.md` §17.3) and missing toolchains fail with an explicit error.
- Registry cache and vendor trees are content-addressed and bounded (eviction
  under configured budget); corrupt cache entries are rejected (never used)
  and replaced atomically by explicit `pkg fetch` staging+rename, which leaves
  the previous cache intact on failure. Offline `pkg fetch --json` receipts
  report `offline: true`, `network: false`, `fetched: 0`, and per-package
  `cached: true`.

## §15.6 Content-addressed cache keys

- Package/build cache keys include: package content hash (canonical file
  list + bytes, excluding ignored build/store artifacts), manifest/lock
  relevant fields, compiler build id/version, flags/profile/target/CPU,
  runtime header hash, and dependency content hashes (transitively resolved
  by the query graph). Keys are computed deterministically and used as the
  build/store namespace, so two identical dependency graphs share compiled
  artifacts safely (`§12.7`).
- File list canonicalization ignores `.lang/store`, `build/`, vendor metadata
  as configured, and OS metadata; path separators normalized to `/`; content
  hashes are cryptographic (e.g. BLAKE3/SHA-256) with documented algorithm in
  the lock/cache metadata.
- Changing any input (source, dependency, manifest/lock, compiler, flags,
  target, runtime) changes the corresponding key; unchanged dependencies are
  not rebuilt (early cutoff preserves interface-hash-based reuse,
  `plan/04-compiler.md` §2.1). Key collisions across different inputs are
  prevented by including cryptographic hashes and schema/version tags.
- Reproducibility requires artifacts/check outputs to be byte-identical for
  the same keys; tests compare cached vs cold builds and verify lock/vendor
  determinism (`§08.5`, `plan/02-targets.md` §4 release-test gate).

## §15.7 No build scripts or hooks

- Packages MUST NOT ship executable build scripts, code generators invoked
  implicitly, compiler plugins, or pre/post build hooks (`plan/03-language.md`
  §6, §7). The manifest schema has no `script`/`hooks` fields and their
  presence is a manifest schema error reported as `E0345`.
- Code generation, if ever supported, must be a first-class declarative
  language feature (e.g. cached `@derive`) with bounds and invalidation
  semantics—never arbitrary host execution. The current bounded derive
  surface is the closed set `@derive(Copy)`/`@derive(Eq)` on non-generic
  struct/enum declarations (`06-declarations.md` §06.17); expansion is
  deterministic from declaration content and bounded by a depth cap. Because
  build/store cache keys include source content hashes (`§15.6`), changing a
  field, payload, or derive list invalidates cached outputs. Macro systems
  beyond bounded derive are deferred/rejected.
- Dependency resolution and builds are pure functions of content-addressed
  inputs (manifest/lock/source/cache state); they do not inspect host random
  state, environment except documented explicit variables (which are recorded
  in cache keys if they affect output), or network.
- The toolchain itself performs no telemetry/network calls during build/
  check/run/test/verify; package registry operations only happen on explicit
  `pkg` commands and are documented/opt-in.

## §15.8 Single-file and workspace modes

- A single `.lore`/Lang file without `lang.toml` can be checked/built/run
  directly (`lang run file.lore`, `lang check file.lore`) using only the
  stdlib/prelude and no package resolution. The file's directory is the
  module root; no package identity is required.
- A package build compiles all modules reachable from its entry target(s)
  (library roots and/or binary entry `main`), respects `pub` interfaces and
  import DAG, and compiles in parallel within package dependencies
  (`plan/04-compiler.md` §2.3). Unreferenced files in a package are not
  compiled unless named as targets/tests; test files discovered by declared
  test targets/conventions are checked in test mode.
- Workspace/multi-package repositories: each package remains independently
  buildable/checkable from its member directory; a workspace manifest
  discovers all members deterministically and resolves local path/workspace
  dependencies with a single lockfile, cache, and vendor tree at the workspace
  root. Commands invoked on a member locate the enclosing workspace root by
  matching discovered members against the canonical directory.
- Implemented package commands: `lang pkg add <dir> <name> --path REL` or
  `--git URL [--rev|--tag|--branch REF] [--json]`, `remove <dir> <name>
  [--json]`, and `update <dir> [--json]`. They edit `lang.toml`
  deterministically (preserving unrelated lines), rewrite `lang.lock` (the
  workspace root lock when invoked on a workspace member), emit
  `schema_version: 1` JSON receipts, and restore the original manifest if
  resolution or locking fails. `tree`, `lock`, `vendor`, `fetch`, `add`,
  `remove`, and `update` accept `--symlink-policy reject|follow` as an explicit
  override of the root manifest policy.
- Symlink policy: the default `reject` mode fails closed on any symlink in a
  package/workspace tree (`symlinks are not supported`). `follow` permits
  symlinks whose canonical target remains inside the package/workspace root
  (regular files and directories are materialized as regular tree entries
  during hashing/copying/fetch/vendor); dangling links, escapes, cycles, and
  special files fail closed with explicit diagnostics. Workspace member
  explicit policies must match the workspace root. The compiler driver enforces
  the same policy while discovering package source directories. Remaining
  package-manager gaps tracked in checklist #102 are HTTPS/TLS registry
  transport (fail-loud unsupported), remote publisher authentication/tokens
  (remote publish refused), multi-version coexistence (explicit fail-loud
  error), and git submodule sources (rejected explicitly); git subpaths, local
  signed publishing, opt-in HTTP registry fetch, and registry `pkg add` are
  implemented.
- Registry add forms `lang pkg add <dir> <name>@<version> [--registry NAME]`
  and `lang pkg add <dir> <name> --version <constraint> [--registry NAME]`
  edit `lang.toml` deterministically, update `lang.lock`, restore the
  manifest and leave the lock unchanged on resolution/conflict failure, and
  emit JSON receipts. `pkg add --git ... --subpath REL` records the git
  subpath; `pkg publish` is the explicit local registry mutation command.
- Package manifest/lock errors emit stable diagnostics with precise spans
  (manifest line/column, lock field path) and deterministic ordering; code
  ranges are reserved until registered in `diagnostics.md` with tests.
