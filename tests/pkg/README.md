# Package manager fixtures and tests

Owned by the package manager wave (`src/pkg/**`, `tests/unit/test_pkg.c`,
`tests/pkg/unit/test_pkg_workspace.c`, `tests/pkg/cli/`).

- `fixtures/basic/`: root package with a shared path-dependency DAG
  (`root -> {mid, util}`, `mid -> util`).
- `fixtures/cycle/`: two packages depending on each other (cycle detection).
- `fixtures/forbidden/`: manifest with a forbidden `scripts` key (E0345).

Implementation status: path and git dependencies (local `file://`/path
repositories offline; remote git URLs only on explicit network-capable package
commands), local/file registry resolution with SemVer constraints and
content-tree hashes, optional Ed25519 registry metadata signatures verified
via OpenSSL libcrypto, workspace manifests with deterministic member discovery,
a single workspace-root lockfile/cache/vendor tree, `{ workspace = true }`
member dependencies, shorthand path dependencies, deterministic pinned
lockfile entries with exact git commits, registry versions/tree hashes and
workspace paths, configurable fail-closed symlink policy (`reject` default,
in-tree `follow` via manifest or CLI), explicit `fetch`/`update` network policy
with offline/vendor integrity checks, fail-loud offline preflight in
build/check/run/test, `add`/`remove`/`update` manifest commands with JSON
receipts (including registry `name@version` and `--version` adds with rollback
and deterministic manifest edits), pinned git subpath package sources, and
local signed `pkg publish` (`packages/<name>/<version>`, deterministic
`index.toml`, `.tar.gz` package archives, optional Ed25519 `index.toml.sig`
from a PEM `--key`), and explicit opt-in bounded numeric-IPv4 `http://`
registry fetch transport (direct socket connect with no DNS/IPv6, strict HTTP
parser, shared timeouts, bounded/truncated responses, same-origin redirects,
archive extraction hardening, hash/signature/lock verification, atomic cache
staging+swap/corrupt recovery, offline no-network receipts, and VM/native/CLI
smoke coverage). HTTPS/TLS and DNS/IPv6 hosts (fail-loud unsupported), remote
publisher auth/tokens, multi-version registry coexistence (explicit fail-loud
error), and git submodule sources remain tracked in checklist #102; unsupported
forms fail closed with explicit errors. Lockfile, vendor manifest, and JSON outputs are deterministic
(`schema_version: 1`). Forbidden manifest keys `build`/`scripts`/`hooks` are
rejected with an `E0345:` diagnostic, registered as `forbidden_package_key`
in `spec/diagnostics.md` and covered by `tests/unit/test_pkg.c`.

Unit and CLI tests (local git/repositories, local registries, and an in-process
Python HTTP server bound to 127.0.0.1 only; signing tests use the OpenSSL CLI,
no external network):

```sh
make -s pkg-tests
```

or directly:

```sh
python3 tests/pkg/test_pkg_cli.py
python3 tests/pkg/test_pkg_registry_cli.py
python3 tests/pkg/cli/test_pkg_workspace_cli.py
```
