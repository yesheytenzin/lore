# Packages, Manifest, Lockfile, and Offline Builds

The package manager lives in `src/pkg/` and is exposed through `lang pkg`.
The normative rules are in `spec/packages.md`; this page is the practical
command/reference summary for the currently implemented subset.

## Manifest (`lang.toml`)

```toml
schema_version = 1
[package]
name = "app"                 # [a-z][a-z0-9_-]*
version = "0.1.0"            # SemVer 2.0.0
edition = "2026"
entry = "src/mod_00.lore"
symlink_policy = "reject"    # reject (default) | follow

[dependencies]
util = { path = "../libb" }
short = "../short"           # shorthand path dependency
gitlib = { git = "file:///srv/gitlib", branch = "main" } # rev|tag|branch
nested = { git = "file:///srv/monorepo", branch = "main", subpath = "packages/util" }
sibling = { workspace = true } # member of an enclosing workspace
http = { version = "^1.2", registry = "default" } # SemVer + registry
```

Dependencies are relative `path` dependencies (inline table or string
shorthand), `git`/`url` dependencies with at most one of `rev`, `tag`,
`branch` and an optional normalized relative `subpath` selecting a package
directory inside the repository, `{ workspace = true }` member dependencies,
or registry dependencies (`version` SemVer requirement; `registry` optional,
default `"default"`). Sources cannot be combined, `subpath` requires `git`,
and multiple git refs are rejected. Git submodules (`.gitmodules`) are
rejected explicitly.
Forbidden `build`/`scripts`/`hooks` keys and tables report `E0345: forbidden
manifest key`.

### Registry configuration and protocol

Registry locations and optional signing keys live outside the package manifest
in `<package-or-workspace-root>/.lang/registries.toml`:

```toml
registry_version = 1
schema_version = 1
[registry.default]
url = "file:///srv/registry"       # or a path relative to the root
public_key = "<64-hex Ed25519 key>" # optional; signs index.toml
```

Registry URLs may be a `file://` URL (with RFC 3986 percent-encoding decoded
in the path, rejecting malformed escapes/control bytes), a path relative to
the package/workspace root, or an explicit numeric-IPv4
`http://a.b.c.d[:port][/prefix]` URL for the opt-in HTTP fetch transport
(default port 80). DNS hostnames, IPv6/bracketed hosts, credentials, queries,
fragments, and invalid ports fail loudly during configuration validation before
any socket is opened. `https://` URLs fail loudly as unsupported (this build
has no TLS backend); HTTP registries are intended for loopback/local
development servers and are never contacted implicitly by
`build`/`check`/`run`/`test`.
The registry index `<registry>/index.toml` is versioned
(`index_version = 1`, `schema_version = 1`) and lists immutable package content
with nested relative package subpaths:

```toml
[[package.util]]
version = "1.3.0"
path = "packages/util/1.3.0"
tree_sha256 = "<64 hex>"
# yanked = true
```

Resolution selects the highest non-yanked version whose `tree_sha256`
matches the content tree at `<registry>/<path>`; `^1.2`/`~1.2.3`/`=1.2.3`
and comparator ranges are supported. Package paths are normalized relative
POSIX subpaths that must remain inside the registry root. Locked versions
stay pinned even when a newer version appears or the locked version becomes
yanked; `update` re-resolves and skips yanked versions. One version per
package name is supported per graph; conflicting requirements fail closed with
an explicit `incompatible registry versions ... multiple versions of one
package name ... are not supported` error (multi-version coexistence would
require version-qualified lock/cache/vendor identities and is deferred).

If `public_key` is configured, `<registry>/index.toml.sig` must contain the
hex-encoded 64-byte Ed25519 signature over the exact index bytes; verification
uses OpenSSL `libcrypto` and missing/invalid signatures fail closed. Signed
metadata without a configured `public_key` is rejected rather than ignored.
### HTTP registry transport

An `http://a.b.c.d[:port][/prefix]` registry (numeric IPv4 only; DNS
resolution and IPv6 are not supported and fail closed) is handled by the
built-in C/POSIX socket client on explicit network commands (`pkg fetch`,
`pkg update`, and registry `pkg add`) only; `tree`, `lock`, `vendor`,
`publish`, and `build`/`check`/`run`/`test` never access the network and fail
loudly with `requires explicit network fetch` or the offline `needs fetch`
preflight. `https://` URLs are rejected before any connection with
`HTTPS registry transport is not supported`; no shell/curl subprocess is used.
The client connects directly to the parsed IPv4 address with `connect(2)` and
emits a canonical `Host` header (omitting `:80`); response status/header
parsing is strict (HTTP/1.0 or 1.1 only, token header names, no folded headers
or NUL bytes, bounded 64 KiB header block and 256 headers).

For an HTTP registry the client fetches:

- `<url>/index.toml` (bounded to 4 MiB) and, when present/configured,
  `<url>/index.toml.sig` (bounded to 4 KiB);
- the selected package archive at `<url>/<path>.tar.gz` (falling back to
  `<url>/<path>.tar` when the `.tar.gz` endpoint returns 404; an index `path`
  already ending in `.tar.gz`/`.tar` is fetched directly).

Package archives are deterministic gzip-compressed tar files whose entries are
package-root-relative regular files (a single top-level package directory is
also accepted). `pkg publish` writes `<registry>/packages/<name>/<version>.tar.gz`
alongside the directory tree and refuses to overwrite a conflicting archive.
Extraction is bounded to 64 MiB decompressed and 100000 files and rejects
absolute paths, `..` traversal, symlinks/hardlinks/devices, duplicate entries,
and malformed headers. The extracted tree hash is recomputed and must match the
index `tree_sha256` before caching or locking. Ed25519 verification of the
exact downloaded index bytes remains mandatory when `public_key` is configured;
signed metadata without a configured key is rejected.

HTTP responses are bounded (64 MiB package limit), redirects are followed only
to the same `http` host/port origin (at most 5; cross-host and HTTPS redirects
are rejected), and connection/read/write operations time out (defaults: 2 s
connect, 2 s idle I/O, 30 s total shared across redirects; override with
`LANG_PKG_HTTP_TIMEOUT_MS` for tests/constrained networks). Truncated
`Content-Length`/chunked bodies, malformed status/headers, unsupported framing
or encodings, oversized responses, bad archives, hash mismatches, and missing
or invalid Ed25519 signatures fail closed with explicit diagnostics.
Downloaded package content flows through the same `.lang/pkg` cache, lockfile
pins, offline checks, and `pkg vendor` integrity verification as local/file
registries. `pkg fetch` builds the complete new cache in a sibling staging
directory, verifies every tree hash and the fetch manifest, then swaps it into
`.lang/pkg` with directory renames; a failed fetch leaves any previous cache
untouched and an explicit fetch replaces corrupt/cache-path-invalid content
atomically. `pkg fetch --json` receipts include `offline`, `network`
(`false` for offline mode), `locked`, `fetched`, and per-package `cached`
flags. Remote publishing and authentication tokens remain unsupported.

### Publishing to a local registry

`lang pkg publish <dir> [--registry NAME] [--key PEM] [--json]` publishes a
package to a local/file:// registry at
`<registry>/packages/<name>/<version>`, also writing the deterministic
package archive `<registry>/packages/<name>/<version>.tar.gz` for HTTP
clients, verifying the copied content tree hash and updating `index.toml` in
deterministic order (package name, then SemVer, then path). Existing
name+version entries and archives are immutable: identical republishes are
idempotent (`changed: false`), while different content/path or conflicting
archive bytes fails closed. Remote registries are refused. When the registry
config declares `public_key`,
`--key` is required and must be a matching Ed25519 PEM private key; the exact
index bytes are signed into `index.toml.sig` (and existing signed metadata is
verified before modification). Signing keys are supplied explicitly per
command and are never written into the registry, manifest, lock, or config.
Clients authenticate local metadata through the registry `public_key` (or
pin it in `.lang/registries.toml`); remote registry authentication tokens and
remote publisher authorization are deferred, not silently emulated.

### Workspaces

A workspace root declares members with glob patterns relative to the root:

```toml
schema_version = 1
[workspace]
members = ["apps/*", "libs/*"]
exclude = ["apps/experimental"]
symlink_policy = "reject"
```

- Virtual workspaces omit `[package]`; dependencies belong to members. A root
  with both `[package]` and `[workspace]` is itself member `"."`.
- Member patterns are normalized (no root escape), may use per-segment `*`/`?`
  wildcards, and are discovered in deterministic byte order. Every matched
  member must have `lang.toml`, a `[package]` table, and a package name unique
  across the workspace. Nested workspace manifests are rejected.
- `{ workspace = true }` resolves a member by package name. Relative path
  dependencies that resolve to members are also marked workspace members.
- Invoking a command on a member locates the enclosing workspace root and uses
  its single `lang.lock`, `.lang/pkg` cache, and `vendor/` tree.
- Members' explicit `symlink_policy` must match the workspace root; the root
  policy governs the whole graph.

## Lockfile (`lang.lock`)

`lang.lock` is canonical LF text sorted by package name. Path entries store
`source = "path"`, `path` relative to the package or workspace root, and
`tree_sha256`. Workspace member entries add `workspace_member = true`, with
the root package as `path = "."`. Git entries store:

```toml
[package.gitlib]
version = "1.2.3"
source = "git"
git = "file:///srv/gitlib"
ref = "branch:main"      # or tag:v1, rev:<...>, head
commit = "<40 hex>"
tree_sha256 = "<64 hex>"
dependencies = []

[package.util]
version = "1.3.0"
source = "registry"
registry = "default"
tree_sha256 = "<64 hex>"
dependencies = []
```

`tree_sha256` is SHA-256 over `lang-tree-v1\n` followed by
`relpath\0sha256_hex(content)\n` for every regular file sorted by normalized
relative path, excluding `.lang`, `build`, and `.git`. Locked git refs and
registry versions/tree hashes stay pinned to `commit`/`version`/`tree_sha256`;
only explicit `update` (or changing/adding the dependency) re-resolves a moving
ref or selects a newer registry version.

## Symlink policy

- `reject` (default) fails closed on any symlink in a package/workspace tree
  with `symlinks are not supported`.
- `follow` follows symlinks whose canonical target remains inside the package
  or workspace root. Files and directories are materialized as regular tree
  entries for hashing, fetch caches, and vendored output. Broken links,
  target escapes outside the root, cycles, and special files fail closed.
- Set the policy in the root package/workspace manifest
  (`symlink_policy = "reject"|"follow"`) or override per command with
  `--symlink-policy reject|follow`. An explicit CLI policy takes precedence;
  otherwise the root manifest value applies (default `reject`). The compiler
  driver enforces the package manifest policy when scanning source trees.

## Commands

```sh
lang pkg tree   <dir> [--json] [--symlink-policy reject|follow]
lang pkg lock   <dir> [--check] [--symlink-policy reject|follow]
lang pkg fetch  <dir> [--offline] [--locked] [--json] [--symlink-policy reject|follow]
lang pkg vendor <dir> --out DIR [--symlink-policy reject|follow]
lang pkg audit  <dir> [--json] [--symlink-policy reject|follow]
lang pkg add    <dir> <name> --path REL | --git URL [--rev|--tag|--branch REF]
                              [--subpath REL] [--json]
lang pkg add    <dir> <name>@<version> [--registry NAME] [--json]
lang pkg add    <dir> <name> --version <constraint> [--registry NAME] [--json]
lang pkg remove <dir> <name> [--json]
lang pkg update <dir> [--json]
lang pkg publish <dir> [--registry NAME] [--key PEM] [--json]
```

- `tree`/`lock --check`/`audit` are read-oriented and deterministic. Workspace
  JSON includes a `workspace` object (`root`, sorted member package names,
  `symlink_policy`), reports `workspace_member` on package entries, and uses
  `package: null` for virtual workspaces. `tree` always includes top-level
  `symlink_policy`.
- `fetch` is the explicit acquisition command. Without `--offline` it
  materializes verified snapshots (path, git, and registry dependencies) under
  `<root>/.lang/pkg/<name>` plus `.lang/pkg/fetch.toml`; `--offline` performs
  no writes and resolves from `.lang/pkg` or `vendor/` only, failing with
  `needs fetch`/integrity errors. For a workspace, `<root>` is the workspace
  root and workspace members are not copied into the cache.
- `vendor --out DIR` copies verified external dependency content (path, git,
  and registry) under `<out>/vendor/<name>` with
  `<out>/vendor/lang-vendor.toml`; workspace members are not vendored.
  Re-runs are byte-identical and tampering is detected by tree-hash
  verification, including from workspace members.
- `build`, `check`, `run`, and `test` never access the network: an offline
  preflight fails loudly with `needs fetch ... never access the network` when a
  git or registry dependency is absent from `.lang/pkg` or `vendor`.
- `add`/`remove`/`update` rewrite `lang.lock` (the workspace root lock when
  run on a member) and emit `schema_version: 1` JSON receipts with `--json`;
  receipts include `workspace: true|false`. `add` accepts path, git (with
  optional ref and `subpath`), or registry `name@version`/`--version`
  sources; registry adds write
  `name = { version = "...", registry = "..." }` deterministically. Failed
  `add`/`remove` restore `lang.toml` byte-identically and leave any existing
  `lang.lock` unchanged. Virtual workspace roots reject `add`.
- `publish` is the explicit local registry mutation command described above:
  it writes package content, the deterministic `.tar.gz` package archive,
  `index.toml`, and optional `index.toml.sig` atomically with failure
  rollback, refusing immutable conflicts, conflicting archives, and malformed
  indices. It never contacts a network (HTTP registry publish is refused).
- Remote git URLs are refused unless the explicit acquisition command allows
  network; local `file://`/path repositories are deterministic and offline.
  The compiler driver resolves git imports from `.lang/pkg/<name>` or
  `vendor/<name>` (package or enclosing workspace root) and `{ workspace = true }`
  member dependencies with no network access.

## Current limitations

Remaining gaps tracked under checklist item #102: HTTPS/TLS registry
transport and DNS/IPv6 registry hosts (explicitly unsupported and fail-loud;
only opt-in numeric-IPv4 `http://` and local `file://`/path registries are
implemented), remote publisher authentication/tokens (remote publish is
refused), multi-version coexistence of one package name in a single graph
(explicit fail-loud limitation), and git submodule sources (rejected
explicitly).
Manifest TOML stays a strict bounded schema subset (no build scripts, hooks,
or duplicate/unknown keys). Ed25519 signing/verification requires linking
OpenSSL `libcrypto` in package-manager binaries.
