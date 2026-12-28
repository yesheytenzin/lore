# 15 — Packages, Manifest, Lockfile, and Offline Builds

Normative keywords follow RFC 2119. Packages are optional for single-file
programs; multi-file projects use a manifest and lockfile. There are NO
build scripts, compiler plugins, or arbitrary pre/post hooks inside packages
(`plan/03-language.md` §1, §6; `plan/03-language.md` §7 deferred list).

## §15.1 Manifest (`lang.toml`)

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
  util = { path = "../util" }
  http = { version = "^1.2", registry = "default" }
  # future: workspace tables, targets/profiles, features/flags
  ```
- `schema_version` is required; unknown/newer versions are rejected with a
  clear "unsupported manifest version" error, never misparsed. The manifest
  itself describes package identity/version, dependencies, and declarative
  build settings (profiles/flags) only—no commands/scripts/arbitrary logic.
- Package names follow a restricted case/character rule to avoid path/escape
  issues; package version MUST be valid SemVer. Multiple packages per
  repository require an explicit workspace manifest (planned, not in initial
  feature set) with unambiguous ownership.
- Manifest edits invalidate only package-level resolution/interface
  queries; unchanged dependency interfaces do not invalidate module checking
  (`§12.7`, `plan/04-compiler.md` §2).

## §15.2 Lockfile (`lang.lock`)

- For any resolved dependency graph (path/git/registry), the toolchain
  writes a deterministic `lang.lock` recording each package: name, resolved
  version, source (registry/path/git URL with exact commit for git), content
  hash of package source, dependency edges, and manifest schema/edition.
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
  constraints report when none exists (diagnostic reserved).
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

- **Path dependencies** (`path = "../util"`): local directory with a valid
  `lang.toml`; resolved relative to the declaring manifest, normalized for
  cache keys but paths are not embedded in binary artifacts. Path deps are
  for local/workspace development; lock records their content hash.
- **Git dependencies** (url + optional `rev`/`tag`/`branch`): resolved to an
  exact commit recorded in the lock; a bare branch/tag is resolved once at
  lock/update time and then pinned (moving refs never silently change a
  locked build). Content is hashed after checkout; submodules/subpaths must
  be explicitly configured and pinned (or rejected if unsupported).
- **Registry dependencies** (default/custom registry): immutable package
  stores keyed by name+version+content hash; registry protocol (fetch/index/
  publish, signing) is versioned and documented with the package feature.
  Registry downloads are integrity-checked against lock hashes and signatures
  where configured; mismatches fail closed, never build.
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
- Vendoring is deterministic: same lock -> byte-identical vendor tree
  (sorted files, normalized timestamps/metadata where applicable), verified
  by content hashes. Tampering with vendored files is detected and fails the
  build (integrity error, reserved diagnostic) rather than building modified
  code.
- Offline mode is the norm for check/build/test/run/verify: if a required
  dependency/version is absent from cache+vendor, the command fails with a
  clear "needs fetch" error (exit `1`, usage-independent) and never hangs on
  network. `pkg fetch` is the explicit online command (optional network use
  only by package commands, never during compilation/runtime).
- No hidden toolchain downloads during compile; external backends (LLVM,
  linker) are explicit prerequisites discovered by versioned tool resolution
  (`tooling.md` §17.3) and missing toolchains fail with an explicit error.
- Registry cache and vendor trees are content-addressed and bounded (eviction
  under configured budget); corrupt cache entries are dropped/re-fetched by
  explicit fetch, never used.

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
  semantics—never arbitrary host execution. Macro systems beyond bounded
  derive are deferred/rejected.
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
- Workspace/multi-package repositories (later): each package is still
  independently buildable/lockable; workspace manifest resolves local path
  deps deterministically and has a single lockfile over the graph. Initial
  skeleton supports one package per root; workspace details land with the
  package feature and grammar/spec lockstep.
- Package manifest/lock errors emit stable diagnostics with precise spans
  (manifest line/column, lock field path) and deterministic ordering; code
  ranges are reserved until registered in `diagnostics.md` with tests.
