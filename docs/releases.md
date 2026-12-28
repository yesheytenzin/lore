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
| `SHA256SUMS` | SHA-256 checksums for the tarballs, SBOMs, provenance file, and any generated signatures |

Signing is optional. When enabled, every tarball, SBOM, provenance file, and
`SHA256SUMS` gets a detached signature: `*.minisig` for minisign or `*.asc`
for GPG. Signature files are created only when the requested tool is present
and succeeds; signing failure aborts the release.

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

After writing all artifacts, the builder validates the bundle automatically
(checksums, archive layout/metadata, SBOM file hashes, provenance hashes,
signature presence) and exits non-zero on any mismatch.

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
  tarballs, SBOMs, provenance, and checksums (covered by
  `scripts/release.sh self-test` and `tests/release/test_release.py`).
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

# 2. Manual checksum check
sha256sum -c SHA256SUMS

# 3. Signature verification (if signed)
minisign -Vm SHA256SUMS -p /path/to/minisign.pub
minisign -Vm lang-0.0.1-scaffold-source.tar.gz -p /path/to/minisign.pub
gpg --verify SHA256SUMS.asc SHA256SUMS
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
- if provenance declares minisign/GPG signing, all expected signature files
  exist and are non-empty.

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
   `sha256sum -c SHA256SUMS`, and signature verification using the public key.
   Optionally extract the source tarball in a clean container and run
   `make -s gate` from it.
5. Publish the tarballs, SBOMs, provenance, `SHA256SUMS`, and detached
   signatures together. Rebuild artifacts in CI (or a clean machine) from the
   same commit and compare hashes where the toolchain is pinned.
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
make -s release-test                  # py_compile + self-test + unit tests
```

`make -s release-test` is included in `make -s python-tests` and in
`scripts/gate.sh`, so CI runs the release tooling tests on every push without
network access. The release script is intentionally not wired to publish or
tag anything automatically.
