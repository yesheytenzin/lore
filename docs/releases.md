# Releases: Building, Verifying, and Security Reporting

This document describes how Lang release artifacts are produced and checked.
The release tool is `scripts/release.sh` (a thin wrapper around the
standard-library Python implementation in `scripts/release.py`). It never
touches the network and works with Python 3.8+.

For vulnerability reporting and the security model, see
[`../SECURITY.md`](../SECURITY.md).

## Artifacts

For the version in `VERSION` (for example `0.0.1-scaffold`), the tool writes a
bundle into `--out-dir` (default: `dist/`):

| File | Contents |
|---|---|
| `lang-<version>-source.tar.gz` | Repository sources: `src/`, `stdlib/`, `spec/`, `grammar/`, `tests/`, `benchmarks/`, `scripts/`, `docs/`, build files, `VERSION`, `LICENSE`, `README.md`, `CHANGELOG.md`, `SECURITY.md` (excludes `.git/`, `.agents/`, `build/`, `dist/`, caches and object files) |
| `lang-<version>-<platform>-<arch>.tar.gz` | Compiler binary at `bin/lang`, `stdlib/` next to it (the loader resolves `../stdlib` relative to the executable), plus `VERSION`, `LICENSE`, `README.md`, `CHANGELOG.md`, `SECURITY.md`, `docs/releases.md` |
| `lang-<version>.spdx.json` | SPDX 2.3 JSON SBOM listing both tarballs, packages, and every archived file with a SHA-256 checksum |
| `lang-<version>.cdx.json` | CycloneDX 1.5 JSON SBOM with SHA-256 hashes for the release artifacts and every archived file |
| `lang-<version>.provenance.json` | Provenance metadata: version, commit, dirty flag, source epoch, hashes of tarballs/SBOMs, signing method, and artifact sizes |
| `lang-<version>.attestation.json` | Deterministic formal-artifact release attestation: proof commit/tree digest, pinned Lean toolchain/version, proof-audit summary/digest (module/theorem counts, forbidden-token and kernel-axiom results), target-matrix declarations and exclusions, benchmark receipt digests/status, compiler binary/source hashes, and SBOM/checksum references |
| `lang-<version>.attestation.txt` | Canonical text rendering of the attestation JSON, including its canonical JSON SHA-256 |
| `SHA256SUMS` | SHA-256 checksums for the tarballs, SBOMs, provenance file, attestation files, and any generated signatures |

Signing is optional. When enabled, every tarball, SBOM, provenance file,
attestation JSON/text, and `SHA256SUMS` gets a detached signature: `*.minisig`
for minisign or `*.asc` for GPG. Signature files are created only when the
requested tool is present and succeeds; signing failure aborts the release.

## Formal-artifact release attestation

Every release build requires deterministic formal evidence inputs and fails
closed if any required input is missing, malformed, reports failure, or is
stale relative to the current proof tree:

| Input | Default path | Required claims |
|---|---|---|
| Proof audit report | `build/proof-audit.json` | schema 1 `proof-audit-report`, `ok=true`, no errors; all manifest theorems verified; zero forbidden-token and kernel-axiom violations; kernel axiom audit executed for every manifest theorem; pinned Lean toolchain matches `proofs/lean/lean-toolchain`; `proof_source_sha256` matches the current `proofs/lean/*.lean` + manifest + toolchain digest |
| Target matrix | `spec/target-matrix.json` | Linux ELF64 `x86_64-linux-gnu` and `aarch64-linux-gnu` declared supported with `safety_claim=true`; macOS/Darwin and Windows declared excluded with `safety_claim=false` and reasons; no overlap between supported and excluded targets |
| Compile benchmark receipt | `benchmarks/compile/results/quick-seed1.json` | schema 1 `compile-bench`, `ok=true`; status ok with tools available/pinned, parity and scaling ok, all scenarios ok |
| Runtime benchmark receipt | `benchmarks/runtime/results/quick-seed1.json` | schema 1 `runtime-bench`, `ok=true`; status ok with tools available/pinned, parity/allocation/workloads ok; requested budget gate must pass if present |
| Perf-gate receipt | `build/perf-gate.json` | schema 1 `perf-gate`, `mode=check`, `ok=true`, comparison ok with no failures, `timing_gating=false` |

Override the default inputs with `--proof-audit PATH`, `--target-matrix PATH`,
`--compile-bench-receipt PATH`, `--runtime-bench-receipt PATH`, or
`--perf-gate-receipt PATH` (relative paths are resolved against `--root`).
`scripts/release.sh verify-inputs --root DIR` validates just these formal
inputs without building an artifact bundle; `make -s release-attestation-check`
runs it on the current checkout after the proof audit and perf-gate receipts
exist. The gate wires this fast validation into its release-tooling step; it
never reruns heavy benchmarks or Lean proofs merely to attest.

The attestation binds:

- release commit, dirty flag, source archive hash, source-tree digest, compiler
  binary hash/size at `lang-<version>/bin/lang`, and binary archive hash;
- proof commit, deterministic proof-tree digest, pinned Lean toolchain and
  normalized version, proof-audit report SHA-256, module/theorem counts,
  forbidden-token file/violation counts, kernel-axiom execution/results/violation
  counts, and coverage status counts;
- canonical target-matrix digest plus the full sorted supported/excluded
  declarations (including exclusion reasons and safety-claim flags);
- each benchmark role, receipt file name, SHA-256 digest/size, and validated
  pass status;
- SPDX/CycloneDX SBOM names and SHA-256 digests, provenance name/digest, and
  the `SHA256SUMS` manifest name/algorithm/covered-file list.

The attestation contains no wall-clock timestamps, hostnames, usernames, or
environment-dependent fields; its JSON uses sorted keys and its text rendering
is derived solely from the JSON. Building twice from the same inputs and epoch
produces byte-identical attestation files. Proof-audit staleness is detected
by comparing `proof_source_sha256` with the current proof tree; benchmark or
target-matrix staleness is detected by recompute verification.

The shipped attestation records formal evidence produced by the repository's
audit/benchmark harnesses. It does not independently rerun Lean or benchmarks
during packaging, and it is only a cryptographic release guarantee when the
bundle (including `SHA256SUMS` and the attestation) is signed and the signing
key is trusted. Without a signature, hashes and recompute checks provide
integrity/consistency evidence rather than authenticity.

## Building a release

```sh
# Full gate first (definition of done)
make -s gate

# Build source + binary tarballs and metadata into dist/
scripts/release.sh

# Explicit version/output and signing choices
scripts/release.sh --version 1.2.3 --out-dir dist \
  --sign minisign --minisign-key /secure/minisign.key

# GPG signing (key id/fingerprint optional; uses your default secret key otherwise)
scripts/release.sh --sign gpg --gpg-key RELEASE_KEY_ID

# Auto signing only activates when a key flag/env var is present
MINISIGN_SECRET_KEY=/secure/minisign.key scripts/release.sh --sign auto
LANG_RELEASE_GPG_KEY=RELEASE_KEY_ID scripts/release.sh --sign auto
```

Useful options:

- `--root DIR` — repository root (default: parent of `scripts/`).
- `--out-dir DIR` — output directory (default: `<root>/dist`).
- `--version VER` — override `VERSION` (validated as SemVer; the tarballs and
  SBOMs use this value, and the bundled `VERSION` file must match it).
- `--binary PATH` — compiler executable; default `build/lang`. If it does not
  exist the tool runs `make -s all` unless `--no-build` is given.
- `--source-date-epoch N` — fixed timestamp for archive metadata and
  `creationInfo.created`/`timestamp`. If unset, `SOURCE_DATE_EPOCH` is used,
  then the commit timestamp (or `0` outside git).
- `--sign {auto,none,minisign,gpg}` — default `auto` (sign only when an
  explicit key flag/env var is provided and the tool exists); `none` disables.
- `--minisign-key PATH` / `--gpg-key KEYID` — signing key override.
- `--require-clean` — fail if `git status --porcelain` is non-empty. Use this
  for official tagged releases; the tool otherwise records `dirty: true` in
  provenance.
- `--no-build` — never invoke `make`; fail if the binary is missing.
- `--proof-audit PATH`, `--target-matrix PATH`,
  `--compile-bench-receipt PATH`, `--runtime-bench-receipt PATH`,
  `--perf-gate-receipt PATH` — override formal attestation inputs (defaults
  listed above).

After writing all artifacts, the builder validates the bundle automatically
(checksums, archive layout/metadata, SBOM file hashes, provenance hashes,
attestation internal consistency/canonical text/checksum coverage, signature
presence) and exits non-zero on any mismatch. A missing or malformed proof
audit, stale proof source digest, mismatched target matrix, failed/missing
benchmark receipt, or tampered artifact aborts the build.

### Determinism

- Tar entries are sorted by archive path, use USTAR format, fixed uid/gid 0,
  empty user/group names, the fixed source epoch as mtime, and normalized
  modes (0644/0755). Directory entries are included deterministically.
- gzip headers use mtime `0` and an empty filename; no host names, absolute
  build paths, or wall-clock timestamps are written.
- SBOM and provenance JSON are written with sorted keys and a fixed timestamp
  derived from the source epoch; CycloneDX serial numbers are derived
  deterministically from the content/version/commit instead of randomness.
- Building the same tree twice with the same epoch produces byte-identical
  tarballs, SBOMs, provenance, attestations, and checksums (covered by
  `scripts/release.sh self-test` and `tests/release/test_release.py`).
- Attestation JSON is sorted-key canonical JSON; the companion `.txt` is a
  deterministic summary plus canonical JSON digest, and both are covered by
  `SHA256SUMS` and optional signatures.
- Packaging is deterministic for a given compiler binary. As documented in
  [`build.md`](build.md), the host `cc` toolchain may not produce byte-identical
  compiler binaries across machines; pin the toolchain (or rebuild with
  reproducible flags) if you need bit-identical binaries, and always compare
  the published hashes/SBOM/provenance.

## Verifying a release

From a downloaded release directory (all artifacts and signatures together):

```sh
# 1. Checksums and bundle validation (offline, standard-library Python)
scripts/release.sh check dist
# or, if you only have the release scripts:
python3 scripts/release.py check dist

# 1b. Recompute the attestation from the current checkout's formal inputs
#     and compare it with the shipped attestation (catches stale proof audit,
#     changed target matrix, changed benchmark receipt, or stale digest):
scripts/release.sh check --recompute --root /path/to/source-checkout dist
# optional explicit input overrides are also accepted with --recompute:
scripts/release.sh check --recompute --root /path/to/source-checkout \
  --proof-audit build/proof-audit.json \
  --target-matrix spec/target-matrix.json dist

# 2. Manual checksum check
sha256sum -c SHA256SUMS

# 3. Signature verification (if signed)
minisign -Vm SHA256SUMS -p /path/to/minisign.pub
minisign -Vm lang-0.0.1-scaffold.attestation.json -p /path/to/minisign.pub
minisign -Vm lang-0.0.1-scaffold-source.tar.gz -p /path/to/minisign.pub
gpg --verify SHA256SUMS.asc SHA256SUMS
gpg --verify lang-0.0.1-scaffold.attestation.json.asc \
  lang-0.0.1-scaffold.attestation.json
gpg --verify lang-0.0.1-scaffold-source.tar.gz.asc \
  lang-0.0.1-scaffold-source.tar.gz

# 4. Inspect the tarball contents/metadata without extracting
tar -tzf lang-0.0.1-scaffold-source.tar.gz | head
tar -tvzf lang-0.0.1-scaffold-source.tar.gz | head

# 5. Smoke-test a binary artifact
tar -xzf lang-0.0.1-scaffold-linux-x86_64.tar.gz
./lang-0.0.1-scaffold/bin/lang version
./lang-0.0.1-scaffold/bin/lang check tests/conformance/hello.lore  # from an extracted source tree
```

`check` verifies:

- every line of `SHA256SUMS` parses, stays within the release directory, and
  matches the actual file hash;
- source and binary tarballs exist with one expected version prefix, sorted
  entries, deterministic ownership/mtime, and required paths (`VERSION`,
  `bin/lang` for binary);
- SPDX and CycloneDX JSON parse, contain SHA-256 digests, cover all archived
  files, and match the actual archive hashes (plus artifact hashes in the
  SBOMs);
- provenance is schema version 1, has the matching version, and its subject
  and artifact hashes match files on disk;
- attestation JSON/text exist, parse and render identically, declare schema 1
  `formal-release-attestation`, contain no timestamp/host fields, match the
  release version/commit/source tree/compiler binary/archive hashes and
  SBOM/provenance references, declare a complete supported/excluded target
  matrix, contain the proof-audit summary with zero forbidden-token/axiom
  violations, list all three benchmark receipts with pass status, and list
  exactly the files covered by `SHA256SUMS`;
- with `--recompute`, the full attestation is regenerated from the source
  checkout's proof audit, target matrix, and benchmark receipts and compared
  field-for-field with the shipped JSON (a stale digest, changed target matrix,
  or changed receipt fails loudly);
- if provenance declares minisign/GPG signing, all expected signature files
  (including attestation and checksum signatures) exist and are non-empty.

Anything that fails validation should be treated as untrusted and not
installed.

## Release process

1. Ensure `VERSION`, `spec/version.md`, and the `CHANGELOG.md` section agree
   on the version and date; update docs/tests if a new command or format
   changed.
2. Run the full definition-of-done gate on the exact release commit:
   `make -s gate`. The gate includes the release tooling self-test and unit
   tests, so checksum/SBOM/provenance/signing logic is exercised before
   packaging.
3. Create a clean tagged commit (`v<version>`), then build with a pinned
   `SOURCE_DATE_EPOCH` and clean-tree check:
   ```sh
   SOURCE_DATE_EPOCH="$(git show -s --format=%ct HEAD)" \
     scripts/release.sh --require-clean --sign minisign \
     --minisign-key /secure/minisign.key
   ```
4. Verify the produced bundle with `scripts/release.sh check dist`,
   `scripts/release.sh check --recompute --root . dist`,
   `sha256sum -c SHA256SUMS`, and signature verification using the public key.
   Optionally extract the source tarball in a clean container and run
   `make -s gate` from it.
5. Publish the tarballs, SBOMs, provenance, attestation JSON/text,
   `SHA256SUMS`, and detached signatures together. For an optional signed
   attestation workflow, sign with minisign or GPG as above (the tool signs
   all release artifacts including the attestation and `SHA256SUMS`); verify
   signatures before accepting the attestation, and have independent reviewers
   compare `check --recompute` output against the trusted source checkout.
   Rebuild artifacts in CI (or a clean machine) from the same commit and
   compare hashes where the toolchain is pinned.
6. Post-release: verify a downloaded artifact set by checksum/signature and
   smoke-test `lang version`/`lang check` from the extracted binary tarball.

### Rollback and yank policy

Published tags, artifacts, and signatures are immutable. If a release has a
security or correctness defect:

- do not overwrite or mutate the published tag/artifacts;
- mark the release as yanked in the hosting release notes and advisory, and
  preserve the artifacts for reproducibility/audit;
- fix forward with a new patch/minor version built through the same process;
- retain the previous release's checksums, SBOMs, provenance, and signatures.

## Security reporting

Report vulnerabilities privately as described in [`../SECURITY.md`](../SECURITY.md).
Do not include private signing keys, tokens, or unredacted exploit payloads in
public issues or release assets. Release artifacts are verifiable but not a
substitute for reviewing the source/provenance: treat unsigned or mismatched
bundles as untrusted.

## Self-tests and CI wiring

```sh
scripts/release.sh self-test          # offline end-to-end test, incl. signing stubs
python3 tests/release/test_release.py # unit tests (no network)
scripts/release.sh verify-inputs --root .  # validate current formal inputs
make -s release-test                  # py_compile + self-test + unit tests
```

`make -s release-test` is included in `make -s python-tests` and in
`scripts/gate.sh`, so CI runs the release tooling tests on every push without
network access. `scripts/gate.sh` additionally runs
`scripts/release.py verify-inputs --root .` against the proof audit and
benchmark/perf-gate receipts produced earlier in the gate; this is a fast
deterministic check that does not rerun Lean or the heavy benchmark suites.
The self-test/tests cover positive deterministic attestation generation and
recompute verification plus failure paths for tampered artifacts, tampered
attestation JSON, missing/malformed/stale proof audits, missing/failed
benchmark receipts, invalid/mismatched target matrices, stale benchmark
digests, missing attestations, and signing stubs. The release script is
intentionally not wired to publish or tag anything automatically.
