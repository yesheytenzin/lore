# Security Policy

This repository contains the Lang/Lore compiler, tooling, standard library,
and package-manager scaffold. We treat memory-safety bugs, silent
miscompilation, sandbox/path escapes, and release-supply-chain integrity as
security issues.

## Supported versions

The project is currently in the `0.0.1-scaffold` pre-release stage. Only
the latest commit on `master` and the latest tagged release receive security
fixes; there are no maintained backport branches yet. This table will be
updated when stable release lines exist.

| Version | Supported |
|---|---|
| `0.0.1-scaffold` (development) | Yes, latest `master` / latest tag |
| Older pre-release tags | No |

## Reporting a vulnerability

Do **not** open a public issue, pull request, or discussion for a suspected
vulnerability. Report privately through the repository's hosting security
advisory feature ("Report a vulnerability" / GitHub Security Advisories) or
the maintainer contact listed on the repository page.

Please include:

- affected version/commit (`build/lang version --json`, `VERSION`, OS/arch);
- a minimal reproducer or proof of concept;
- impact (crash, hang, memory corruption, miscompilation, path escape,
  signature/verification bypass, etc.);
- whether the input is untrusted source, a package manifest/lockfile,
  emitted C, a release artifact, or local tooling.

We aim to acknowledge reports within 3 business days and send an initial
assessment within 7 business days. Coordinated disclosure is preferred:
we will agree on a disclosure date, credit reporters who want credit, and
publish an advisory plus fixed release. Please give us a reasonable window
(typically 90 days) before public disclosure.

## Scope

In scope:

- compiler frontend/parser/checker/ownership checker/IR verifier/backend
  crashes, assertion failures, out-of-bounds access, use-after-free, or
  unbounded resource consumption on untrusted `.lore`/manifest inputs;
- silent miscompilation or verifier/contract-check bypasses;
- path traversal or symlink escapes in module loading, package resolution,
  `lang.lock`/vendor handling, diagnostics, or doc generation;
- release tooling and artifacts: checksum/SBOM/provenance mismatches,
  non-deterministic or tampered tarballs, and signature-verification bypasses;
- command/code injection through emitted C, subprocess argument handling, or
  compiler-generated paths.

Out of scope or documented limitations:

- running arbitrary language programs (`lang run` / native binaries) is
  executing untrusted code by design and is not a sandbox;
- the compiler relies on the host C compiler (`cc`), libc, pthreads, OS
  filesystem permissions, and (when used) GPG/minisign tooling as trusted
  components; the current trust boundary and threat model (including Lean
  toolchain pinning, runtime/linker/FFI surfaces, and release/supply-chain
  assumptions) are documented in [`docs/tcb.md`](docs/tcb.md);
- denial of service on local builds from deliberately expensive inputs is
  handled as a resource-limit bug when limits are documented and bypassable;
- pre-existing vulnerabilities in third-party dependencies or host tools,
  unless the compiler exposes them to untrusted input in a new way.

## Security model and release integrity

- Untrusted inputs are parsed with bounded structures and checked
  diagnostics; compiler crashes or hangs are bugs and should be reported.
- Lean proof artifacts are checked by `make proof-audit` /
  `scripts/proof_audit.py` with the pinned toolchain in
  `proofs/lean/lean-toolchain`; forbidden tokens, weakened/missing manifest
  theorems, and disallowed kernel axioms fail closed (see
  [`docs/lean-verification.md`](docs/lean-verification.md) and
  [`docs/tcb.md`](docs/tcb.md)).
- Release artifacts are built by `scripts/release.sh` (see
  [`docs/releases.md`](docs/releases.md)): deterministic source/binary
  tarballs, SPDX 2.3 and CycloneDX 1.5 JSON SBOMs with SHA-256 file hashes,
  provenance metadata, `SHA256SUMS`, and optional minisign/GPG signatures.
- Verify checksums, SBOM/provenance consistency, and signatures before
  trusting a release artifact. Do not trust an opaque binary without
  provenance. Release tags and published artifacts are immutable: a bad
  release is yanked and replaced by a new version, never silently mutated.
- Signing keys are maintained separately from CI artifacts and are not
  committed to this repository. Never include secrets, private keys, or
  credentials in issues, fixtures, or test logs.

## Known scaffold gaps

The project is an early scaffold; the threat model, resource-limit registry,
fuzzing matrix, and package registry/network fetching are still being built
out. Existing documentation honestly lists implemented and unimplemented
slices (see `README.md`, `plan/06-safety.md`, and `docs/releases.md`). If a
boundary is missing or a documented limit can be bypassed, report it as a
security issue.
