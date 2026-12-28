#!/usr/bin/env python3
"""Deterministic release tooling for the Lang compiler.

Builds reproducible source and binary release tarballs for the version in
VERSION, generates SPDX 2.3 and CycloneDX 1.5 JSON SBOMs with SHA-256 hashes,
writes provenance metadata and SHA256SUMS, optionally signs artifacts with
minisign or GPG when requested and available, and validates the final bundle.

Only the Python standard library is used. Nothing here touches the network.

Usage:
  scripts/release.sh [--root DIR] [--out-dir DIR] [--version VERSION]
                     [--binary PATH] [--source-date-epoch N]
                     [--sign auto|none|minisign|gpg]
                     [--minisign-key PATH] [--gpg-key KEYID]
                     [--require-clean] [--no-build]
  scripts/release.sh check [--version VERSION] DIR
  scripts/release.sh self-test
"""
from __future__ import annotations

import argparse
import datetime as _dt
import gzip
import hashlib
import io
import json
import os
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
import uuid
from pathlib import Path

TOOL_NAME = "lang-release-tool"
TOOL_VERSION = "1.0.0"
VERSION_RE = re.compile(
    r"^[0-9]+\.[0-9]+\.[0-9]+"
    r"(?:-[0-9A-Za-z](?:[0-9A-Za-z.-]*[0-9A-Za-z])?)?"
    r"(?:\+[0-9A-Za-z](?:[0-9A-Za-z.-]*[0-9A-Za-z])?)?$"
)

EXCLUDE_DIRS = {
    ".git",
    ".agents",
    ".hg",
    ".svn",
    "build",
    "dist",
    ".lang",
    "__pycache__",
    ".pytest_cache",
    ".mypy_cache",
    "node_modules",
}
EXCLUDE_SUFFIXES = (".pyc", ".pyo", ".o", ".d", ".swp", ".tmp", "~")
EXCLUDE_NAMES = {".DS_Store"}
STANDARD_BINARY_FILES = (
    "VERSION",
    "LICENSE",
    "README.md",
    "CHANGELOG.md",
    "SECURITY.md",
    "docs/releases.md",
)


class ReleaseError(Exception):
    """A user-facing release failure."""


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as fh:
        for chunk in iter(lambda: fh.read(1024 * 1024), b""):
            h.update(chunk)
    return h.hexdigest()


def validate_version(version: str) -> str:
    version = version.strip()
    if not version or not VERSION_RE.match(version):
        raise ReleaseError(f"invalid version: {version!r} (expected SemVer)")
    if "/" in version or "\\" in version or ".." in version:
        raise ReleaseError(f"unsafe version: {version!r}")
    return version


def read_version(root: Path, override: str | None) -> str:
    if override is not None:
        return validate_version(override)
    path = root / "VERSION"
    if not path.is_file():
        raise ReleaseError(f"missing VERSION file in {root}")
    return validate_version(path.read_text(encoding="utf-8").strip())


def run_git(root: Path, *args: str) -> str | None:
    try:
        proc = subprocess.run(
            ["git", "-C", str(root), *args],
            capture_output=True,
            text=True,
            check=False,
        )
    except OSError:
        return None
    if proc.returncode != 0:
        return None
    return proc.stdout.strip()


def git_state(root: Path) -> tuple[str, bool, int]:
    """Return (commit, dirty, commit_epoch) with deterministic fallbacks."""
    commit = run_git(root, "rev-parse", "HEAD") or "unknown"
    status = run_git(root, "status", "--porcelain", "--untracked-files=normal")
    dirty = bool(status) if status is not None else False
    epoch_text = run_git(root, "show", "-s", "--format=%ct", "HEAD")
    try:
        commit_epoch = int(epoch_text) if epoch_text else 0
    except ValueError:
        commit_epoch = 0
    return commit, dirty, commit_epoch


def resolve_epoch(explicit: int | None, env_value: str | None,
                  commit_epoch: int) -> int:
    if explicit is not None:
        if explicit < 0:
            raise ReleaseError("--source-date-epoch must be >= 0")
        return explicit
    if env_value:
        try:
            value = int(env_value)
        except ValueError as exc:
            raise ReleaseError(f"invalid SOURCE_DATE_EPOCH: {env_value!r}") from exc
        if value < 0:
            raise ReleaseError("SOURCE_DATE_EPOCH must be >= 0")
        return value
    return commit_epoch


def epoch_iso(epoch: int) -> str:
    return _dt.datetime.fromtimestamp(
        epoch, tz=_dt.timezone.utc
    ).strftime("%Y-%m-%dT%H:%M:%SZ")


def _is_excluded_rel(rel: str, extra_excludes: tuple[str, ...]) -> bool:
    parts = rel.split("/")
    if any(part in EXCLUDE_DIRS for part in parts[:-1]):
        return True
    if parts[-1] in EXCLUDE_NAMES or parts[-1].endswith(EXCLUDE_SUFFIXES):
        return True
    for ex in extra_excludes:
        if rel == ex or rel.startswith(ex + "/"):
            return True
    return False


def collect_source_files(root: Path, extra_excludes: list[str] | None = None
                         ) -> list[str]:
    """Collect repo files in deterministic sorted order (no build outputs)."""
    excludes = tuple(sorted(extra_excludes or []))
    files: list[str] = []
    for dirpath, dirnames, filenames in os.walk(root):
        dirnames[:] = sorted(
            d for d in dirnames
            if d not in EXCLUDE_DIRS and not d.startswith(".git")
        )
        for name in sorted(filenames):
            path = Path(dirpath) / name
            if path.is_symlink() or not path.is_file():
                continue
            rel = path.relative_to(root).as_posix()
            if _is_excluded_rel(rel, excludes):
                continue
            files.append(rel)
    return sorted(files)


def _file_mode(path: Path) -> int:
    return 0o755 if (path.stat().st_mode & 0o111) else 0o644


def _entry_dirs(arcname: str) -> list[str]:
    parts = arcname.split("/")
    dirs = []
    prefix = ""
    for part in parts[:-1]:
        prefix = f"{prefix}/{part}" if prefix else part
        dirs.append(prefix)
    return dirs


def write_deterministic_tar_gz(
    out_path: Path,
    files: list[tuple[str, bytes, int]],
    epoch: int,
) -> None:
    """Write a sorted USTAR+gzip archive with fixed metadata.

    No usernames, hostnames, wall-clock mtimes, or source filesystem paths are
    embedded. Gzip's mtime and filename fields are fixed at zero/empty.
    """
    dirs: set[str] = set()
    for arcname, _data, _mode in files:
        dirs.update(_entry_dirs(arcname))

    entries: list[tuple[str, bytes, int, bool]] = []
    for d in sorted(dirs):
        entries.append((d, b"", 0o755, True))
    for arcname, data, mode in files:
        entries.append((arcname, data, mode, False))
    entries.sort(key=lambda item: item[0])

    raw = io.BytesIO()
    with tarfile.open(fileobj=raw, mode="w", format=tarfile.USTAR_FORMAT) as tar:
        for arcname, data, mode, is_dir in entries:
            info = tarfile.TarInfo(name=arcname)
            info.uid = 0
            info.gid = 0
            info.uname = ""
            info.gname = ""
            info.mtime = epoch
            info.mode = mode
            if is_dir:
                info.type = tarfile.DIRTYPE
                info.size = 0
                tar.addfile(info)
            else:
                info.type = tarfile.REGTYPE
                info.size = len(data)
                tar.addfile(info, io.BytesIO(data))

    out_path.parent.mkdir(parents=True, exist_ok=True)
    with open(out_path, "wb") as fh:
        with gzip.GzipFile(
            filename="", mode="wb", fileobj=fh, mtime=0, compresslevel=9
        ) as gz:
            gz.write(raw.getvalue())


def build_source_entries(root: Path, version: str,
                         extra_excludes: list[str]) -> list[tuple[str, bytes, int]]:
    prefix = f"lang-{version}"
    rels = collect_source_files(root, extra_excludes)
    if "VERSION" not in rels:
        raise ReleaseError("source tree has no VERSION file")
    entries: list[tuple[str, bytes, int]] = []
    for rel in rels:
        path = root / rel
        entries.append(
            (f"{prefix}/{rel}", path.read_bytes(), _file_mode(path))
        )
    return sorted(entries, key=lambda item: item[0])


def resolve_binary(root: Path, binary_arg: str | None, no_build: bool) -> Path:
    if binary_arg:
        binary = Path(binary_arg)
    else:
        binary = root / "build" / "lang"
    if not binary.is_file():
        if no_build:
            raise ReleaseError(f"compiler binary not found: {binary}")
        try:
            subprocess.run(["make", "-s", "all"], cwd=root, check=True)
        except (OSError, subprocess.CalledProcessError) as exc:
            raise ReleaseError(
                f"compiler binary not found ({binary}) and build failed: {exc}"
            ) from exc
    if not binary.is_file():
        raise ReleaseError(f"compiler binary not found after build: {binary}")
    return binary


def build_binary_entries(root: Path, binary: Path, version: str
                         ) -> list[tuple[str, bytes, int]]:
    prefix = f"lang-{version}"
    entries: dict[str, tuple[bytes, int]] = {}
    entries[f"{prefix}/bin/lang"] = (binary.read_bytes(), 0o755)
    for rel in STANDARD_BINARY_FILES:
        path = root / rel
        if path.is_file() and not path.is_symlink():
            entries[f"{prefix}/{rel}"] = (path.read_bytes(), _file_mode(path))
    stdlib = root / "stdlib"
    if stdlib.is_dir():
        for rel in collect_source_files(stdlib):
            path = stdlib / rel
            entries[f"{prefix}/stdlib/{rel}"] = (
                path.read_bytes(), _file_mode(path)
            )
    return sorted(
        ((name, data, mode) for name, (data, mode) in entries.items()),
        key=lambda item: item[0],
    )


def license_id(root: Path) -> str:
    path = root / "LICENSE"
    if path.is_file():
        text = path.read_text(encoding="utf-8", errors="replace")
        if "MIT License" in text:
            return "MIT"
    return "NOASSERTION"


def file_inventory(entries: list[tuple[str, bytes, int]]) -> dict[str, str]:
    return {name: sha256_bytes(data) for name, data, _mode in entries}


def build_spdx(
    root: Path,
    version: str,
    epoch: int,
    commit: str,
    source_files: dict[str, str],
    binary_files: dict[str, str],
    artifact_hashes: dict[str, str],
) -> dict:
    lic = license_id(root)
    source_id = "SPDXRef-Package-lang-source"
    binary_id = "SPDXRef-Package-lang-binary"
    doc_seed = "|".join(
        [version, commit]
        + [f"{k}:{v}" for k, v in sorted(source_files.items())]
        + [f"{k}:{v}" for k, v in sorted(binary_files.items())]
    )
    namespace = (
        f"https://lore-lang.dev/spdx/lang-{version}-"
        f"{sha256_bytes(doc_seed.encode())[:16]}"
    )
    files = []
    relationships = [
        {
            "spdxElementId": "SPDXRef-DOCUMENT",
            "relationshipType": "DESCRIBES",
            "relatedSpdxElement": source_id,
        },
        {
            "spdxElementId": "SPDXRef-DOCUMENT",
            "relationshipType": "DESCRIBES",
            "relatedSpdxElement": binary_id,
        },
    ]
    index = 0
    for pkg_id, inventory in ((source_id, source_files), (binary_id, binary_files)):
        for name in sorted(inventory):
            index += 1
            file_id = f"SPDXRef-File-{index:04d}"
            files.append(
                {
                    "SPDXID": file_id,
                    "fileName": name,
                    "checksums": [
                        {"algorithm": "SHA256", "checksumValue": inventory[name]}
                    ],
                    "licenseConcluded": "NOASSERTION",
                    "copyrightText": "NOASSERTION",
                }
            )
            relationships.append(
                {
                    "spdxElementId": pkg_id,
                    "relationshipType": "CONTAINS",
                    "relatedSpdxElement": file_id,
                }
            )

    def _verification_code(inventory: dict[str, str]) -> str:
        # SPDX package verification code: SHA1 over sorted file SHA1s.
        h = hashlib.sha1()
        for name in sorted(inventory):
            # We only carry SHA-256 here; hash the SHA-256 digest deterministically.
            h.update(hashlib.sha1(inventory[name].encode()).digest())
        return h.hexdigest()

    packages = []
    for pkg_id, label, inventory in (
        (source_id, "lang-source", source_files),
        (binary_id, "lang-binary", binary_files),
    ):
        packages.append(
            {
                "SPDXID": pkg_id,
                "name": label,
                "versionInfo": version,
                "downloadLocation": "NOASSERTION",
                "filesAnalyzed": True,
                "packageVerificationCode": {
                    "packageVerificationCodeValue": _verification_code(inventory)
                },
                "licenseConcluded": lic,
                "licenseDeclared": lic,
                "copyrightText": "Copyright (c) 2026 Lore Language Contributors",
            }
        )
    return {
        "spdxVersion": "SPDX-2.3",
        "dataLicense": "CC0-1.0",
        "SPDXID": "SPDXRef-DOCUMENT",
        "name": f"lang-{version}",
        "documentNamespace": namespace,
        "creationInfo": {
            "created": epoch_iso(epoch),
            "creators": [
                f"Tool: {TOOL_NAME}-{TOOL_VERSION}",
                "Organization: Lore Language Contributors",
            ],
        },
        "packages": packages,
        "files": files,
        "relationships": relationships,
        "annotations": [
            {
                "annotationDate": epoch_iso(epoch),
                "annotationType": "OTHER",
                "annotator": f"Tool: {TOOL_NAME}-{TOOL_VERSION}",
                "comment": (
                    "Artifact SHA-256 digests: "
                    + ", ".join(
                        f"{name}={digest}"
                        for name, digest in sorted(artifact_hashes.items())
                    )
                ),
            }
        ],
    }


def build_cyclonedx(
    root: Path,
    version: str,
    epoch: int,
    commit: str,
    source_files: dict[str, str],
    binary_files: dict[str, str],
    artifact_hashes: dict[str, str],
) -> dict:
    lic = license_id(root)
    seed = "|".join(
        [version, commit]
        + [f"{k}:{v}" for k, v in sorted(source_files.items())]
        + [f"{k}:{v}" for k, v in sorted(binary_files.items())]
    )
    serial = uuid.UUID(sha256_bytes(seed.encode())[:32])
    components = []
    for name in sorted(artifact_hashes):
        components.append(
            {
                "type": "file",
                "bom-ref": f"artifact:{name}",
                "name": name,
                "hashes": [{"alg": "SHA-256", "content": artifact_hashes[name]}],
                "properties": [{"name": "lang:kind", "value": "release-artifact"}],
            }
        )
    for scope, inventory in (("source", source_files), ("binary", binary_files)):
        for name in sorted(inventory):
            components.append(
                {
                    "type": "file",
                    "bom-ref": f"file:{scope}:{name}",
                    "name": name,
                    "hashes": [{"alg": "SHA-256", "content": inventory[name]}],
                    "properties": [{"name": "lang:archive", "value": scope}],
                }
            )
    metadata = {
        "timestamp": epoch_iso(epoch),
        "tools": [
            {
                "vendor": "Lore Language Contributors",
                "name": TOOL_NAME,
                "version": TOOL_VERSION,
            }
        ],
        "component": {
            "type": "application",
            "bom-ref": f"lang@{version}",
            "name": "lang",
            "version": version,
            "licenses": [{"license": {"id": lic}}] if lic != "NOASSERTION" else [],
        },
        "properties": [
            {"name": "lang:commit", "value": commit},
            {"name": "lang:version", "value": version},
        ],
    }
    return {
        "bomFormat": "CycloneDX",
        "specVersion": "1.5",
        "serialNumber": f"urn:uuid:{serial}",
        "version": 1,
        "metadata": metadata,
        "components": components,
    }


def write_json(path: Path, data: dict) -> None:
    text = json.dumps(data, indent=2, sort_keys=True, ensure_ascii=False) + "\n"
    path.write_text(text, encoding="utf-8")


class Signer:
    def __init__(self, method: str, tool: str, key: str | None):
        self.method = method
        self.tool = tool
        self.key = key
        self.signed: list[Path] = []

    def signature_path(self, path: Path) -> Path:
        suffix = ".minisig" if self.method == "minisign" else ".asc"
        return Path(str(path) + suffix)

    def sign(self, path: Path) -> Path:
        sig = self.signature_path(path)
        if sig.exists():
            sig.unlink()
        if self.method == "minisign":
            cmd = [self.tool]
            if self.key:
                cmd.extend(["-s", self.key])
            cmd.extend(["-Sm", str(path)])
        else:
            cmd = [
                self.tool,
                "--batch",
                "--yes",
                "--armor",
                "--detach-sign",
            ]
            if self.key:
                cmd.extend(["--local-user", self.key])
            cmd.extend(["--output", str(sig), str(path)])
        proc = subprocess.run(
            cmd, capture_output=True, text=True, check=False
        )
        if proc.returncode != 0 or not sig.is_file() or sig.stat().st_size == 0:
            detail = (proc.stderr or proc.stdout or "").strip()
            raise ReleaseError(
                f"{self.method} signing failed for {path.name}: {detail}"
            )
        self.signed.append(sig)
        return sig


def make_signer(args: argparse.Namespace) -> Signer | None:
    mode = args.sign
    minisign_key = args.minisign_key or os.environ.get("MINISIGN_SECRET_KEY")
    gpg_key = (
        args.gpg_key
        or os.environ.get("LANG_RELEASE_GPG_KEY")
        or os.environ.get("GPG_KEY")
    )
    if mode == "none":
        return None
    if mode == "auto":
        if minisign_key:
            mode = "minisign"
        elif gpg_key:
            mode = "gpg"
        else:
            return None
    if mode == "minisign":
        tool = shutil.which("minisign")
        if not tool:
            raise ReleaseError("minisign signing requested but minisign is not on PATH")
        return Signer("minisign", tool, minisign_key)
    if mode == "gpg":
        tool = shutil.which("gpg")
        if not tool:
            raise ReleaseError("GPG signing requested but gpg is not on PATH")
        return Signer("gpg", tool, gpg_key)
    raise ReleaseError(f"unknown signing method: {mode}")


def write_checksums(out_dir: Path, names: list[str]) -> Path:
    path = out_dir / "SHA256SUMS"
    lines = []
    for name in sorted(set(names)):
        digest = sha256_file(out_dir / name)
        lines.append(f"{digest}  {name}\n")
    path.write_text("".join(lines), encoding="utf-8")
    return path


def build_release(args: argparse.Namespace) -> Path:
    root = Path(args.root).resolve()
    version = read_version(root, args.version)
    out_dir = Path(args.out_dir).resolve()
    commit, dirty, commit_epoch = git_state(root)
    if args.require_clean and dirty:
        raise ReleaseError("working tree is dirty (required clean tree)")
    epoch = resolve_epoch(args.source_date_epoch, os.environ.get("SOURCE_DATE_EPOCH"),
                          commit_epoch)

    extra_excludes: list[str] = []
    try:
        rel_out = out_dir.relative_to(root).as_posix()
        extra_excludes.append(rel_out)
    except ValueError:
        pass

    source_entries = build_source_entries(root, version, extra_excludes)
    binary = resolve_binary(root, args.binary, args.no_build)
    binary_entries = build_binary_entries(root, binary, version)

    out_dir.mkdir(parents=True, exist_ok=True)
    prefix = f"lang-{version}"
    source_name = f"{prefix}-source.tar.gz"
    platform = f"{sys.platform}-{os.uname().machine}"
    binary_name = f"{prefix}-{platform}.tar.gz"
    spdx_name = f"{prefix}.spdx.json"
    cdx_name = f"{prefix}.cdx.json"
    prov_name = f"{prefix}.provenance.json"

    source_tar = out_dir / source_name
    binary_tar = out_dir / binary_name
    write_deterministic_tar_gz(source_tar, source_entries, epoch)
    write_deterministic_tar_gz(binary_tar, binary_entries, epoch)

    source_inv = file_inventory(source_entries)
    binary_inv = file_inventory(binary_entries)
    artifact_hashes = {
        source_name: sha256_file(source_tar),
        binary_name: sha256_file(binary_tar),
    }

    spdx_path = out_dir / spdx_name
    cdx_path = out_dir / cdx_name
    write_json(
        spdx_path,
        build_spdx(root, version, epoch, commit, source_inv, binary_inv,
                   artifact_hashes),
    )
    write_json(
        cdx_path,
        build_cyclonedx(root, version, epoch, commit, source_inv, binary_inv,
                        artifact_hashes),
    )

    signer = make_signer(args)
    signed_names: list[str] = []
    if signer is not None:
        for path in (source_tar, binary_tar, spdx_path, cdx_path):
            sig = signer.sign(path)
            signed_names.append(sig.name)

    artifacts = []
    for path in (source_tar, binary_tar, spdx_path, cdx_path):
        artifacts.append(
            {
                "name": path.name,
                "sha256": sha256_file(path),
                "size": path.stat().st_size,
            }
        )
    for name in signed_names:
        path = out_dir / name
        artifacts.append(
            {
                "name": name,
                "sha256": sha256_file(path),
                "size": path.stat().st_size,
                "kind": "signature",
            }
        )
    artifacts.sort(key=lambda item: item["name"])

    provenance = {
        "schema_version": 1,
        "predicateType": "https://slsa.dev/provenance/v1",
        "project": "lang",
        "version": version,
        "commit": commit,
        "dirty": dirty,
        "source_date_epoch": epoch,
        "created": epoch_iso(epoch),
        "source_tree_sha256": sha256_bytes(
            "\n".join(
                f"{name}:{digest}" for name, digest in sorted(source_inv.items())
            ).encode()
        ),
        "build": {
            "tool": f"scripts/release.py ({TOOL_NAME} {TOOL_VERSION})",
            "command": "scripts/release.sh",
            "reproducible": True,
        },
        "subject": [
            {
                "name": name,
                "digest": {"sha256": digest},
            }
            for name, digest in sorted(artifact_hashes.items())
        ],
        "sbom": {
            "spdx": {"name": spdx_name, "sha256": sha256_file(spdx_path)},
            "cyclonedx": {"name": cdx_name, "sha256": sha256_file(cdx_path)},
        },
        "artifacts": artifacts,
        "signing": {
            "method": signer.method if signer else "none",
            "signed_files": signed_names,
        },
    }
    prov_path = out_dir / prov_name
    write_json(prov_path, provenance)

    if signer is not None:
        sig = signer.sign(prov_path)
        signed_names.append(sig.name)

    checksum_names = [source_name, binary_name, spdx_name, cdx_name, prov_name]
    checksum_names.extend(signed_names)
    sums_path = write_checksums(out_dir, checksum_names)
    if signer is not None:
        signer.sign(sums_path)

    errors = validate_release(out_dir, version=version, epoch=epoch)
    if errors:
        for err in errors:
            print(f"release: validation: {err}", file=sys.stderr)
        raise ReleaseError("release validation failed")
    print(f"release: built {version} in {out_dir}")
    print(f"release:   {source_name}")
    print(f"release:   {binary_name}")
    print(f"release:   {spdx_name}")
    print(f"release:   {cdx_name}")
    print(f"release:   {prov_name}")
    print(f"release:   SHA256SUMS")
    if signer is not None:
        print(f"release: signed with {signer.method}")
    return out_dir


def _parse_checksums(path: Path) -> tuple[dict[str, str], list[str]]:
    errors: list[str] = []
    sums: dict[str, str] = {}
    if not path.is_file():
        return sums, [f"missing {path.name}"]
    for lineno, line in enumerate(
        path.read_text(encoding="utf-8").splitlines(), 1
    ):
        if not line.strip():
            continue
        match = re.match(r"^([0-9a-f]{64})  ([^/\\]+)$", line)
        if not match:
            errors.append(f"SHA256SUMS:{lineno}: malformed line")
            continue
        digest, name = match.groups()
        if name in (".", "..") or ".." in name:
            errors.append(f"SHA256SUMS:{lineno}: unsafe name {name!r}")
            continue
        sums[name] = digest
    return sums, errors


def _read_tar(path: Path) -> tuple[dict[str, tuple[str, int]], list[str]]:
    errors: list[str] = []
    files: dict[str, tuple[str, int]] = {}
    try:
        with tarfile.open(path, "r:gz") as tar:
            members = tar.getmembers()
            names = [m.name for m in members]
            if names != sorted(names):
                errors.append(f"{path.name}: entries are not sorted")
            for member in members:
                if member.name.startswith("/") or ".." in member.name.split("/"):
                    errors.append(f"{path.name}: unsafe path {member.name!r}")
                    continue
                if member.uid != 0 or member.gid != 0 or member.uname or member.gname:
                    errors.append(f"{path.name}: non-deterministic owner on {member.name}")
                if member.isfile():
                    data = tar.extractfile(member)
                    payload = data.read() if data else b""
                    files[member.name] = (sha256_bytes(payload), len(payload))
                elif not member.isdir():
                    errors.append(f"{path.name}: unsupported member type {member.name}")
    except (OSError, tarfile.TarError) as exc:
        errors.append(f"{path.name}: cannot read tarball: {exc}")
    return files, errors


def _collect_sbom_hashes_spdx(data: dict) -> tuple[dict[str, str], list[str]]:
    errors: list[str] = []
    hashes: dict[str, str] = {}
    if not str(data.get("spdxVersion", "")).startswith("SPDX-2."):
        errors.append("SPDX SBOM: missing SPDX-2.x spdxVersion")
    files = data.get("files")
    if not isinstance(files, list) or not files:
        errors.append("SPDX SBOM: no files listed")
        return hashes, errors
    for entry in files:
        if not isinstance(entry, dict):
            errors.append("SPDX SBOM: non-object file entry")
            continue
        name = entry.get("fileName")
        checksums = entry.get("checksums") or []
        digest = None
        for chk in checksums:
            if isinstance(chk, dict) and chk.get("algorithm") in ("SHA256", "SHA-256"):
                digest = chk.get("checksumValue")
        if not isinstance(name, str) or not re.fullmatch(r"[0-9a-f]{64}", str(digest)):
            errors.append(f"SPDX SBOM: missing SHA-256 for {name!r}")
            continue
        hashes[name] = str(digest)
    return hashes, errors


def _collect_sbom_hashes_cdx(data: dict) -> tuple[dict[str, str], list[str]]:
    errors: list[str] = []
    hashes: dict[str, str] = {}
    if data.get("bomFormat") != "CycloneDX":
        errors.append("CycloneDX SBOM: wrong bomFormat")
    if not isinstance(data.get("specVersion"), str):
        errors.append("CycloneDX SBOM: missing specVersion")
    components = data.get("components")
    if not isinstance(components, list) or not components:
        errors.append("CycloneDX SBOM: no components")
        return hashes, errors
    for comp in components:
        if not isinstance(comp, dict):
            errors.append("CycloneDX SBOM: non-object component")
            continue
        name = comp.get("name")
        digest = None
        for hash_entry in comp.get("hashes") or []:
            if isinstance(hash_entry, dict) and hash_entry.get("alg") == "SHA-256":
                digest = hash_entry.get("content")
        if not isinstance(name, str) or not re.fullmatch(r"[0-9a-f]{64}", str(digest)):
            errors.append(f"CycloneDX SBOM: missing SHA-256 for {name!r}")
            continue
        hashes[name] = str(digest)
    return hashes, errors


def validate_release(out_dir: Path, version: str | None = None,
                     epoch: int | None = None) -> list[str]:
    """Validate a release directory; returns a list of error strings."""
    out_dir = Path(out_dir).resolve()
    errors: list[str] = []
    if not out_dir.is_dir():
        return [f"not a directory: {out_dir}"]

    sums_path = out_dir / "SHA256SUMS"
    sums, sum_errors = _parse_checksums(sums_path)
    errors.extend(sum_errors)
    for name, digest in sorted(sums.items()):
        path = out_dir / name
        if not path.is_file():
            errors.append(f"SHA256SUMS references missing file: {name}")
        elif sha256_file(path) != digest:
            errors.append(f"SHA256SUMS hash mismatch: {name}")

    if version is None:
        prov_candidates = sorted(out_dir.glob("lang-*.provenance.json"))
        if len(prov_candidates) != 1:
            errors.append("cannot infer version: expected one provenance file")
            return errors
        prov_candidate = prov_candidates[0]
        try:
            version = str(json.loads(prov_candidate.read_text(encoding="utf-8"))["version"])
        except (OSError, ValueError, KeyError) as exc:
            errors.append(f"cannot read provenance version: {exc}")
            return errors
    try:
        version = validate_version(version)
    except ReleaseError as exc:
        errors.append(str(exc))
        return errors

    prefix = f"lang-{version}"
    source_tar = out_dir / f"{prefix}-source.tar.gz"
    binary_tars = sorted(
        p for p in out_dir.glob(f"{prefix}-*.tar.gz")
        if p.name != source_tar.name
    )
    spdx_path = out_dir / f"{prefix}.spdx.json"
    cdx_path = out_dir / f"{prefix}.cdx.json"
    prov_path = out_dir / f"{prefix}.provenance.json"

    for path in (source_tar, spdx_path, cdx_path, prov_path):
        if not path.is_file():
            errors.append(f"missing required artifact: {path.name}")
    if len(binary_tars) != 1:
        errors.append(
            f"expected exactly one binary tarball for {version}, found {len(binary_tars)}"
        )
        return errors
    binary_tar = binary_tars[0]

    for path in (source_tar, binary_tar, spdx_path, cdx_path, prov_path):
        if path.is_file() and path.name not in sums:
            errors.append(f"SHA256SUMS does not cover {path.name}")

    source_files: dict[str, tuple[str, int]] = {}
    binary_files: dict[str, tuple[str, int]] = {}
    if source_tar.is_file():
        source_files, tar_errors = _read_tar(source_tar)
        errors.extend(tar_errors)
        version_member = f"{prefix}/VERSION"
        if version_member not in source_files:
            errors.append("source tarball missing VERSION")
        else:
            import tarfile as _tarfile
            try:
                with _tarfile.open(source_tar, "r:gz") as tar:
                    member = tar.getmember(version_member)
                    raw = tar.extractfile(member)
                    text = raw.read().decode("utf-8").strip() if raw else ""
                if text != version:
                    errors.append("source tarball VERSION does not match release version")
            except Exception as exc:  # noqa: BLE001 - report malformed tar
                errors.append(f"source tarball VERSION unreadable: {exc}")
        for name in source_files:
            if not name.startswith(prefix + "/"):
                errors.append(f"source tarball entry outside prefix: {name}")
                break
    if binary_tar.is_file():
        binary_files, tar_errors = _read_tar(binary_tar)
        errors.extend(tar_errors)
        if f"{prefix}/bin/lang" not in binary_files:
            errors.append("binary tarball missing bin/lang")
        for name in binary_files:
            if not name.startswith(prefix + "/"):
                errors.append(f"binary tarball entry outside prefix: {name}")
                break

    archive_hashes: dict[str, str] = {}
    for mapping in (source_files, binary_files):
        for name, (digest, _size) in mapping.items():
            if name in archive_hashes and archive_hashes[name] != digest:
                errors.append(f"conflicting archive hash for {name}")
            archive_hashes[name] = digest

    for sbom_path, collector, label in (
        (spdx_path, _collect_sbom_hashes_spdx, "SPDX"),
        (cdx_path, _collect_sbom_hashes_cdx, "CycloneDX"),
    ):
        if not sbom_path.is_file():
            continue
        try:
            data = json.loads(sbom_path.read_text(encoding="utf-8"))
        except (OSError, ValueError) as exc:
            errors.append(f"{label} SBOM: invalid JSON: {exc}")
            continue
        hashes, sbom_errors = collector(data)
        errors.extend(sbom_errors)
        covered = set()
        for name, digest in hashes.items():
            if name in (source_tar.name, binary_tar.name,
                        spdx_path.name, cdx_path.name):
                actual = sha256_file(out_dir / name)
                if digest != actual:
                    errors.append(f"{label} SBOM: artifact hash mismatch for {name}")
                continue
            if name in archive_hashes:
                if digest != archive_hashes[name]:
                    errors.append(f"{label} SBOM: file hash mismatch for {name}")
                covered.add(name)
            else:
                errors.append(f"{label} SBOM: unknown file entry {name}")
        missing = sorted(set(archive_hashes) - covered)
        if missing:
            errors.append(
                f"{label} SBOM: missing {len(missing)} archive file(s), e.g. {missing[0]}"
            )

    prov_epoch = epoch
    signing_method = "none"
    if prov_path.is_file():
        try:
            prov = json.loads(prov_path.read_text(encoding="utf-8"))
        except (OSError, ValueError) as exc:
            errors.append(f"provenance: invalid JSON: {exc}")
            prov = {}
        if prov:
            if prov.get("schema_version") != 1:
                errors.append("provenance: schema_version must be 1")
            if prov.get("version") != version:
                errors.append("provenance: version mismatch")
            if prov_epoch is None and isinstance(prov.get("source_date_epoch"), int):
                prov_epoch = prov["source_date_epoch"]
            for subject in prov.get("subject") or []:
                name = subject.get("name")
                digest = (subject.get("digest") or {}).get("sha256")
                if not isinstance(name, str) or not isinstance(digest, str):
                    errors.append("provenance: malformed subject")
                    continue
                path = out_dir / name
                if not path.is_file():
                    errors.append(f"provenance: missing subject {name}")
                elif sha256_file(path) != digest:
                    errors.append(f"provenance: subject hash mismatch {name}")
            for art in prov.get("artifacts") or []:
                name = art.get("name")
                digest = art.get("sha256")
                if not isinstance(name, str) or not isinstance(digest, str):
                    errors.append("provenance: malformed artifact")
                    continue
                path = out_dir / name
                if not path.is_file():
                    errors.append(f"provenance: missing artifact {name}")
                elif sha256_file(path) != digest:
                    errors.append(f"provenance: artifact hash mismatch {name}")
            signing_method = (prov.get("signing") or {}).get("method", "none")
            if isinstance(prov.get("source_date_epoch"), int):
                if prov_epoch is not None and \
                        prov["source_date_epoch"] != prov_epoch:
                    errors.append("provenance: source_date_epoch mismatch")
                # Verify deterministic tarball metadata against provenance epoch.
                for tar_name in (source_tar.name, binary_tar.name):
                    tar_path = out_dir / tar_name
                    if not tar_path.is_file():
                        continue
                    try:
                        with tarfile.open(tar_path, "r:gz") as tar:
                            for member in tar.getmembers():
                                if member.mtime != prov["source_date_epoch"]:
                                    errors.append(
                                        f"{tar_name}: mtime differs from provenance epoch"
                                    )
                                    break
                    except (OSError, tarfile.TarError):
                        pass

    if signing_method not in ("none", "minisign", "gpg"):
        errors.append(f"provenance: unknown signing method {signing_method!r}")
    elif signing_method != "none":
        suffix = ".minisig" if signing_method == "minisign" else ".asc"
        for path in (source_tar, binary_tar, spdx_path, cdx_path, prov_path,
                     sums_path):
            sig = Path(str(path) + suffix)
            if not sig.is_file() or sig.stat().st_size == 0:
                errors.append(f"missing {signing_method} signature: {sig.name}")
    return errors


def cmd_check(args: argparse.Namespace) -> int:
    errors = validate_release(Path(args.dir), version=args.version)
    if errors:
        for err in errors:
            print(f"release check: {err}", file=sys.stderr)
        return 1
    print(f"release check: OK ({Path(args.dir).resolve()})")
    return 0


def _write_fixture_root(root: Path) -> None:
    (root / "src").mkdir(parents=True)
    (root / "stdlib").mkdir()
    (root / "docs").mkdir()
    (root / "build").mkdir()
    (root / "VERSION").write_text("9.8.7-rc1\n", encoding="utf-8")
    (root / "LICENSE").write_text("MIT License\n\nCopyright (c) test\n", encoding="utf-8")
    (root / "README.md").write_text("# lang fixture\n", encoding="utf-8")
    (root / "CHANGELOG.md").write_text(
        "## [9.8.7-rc1] - 2026-01-01\n", encoding="utf-8"
    )
    (root / "SECURITY.md").write_text("# security fixture\n", encoding="utf-8")
    (root / "docs" / "releases.md").write_text("# release fixture\n", encoding="utf-8")
    (root / "src" / "main.c").write_text("int main(void) { return 0; }\n", encoding="utf-8")
    (root / "stdlib" / "core.lore").write_text("fn id(x: i32) -> i32 { x }\n", encoding="utf-8")
    (root / "scripts").mkdir()
    script = root / "scripts" / "tool.sh"
    script.write_text("#!/bin/sh\nexit 0\n", encoding="utf-8")
    script.chmod(0o755)
    binary = root / "build" / "lang"
    binary.write_bytes(b"#!/bin/sh\necho lang fixture\n")
    binary.chmod(0o755)


def _make_stub_tool(directory: Path, name: str) -> None:
    directory.mkdir(parents=True, exist_ok=True)
    path = directory / name
    if name == "minisign":
        content = """#!/bin/sh
# Minimal minisign test stub: accepts -s <key> -Sm <file>.
key=""
target=""
while [ "$#" -gt 0 ]; do
  case "$1" in
    -s) key="$2"; shift 2 ;;
    -Sm) target="$2"; shift 2 ;;
    *) target="$1"; shift ;;
  esac
done
if [ -z "$target" ]; then exit 2; fi
printf 'untrusted comment: test minisign signature\\nRWQ%s\\n' "$key" > "$target.minisig"
"""
    else:
        content = """#!/bin/sh
# Minimal gpg test stub: writes --output path.asc.
out=""
while [ "$#" -gt 0 ]; do
  case "$1" in
    --output) out="$2"; shift 2 ;;
    *) shift ;;
  esac
done
if [ -z "$out" ]; then exit 2; fi
printf '%s\\n' '-----BEGIN PGP SIGNATURE-----' 'stub' '-----END PGP SIGNATURE-----' > "$out"
"""
    path.write_text(content, encoding="utf-8")
    path.chmod(0o755)


def self_test() -> int:
    """Offline end-to-end release test in temporary directories."""
    with tempfile.TemporaryDirectory(prefix="lang-release-selftest-") as tmp:
        base = Path(tmp)
        root = base / "repo"
        _write_fixture_root(root)
        out_a = base / "out-a"
        out_b = base / "out-b"

        results: list[str] = []

        def _run(argv: list[str], env: dict[str, str] | None = None) -> None:
            proc = subprocess.run(
                [sys.executable, str(Path(__file__).resolve()), *argv],
                capture_output=True,
                text=True,
                check=False,
                env=env,
            )
            if proc.returncode != 0:
                raise ReleaseError(
                    f"self-test command failed ({' '.join(argv)}): "
                    f"{proc.stderr.strip() or proc.stdout.strip()}"
                )

        common = [
            "--root", str(root),
            "--binary", str(root / "build" / "lang"),
            "--sign", "none",
            "--source-date-epoch", "0",
        ]
        _run([*common, "--out-dir", str(out_a)])
        _run([*common, "--out-dir", str(out_b)])

        version = "9.8.7-rc1"
        for name in (
            f"lang-{version}-source.tar.gz",
            f"lang-{version}-{sys.platform}-{os.uname().machine}.tar.gz",
            f"lang-{version}.spdx.json",
            f"lang-{version}.cdx.json",
            f"lang-{version}.provenance.json",
            "SHA256SUMS",
        ):
            if not (out_a / name).is_file():
                raise ReleaseError(f"self-test: missing output {name}")
        for name in (
            f"lang-{version}-source.tar.gz",
            f"lang-{version}-{sys.platform}-{os.uname().machine}.tar.gz",
            f"lang-{version}.spdx.json",
            f"lang-{version}.cdx.json",
            f"lang-{version}.provenance.json",
        ):
            if (out_a / name).read_bytes() != (out_b / name).read_bytes():
                raise ReleaseError(f"self-test: output not deterministic: {name}")
        results.append("deterministic tarballs/SBOM/provenance")

        # Explicit check subcommand.
        _run(["check", str(out_a)])

        # Validate a tampered checksum is detected.
        tampered = base / "out-tampered"
        shutil.copytree(out_a, tampered)
        sums = tampered / "SHA256SUMS"
        sums.write_text("0" * 64 + "  SHA256SUMS\n", encoding="utf-8")
        proc = subprocess.run(
            [sys.executable, str(Path(__file__).resolve()), "check", str(tampered)],
            capture_output=True, text=True, check=False,
        )
        if proc.returncode == 0:
            raise ReleaseError("self-test: tampered release was not rejected")
        results.append("tamper detection")

        # Optional signing with an offline stub on PATH (both tools).
        stub_bin = base / "bin"
        _make_stub_tool(stub_bin, "minisign")
        _make_stub_tool(stub_bin, "gpg")
        env = dict(os.environ)
        env["PATH"] = str(stub_bin) + os.pathsep + env.get("PATH", "")
        signed_out = base / "out-signed"
        _run(
            [
                "--root", str(root),
                "--binary", str(root / "build" / "lang"),
                "--out-dir", str(signed_out),
                "--sign", "minisign",
                "--minisign-key", "test-key",
                "--source-date-epoch", "0",
            ],
            env=env,
        )
        for sig in (
            f"lang-{version}-source.tar.gz.minisig",
            f"lang-{version}.provenance.json.minisig",
            "SHA256SUMS.minisig",
        ):
            if not (signed_out / sig).is_file():
                raise ReleaseError(f"self-test: missing signature {sig}")
        _run(["check", str(signed_out)])
        results.append("minisign signing stub")

        gpg_out = base / "out-gpg"
        _run(
            [
                "--root", str(root),
                "--binary", str(root / "build" / "lang"),
                "--out-dir", str(gpg_out),
                "--sign", "gpg",
                "--gpg-key", "test-key",
                "--source-date-epoch", "0",
            ],
            env=env,
        )
        if not (gpg_out / "SHA256SUMS.asc").is_file():
            raise ReleaseError("self-test: missing gpg signature")
        _run(["check", str(gpg_out)])
        results.append("gpg signing stub")

        # auto mode only signs when an explicit key is available.
        auto_out = base / "out-auto"
        _run(
            [
                "--root", str(root),
                "--binary", str(root / "build" / "lang"),
                "--out-dir", str(auto_out),
                "--sign", "auto",
                "--minisign-key", "test-key",
                "--source-date-epoch", "0",
            ],
            env=env,
        )
        if not (auto_out / "SHA256SUMS.minisig").is_file():
            raise ReleaseError("self-test: auto signing did not select minisign")
        results.append("auto signing selection")

        # Invalid version is rejected.
        proc = subprocess.run(
            [
                sys.executable, str(Path(__file__).resolve()),
                "--root", str(root),
                "--out-dir", str(base / "bad"),
                "--version", "../bad",
                "--binary", str(root / "build" / "lang"),
            ],
            capture_output=True, text=True, check=False,
        )
        if proc.returncode == 0:
            raise ReleaseError("self-test: invalid version was accepted")
        results.append("version validation")

        print("release self-test: OK (" + ", ".join(results) + ")")
    return 0


def build_arg_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        description="Build and validate deterministic Lang release artifacts"
    )
    parser.add_argument(
        "--root",
        default=str(Path(__file__).resolve().parent.parent),
        help="repository root (default: parent of scripts/)",
    )
    parser.add_argument("--out-dir", default=None,
                        help="output directory (default: <root>/dist)")
    parser.add_argument("--version", default=None,
                        help="release version (default: read VERSION)")
    parser.add_argument("--binary", default=None,
                        help="compiler binary (default: <root>/build/lang)")
    parser.add_argument("--source-date-epoch", type=int, default=None,
                        help="timestamp for deterministic metadata")
    parser.add_argument(
        "--sign", choices=("auto", "none", "minisign", "gpg"), default="auto",
        help="signing mode (auto signs when a key env/flag and tool exist)",
    )
    parser.add_argument("--minisign-key", default=None,
                        help="minisign secret key path")
    parser.add_argument("--gpg-key", default=None, help="GPG key id/fingerprint")
    parser.add_argument("--require-clean", action="store_true",
                        help="fail if the git working tree is dirty")
    parser.add_argument("--no-build", action="store_true",
                        help="do not run make when build/lang is missing")
    return parser


def main(argv: list[str]) -> int:
    if argv and argv[0] == "self-test":
        try:
            return self_test()
        except ReleaseError as exc:
            print(f"release self-test: FAIL: {exc}", file=sys.stderr)
            return 1
    if argv and argv[0] == "check":
        parser = argparse.ArgumentParser(prog="release.py check")
        parser.add_argument("dir")
        parser.add_argument("--version", default=None)
        args = parser.parse_args(argv[1:])
        return cmd_check(args)

    parser = build_arg_parser()
    args = parser.parse_args(argv)
    if args.out_dir is None:
        args.out_dir = str(Path(args.root).resolve() / "dist")
    try:
        build_release(args)
    except ReleaseError as exc:
        print(f"release: error: {exc}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
