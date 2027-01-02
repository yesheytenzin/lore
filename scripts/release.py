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
                     [--proof-audit PATH] [--target-matrix PATH]
                     [--compile-bench-receipt PATH]
                     [--runtime-bench-receipt PATH]
                     [--perf-gate-receipt PATH]
                     [--require-clean] [--no-build]
  scripts/release.sh check [--version VERSION] DIR
  scripts/release.sh check --recompute [--root DIR] [inputs...] DIR
  scripts/release.sh verify-inputs [--root DIR] [inputs...]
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
ATTESTATION_SCHEMA_VERSION = 1
ATTESTATION_KIND = "formal-release-attestation"
TARGET_MATRIX_SCHEMA_VERSION = 1
TARGET_MATRIX_KIND = "release-target-matrix"
DEFAULT_PROOF_AUDIT = "build/proof-audit.json"
DEFAULT_TARGET_MATRIX = "spec/target-matrix.json"
DEFAULT_COMPILE_RECEIPT = "benchmarks/compile/results/quick-seed1.json"
DEFAULT_RUNTIME_RECEIPT = "benchmarks/runtime/results/quick-seed1.json"
DEFAULT_PERF_GATE_RECEIPT = "build/perf-gate.json"
EXPECTED_SUPPORTED_TARGETS = {
    "x86_64-linux-gnu": "x86_64",
    "aarch64-linux-gnu": "aarch64",
}
REQUIRED_EXCLUDED_OS = {"darwin", "windows"}
FB_FORMAT_KEYS = {
    "created",
    "timestamp",
    "time",
    "built_at",
    "host",
    "hostname",
    "username",
}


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


def canonical_json_bytes(data: dict) -> bytes:
    return (
        json.dumps(data, indent=2, sort_keys=True, ensure_ascii=False) + "\n"
    ).encode("utf-8")


def proof_source_sha256(root: Path) -> str:
    """SHA-256 of the proof tree, matching scripts/proof_audit.py."""
    proofs_dir = root / "proofs" / "lean"
    lines: list[str] = []
    if proofs_dir.is_dir():
        candidates = sorted(
            p for p in proofs_dir.rglob("*")
            if p.is_file() and not p.is_symlink() and (
                p.suffix == ".lean"
                or p.name in {"proof-manifest.json", "lean-toolchain"}
            )
        )
        for path in candidates:
            rel = path.relative_to(root).as_posix()
            lines.append(f"{rel}:{sha256_file(path)}")
    return sha256_bytes("\n".join(lines).encode("utf-8"))


def _input_display(root: Path, path: Path) -> str:
    try:
        return path.resolve().relative_to(root.resolve()).as_posix()
    except ValueError:
        return path.name


def _resolve_input(root: Path, value: str) -> Path:
    path = Path(value)
    return path if path.is_absolute() else root / path


def _require_json_object(path: Path, label: str) -> dict:
    if not path.is_file():
        raise ReleaseError(f"missing required {label}: {path}")
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError) as exc:
        raise ReleaseError(f"malformed {label} {path}: {exc}") from exc
    if not isinstance(data, dict):
        raise ReleaseError(f"malformed {label} {path}: root is not an object")
    return data


def _get_dict(data: dict, key: str, label: str) -> dict:
    value = data.get(key)
    if not isinstance(value, dict):
        raise ReleaseError(f"malformed {label}: missing object field '{key}'")
    return value


def _get_int(data: dict, key: str, label: str) -> int:
    value = data.get(key)
    if type(value) is not int:
        raise ReleaseError(f"malformed {label}: field '{key}' must be an integer")
    return value


def _get_bool(data: dict, key: str, label: str) -> bool:
    value = data.get(key)
    if type(value) is not bool:
        raise ReleaseError(f"malformed {label}: field '{key}' must be a boolean")
    return value


def _get_str(data: dict, key: str, label: str) -> str:
    value = data.get(key)
    if not isinstance(value, str) or not value:
        raise ReleaseError(f"malformed {label}: field '{key}' must be a non-empty string")
    return value


def _get_str_list(data: dict, key: str, label: str) -> list[str]:
    value = data.get(key)
    if not isinstance(value, list) or any(
        not isinstance(item, str) or not item for item in value
    ):
        raise ReleaseError(
            f"malformed {label}: field '{key}' must be a list of strings"
        )
    return value


def _assert_no_format_time_fields(value: object, where: str = "attestation") -> None:
    if isinstance(value, dict):
        for key, item in value.items():
            if key in FB_FORMAT_KEYS:
                raise ReleaseError(
                    f"{where}: nondeterministic field {key!r} is forbidden"
                )
            _assert_no_format_time_fields(item, f"{where}.{key}")
    elif isinstance(value, list):
        for idx, item in enumerate(value):
            _assert_no_format_time_fields(item, f"{where}[{idx}]")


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
    path.write_bytes(canonical_json_bytes(data))


def validate_proof_audit(root: Path, path: Path) -> tuple[dict, str]:
    """Validate a proof-audit report against the current proof tree."""
    data = _require_json_object(path, "proof audit artifact")
    label = f"proof audit {path.name}"
    if _get_int(data, "schema_version", label) != 1:
        raise ReleaseError(f"{label}: schema_version must be 1")
    if data.get("kind") != "proof-audit-report":
        raise ReleaseError(f"{label}: kind must be 'proof-audit-report'")
    if not _get_bool(data, "ok", label):
        raise ReleaseError(f"{label}: audit reports ok=false")
    errors = data.get("errors")
    if not isinstance(errors, list) or errors:
        raise ReleaseError(f"{label}: audit errors must be an empty list")

    modules = _get_dict(data, "modules", label)
    module_count = _get_int(modules, "count", f"{label}.modules")
    if module_count <= 0:
        raise ReleaseError(f"{label}: module count must be positive")
    compile_order = modules.get("compile_order")
    if not isinstance(compile_order, list) or len(compile_order) != module_count:
        raise ReleaseError(
            f"{label}: compile_order must contain exactly {module_count} modules"
        )

    manifest = _get_dict(data, "manifest", label)
    theorem_count = _get_int(manifest, "theorem_count", f"{label}.manifest")
    verified = _get_int(manifest, "verified", f"{label}.manifest")
    if theorem_count <= 0 or verified != theorem_count:
        raise ReleaseError(
            f"{label}: manifest must verify all theorems "
            f"({verified}/{theorem_count})"
        )
    if manifest.get("violations") != []:
        raise ReleaseError(f"{label}: manifest violations must be empty")

    forbidden = _get_dict(data, "forbidden_token_scan", label)
    tokens = _get_str_list(forbidden, "tokens", f"{label}.forbidden_token_scan")
    if not tokens:
        raise ReleaseError(f"{label}: forbidden token list is empty")
    if forbidden.get("violations") != []:
        raise ReleaseError(f"{label}: forbidden-token violations must be empty")

    kernel = _get_dict(data, "kernel_axiom_audit", label)
    if not _get_bool(kernel, "executed", f"{label}.kernel_axiom_audit"):
        raise ReleaseError(f"{label}: kernel axiom audit was not executed")
    if kernel.get("violations") != []:
        raise ReleaseError(f"{label}: kernel axiom violations must be empty")
    allowed = sorted(
        _get_str_list(kernel, "allowed_axioms", f"{label}.kernel_axiom_audit")
    )
    if not set(allowed) <= {"propext", "Classical.choice", "Quot.sound"}:
        raise ReleaseError(f"{label}: nonstandard allowed axiom declared")
    results = kernel.get("results")
    if not isinstance(results, list) or len(results) != theorem_count:
        raise ReleaseError(
            f"{label}: kernel axiom results must cover {theorem_count} theorems"
        )
    for result in results:
        if not isinstance(result, dict):
            raise ReleaseError(f"{label}: malformed kernel axiom result")
        if not _get_bool(result, "ok", f"{label}.kernel_axiom_audit.result"):
            raise ReleaseError(f"{label}: kernel axiom result failed")
        axioms = _get_str_list(
            result, "axioms", f"{label}.kernel_axiom_audit.result"
        )
        if not set(axioms) <= set(allowed):
            raise ReleaseError(f"{label}: theorem uses disallowed axiom")

    toolchain = _get_dict(data, "lean_toolchain", label)
    pin_path = root / "proofs" / "lean" / "lean-toolchain"
    if pin_path.is_file():
        pin = pin_path.read_text(encoding="utf-8").strip()
    else:
        raise ReleaseError("missing Lean toolchain pin: proofs/lean/lean-toolchain")
    pin_match = re.match(r"^leanprover/lean4:v([0-9][0-9A-Za-z.+-]*)$", pin)
    if not pin_match:
        raise ReleaseError(f"unsupported Lean toolchain pin format: {pin!r}")
    pinned = _get_str(toolchain, "pinned", f"{label}.lean_toolchain")
    if pinned != pin:
        raise ReleaseError(
            f"{label}: pinned Lean toolchain {pinned!r} does not match {pin!r}"
        )
    version_text = _get_str(toolchain, "version", f"{label}.lean_toolchain")
    pinned_version = pin_match.group(1)
    if not re.search(rf"\bversion {re.escape(pinned_version)}\b", version_text):
        raise ReleaseError(
            f"{label}: detected Lean version {version_text!r} does not match "
            f"pin {pinned_version!r}"
        )

    recorded_tree = data.get("proof_source_sha256")
    if not isinstance(recorded_tree, str) or not re.fullmatch(
        r"[0-9a-f]{64}", recorded_tree
    ):
        raise ReleaseError(
            f"{label}: missing deterministic proof_source_sha256 digest"
        )
    current_tree = proof_source_sha256(root)
    if recorded_tree != current_tree:
        raise ReleaseError(
            f"{label}: stale proof audit digest {recorded_tree} != current "
            f"proof tree {current_tree}"
        )

    coverage_counts: dict[str, int] = {}
    coverage = data.get("coverage_matrix")
    if isinstance(coverage, dict) and isinstance(coverage.get("status_counts"), dict):
        counts = coverage["status_counts"]
        if any(
            not isinstance(k, str) or type(v) is not int
            for k, v in counts.items()
        ):
            raise ReleaseError(f"{label}: malformed coverage status_counts")
        coverage_counts = {k: counts[k] for k in sorted(counts)}

    audit_summary = {
        "report_sha256": sha256_file(path),
        "ok": True,
        "modules": module_count,
        "theorems_total": theorem_count,
        "theorems_verified": verified,
        "forbidden_token_files": len(_get_str_list(
            forbidden, "files", f"{label}.forbidden_token_scan"
        )),
        "forbidden_token_violations": 0,
        "kernel_axiom_audit": {
            "executed": True,
            "results": len(results),
            "violations": 0,
        },
        "coverage_status_counts": coverage_counts,
    }
    proofs = {
        "source_sha256": recorded_tree,
        "toolchain": {
            "pinned": pinned,
            "version": pinned_version,
        },
        "audit": audit_summary,
    }
    return proofs, sha256_file(path)


def validate_target_matrix(root: Path, path: Path) -> tuple[dict, str]:
    data = _require_json_object(path, "target matrix")
    label = f"target matrix {path.name}"
    if _get_int(data, "schema_version", label) != 1:
        raise ReleaseError(f"{label}: schema_version must be 1")
    if data.get("kind") != TARGET_MATRIX_KIND:
        raise ReleaseError(f"{label}: kind must be '{TARGET_MATRIX_KIND}'")
    supported_raw = data.get("supported_targets")
    excluded_raw = data.get("excluded_targets")
    if not isinstance(supported_raw, list) or not supported_raw:
        raise ReleaseError(f"{label}: supported_targets must be non-empty")
    if not isinstance(excluded_raw, list) or not excluded_raw:
        raise ReleaseError(f"{label}: excluded_targets must be non-empty")

    supported: list[dict] = []
    seen: set[str] = set()
    for entry in supported_raw:
        if not isinstance(entry, dict):
            raise ReleaseError(f"{label}: supported target must be an object")
        ident = _get_str(entry, "id", f"{label}.supported")
        if ident in seen:
            raise ReleaseError(f"{label}: duplicate target id {ident!r}")
        seen.add(ident)
        os_name = _get_str(entry, "os", f"{label}.supported[{ident}]")
        arch = _get_str(entry, "arch", f"{label}.supported[{ident}]")
        abi = _get_str(entry, "abi", f"{label}.supported[{ident}]")
        obj = _get_str(entry, "object_format", f"{label}.supported[{ident}]")
        status = _get_str(entry, "status", f"{label}.supported[{ident}]")
        claim = _get_bool(entry, "safety_claim", f"{label}.supported[{ident}]")
        if ident not in EXPECTED_SUPPORTED_TARGETS:
            raise ReleaseError(
                f"{label}: target {ident!r} is not an approved supported target"
            )
        if os_name != "linux" or obj != "elf64":
            raise ReleaseError(
                f"{label}: supported target {ident!r} must be Linux ELF64"
            )
        if arch != EXPECTED_SUPPORTED_TARGETS[ident]:
            raise ReleaseError(
                f"{label}: supported target {ident!r} has wrong arch {arch!r}"
            )
        if status != "supported" or not claim:
            raise ReleaseError(
                f"{label}: supported target {ident!r} must declare supported "
                "status and safety_claim=true"
            )
        supported.append({
            "id": ident,
            "os": os_name,
            "arch": arch,
            "abi": abi,
            "object_format": obj,
            "status": status,
            "safety_claim": claim,
        })
    if {item["id"] for item in supported} != set(EXPECTED_SUPPORTED_TARGETS):
        raise ReleaseError(
            f"{label}: supported target set must be exactly "
            + ", ".join(sorted(EXPECTED_SUPPORTED_TARGETS))
        )

    excluded: list[dict] = []
    excluded_os: set[str] = set()
    for entry in excluded_raw:
        if not isinstance(entry, dict):
            raise ReleaseError(f"{label}: excluded target must be an object")
        ident = _get_str(entry, "id", f"{label}.excluded")
        if ident in seen:
            raise ReleaseError(
                f"{label}: duplicate or supported id in exclusions {ident!r}"
            )
        seen.add(ident)
        os_name = _get_str(entry, "os", f"{label}.excluded[{ident}]")
        arch = _get_str(entry, "arch", f"{label}.excluded[{ident}]")
        obj = _get_str(entry, "object_format", f"{label}.excluded[{ident}]")
        status = _get_str(entry, "status", f"{label}.excluded[{ident}]")
        claim = _get_bool(entry, "safety_claim", f"{label}.excluded[{ident}]")
        reason = _get_str(entry, "reason", f"{label}.excluded[{ident}]")
        if status != "excluded" or claim:
            raise ReleaseError(
                f"{label}: excluded target {ident!r} must declare excluded "
                "status and safety_claim=false"
            )
        if os_name == "linux" and arch in {"x86_64", "aarch64"} and \
                obj == "elf64":
            raise ReleaseError(
                f"{label}: excluded target {ident!r} overlaps supported Linux "
                "ELF64 claim"
            )
        excluded_os.add(os_name)
        excluded.append({
            "id": ident,
            "os": os_name,
            "arch": arch,
            "object_format": obj,
            "status": status,
            "safety_claim": claim,
            "reason": reason,
        })
    if not REQUIRED_EXCLUDED_OS <= excluded_os:
        missing = sorted(REQUIRED_EXCLUDED_OS - excluded_os)
        raise ReleaseError(
            f"{label}: missing explicit exclusions for "
            + ", ".join(missing)
        )
    supported.sort(key=lambda item: item["id"])
    excluded.sort(key=lambda item: item["id"])
    normalized = {
        "schema_version": TARGET_MATRIX_SCHEMA_VERSION,
        "kind": TARGET_MATRIX_KIND,
        "supported_targets": supported,
        "excluded_targets": excluded,
    }
    declaration_digest = sha256_bytes(canonical_json_bytes(normalized))
    matrix = {
        "declaration_sha256": declaration_digest,
        "supported_targets": supported,
        "excluded_targets": excluded,
    }
    return matrix, declaration_digest


def validate_benchmark_receipt(
    root: Path,
    role: str,
    path: Path,
    expected_kind: str,
    expected_status_kind: str | None,
) -> dict:
    data = _require_json_object(path, f"benchmark receipt ({role})")
    label = f"benchmark receipt {path.name} ({role})"
    if _get_int(data, "schema_version", label) != 1:
        raise ReleaseError(f"{label}: schema_version must be 1")
    if data.get("kind") != expected_kind:
        raise ReleaseError(
            f"{label}: kind must be {expected_kind!r}, got {data.get('kind')!r}"
        )
    if not _get_bool(data, "ok", label):
        raise ReleaseError(f"{label}: receipt reports ok=false")
    status_summary: dict = {
        "ok": True,
        "kind": data.get("kind"),
        "mode": data.get("mode"),
        "seed": data.get("seed"),
    }
    if expected_status_kind is not None:
        status = _get_dict(data, "status", label)
        if _get_int(status, "schema_version", f"{label}.status") != 1:
            raise ReleaseError(f"{label}: status schema_version must be 1")
        if status.get("kind") != expected_status_kind:
            raise ReleaseError(
                f"{label}: status kind must be {expected_status_kind!r}"
            )
        if not _get_bool(status, "ok", f"{label}.status"):
            raise ReleaseError(f"{label}: status reports ok=false")
        for field in ("all_tools_available", "all_versions_pinned", "parity_ok"):
            if not _get_bool(status, field, f"{label}.status"):
                raise ReleaseError(f"{label}: status.{field} must be true")
        status_summary["kind"] = expected_status_kind
        status_summary["all_tools_available"] = True
        status_summary["all_versions_pinned"] = True
        status_summary["parity_ok"] = True
        if role == "compile-bench":
            scenarios = _get_dict(status, "scenarios_ok", f"{label}.status")
            if not scenarios or any(value is not True for value in scenarios.values()):
                raise ReleaseError(f"{label}: scenario results must all be ok")
            if not _get_bool(status, "scaling_ok", f"{label}.status"):
                raise ReleaseError(f"{label}: status.scaling_ok must be true")
        if role == "runtime-bench":
            workloads = _get_dict(status, "workloads_ok", f"{label}.status")
            if not workloads or any(value is not True for value in workloads.values()):
                raise ReleaseError(f"{label}: workload results must all be ok")
            gate = data.get("gate")
            if isinstance(gate, dict) and gate.get("requested") is True and \
                    gate.get("ok") is not True:
                raise ReleaseError(f"{label}: requested budget gate failed")
            status_summary["allocation_probe_ok"] = _get_bool(
                status, "allocation_probe_ok", f"{label}.status"
            )
    if role == "perf-gate":
        if data.get("mode") != "check":
            raise ReleaseError(f"{label}: perf-gate receipt mode must be 'check'")
        if data.get("timing_gating") is not False:
            raise ReleaseError(f"{label}: timing_gating must be false")
        comparison = _get_dict(data, "comparison", label)
        if not _get_bool(comparison, "ok", f"{label}.comparison"):
            raise ReleaseError(f"{label}: comparison reports ok=false")
        if comparison.get("failures") != []:
            raise ReleaseError(f"{label}: comparison failures must be empty")
        status_summary["kind"] = "perf-gate"
        status_summary["timing_gating"] = False
    return {
        "id": role,
        "kind": expected_kind,
        "file": _input_display(root, path),
        "sha256": sha256_file(path),
        "size": path.stat().st_size,
        "status": status_summary,
    }


def load_attestation_inputs(root: Path, args: argparse.Namespace
                            ) -> tuple[dict, dict, list[dict]]:
    proof_path = _resolve_input(
        root, getattr(args, "proof_audit", None) or DEFAULT_PROOF_AUDIT
    )
    matrix_path = _resolve_input(
        root, getattr(args, "target_matrix", None) or DEFAULT_TARGET_MATRIX
    )
    proofs, _proof_digest = validate_proof_audit(root, proof_path)
    matrix, _matrix_digest = validate_target_matrix(root, matrix_path)
    receipts = [
        ("compile-bench", "compile-bench", "compile-bench-status",
         getattr(args, "compile_bench_receipt", None) or DEFAULT_COMPILE_RECEIPT),
        ("runtime-bench", "runtime-bench", "runtime-bench-status",
         getattr(args, "runtime_bench_receipt", None) or DEFAULT_RUNTIME_RECEIPT),
        ("perf-gate", "perf-gate", None,
         getattr(args, "perf_gate_receipt", None) or DEFAULT_PERF_GATE_RECEIPT),
    ]
    benchmarks = []
    for role, expected_kind, status_kind, configured in receipts:
        receipt_path = _resolve_input(root, configured)
        benchmarks.append(
            validate_benchmark_receipt(
                root, role, receipt_path, expected_kind, status_kind
            )
        )
    benchmarks.sort(key=lambda item: item["id"])
    return proofs, matrix, benchmarks


def build_attestation(
    version: str,
    commit: str,
    dirty: bool,
    proofs: dict,
    target_matrix: dict,
    benchmarks: list[dict],
    source_name: str,
    source_sha256: str,
    source_tree_sha256: str,
    binary_name: str,
    binary_sha256: str,
    compiler_archive_path: str,
    compiler_binary_sha256: str,
    compiler_binary_size: int,
    spdx_name: str,
    spdx_sha256: str,
    cdx_name: str,
    cdx_sha256: str,
    prov_name: str,
    prov_sha256: str,
    checksum_covers: list[str],
) -> dict:
    attestation = {
        "schema_version": ATTESTATION_SCHEMA_VERSION,
        "kind": ATTESTATION_KIND,
        "project": "lang",
        "version": version,
        "commit": commit,
        "dirty": dirty,
        "proofs": {
            "commit": commit,
            **proofs,
        },
        "target_matrix": target_matrix,
        "benchmarks": benchmarks,
        "release": {
            "source_archive": {
                "name": source_name,
                "sha256": source_sha256,
            },
            "source_tree_sha256": source_tree_sha256,
            "binary_archive": {
                "name": binary_name,
                "sha256": binary_sha256,
            },
            "compiler": {
                "archive_path": compiler_archive_path,
                "binary_sha256": compiler_binary_sha256,
                "binary_size": compiler_binary_size,
            },
            "sbom": {
                "spdx": {"name": spdx_name, "sha256": spdx_sha256},
                "cyclonedx": {"name": cdx_name, "sha256": cdx_sha256},
            },
            "provenance": {"name": prov_name, "sha256": prov_sha256},
            "checksums": {
                "name": "SHA256SUMS",
                "algorithm": "SHA-256",
                "covers": sorted(checksum_covers),
            },
        },
    }
    _assert_no_format_time_fields(attestation)
    return attestation


def render_attestation_text(attestation: dict) -> bytes:
    """Render a deterministic canonical text statement from attestation JSON."""
    json_digest = sha256_bytes(canonical_json_bytes(attestation))
    proofs = attestation["proofs"]
    audit = proofs["audit"]
    matrix = attestation["target_matrix"]
    release = attestation["release"]
    lines = [
        "lang formal-artifact release attestation v1",
        f"version: {attestation['version']}",
        f"commit: {attestation['commit']}",
        f"dirty: {str(attestation['dirty']).lower()}",
        f"proof-commit: {proofs['commit']}",
        f"proof-source-sha256: {proofs['source_sha256']}",
        f"lean-toolchain-pinned: {proofs['toolchain']['pinned']}",
        f"lean-toolchain-version: {proofs['toolchain']['version']}",
        f"proof-audit-sha256: {audit['report_sha256']}",
        f"proof-audit-ok: {str(audit['ok']).lower()}",
        f"proof-modules: {audit['modules']}",
        f"proof-theorems: {audit['theorems_verified']}/{audit['theorems_total']}",
        "proof-forbidden-token-violations: "
        f"{audit['forbidden_token_violations']}",
        "proof-kernel-axiom-executed: "
        f"{str(audit['kernel_axiom_audit']['executed']).lower()}",
        "proof-kernel-axiom-results: "
        f"{audit['kernel_axiom_audit']['results']}",
        "proof-kernel-axiom-violations: "
        f"{audit['kernel_axiom_audit']['violations']}",
        f"target-matrix-sha256: {matrix['declaration_sha256']}",
        "supported-targets: "
        + ",".join(item["id"] for item in matrix["supported_targets"]),
        "excluded-targets: "
        + ",".join(item["id"] for item in matrix["excluded_targets"]),
        f"source-archive: {release['source_archive']['name']} "
        f"sha256={release['source_archive']['sha256']}",
        f"source-tree-sha256: {release['source_tree_sha256']}",
        f"binary-archive: {release['binary_archive']['name']} "
        f"sha256={release['binary_archive']['sha256']}",
        f"compiler-binary: {release['compiler']['archive_path']} "
        f"sha256={release['compiler']['binary_sha256']} "
        f"size={release['compiler']['binary_size']}",
        f"sbom-spdx: {release['sbom']['spdx']['name']} "
        f"sha256={release['sbom']['spdx']['sha256']}",
        f"sbom-cyclonedx: {release['sbom']['cyclonedx']['name']} "
        f"sha256={release['sbom']['cyclonedx']['sha256']}",
        f"provenance: {release['provenance']['name']} "
        f"sha256={release['provenance']['sha256']}",
        f"checksums: {release['checksums']['name']} "
        f"algorithm={release['checksums']['algorithm']} "
        f"covers={len(release['checksums']['covers'])}",
    ]
    for bench in attestation["benchmarks"]:
        lines.append(
            f"benchmark-{bench['id']}: {bench['file']} "
            f"sha256={bench['sha256']} ok=true "
            f"kind={bench['status']['kind']}"
        )
    lines.append(f"attestation-json-sha256: {json_digest}")
    return ("\n".join(lines) + "\n").encode("utf-8")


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
    proofs, target_matrix, benchmarks = load_attestation_inputs(root, args)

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
    att_json_name = f"{prefix}.attestation.json"
    att_text_name = f"{prefix}.attestation.txt"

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

    source_tree_sha = sha256_bytes(
        "\n".join(
            f"{name}:{digest}" for name, digest in sorted(source_inv.items())
        ).encode()
    )
    provenance = {
        "schema_version": 1,
        "predicateType": "https://slsa.dev/provenance/v1",
        "project": "lang",
        "version": version,
        "commit": commit,
        "dirty": dirty,
        "source_date_epoch": epoch,
        "created": epoch_iso(epoch),
        "source_tree_sha256": source_tree_sha,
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

    compiler_path = f"{prefix}/bin/lang"
    compiler_size = next(
        len(data) for name, data, _mode in binary_entries
        if name == compiler_path
    )
    base_checksum_names = [
        source_name, binary_name, spdx_name, cdx_name, prov_name,
        att_json_name, att_text_name,
    ]
    if signer is not None:
        sig_suffix = ".minisig" if signer.method == "minisign" else ".asc"
        expected_signed = [name + sig_suffix for name in base_checksum_names]
        if not set(signed_names) <= set(expected_signed):
            raise ReleaseError("internal signing bookkeeping mismatch")
        expected_checksum_names = sorted(
            set(signed_names) | set(expected_signed) | set(base_checksum_names)
        )
    else:
        expected_checksum_names = sorted(base_checksum_names)

    attestation = build_attestation(
        version=version,
        commit=commit,
        dirty=dirty,
        proofs=proofs,
        target_matrix=target_matrix,
        benchmarks=benchmarks,
        source_name=source_name,
        source_sha256=artifact_hashes[source_name],
        source_tree_sha256=source_tree_sha,
        binary_name=binary_name,
        binary_sha256=artifact_hashes[binary_name],
        compiler_archive_path=compiler_path,
        compiler_binary_sha256=binary_inv[compiler_path],
        compiler_binary_size=compiler_size,
        spdx_name=spdx_name,
        spdx_sha256=sha256_file(spdx_path),
        cdx_name=cdx_name,
        cdx_sha256=sha256_file(cdx_path),
        prov_name=prov_name,
        prov_sha256=sha256_file(prov_path),
        checksum_covers=expected_checksum_names,
    )
    att_json_path = out_dir / att_json_name
    att_text_path = out_dir / att_text_name
    att_json_path.write_bytes(canonical_json_bytes(attestation))
    att_text_path.write_bytes(render_attestation_text(attestation))
    if signer is not None:
        for path in (att_json_path, att_text_path):
            sig = signer.sign(path)
            signed_names.append(sig.name)

    checksum_names = base_checksum_names + [
        name for name in signed_names if name not in base_checksum_names
    ]
    checksum_names = sorted(set(checksum_names))
    if checksum_names != expected_checksum_names:
        raise ReleaseError("internal checksum coverage mismatch")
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
    print(f"release:   {att_json_name}")
    print(f"release:   {att_text_name}")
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


def _validate_attestation_document(
    out_dir: Path,
    version: str,
    prefix: str,
    sums: dict[str, str],
    source_files: dict[str, tuple[str, int]],
    binary_files: dict[str, tuple[str, int]],
    prov: dict,
    source_tar: Path,
    binary_tar: Path,
    spdx_path: Path,
    cdx_path: Path,
    prov_path: Path,
) -> list[str]:
    errors: list[str] = []
    att_json_path = out_dir / f"{prefix}.attestation.json"
    att_text_path = out_dir / f"{prefix}.attestation.txt"
    if not att_json_path.is_file() or not att_text_path.is_file():
        return errors
    try:
        att = json.loads(att_json_path.read_text(encoding="utf-8"))
    except (OSError, ValueError) as exc:
        return [f"attestation: invalid JSON: {exc}"]
    if not isinstance(att, dict):
        return ["attestation: root is not an object"]
    try:
        _assert_no_format_time_fields(att)
    except ReleaseError as exc:
        errors.append(str(exc))
    if att.get("schema_version") != ATTESTATION_SCHEMA_VERSION:
        errors.append("attestation: schema_version must be 1")
    if att.get("kind") != ATTESTATION_KIND:
        errors.append(f"attestation: kind must be {ATTESTATION_KIND!r}")
    if att.get("project") != "lang":
        errors.append("attestation: project must be 'lang'")
    if att.get("version") != version:
        errors.append("attestation: version mismatch")
    if not isinstance(att.get("commit"), str) or not att.get("commit"):
        errors.append("attestation: missing commit")
    if type(att.get("dirty")) is not bool:
        errors.append("attestation: dirty must be boolean")
    if prov:
        if att.get("commit") != prov.get("commit"):
            errors.append("attestation: commit does not match provenance")
        if att.get("dirty") != prov.get("dirty"):
            errors.append("attestation: dirty flag does not match provenance")

    proofs = att.get("proofs")
    if not isinstance(proofs, dict):
        errors.append("attestation: missing proofs object")
    else:
        if proofs.get("commit") != att.get("commit"):
            errors.append("attestation: proof commit does not match release commit")
        if not isinstance(proofs.get("source_sha256"), str) or not re.fullmatch(
            r"[0-9a-f]{64}", proofs["source_sha256"]
        ):
            errors.append("attestation: malformed proof source_sha256")
        toolchain = proofs.get("toolchain")
        if not isinstance(toolchain, dict) or not isinstance(
            toolchain.get("pinned"), str
        ) or not toolchain.get("pinned") or not isinstance(
            toolchain.get("version"), str
        ) or not toolchain.get("version"):
            errors.append("attestation: malformed Lean toolchain")
        audit = proofs.get("audit")
        if not isinstance(audit, dict):
            errors.append("attestation: missing proof audit summary")
        else:
            if not isinstance(audit.get("report_sha256"), str) or not re.fullmatch(
                r"[0-9a-f]{64}", audit["report_sha256"]
            ):
                errors.append("attestation: malformed proof audit digest")
            if audit.get("ok") is not True:
                errors.append("attestation: proof audit is not ok")
            modules = audit.get("modules")
            total = audit.get("theorems_total")
            verified = audit.get("theorems_verified")
            if type(modules) is not int or modules <= 0:
                errors.append("attestation: invalid proof module count")
            if type(total) is not int or total <= 0 or verified != total:
                errors.append("attestation: invalid proof theorem counts")
            if audit.get("forbidden_token_violations") != 0:
                errors.append("attestation: forbidden-token violations present")
            kernel = audit.get("kernel_axiom_audit")
            if not isinstance(kernel, dict):
                errors.append("attestation: missing kernel axiom summary")
            else:
                if kernel.get("executed") is not True:
                    errors.append("attestation: kernel axiom audit not executed")
                if kernel.get("violations") != 0:
                    errors.append("attestation: kernel axiom violations present")
                if kernel.get("results") != total:
                    errors.append(
                        "attestation: kernel axiom results do not cover theorems"
                    )

    matrix = att.get("target_matrix")
    if not isinstance(matrix, dict):
        errors.append("attestation: missing target_matrix")
    else:
        if not isinstance(matrix.get("declaration_sha256"), str) or not re.fullmatch(
            r"[0-9a-f]{64}", matrix["declaration_sha256"]
        ):
            errors.append("attestation: malformed target matrix digest")
        supported = matrix.get("supported_targets")
        excluded = matrix.get("excluded_targets")
        if not isinstance(supported, list) or not supported:
            errors.append("attestation: missing supported targets")
        else:
            supported_ids = []
            for entry in supported:
                if not isinstance(entry, dict) or not isinstance(entry.get("id"), str):
                    errors.append("attestation: malformed supported target")
                    continue
                supported_ids.append(entry["id"])
                if entry.get("status") != "supported" or entry.get("safety_claim") is not True:
                    errors.append(
                        f"attestation: supported target {entry['id']!r} has invalid claims"
                    )
                if entry.get("os") != "linux" or entry.get("object_format") != "elf64":
                    errors.append(
                        f"attestation: supported target {entry['id']!r} is not Linux ELF64"
                    )
            if sorted(supported_ids) != sorted(EXPECTED_SUPPORTED_TARGETS) or \
                    len(set(supported_ids)) != len(supported_ids):
                errors.append("attestation: supported target set does not match approved targets")
        if not isinstance(excluded, list) or not excluded:
            errors.append("attestation: missing excluded targets")
        else:
            excluded_os = set()
            for entry in excluded:
                if not isinstance(entry, dict) or not isinstance(entry.get("id"), str):
                    errors.append("attestation: malformed excluded target")
                    continue
                excluded_os.add(entry.get("os"))
                if entry.get("status") != "excluded" or entry.get("safety_claim") is not False:
                    errors.append(
                        f"attestation: excluded target {entry['id']!r} has invalid claims"
                    )
                if not isinstance(entry.get("reason"), str) or not entry.get("reason"):
                    errors.append(
                        f"attestation: excluded target {entry['id']!r} lacks a reason"
                    )
            if not REQUIRED_EXCLUDED_OS <= excluded_os:
                errors.append("attestation: missing darwin/windows exclusions")

    benchmarks = att.get("benchmarks")
    if not isinstance(benchmarks, list):
        errors.append("attestation: missing benchmarks list")
    else:
        seen_roles = set()
        for entry in benchmarks:
            if not isinstance(entry, dict):
                errors.append("attestation: malformed benchmark entry")
                continue
            role = entry.get("id")
            if role not in {"compile-bench", "runtime-bench", "perf-gate"}:
                errors.append(f"attestation: unknown benchmark role {role!r}")
                continue
            seen_roles.add(role)
            if not isinstance(entry.get("sha256"), str) or not re.fullmatch(
                r"[0-9a-f]{64}", entry["sha256"]
            ):
                errors.append(f"attestation: malformed benchmark digest for {role}")
            status = entry.get("status")
            if not isinstance(status, dict) or status.get("ok") is not True:
                errors.append(f"attestation: benchmark {role} is not ok")
        if seen_roles != {"compile-bench", "runtime-bench", "perf-gate"}:
            errors.append("attestation: incomplete benchmark receipt set")

    release = att.get("release")
    if not isinstance(release, dict):
        errors.append("attestation: missing release object")
    else:
        def check_ref(block: object, expected_name: str, path: Path,
                      label: str) -> None:
            if not isinstance(block, dict):
                errors.append(f"attestation: missing {label} reference")
                return
            if block.get("name") != expected_name:
                errors.append(f"attestation: {label} name mismatch")
            if path.is_file() and block.get("sha256") != sha256_file(path):
                errors.append(f"attestation: {label} digest mismatch")

        check_ref(release.get("source_archive"), source_tar.name, source_tar,
                  "source archive")
        check_ref(release.get("binary_archive"), binary_tar.name, binary_tar,
                  "binary archive")
        if prov and release.get("source_tree_sha256") != prov.get("source_tree_sha256"):
            errors.append("attestation: source tree hash mismatch")
        compiler = release.get("compiler")
        compiler_path = f"{prefix}/bin/lang"
        if not isinstance(compiler, dict):
            errors.append("attestation: missing compiler reference")
        else:
            if compiler.get("archive_path") != compiler_path:
                errors.append("attestation: compiler archive path mismatch")
            expected = binary_files.get(compiler_path)
            if expected is None or compiler.get("binary_sha256") != expected[0] \
                    or compiler.get("binary_size") != expected[1]:
                errors.append("attestation: compiler binary hash/size mismatch")
        sbom = release.get("sbom")
        if not isinstance(sbom, dict):
            errors.append("attestation: missing SBOM references")
        else:
            check_ref(sbom.get("spdx"), spdx_path.name, spdx_path, "SPDX SBOM")
            check_ref(sbom.get("cyclonedx"), cdx_path.name, cdx_path,
                      "CycloneDX SBOM")
        check_ref(release.get("provenance"), prov_path.name, prov_path,
                  "provenance")
        checksums = release.get("checksums")
        if not isinstance(checksums, dict):
            errors.append("attestation: missing checksum manifest reference")
        else:
            if checksums.get("name") != "SHA256SUMS":
                errors.append("attestation: checksum manifest name mismatch")
            if checksums.get("algorithm") != "SHA-256":
                errors.append("attestation: checksum manifest algorithm mismatch")
            covers = checksums.get("covers")
            if not isinstance(covers, list) or any(
                not isinstance(name, str) for name in covers
            ) or sorted(covers) != sorted(sums.keys()) or \
                    len(covers) != len(set(covers)):
                errors.append("attestation: checksum coverage mismatch")

    if att_text_path.is_file():
        try:
            expected_text = render_attestation_text(att)
            if att_text_path.read_bytes() != expected_text:
                errors.append("attestation: canonical text mismatch")
        except (KeyError, TypeError, ValueError) as exc:
            errors.append(f"attestation: cannot render canonical text: {exc}")
    return errors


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
    att_json_path = out_dir / f"{prefix}.attestation.json"
    att_text_path = out_dir / f"{prefix}.attestation.txt"

    for path in (source_tar, spdx_path, cdx_path, prov_path,
                 att_json_path, att_text_path):
        if not path.is_file():
            errors.append(f"missing required artifact: {path.name}")
    if len(binary_tars) != 1:
        errors.append(
            f"expected exactly one binary tarball for {version}, found {len(binary_tars)}"
        )
        return errors
    binary_tar = binary_tars[0]

    for path in (source_tar, binary_tar, spdx_path, cdx_path, prov_path,
                 att_json_path, att_text_path):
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
    prov: dict = {}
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

    errors.extend(_validate_attestation_document(
        out_dir, version, prefix, sums, source_files, binary_files, prov,
        source_tar, binary_tar, spdx_path, cdx_path, prov_path,
    ))

    if signing_method not in ("none", "minisign", "gpg"):
        errors.append(f"provenance: unknown signing method {signing_method!r}")
    elif signing_method != "none":
        suffix = ".minisig" if signing_method == "minisign" else ".asc"
        for path in (source_tar, binary_tar, spdx_path, cdx_path, prov_path,
                     att_json_path, att_text_path, sums_path):
            sig = Path(str(path) + suffix)
            if not sig.is_file() or sig.stat().st_size == 0:
                errors.append(f"missing {signing_method} signature: {sig.name}")
    return errors


def _diff_values(expected: object, actual: object, where: str,
                 out: list[str]) -> None:
    if type(expected) is not type(actual):
        out.append(f"{where}: expected {expected!r}, found {actual!r}")
        return
    if isinstance(expected, dict):
        for key in sorted(set(expected) | set(actual)):
            if key not in expected:
                out.append(f"{where}.{key}: unexpected field")
            elif key not in actual:
                out.append(f"{where}.{key}: missing field")
            else:
                _diff_values(expected[key], actual[key], f"{where}.{key}", out)
        return
    if isinstance(expected, list):
        if len(expected) != len(actual):
            out.append(
                f"{where}: expected {len(expected)} entries, found {len(actual)}"
            )
            return
        for idx, (exp_item, act_item) in enumerate(zip(expected, actual)):
            _diff_values(exp_item, act_item, f"{where}[{idx}]", out)
        return
    if expected != actual:
        out.append(f"{where}: expected {expected!r}, found {actual!r}")


def recompute_attestation_errors(
    out_dir: Path,
    version: str,
    root: Path,
    args: argparse.Namespace,
) -> list[str]:
    """Recompute the attestation from current formal inputs and bundle files."""
    out_dir = Path(out_dir).resolve()
    prefix = f"lang-{version}"
    try:
        proofs, matrix, benchmarks = load_attestation_inputs(root, args)
        prov_path = out_dir / f"{prefix}.provenance.json"
        prov = _require_json_object(prov_path, "provenance artifact")
        commit = prov.get("commit")
        dirty = prov.get("dirty")
        if not isinstance(commit, str) or not commit:
            raise ReleaseError("provenance artifact has no commit")
        if type(dirty) is not bool:
            raise ReleaseError("provenance artifact has no boolean dirty flag")
        source_tar = out_dir / f"{prefix}-source.tar.gz"
        binary_tars = sorted(
            p for p in out_dir.glob(f"{prefix}-*.tar.gz")
            if p.name != source_tar.name
        )
        if not source_tar.is_file() or len(binary_tars) != 1:
            raise ReleaseError("cannot locate source/binary tarballs for recompute")
        binary_tar = binary_tars[0]
        source_files, source_errors = _read_tar(source_tar)
        binary_files, binary_errors = _read_tar(binary_tar)
        if source_errors or binary_errors:
            raise ReleaseError(
                "cannot read tarballs for recompute: "
                + "; ".join(source_errors + binary_errors)
            )
        source_tree_sha = sha256_bytes(
            "\n".join(
                f"{name}:{digest}"
                for name, (digest, _size) in sorted(source_files.items())
            ).encode("utf-8")
        )
        compiler_path = f"{prefix}/bin/lang"
        if compiler_path not in binary_files:
            raise ReleaseError("binary tarball missing compiler for recompute")
        compiler_digest, compiler_size = binary_files[compiler_path]
        sums_path = out_dir / "SHA256SUMS"
        sums, sum_errors = _parse_checksums(sums_path)
        if sum_errors:
            raise ReleaseError("; ".join(sum_errors))
        spdx_path = out_dir / f"{prefix}.spdx.json"
        cdx_path = out_dir / f"{prefix}.cdx.json"
        expected = build_attestation(
            version=version,
            commit=commit,
            dirty=dirty,
            proofs=proofs,
            target_matrix=matrix,
            benchmarks=benchmarks,
            source_name=source_tar.name,
            source_sha256=sha256_file(source_tar),
            source_tree_sha256=source_tree_sha,
            binary_name=binary_tar.name,
            binary_sha256=sha256_file(binary_tar),
            compiler_archive_path=compiler_path,
            compiler_binary_sha256=compiler_digest,
            compiler_binary_size=compiler_size,
            spdx_name=spdx_path.name,
            spdx_sha256=sha256_file(spdx_path),
            cdx_name=cdx_path.name,
            cdx_sha256=sha256_file(cdx_path),
            prov_name=prov_path.name,
            prov_sha256=sha256_file(prov_path),
            checksum_covers=sorted(sums.keys()),
        )
        att_path = out_dir / f"{prefix}.attestation.json"
        actual = _require_json_object(att_path, "attestation artifact")
    except ReleaseError as exc:
        return [f"attestation recompute: {exc}"]
    diffs: list[str] = []
    _diff_values(expected, actual, "attestation", diffs)
    return [f"attestation recompute: {item}" for item in diffs]


def cmd_check(args: argparse.Namespace) -> int:
    out_dir = Path(args.dir)
    input_flags = {
        "proof_audit": args.proof_audit,
        "target_matrix": args.target_matrix,
        "compile_bench_receipt": args.compile_bench_receipt,
        "runtime_bench_receipt": args.runtime_bench_receipt,
        "perf_gate_receipt": args.perf_gate_receipt,
        "root": args.root,
    }
    if not args.recompute and any(value is not None for value in input_flags.values()):
        print(
            "release check: error: input flags require --recompute",
            file=sys.stderr,
        )
        return 2
    errors = validate_release(out_dir, version=args.version)
    if args.recompute:
        version = args.version
        if version is None:
            candidates = sorted(out_dir.glob("lang-*.provenance.json"))
            if len(candidates) == 1:
                try:
                    version = str(json.loads(
                        candidates[0].read_text(encoding="utf-8")
                    ).get("version", ""))
                except (OSError, ValueError):
                    version = None
        if not version:
            errors.append("attestation recompute: cannot determine release version")
        else:
            try:
                version = validate_version(version)
            except ReleaseError as exc:
                errors.append(f"attestation recompute: {exc}")
            else:
                root = (
                    Path(args.root).resolve()
                    if args.root is not None
                    else Path(__file__).resolve().parent.parent
                )
                errors.extend(
                    recompute_attestation_errors(out_dir, version, root, args)
                )
    if errors:
        for err in errors:
            print(f"release check: {err}", file=sys.stderr)
        return 1
    suffix = " with attestation recompute" if args.recompute else ""
    print(f"release check: OK ({out_dir.resolve()}){suffix}")
    return 0


def cmd_verify_inputs(args: argparse.Namespace) -> int:
    root = Path(args.root).resolve()
    try:
        proofs, matrix, benchmarks = load_attestation_inputs(root, args)
    except ReleaseError as exc:
        print(f"release verify-inputs: {exc}", file=sys.stderr)
        return 1
    audit = proofs["audit"]
    print(
        "release verify-inputs: OK "
        f"(proof modules={audit['modules']} "
        f"theorems={audit['theorems_verified']}/{audit['theorems_total']} "
        f"lean={proofs['toolchain']['version']}; "
        f"targets={len(matrix['supported_targets'])} supported/"
        f"{len(matrix['excluded_targets'])} excluded; "
        "benchmarks="
        + ",".join(item["id"] for item in benchmarks)
        + ")"
    )
    return 0


def _write_fixture_formal_artifacts(root: Path) -> None:
    proofs_dir = root / "proofs" / "lean"
    proofs_dir.mkdir(parents=True, exist_ok=True)
    (proofs_dir / "Abi.lean").write_text(
        "theorem fixture_true : True := trivial\n", encoding="utf-8"
    )
    pin = "leanprover/lean4:v4.10.0"
    (proofs_dir / "lean-toolchain").write_text(pin + "\n", encoding="utf-8")
    (proofs_dir / "proof-manifest.json").write_text(
        json.dumps({"schema_version": 1, "theorems": []}) + "\n",
        encoding="utf-8",
    )
    proof_tree = proof_source_sha256(root)
    proof_report = {
        "schema_version": 1,
        "kind": "proof-audit-report",
        "ok": True,
        "errors": [],
        "proof_source_sha256": proof_tree,
        "lean_toolchain": {
            "pinned": pin,
            "version": "Lean (version 4.10.0, x86_64-linux)",
        },
        "modules": {
            "count": 1,
            "graph": [{"module": "Abi", "imports": []}],
            "compile_order": ["Abi"],
        },
        "forbidden_token_scan": {
            "files": ["Abi.lean"],
            "tokens": [
                "sorry", "admit", "axiom", "unsafe", "native_decide",
                "implemented_by",
            ],
            "violations": [],
        },
        "manifest": {
            "path": "proofs/lean/proof-manifest.json",
            "theorem_count": 2,
            "verified": 2,
            "violations": [],
        },
        "kernel_axiom_audit": {
            "executed": True,
            "allowed_axioms": ["Classical.choice", "Quot.sound", "propext"],
            "theorems": 2,
            "results": [
                {"theorem": "fixture_one", "module": "Abi",
                 "axioms": ["propext"], "ok": True},
                {"theorem": "fixture_two", "module": "Abi",
                 "axioms": [], "ok": True},
            ],
            "violations": [],
        },
        "theorem_graph": {
            "node_count": 2,
            "edge_count": 1,
            "nodes": [],
            "edges": [],
        },
        "coverage_matrix": {
            "entries": [{"task": "VER-TEST", "status": "infrastructure"}],
            "status_counts": {"infrastructure": 1},
        },
    }
    (root / "build" / "proof-audit.json").write_bytes(
        canonical_json_bytes(proof_report)
    )

    matrix = {
        "schema_version": 1,
        "kind": "release-target-matrix",
        "supported_targets": [
            {
                "id": "x86_64-linux-gnu", "os": "linux", "arch": "x86_64",
                "abi": "gnu", "object_format": "elf64",
                "status": "supported", "safety_claim": True,
            },
            {
                "id": "aarch64-linux-gnu", "os": "linux", "arch": "aarch64",
                "abi": "gnu", "object_format": "elf64",
                "status": "supported", "safety_claim": True,
            },
        ],
        "excluded_targets": [
            {
                "id": "x86_64-apple-darwin", "os": "darwin", "arch": "x86_64",
                "object_format": "macho", "status": "excluded",
                "safety_claim": False,
                "reason": "Mach-O/Darwin targets are excluded from claims.",
            },
            {
                "id": "x86_64-pc-windows-msvc", "os": "windows",
                "arch": "x86_64", "object_format": "pe",
                "status": "excluded", "safety_claim": False,
                "reason": "PE/Windows targets are excluded from claims.",
            },
        ],
    }
    matrix_path = root / "spec" / "target-matrix.json"
    matrix_path.parent.mkdir(parents=True, exist_ok=True)
    matrix_path.write_bytes(canonical_json_bytes(matrix))

    compile_receipt = {
        "schema_version": 1,
        "kind": "compile-bench",
        "ok": True,
        "mode": "quick",
        "seed": 1,
        "status": {
            "schema_version": 1,
            "kind": "compile-bench-status",
            "ok": True,
            "all_tools_available": True,
            "all_versions_pinned": True,
            "parity_ok": True,
            "scaling_ok": True,
            "scenarios_ok": {"single_clean": True},
        },
    }
    runtime_receipt = {
        "schema_version": 1,
        "kind": "runtime-bench",
        "ok": True,
        "mode": "quick",
        "seed": 1,
        "gate": {"requested": False, "ok": False},
        "status": {
            "schema_version": 1,
            "kind": "runtime-bench-status",
            "ok": True,
            "all_tools_available": True,
            "all_versions_pinned": True,
            "parity_ok": True,
            "allocation_probe_ok": True,
            "workloads_ok": {"hello": True},
        },
    }
    perf_receipt = {
        "schema_version": 1,
        "kind": "perf-gate",
        "mode": "check",
        "ok": True,
        "timing_gating": False,
        "comparison": {"ok": True, "rows": [], "failures": []},
    }
    for rel, payload in (
        (DEFAULT_COMPILE_RECEIPT, compile_receipt),
        (DEFAULT_RUNTIME_RECEIPT, runtime_receipt),
        (DEFAULT_PERF_GATE_RECEIPT, perf_receipt),
    ):
        path = root / rel
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(canonical_json_bytes(payload))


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
    _write_fixture_formal_artifacts(root)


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
        binary_name = f"lang-{version}-{sys.platform}-{os.uname().machine}.tar.gz"
        artifact_names = (
            f"lang-{version}-source.tar.gz",
            binary_name,
            f"lang-{version}.spdx.json",
            f"lang-{version}.cdx.json",
            f"lang-{version}.provenance.json",
            f"lang-{version}.attestation.json",
            f"lang-{version}.attestation.txt",
        )
        for name in (*artifact_names, "SHA256SUMS"):
            if not (out_a / name).is_file():
                raise ReleaseError(f"self-test: missing output {name}")
        for name in artifact_names:
            if (out_a / name).read_bytes() != (out_b / name).read_bytes():
                raise ReleaseError(f"self-test: output not deterministic: {name}")
        att = json.loads(
            (out_a / f"lang-{version}.attestation.json").read_text(encoding="utf-8")
        )
        try:
            _assert_no_format_time_fields(att)
        except ReleaseError as exc:
            raise ReleaseError(f"self-test: {exc}") from exc
        if att["proofs"]["audit"]["modules"] != 1 or \
                att["proofs"]["audit"]["theorems_verified"] != 2:
            raise ReleaseError("self-test: attestation proof summary mismatch")
        if len(att["target_matrix"]["supported_targets"]) != 2 or \
                len(att["target_matrix"]["excluded_targets"]) != 2:
            raise ReleaseError("self-test: attestation target matrix mismatch")
        results.append("deterministic tarballs/SBOM/provenance/attestation")

        # Explicit check subcommand plus recompute verification.
        _run(["check", str(out_a)])
        _run(["check", "--recompute", "--root", str(root), str(out_a)])
        _run(["verify-inputs", "--root", str(root)])
        results.append("attestation recompute positive")

        def _expect_fail(argv: list[str], label: str) -> None:
            proc = subprocess.run(
                [sys.executable, str(Path(__file__).resolve()), *argv],
                capture_output=True, text=True, check=False,
            )
            if proc.returncode == 0:
                raise ReleaseError(f"self-test: {label} was not rejected")

        # Validate a tampered checksum is detected.
        tampered = base / "out-tampered"
        shutil.copytree(out_a, tampered)
        sums = tampered / "SHA256SUMS"
        sums.write_text("0" * 64 + "  SHA256SUMS\n", encoding="utf-8")
        _expect_fail(["check", str(tampered)], "tampered checksum")
        results.append("tamper detection")

        # Tampered attestation JSON with refreshed checksums still fails
        # internal/canonical-text validation.
        tampered_att = base / "out-tampered-attestation"
        shutil.copytree(out_a, tampered_att)
        att_file = tampered_att / f"lang-{version}.attestation.json"
        att_data = json.loads(att_file.read_text(encoding="utf-8"))
        att_data["proofs"]["audit"]["theorems_verified"] = 999
        att_file.write_bytes(canonical_json_bytes(att_data))
        sums_lines = []
        for line in (tampered_att / "SHA256SUMS").read_text().splitlines():
            digest, name = line.split("  ", 1)
            sums_lines.append(f"{sha256_file(tampered_att / name)}  {name}")
        (tampered_att / "SHA256SUMS").write_text(
            "\n".join(sorted(sums_lines)) + "\n", encoding="utf-8"
        )
        _expect_fail(["check", str(tampered_att)], "tampered attestation")
        results.append("attestation internal/canonical-text validation")

        # Missing or malformed proof audit inputs fail loudly at build time.
        missing_root = base / "repo-missing-proof"
        shutil.copytree(root, missing_root)
        (missing_root / "build" / "proof-audit.json").unlink()
        _expect_fail([
            "--root", str(missing_root),
            "--binary", str(missing_root / "build" / "lang"),
            "--out-dir", str(base / "bad-missing-proof"),
            "--sign", "none", "--source-date-epoch", "0",
        ], "missing proof audit")

        malformed_root = base / "repo-malformed-proof"
        shutil.copytree(root, malformed_root)
        bad_proof = malformed_root / "build" / "proof-audit.json"
        bad_data = json.loads(bad_proof.read_text(encoding="utf-8"))
        bad_data["forbidden_token_scan"]["violations"] = [
            {"file": "Abi.lean", "line": 1, "token": "sorry"}
        ]
        bad_proof.write_bytes(canonical_json_bytes(bad_data))
        _expect_fail([
            "--root", str(malformed_root),
            "--binary", str(malformed_root / "build" / "lang"),
            "--out-dir", str(base / "bad-malformed-proof"),
            "--sign", "none", "--source-date-epoch", "0",
        ], "malformed proof audit")

        stale_proof_root = base / "repo-stale-proof"
        shutil.copytree(root, stale_proof_root)
        (stale_proof_root / "proofs" / "lean" / "Abi.lean").write_text(
            "theorem fixture_true : True := trivial\n-- edited after audit\n",
            encoding="utf-8",
        )
        _expect_fail([
            "--root", str(stale_proof_root),
            "--binary", str(stale_proof_root / "build" / "lang"),
            "--out-dir", str(base / "bad-stale-proof"),
            "--sign", "none", "--source-date-epoch", "0",
        ], "stale proof audit")
        results.append("missing/malformed/stale proof audit rejection")

        # Missing or failed benchmark receipts fail loudly.
        missing_bench_root = base / "repo-missing-bench"
        shutil.copytree(root, missing_bench_root)
        (missing_bench_root / DEFAULT_PERF_GATE_RECEIPT).unlink()
        _expect_fail([
            "--root", str(missing_bench_root),
            "--binary", str(missing_bench_root / "build" / "lang"),
            "--out-dir", str(base / "bad-missing-bench"),
            "--sign", "none", "--source-date-epoch", "0",
        ], "missing benchmark receipt")

        failed_bench_root = base / "repo-failed-bench"
        shutil.copytree(root, failed_bench_root)
        bad_bench = failed_bench_root / DEFAULT_COMPILE_RECEIPT
        bad_bench_data = json.loads(bad_bench.read_text(encoding="utf-8"))
        bad_bench_data["ok"] = False
        bad_bench.write_bytes(canonical_json_bytes(bad_bench_data))
        _expect_fail([
            "--root", str(failed_bench_root),
            "--binary", str(failed_bench_root / "build" / "lang"),
            "--out-dir", str(base / "bad-failed-bench"),
            "--sign", "none", "--source-date-epoch", "0",
        ], "failed benchmark receipt")
        results.append("missing/failed benchmark receipt rejection")

        # Mismatched target matrix is rejected at build and recompute time.
        matrix_root = base / "repo-mismatch-matrix"
        shutil.copytree(root, matrix_root)
        matrix_path = matrix_root / "spec" / "target-matrix.json"
        matrix_data = json.loads(matrix_path.read_text(encoding="utf-8"))
        matrix_data["excluded_targets"][0]["reason"] = "Changed claim reason."
        matrix_path.write_bytes(canonical_json_bytes(matrix_data))
        _expect_fail([
            "check", "--recompute", "--root", str(matrix_root), str(out_a),
        ], "mismatched target matrix recompute")

        invalid_matrix_root = base / "repo-invalid-matrix"
        shutil.copytree(root, invalid_matrix_root)
        invalid_matrix_path = invalid_matrix_root / "spec" / "target-matrix.json"
        invalid_matrix_data = json.loads(
            invalid_matrix_path.read_text(encoding="utf-8")
        )
        invalid_matrix_data["supported_targets"].append({
            "id": "x86_64-apple-darwin", "os": "darwin", "arch": "x86_64",
            "abi": "gnu", "object_format": "macho",
            "status": "supported", "safety_claim": True,
        })
        invalid_matrix_path.write_bytes(canonical_json_bytes(invalid_matrix_data))
        _expect_fail([
            "--root", str(invalid_matrix_root),
            "--binary", str(invalid_matrix_root / "build" / "lang"),
            "--out-dir", str(base / "bad-invalid-matrix"),
            "--sign", "none", "--source-date-epoch", "0",
        ], "unsupported target matrix claim")
        results.append("target matrix claim mismatch rejection")

        # Stale benchmark digest is rejected by recompute verification.
        stale_digest_root = base / "repo-stale-digest"
        shutil.copytree(root, stale_digest_root)
        stale_bench = stale_digest_root / DEFAULT_RUNTIME_RECEIPT
        stale_data = json.loads(stale_bench.read_text(encoding="utf-8"))
        stale_data["seed"] = 99
        stale_bench.write_bytes(canonical_json_bytes(stale_data))
        _expect_fail([
            "check", "--recompute", "--root", str(stale_digest_root), str(out_a),
        ], "stale benchmark digest recompute")
        results.append("stale digest rejection")

        # Missing attestation artifact is rejected by check.
        no_att = base / "out-no-attestation"
        shutil.copytree(out_a, no_att)
        (no_att / f"lang-{version}.attestation.json").unlink()
        _expect_fail(["check", str(no_att)], "missing attestation")
        results.append("missing attestation rejection")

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
            f"lang-{version}.attestation.json.minisig",
            f"lang-{version}.attestation.txt.minisig",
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


def _add_attestation_input_args(parser: argparse.ArgumentParser) -> None:
    parser.add_argument(
        "--proof-audit", default=None,
        help=f"proof-audit report path relative to root (default: {DEFAULT_PROOF_AUDIT})",
    )
    parser.add_argument(
        "--target-matrix", default=None,
        help=f"target-matrix declaration path relative to root (default: {DEFAULT_TARGET_MATRIX})",
    )
    parser.add_argument(
        "--compile-bench-receipt", default=None,
        help=f"compile benchmark receipt path (default: {DEFAULT_COMPILE_RECEIPT})",
    )
    parser.add_argument(
        "--runtime-bench-receipt", default=None,
        help=f"runtime benchmark receipt path (default: {DEFAULT_RUNTIME_RECEIPT})",
    )
    parser.add_argument(
        "--perf-gate-receipt", default=None,
        help=f"perf-gate receipt path (default: {DEFAULT_PERF_GATE_RECEIPT})",
    )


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
    _add_attestation_input_args(parser)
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
        parser.add_argument(
            "--recompute", action="store_true",
            help="recompute attestation from current formal inputs and compare",
        )
        parser.add_argument(
            "--root", default=None,
            help="source root for --recompute (default: this repository)",
        )
        _add_attestation_input_args(parser)
        args = parser.parse_args(argv[1:])
        return cmd_check(args)
    if argv and argv[0] == "verify-inputs":
        parser = argparse.ArgumentParser(prog="release.py verify-inputs")
        parser.add_argument(
            "--root", default=str(Path(__file__).resolve().parent.parent),
            help="repository root (default: this checkout)",
        )
        _add_attestation_input_args(parser)
        args = parser.parse_args(argv[1:])
        return cmd_verify_inputs(args)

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
