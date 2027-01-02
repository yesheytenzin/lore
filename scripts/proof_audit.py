#!/usr/bin/env python3
"""Deterministic Lean proof lint, manifest audit, kernel axiom audit,
theorem dependency graph, and proof coverage report for Lore.

The auditor scans every `proofs/lean/*.lean` module, rejects forbidden proof
tokens outside comments/strings, verifies the checked-in proof manifest against
the exact normalized theorem declarations, compiles every module with the
pinned Lean toolchain, runs `#print axioms` for the manifest's key theorems,
and writes a deterministic JSON report.

Only Python's standard library is required. Lean is resolved from an explicit
`--lean` path, `LEAN`/`LEAN_BIN`, the elan toolchain matching
`proofs/lean/lean-toolchain`, or `lean` on `PATH`; a version mismatch with the
pinned toolchain is a hard failure.
"""
from __future__ import annotations

import argparse
import concurrent.futures
import contextlib
import fcntl
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[1]
REPORT_DEFAULT = "build/proof-audit.json"
MANIFEST_PATH = "proofs/lean/proof-manifest.json"
TOOLCHAIN_PATH = "proofs/lean/lean-toolchain"
PROOFS_DIR = "proofs/lean"
SCHEMA_VERSION = 1
PROOF_CACHE_FORMAT = 1
PROOF_CACHE_DEFAULT_DIR = ".lang-cache/proof"
PROOF_CACHE_ENTRY_KIND = "proof-check-cache-entry"
PROOF_CACHE_RECEIPT_KIND = "proof-cache-receipt"
PROOF_CACHE_RECEIPT_SCHEMA = 1
# Lean invocations use explicit, deterministic flags and locale/environment.
LEAN_COMPILE_FLAGS: tuple[str, ...] = ()
LEAN_AUDIT_FLAGS: tuple[str, ...] = ()
LEAN_ENV_POLICY = {
    "LANG": "C",
    "LC_ALL": "C",
    "LEAN_PATH": ".",
}
REQUIRED_FORBIDDEN_TOKENS = (
    "sorry",
    "admit",
    "axiom",
    "unsafe",
    "native_decide",
    "implemented_by",
)
ALLOWED_STANDARD_AXIOMS = frozenset(
    {"propext", "Classical.choice", "Quot.sound"}
)
COVERAGE_STATUSES = frozenset(
    {"model-proved", "partial", "executable-only", "infrastructure", "not-proved"}
)
MODULE_RE = re.compile(r"^[A-Z][A-Za-z0-9_]*$")
THEOREM_NAME_RE = re.compile(r"^[A-Za-z_][A-Za-z0-9_'?!.]*$")
THEOREM_DECL_RE = re.compile(
    r"^[ \t]*(?:(?:private|protected)\s+)?(?:theorem|lemma)\s+"
    r"([A-Za-z_][A-Za-z0-9_'?!.]*)"
)
DECL_START_RE = re.compile(
    r"^(?:[ \t]*(?:(?:private|protected|noncomputable|partial)\s+)*"
    r"(?:theorem|lemma|def|abbrev|structure|inductive|class|instance|opaque|"
    r"axiom|example)\b|namespace\b|section\b|end\b|#)"
)
IDENT_RE = re.compile(r"[A-Za-z_][A-Za-z0-9_'?!.]*")


class AuditError(Exception):
    """A fail-loud audit error with a deterministic message."""


def _blank_slice(chars: list[str], start: int, end: int) -> None:
    for j in range(start, end):
        if chars[j] != "\n":
            chars[j] = " "


def mask_lean(text: str) -> tuple[str, str]:
    """Return (no_comments, code_only) views with identical length/newlines.

    `no_comments` masks `--` line comments and nested `/- ... -/` block
    comments while preserving strings; `code_only` additionally masks string
    and character literal contents so token scans only see Lean code.
    """
    n = len(text)
    no_comments = list(text)
    code_only = list(text)
    i = 0

    def mask(start: int, end: int, also_code: bool = True) -> None:
        _blank_slice(no_comments, start, end)
        if also_code:
            _blank_slice(code_only, start, end)

    while i < n:
        if text.startswith("--", i):
            j = text.find("\n", i)
            if j == -1:
                j = n
            mask(i, j)
            i = j
        elif text.startswith("/-", i):
            start = i
            depth = 1
            i += 2
            while i < n and depth > 0:
                if text.startswith("/-", i):
                    depth += 1
                    i += 2
                elif text.startswith("-/", i):
                    depth -= 1
                    i += 2
                else:
                    i += 1
            mask(start, i)
        elif text[i] == '"':
            start = i
            i += 1
            while i < n:
                if text[i] == "\\" and i + 1 < n:
                    i += 2
                elif text[i] == '"':
                    i += 1
                    break
                else:
                    i += 1
            # Keep string text in no_comments, hide it from token scans.
            _blank_slice(code_only, start, i)
        elif text[i] == "'":
            # Lean character literal (`'a'`, `'\n'`, `'\u{...}'`); an
            # identifier prime follows an identifier character instead.
            j = i + 1
            if j < n and text[j] == "\\":
                j += 2
                while j < n and text[j] != "'" and text[j] != "\n":
                    j += 1
            elif j < n and text[j] != "\n":
                j += 1
            if j < n and text[j] == "'":
                end = j + 1
                _blank_slice(code_only, i, end)
                i = end
            else:
                i += 1
        else:
            i += 1
    return "".join(no_comments), "".join(code_only)


def line_of(text: str, offset: int) -> int:
    return text.count("\n", 0, offset) + 1


def parse_imports(no_comments: str) -> list[str]:
    imports = []
    for line in no_comments.splitlines():
        m = re.match(r"^import\s+([A-Za-z_][A-Za-z0-9_.]*)\s*$", line)
        if m:
            imports.append(m.group(1).split(".")[-1])
    return imports


def find_header_end(code_only: str, start: int) -> int:
    """Find the top-level `:=` ending a theorem declaration header."""
    depth = 0
    i = start
    n = len(code_only)
    while i < n:
        c = code_only[i]
        if c in "([{⟨":
            depth += 1
        elif c in ")]}⟩":
            depth -= 1
        elif c == ":" and i + 1 < n and code_only[i + 1] == "=" and depth == 0:
            return i
        i += 1
    return -1


def extract_declarations(text: str) -> list[dict]:
    """Extract theorem/lemma declarations with namespace-qualified names."""
    no_comments, code_only = mask_lean(text)
    lines = code_only.splitlines(keepends=True)
    offsets = []
    pos = 0
    for line in lines:
        offsets.append(pos)
        pos += len(line)

    scopes: list[tuple[str, str]] = []
    namespace_stack: list[str] = []
    declarations: list[dict] = []
    decl_starts: list[int] = []

    for idx, line in enumerate(lines):
        stripped = line.rstrip("\r\n")
        off = offsets[idx]
        ns_m = re.match(r"^namespace\s+([A-Za-z_][A-Za-z0-9_.']*)\s*$", stripped)
        if ns_m:
            name = ns_m.group(1)
            scopes.append(("namespace", name))
            namespace_stack.append(name)
            decl_starts.append(off)
            continue
        if re.match(r"^section(?:\s+[A-Za-z_][A-Za-z0-9_.']*)?\s*$", stripped):
            scopes.append(("section", ""))
            decl_starts.append(off)
            continue
        if re.match(r"^mutual\s*$", stripped):
            scopes.append(("mutual", ""))
            decl_starts.append(off)
            continue
        if re.match(r"^end(?:\s+[A-Za-z_][A-Za-z0-9_.']*)?\s*$", stripped):
            if scopes:
                kind, _ = scopes.pop()
                if kind == "namespace" and namespace_stack:
                    namespace_stack.pop()
            decl_starts.append(off)
            continue
        m = THEOREM_DECL_RE.match(line)
        if m and not line[0].isspace():
            name = m.group(1)
            is_private = bool(re.match(r"^[ \t]*private\s+", line))
            is_protected = bool(re.match(r"^[ \t]*protected\s+", line))
            prefix = ".".join(namespace_stack)
            full_name = f"{prefix}.{name}" if prefix else name
            assign = find_header_end(code_only, off)
            if assign < 0:
                raise AuditError(
                    f"{full_name}: cannot find top-level ':=' in declaration"
                )
            signature = re.sub(r"\s+", " ", no_comments[off:assign]).strip()
            declarations.append(
                {
                    "module": None,
                    "name": name,
                    "full_name": full_name,
                    "private": is_private,
                    "protected": is_protected,
                    "signature": signature,
                    "offset": off,
                }
            )
            decl_starts.append(off)
            continue
        if DECL_START_RE.match(stripped):
            decl_starts.append(off)

    decl_starts = sorted(set(decl_starts))
    for decl in declarations:
        next_offsets = [o for o in decl_starts if o > decl["offset"]]
        end = next_offsets[0] if next_offsets else len(no_comments)
        # Use the code-only body for identifier references (strings/comments gone).
        body = code_only[decl["offset"] + len("theorem "):end]
        decl["tokens"] = sorted(set(IDENT_RE.findall(body)))
    return declarations


def load_module(root: Path, module: str) -> dict:
    path = root / PROOFS_DIR / f"{module}.lean"
    try:
        text = path.read_text(encoding="utf-8")
    except OSError as exc:
        raise AuditError(f"cannot read {path.relative_to(root)}: {exc}") from exc
    no_comments, code_only = mask_lean(text)
    decls = extract_declarations(text)
    for d in decls:
        d["module"] = module
    return {
        "module": module,
        "file": f"{PROOFS_DIR}/{module}.lean",
        "path": path,
        "text": text,
        "no_comments": no_comments,
        "code_only": code_only,
        "imports": parse_imports(no_comments),
        "declarations": decls,
    }


def resolve_lean(root: Path, explicit: str | None) -> tuple[str, str, str]:
    toolchain_file = root / TOOLCHAIN_PATH
    if not toolchain_file.is_file():
        raise AuditError(f"missing toolchain pin: {TOOLCHAIN_PATH}")
    pin = toolchain_file.read_text(encoding="utf-8").strip()
    m = re.match(r"^leanprover/lean4:v([0-9][0-9A-Za-z.+-]*)$", pin)
    if not m:
        raise AuditError(f"unsupported Lean toolchain pin format: {pin!r}")
    pinned_version = m.group(1)

    candidates: list[str] = []
    if explicit:
        candidates.append(explicit)
    env_lean = os.environ.get("LEAN_BIN") or os.environ.get("LEAN")
    if env_lean:
        candidates.append(env_lean)

    elan_home = Path(os.environ.get("ELAN_HOME", str(Path.home() / ".elan")))
    # elan stores `leanprover/lean4:v4.10.0` as `leanprover--lean4---v4.10.0`.
    elan_dir = pin.replace("/", "--").replace(":", "---")
    candidates.append(str(elan_home / "toolchains" / elan_dir / "bin" / "lean"))
    which_lean = shutil.which("lean")
    if which_lean:
        candidates.append(which_lean)

    tried = []
    for candidate in candidates:
        if not candidate:
            continue
        path = Path(candidate)
        if not path.is_file() or not os.access(path, os.X_OK):
            tried.append(candidate)
            continue
        try:
            proc = subprocess.run(
                [str(path), "--version"],
                text=True,
                stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT,
                env={**os.environ, "LANG": "C", "LC_ALL": "C"},
                timeout=30,
            )
        except (OSError, subprocess.TimeoutExpired) as exc:
            tried.append(f"{candidate} ({exc})")
            continue
        out = proc.stdout.strip()
        if proc.returncode == 0 and re.search(
            rf"\bversion {re.escape(pinned_version)}\b", out
        ):
            return str(path), pin, out
        tried.append(f"{candidate} ({out})")

    raise AuditError(
        f"pinned Lean toolchain {pin} not found; checked: " + ", ".join(tried)
    )


def proof_source_sha256(root: Path) -> str:
    """Deterministic SHA-256 over the proof tree inputs.

    Includes every ``proofs/lean/*.lean`` module plus the manifest and
    toolchain pin, relative to the repository root. Release attestations bind
    this digest so a proof-audit report cannot silently become stale.
    """
    import hashlib

    proofs_dir = root / PROOFS_DIR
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
            digest = hashlib.sha256(path.read_bytes()).hexdigest()
            lines.append(f"{rel}:{digest}")
    return hashlib.sha256("\n".join(lines).encode("utf-8")).hexdigest()


def _canonical_json_bytes(value: object) -> bytes:
    return json.dumps(
        value, sort_keys=True, separators=(",", ":"), ensure_ascii=True
    ).encode("utf-8")


def _pretty_json_bytes(value: object) -> bytes:
    return (json.dumps(value, indent=2, sort_keys=True) + "\n").encode("utf-8")


def _sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _atomic_write_bytes(path: Path, data: bytes) -> None:
    try:
        path.parent.mkdir(parents=True, exist_ok=True)
        fd, tmp_name = tempfile.mkstemp(
            prefix=f".{path.name}.", suffix=".tmp", dir=str(path.parent)
        )
    except OSError as exc:
        raise AuditError(f"cannot prepare cache write {path}: {exc}") from exc
    tmp_path = Path(tmp_name)
    try:
        with os.fdopen(fd, "wb") as handle:
            handle.write(data)
            handle.flush()
            os.fsync(handle.fileno())
        os.chmod(tmp_path, 0o644)
        os.replace(tmp_path, path)
        try:
            dir_fd = os.open(str(path.parent), os.O_RDONLY)
        except OSError:
            dir_fd = -1
        if dir_fd >= 0:
            try:
                os.fsync(dir_fd)
            finally:
                os.close(dir_fd)
    except OSError as exc:
        try:
            tmp_path.unlink()
        except OSError:
            pass
        raise AuditError(f"cannot write cache file {path}: {exc}") from exc


@contextlib.contextmanager
def _cache_lock(cache_dir: Path, exclusive: bool):
    try:
        cache_dir.mkdir(parents=True, exist_ok=True)
        lock_path = cache_dir / ".lock"
        fd = os.open(str(lock_path), os.O_CREAT | os.O_RDWR, 0o644)
    except OSError as exc:
        raise AuditError(f"cannot open proof cache lock in {cache_dir}: {exc}") from exc
    try:
        fcntl.flock(fd, fcntl.LOCK_EX if exclusive else fcntl.LOCK_SH)
        yield
    except OSError as exc:
        raise AuditError(f"cannot lock proof cache in {cache_dir}: {exc}") from exc
    finally:
        try:
            fcntl.flock(fd, fcntl.LOCK_UN)
        except OSError:
            pass
        os.close(fd)


def proof_cache_key_inputs(
    root: Path, static: dict, pin: str, version_line: str
) -> dict:
    """Deterministic content-addressed cache key inputs.

    Includes the full proof-tree hash, per-file Lean source hash, manifest hash,
    pinned/detected toolchain identity, Lean flags/locale, and the ordered
    module dependency closure with per-module source digests.
    """
    proofs_dir = root / PROOFS_DIR
    lean_lines: list[str] = []
    if proofs_dir.is_dir():
        for path in sorted(
            p for p in proofs_dir.glob("*.lean")
            if p.is_file() and not p.is_symlink()
        ):
            rel = path.relative_to(root).as_posix()
            lean_lines.append(
                f"{rel}:{_sha256_bytes(path.read_bytes())}"
            )
    manifest_bytes = (root / MANIFEST_PATH).read_bytes()
    closure = []
    for mod in static["compile_order"]:
        module = static["modules"][mod]
        source = module["path"]
        closure.append(
            {
                "module": mod,
                "sha256": _sha256_bytes(source.read_bytes()),
                "imports": sorted(module["imports"]),
            }
        )
    return {
        "cache_format": PROOF_CACHE_FORMAT,
        "audit_script_sha256": _sha256_bytes(
            Path(__file__).resolve().read_bytes()
        ),
        "proof_source_sha256": static["report"]["proof_source_sha256"],
        "lean_sources_sha256": _sha256_bytes(
            "\n".join(lean_lines).encode("utf-8")
        ),
        "manifest_sha256": _sha256_bytes(manifest_bytes),
        "toolchain_pin": pin,
        "toolchain_version": version_line,
        "lean_flags": list(LEAN_COMPILE_FLAGS),
        "lean_audit_flags": list(LEAN_AUDIT_FLAGS),
        "lean_env": dict(sorted(LEAN_ENV_POLICY.items())),
        "module_dependency_closure": closure,
        "module_dependency_closure_sha256": _sha256_bytes(
            _canonical_json_bytes(closure)
        ),
    }


def proof_cache_key(key_inputs: dict) -> str:
    return _sha256_bytes(_canonical_json_bytes(key_inputs))


def validate_cached_audit(
    audit: object, manifest: dict, expected_by_name: dict
) -> str | None:
    """Return a failure reason when a cached kernel audit is not trustworthy."""
    if not isinstance(audit, dict):
        return "invalid-payload"
    if set(audit) != {
        "executed",
        "allowed_axioms",
        "theorems",
        "results",
        "violations",
    }:
        return "invalid-payload"
    if audit.get("executed") is not True:
        return "invalid-payload"
    allowed = sorted(manifest["allowed_axioms"])
    if audit.get("allowed_axioms") != allowed:
        return "invalid-payload"
    if audit.get("theorems") != len(expected_by_name):
        return "invalid-payload"
    if audit.get("violations") != []:
        return "invalid-payload"
    results = audit.get("results")
    if not isinstance(results, list) or len(results) != len(expected_by_name):
        return "invalid-payload"
    seen: set[str] = set()
    ordered = True
    prev: tuple[str, str] | None = None
    for row in results:
        if not isinstance(row, dict) or set(row) != {
            "theorem",
            "module",
            "axioms",
            "ok",
        }:
            return "invalid-payload"
        theorem = row.get("theorem")
        module = row.get("module")
        axioms = row.get("axioms")
        if not isinstance(theorem, str) or theorem not in expected_by_name:
            return "invalid-payload"
        if theorem in seen:
            return "invalid-payload"
        seen.add(theorem)
        expected_module = expected_by_name[theorem]["module"]
        if module != expected_module:
            return "invalid-payload"
        if row.get("ok") is not True:
            return "invalid-payload"
        if (
            not isinstance(axioms, list)
            or axioms != sorted(axioms)
            or len(set(axioms)) != len(axioms)
            or any(
                not isinstance(a, str) or a not in allowed for a in axioms
            )
        ):
            return "invalid-payload"
        order_key = (module, theorem)
        if prev is not None and order_key < prev:
            ordered = False
        prev = order_key
    if seen != set(expected_by_name) or not ordered:
        return "invalid-payload"
    return None


def _cache_entry_payload(
    key: str, key_inputs: dict, audit: dict
) -> dict:
    return {
        "schema_version": 1,
        "kind": PROOF_CACHE_ENTRY_KIND,
        "format": PROOF_CACHE_FORMAT,
        "key": key,
        "key_inputs": key_inputs,
        "result": {"kernel_axiom_audit": audit},
    }


def load_cached_audit(
    cache_dir: Path, key: str, key_inputs: dict, manifest: dict,
    expected_by_name: dict,
) -> tuple[dict | None, str, str | None]:
    """Read and verify a cache entry. Returns (audit, read_status, artifact_sha)."""
    path = cache_dir / f"{key}.json"
    with _cache_lock(cache_dir, exclusive=False):
        try:
            raw = path.read_bytes()
        except FileNotFoundError:
            return None, "missing", None
        except OSError as exc:
            raise AuditError(f"cannot read proof cache entry {path}: {exc}") from exc
    try:
        entry = json.loads(raw.decode("utf-8"))
    except (UnicodeDecodeError, json.JSONDecodeError):
        return None, "corrupt", None
    if not isinstance(entry, dict):
        return None, "corrupt", None
    if entry.get("schema_version") != 1 or entry.get("kind") != PROOF_CACHE_ENTRY_KIND:
        return None, "corrupt", None
    if entry.get("format") != PROOF_CACHE_FORMAT:
        return None, "corrupt", None
    if entry.get("key") != key:
        return None, "key-mismatch", None
    if entry.get("key_inputs") != key_inputs:
        return None, "key-mismatch", None
    result = entry.get("result")
    if not isinstance(result, dict) or set(result) != {"kernel_axiom_audit"}:
        return None, "invalid-payload", None
    checksum = entry.get("payload_sha256")
    payload = _cache_entry_payload(key, key_inputs, result["kernel_axiom_audit"])
    expected_checksum = _sha256_bytes(_canonical_json_bytes(payload))
    if not isinstance(checksum, str) or checksum != expected_checksum:
        return None, "checksum-mismatch", None
    reason = validate_cached_audit(
        result["kernel_axiom_audit"], manifest, expected_by_name
    )
    if reason is not None:
        return None, reason, None
    return result["kernel_axiom_audit"], "hit", _sha256_bytes(raw)


def store_cached_audit(
    cache_dir: Path, key: str, key_inputs: dict, audit: dict
) -> tuple[Path, str]:
    entry = _cache_entry_payload(key, key_inputs, audit)
    entry["payload_sha256"] = _sha256_bytes(_canonical_json_bytes(entry))
    data = _pretty_json_bytes(entry)
    path = cache_dir / f"{key}.json"
    with _cache_lock(cache_dir, exclusive=True):
        _atomic_write_bytes(path, data)
    return path, _sha256_bytes(data)


def _display_path(path: Path, root: Path) -> str:
    try:
        return path.resolve().relative_to(root.resolve()).as_posix()
    except ValueError:
        return str(path)


def write_cache_receipt(
    root: Path, path: Path, receipt: dict
) -> None:
    _atomic_write_bytes(path, _pretty_json_bytes(receipt))


def static_audit(root: Path) -> dict:
    """Run all source-level checks without invoking Lean."""
    errors: list[str] = []
    manifest_file = root / MANIFEST_PATH
    if not manifest_file.is_file():
        raise AuditError(f"missing proof manifest: {MANIFEST_PATH}")
    try:
        manifest = json.loads(manifest_file.read_text(encoding="utf-8"))
    except json.JSONDecodeError as exc:
        raise AuditError(f"invalid JSON in {MANIFEST_PATH}: {exc}") from exc
    if not isinstance(manifest, dict) or manifest.get("schema_version") != SCHEMA_VERSION:
        raise AuditError(f"{MANIFEST_PATH}: expected schema_version {SCHEMA_VERSION}")

    forbidden = manifest.get("forbidden_tokens")
    if not isinstance(forbidden, list) or not all(
        isinstance(t, str) and t for t in forbidden
    ):
        raise AuditError(f"{MANIFEST_PATH}: forbidden_tokens must be a string list")
    missing_forbidden = sorted(set(REQUIRED_FORBIDDEN_TOKENS) - set(forbidden))
    if missing_forbidden:
        raise AuditError(
            f"{MANIFEST_PATH}: forbidden_tokens missing required tokens: "
            + ", ".join(missing_forbidden)
        )
    forbidden_re = re.compile(
        r"\b(" + "|".join(sorted(set(forbidden), key=lambda s: (-len(s), s))) + r")\b"
    )

    allowed_axioms = manifest.get("allowed_axioms")
    if not isinstance(allowed_axioms, list) or not all(
        isinstance(a, str) and a for a in allowed_axioms
    ):
        raise AuditError(f"{MANIFEST_PATH}: allowed_axioms must be a string list")
    extra_axioms = sorted(set(allowed_axioms) - ALLOWED_STANDARD_AXIOMS)
    if extra_axioms:
        raise AuditError(
            f"{MANIFEST_PATH}: allowed_axioms may not add nonstandard axioms: "
            + ", ".join(extra_axioms)
        )

    toolchain_file = root / TOOLCHAIN_PATH
    if not toolchain_file.is_file():
        raise AuditError(f"missing toolchain pin: {TOOLCHAIN_PATH}")
    pinned_toolchain = toolchain_file.read_text(encoding="utf-8").strip()
    if manifest.get("lean_toolchain") != pinned_toolchain:
        raise AuditError(
            f"{MANIFEST_PATH}: lean_toolchain {manifest.get('lean_toolchain')!r} "
            f"does not match {TOOLCHAIN_PATH} {pinned_toolchain!r}"
        )

    proofs_dir = root / PROOFS_DIR
    actual_files = sorted(
        p.name for p in proofs_dir.glob("*.lean") if p.is_file()
    )
    actual_modules = sorted(p[:-5] for p in actual_files)
    manifest_modules = manifest.get("modules")
    if not isinstance(manifest_modules, list) or not all(
        isinstance(m, str) and MODULE_RE.match(m) for m in manifest_modules
    ):
        raise AuditError(f"{MANIFEST_PATH}: modules must be Lean module names")
    if len(set(manifest_modules)) != len(manifest_modules):
        raise AuditError(f"{MANIFEST_PATH}: duplicate modules entry")
    missing_modules = sorted(set(manifest_modules) - set(actual_modules))
    unlisted_modules = sorted(set(actual_modules) - set(manifest_modules))
    for mod in missing_modules:
        errors.append(f"manifest module missing: {mod}.lean")
    for mod in unlisted_modules:
        errors.append(
            f"unlisted proof module {mod}.lean (add it to {MANIFEST_PATH})"
        )

    modules: dict[str, dict] = {}
    for mod in actual_modules:
        try:
            modules[mod] = load_module(root, mod)
        except AuditError as exc:
            errors.append(str(exc))

    # Forbidden token scan over all actual .lean modules (including unlisted).
    token_violations: list[dict] = []
    scanned_files = sorted(actual_files)
    for fname in scanned_files:
        try:
            text = (proofs_dir / fname).read_text(encoding="utf-8")
        except OSError as exc:
            errors.append(f"cannot read {PROOFS_DIR}/{fname}: {exc}")
            continue
        _, code_only = mask_lean(text)
        for m in forbidden_re.finditer(code_only):
            token_violations.append(
                {
                    "file": f"{PROOFS_DIR}/{fname}",
                    "line": line_of(code_only, m.start()),
                    "token": m.group(1),
                }
            )
    for v in token_violations:
        errors.append(
            f"forbidden proof token {v['token']!r} in {v['file']}:{v['line']}"
        )

    # Import/module graph validation.
    local_module_set = set(actual_modules)
    module_graph = []
    for mod in sorted(modules):
        imports = sorted(modules[mod]["imports"])
        unresolved = [
            imp
            for imp in imports
            if imp in local_module_set
            and imp not in modules
        ]
        for imp in unresolved:
            errors.append(f"{mod}.lean: imported module missing: {imp}")
        module_graph.append({"module": mod, "imports": imports})

    # Topological order of local module imports for compilation.
    compile_order: list[str] = []
    visiting: set[str] = set()
    visited: set[str] = set()
    cycle_errors: list[str] = []

    def visit(mod: str, stack: list[str]) -> None:
        if mod in visited:
            return
        if mod in visiting:
            cycle = " -> ".join(stack + [mod])
            cycle_errors.append(f"module import cycle: {cycle}")
            return
        if mod not in modules:
            return
        visiting.add(mod)
        for imp in sorted(modules[mod]["imports"]):
            if imp in modules:
                visit(imp, stack + [mod])
        visiting.remove(mod)
        visited.add(mod)
        compile_order.append(mod)

    for mod in sorted(modules):
        visit(mod, [])
    errors.extend(sorted(set(cycle_errors)))

    # Build declaration index; detect duplicate full names.
    declarations_by_name: dict[str, dict] = {}
    declarations_by_module: dict[str, list[dict]] = {}
    for mod in sorted(modules):
        decls = modules[mod]["declarations"]
        declarations_by_module[mod] = sorted(decls, key=lambda d: d["full_name"])
        for d in decls:
            full = d["full_name"]
            if full in declarations_by_name:
                other = declarations_by_name[full]["module"]
                errors.append(
                    f"duplicate theorem name {full} in {other}.lean and {mod}.lean"
                )
            else:
                declarations_by_name[full] = d

    # Manifest theorem signature checks.
    manifest_theorems = manifest.get("theorems")
    if not isinstance(manifest_theorems, list) or not manifest_theorems:
        raise AuditError(f"{MANIFEST_PATH}: theorems must be a non-empty list")
    manifest_violations: list[dict] = []
    expected_by_name: dict[str, dict] = {}
    for entry in manifest_theorems:
        if not isinstance(entry, dict):
            raise AuditError(f"{MANIFEST_PATH}: theorem entry must be an object")
        for key in ("module", "name", "full_name", "signature"):
            if key not in entry or not isinstance(entry[key], str) or not entry[key]:
                raise AuditError(
                    f"{MANIFEST_PATH}: theorem entry missing string field {key!r}"
                )
        mod = entry["module"]
        full = entry["full_name"]
        if not MODULE_RE.match(mod):
            raise AuditError(f"{MANIFEST_PATH}: invalid module {mod!r}")
        if not THEOREM_NAME_RE.match(entry["name"]):
            raise AuditError(f"{MANIFEST_PATH}: invalid theorem name {entry['name']!r}")
        if full in expected_by_name:
            raise AuditError(f"{MANIFEST_PATH}: duplicate theorem entry {full}")
        expected_by_name[full] = entry
        actual = declarations_by_name.get(full)
        if actual is None:
            manifest_violations.append(
                {
                    "full_name": full,
                    "module": mod,
                    "kind": "missing",
                    "expected_signature": entry["signature"],
                }
            )
            errors.append(f"manifest theorem missing: {full} ({mod}.lean)")
            continue
        if actual["module"] != mod:
            manifest_violations.append(
                {
                    "full_name": full,
                    "module": mod,
                    "actual_module": actual["module"],
                    "kind": "wrong-module",
                    "expected_signature": entry["signature"],
                }
            )
            errors.append(
                f"manifest theorem {full} expected in {mod}.lean but found in "
                f"{actual['module']}.lean"
            )
            continue
        if actual["name"] != entry["name"]:
            manifest_violations.append(
                {
                    "full_name": full,
                    "module": mod,
                    "kind": "name-mismatch",
                    "expected_name": entry["name"],
                    "actual_name": actual["name"],
                }
            )
            errors.append(
                f"manifest theorem {full}: declared name {actual['name']} != "
                f"manifest name {entry['name']}"
            )
        if actual["signature"] != entry["signature"]:
            manifest_violations.append(
                {
                    "full_name": full,
                    "module": mod,
                    "kind": "weakened-signature",
                    "expected_signature": entry["signature"],
                    "actual_signature": actual["signature"],
                }
            )
            errors.append(
                f"manifest theorem signature mismatch: {full} ({mod}.lean)"
            )

    # Coverage matrix validation.
    coverage = manifest.get("coverage")
    if not isinstance(coverage, list) or not coverage:
        raise AuditError(f"{MANIFEST_PATH}: coverage must be a non-empty list")
    seen_keys: set[tuple[str, str]] = set()
    coverage_entries = []
    for idx, entry in enumerate(coverage):
        if not isinstance(entry, dict):
            raise AuditError(f"{MANIFEST_PATH}: coverage entry {idx} must be an object")
        task = entry.get("task")
        feature = entry.get("feature")
        status = entry.get("status")
        limits = entry.get("limits")
        mods = entry.get("modules")
        thms = entry.get("theorems")
        artifacts = entry.get("artifacts", [])
        if not isinstance(task, str) or not task:
            raise AuditError(f"{MANIFEST_PATH}: coverage[{idx}] missing task")
        if not isinstance(feature, str) or not feature:
            raise AuditError(f"{MANIFEST_PATH}: coverage[{idx}] missing feature")
        if (task, feature) in seen_keys:
            raise AuditError(
                f"{MANIFEST_PATH}: duplicate coverage entry {task}/{feature}"
            )
        seen_keys.add((task, feature))
        if status not in COVERAGE_STATUSES:
            raise AuditError(
                f"{MANIFEST_PATH}: coverage[{idx}] invalid status {status!r}"
            )
        if not isinstance(limits, str):
            raise AuditError(f"{MANIFEST_PATH}: coverage[{idx}] missing limits")
        if not isinstance(mods, list) or not all(isinstance(m, str) for m in mods):
            raise AuditError(f"{MANIFEST_PATH}: coverage[{idx}] modules must be a list")
        if not isinstance(thms, list) or not all(isinstance(t, str) for t in thms):
            raise AuditError(f"{MANIFEST_PATH}: coverage[{idx}] theorems must be a list")
        if not isinstance(artifacts, list) or not all(
            isinstance(a, str) for a in artifacts
        ):
            raise AuditError(
                f"{MANIFEST_PATH}: coverage[{idx}] artifacts must be a list"
            )
        missing_mods = [m for m in mods if m not in actual_modules]
        missing_thms = [t for t in thms if t not in declarations_by_name]
        unaudited_thms = [t for t in thms if t not in expected_by_name]
        missing_artifacts = [
            a for a in artifacts if not (root / a).is_file()
        ]
        for m in missing_mods:
            errors.append(f"coverage {task}: missing module {m}.lean")
        for t in missing_thms:
            errors.append(f"coverage {task}: missing theorem {t}")
        for t in unaudited_thms:
            errors.append(
                f"coverage {task}: theorem {t} is not in the manifest theorem list"
            )
        for a in missing_artifacts:
            errors.append(f"coverage {task}: missing artifact {a}")
        coverage_entries.append(
            {
                "task": task,
                "feature": feature,
                "status": status,
                "modules": sorted(mods),
                "theorems": sorted(thms),
                "artifacts": sorted(artifacts),
                "limits": limits,
                "modules_present": not missing_mods,
                "theorems_present": not missing_thms,
                "theorems_manifest_audited": not unaudited_thms,
            }
        )

    # Static theorem dependency graph.
    short_names: dict[str, list[str]] = {}
    for full, d in declarations_by_name.items():
        short_names.setdefault(d["name"], []).append(full)
    for values in short_names.values():
        values.sort()
    edges: set[tuple[str, str]] = set()
    for full in sorted(declarations_by_name):
        d = declarations_by_name[full]
        prefix = full[: -(len(d["name"]) + 1)] if full != d["name"] else ""
        for token in d.get("tokens", []):
            if token == full:
                continue
            candidates: list[str] = []
            if prefix and f"{prefix}.{token}" in declarations_by_name:
                candidates = [f"{prefix}.{token}"]
            elif token in declarations_by_name:
                candidates = [token]
            elif token in short_names:
                # Restrict ambiguous short names to declarations in the same
                # module to avoid cross-module false edges.
                same = [
                    f for f in short_names[token]
                    if declarations_by_name[f]["module"] == d["module"]
                ]
                candidates = same or short_names[token]
            for target in candidates:
                if target != full:
                    edges.add((full, target))

    graph_nodes = [
        {
            "full_name": full,
            "module": declarations_by_name[full]["module"],
            "manifest": full in expected_by_name,
        }
        for full in sorted(declarations_by_name)
    ]

    report = {
        "schema_version": SCHEMA_VERSION,
        "kind": "proof-audit-report",
        "ok": False,
        "proof_source_sha256": proof_source_sha256(root),
        "lean_toolchain": {"pinned": pinned_toolchain},
        "modules": {
            "count": len(actual_modules),
            "graph": module_graph,
            "compile_order": compile_order,
        },
        "forbidden_token_scan": {
            "files": scanned_files,
            "tokens": sorted(set(forbidden)),
            "violations": sorted(
                token_violations,
                key=lambda v: (v["file"], v["line"], v["token"]),
            ),
        },
        "manifest": {
            "path": MANIFEST_PATH,
            "theorem_count": len(manifest_theorems),
            "verified": 0,
            "violations": sorted(
                manifest_violations,
                key=lambda v: (v["module"], v["full_name"], v["kind"]),
            ),
        },
        "kernel_axiom_audit": {
            "executed": False,
            "allowed_axioms": sorted(allowed_axioms),
            "theorems": len(manifest_theorems),
            "results": [],
            "violations": [],
        },
        "theorem_graph": {
            "node_count": len(graph_nodes),
            "edge_count": len(edges),
            "nodes": graph_nodes,
            "edges": [list(e) for e in sorted(edges)],
        },
        "coverage_matrix": {
            "entries": sorted(coverage_entries, key=lambda e: e["task"]),
            "status_counts": {},
        },
        "errors": sorted(set(errors)),
    }
    status_counts: dict[str, int] = {}
    for entry in coverage_entries:
        status_counts[entry["status"]] = status_counts.get(entry["status"], 0) + 1
    report["coverage_matrix"]["status_counts"] = {
        k: status_counts[k] for k in sorted(status_counts)
    }
    report["manifest"]["verified"] = len(manifest_theorems) - len(
        {v["full_name"] for v in manifest_violations}
    )
    report["ok"] = not report["errors"]
    return {
        "report": report,
        "manifest": manifest,
        "modules": modules,
        "expected_by_name": expected_by_name,
        "compile_order": compile_order,
    }


def _lean_env() -> dict[str, str]:
    return {**os.environ, **LEAN_ENV_POLICY}


def compile_modules_into(
    lean_bin: str, tmp_path: Path, modules: dict[str, dict],
    compile_order: list[str],
) -> tuple[list[str], dict[str, str], int]:
    """Compile every proof module into `tmp_path` with the pinned Lean."""
    errors: list[str] = []
    outputs: dict[str, str] = {}
    invocations = 0
    for mod in sorted(modules):
        src = modules[mod]["path"]
        shutil.copy2(src, tmp_path / f"{mod}.lean")
    pending = list(compile_order)
    done: set[str] = set()
    local_deps = {
        mod: {imp for imp in modules[mod]["imports"] if imp in modules}
        for mod in modules
    }
    env = _lean_env()
    workers = max(1, min(4, os.cpu_count() or 1))

    while pending:
        ready = sorted(m for m in pending if local_deps[m] <= done)
        if not ready:
            errors.append("compile order unresolved (module cycle)")
            break
        with concurrent.futures.ThreadPoolExecutor(max_workers=workers) as pool:
            futures = {}
            for mod in ready:
                cmd = [
                    lean_bin, *LEAN_COMPILE_FLAGS,
                    "-o", f"{mod}.olean", f"{mod}.lean",
                ]
                invocations += 1
                futures[mod] = pool.submit(
                    subprocess.run,
                    cmd,
                    cwd=str(tmp_path),
                    env=env,
                    text=True,
                    stdout=subprocess.PIPE,
                    stderr=subprocess.PIPE,
                    timeout=600,
                )
            for mod in ready:
                fut = futures[mod]
                try:
                    proc = fut.result()
                except subprocess.TimeoutExpired:
                    errors.append(f"Lean compile timed out: {mod}.lean")
                    continue
                except OSError as exc:
                    errors.append(
                        f"Lean compile failed to start for {mod}.lean: {exc}"
                    )
                    continue
                outputs[mod] = proc.stdout
                if proc.returncode != 0:
                    detail = (proc.stderr + proc.stdout).strip()
                    detail = detail.replace(str(tmp_path), "<work>")
                    if detail:
                        lines = detail.splitlines()
                        detail = " | ".join(lines[:8])
                        if len(lines) > 8:
                            detail += f" | ... ({len(lines) - 8} more lines)"
                        errors.append(
                            f"Lean compile failed for {mod}.lean: {detail}"
                        )
                    else:
                        errors.append(f"Lean compile failed for {mod}.lean")
                else:
                    done.add(mod)
        if errors:
            break
        pending = [m for m in pending if m not in done]
    return errors, outputs, invocations


def parse_axiom_output(name: str, stdout: str) -> tuple[list[str] | None, str | None]:
    """Parse `#print axioms <name>` output for one theorem."""
    normalized = re.sub(r"\s+", " ", stdout).strip()
    none_re = re.compile(
        r"'" + re.escape(name) + r"' does not depend on any axioms"
    )
    dep_re = re.compile(
        r"'" + re.escape(name) + r"' depends on axioms: \[([^\]]*)\]"
    )
    m = dep_re.search(normalized)
    if m:
        body = m.group(1).strip()
        if not body:
            return [], None
        axioms = sorted(a.strip() for a in body.split(",") if a.strip())
        return axioms, None
    if none_re.search(normalized):
        return [], None
    return None, f"unexpected #print axioms output for {name}: {stdout.strip()}"


def run_kernel_audit(
    lean_bin: str, root: Path, manifest: dict, expected_by_name: dict,
    modules: dict[str, dict], compile_order: list[str],
) -> tuple[dict, list[str], str, int]:
    theorem_names = sorted(
        expected_by_name,
        key=lambda n: (expected_by_name[n]["module"], n),
    )
    by_module: dict[str, list[str]] = {}
    for name in theorem_names:
        by_module.setdefault(expected_by_name[name]["module"], []).append(name)

    allowed = set(manifest["allowed_axioms"])
    results = []
    violations = []
    with tempfile.TemporaryDirectory(prefix="lore-proof-audit-") as tmp:
        tmp_path = Path(tmp)
        errors, _, compile_invocations = compile_modules_into(
            lean_bin, tmp_path, modules, compile_order
        )
        if errors:
            return (
                {
                    "executed": False,
                    "allowed_axioms": sorted(manifest["allowed_axioms"]),
                    "theorems": len(expected_by_name),
                    "results": [],
                    "violations": [],
                },
                errors,
                "",
                compile_invocations,
            )
        env = _lean_env()
        audit_invocations = 0
        # Audit one importing module per Lean process: some standalone model
        # modules intentionally duplicate definitions (for example Safety and
        # Semantics), so importing them together would collide.
        stdout_parts: list[str] = []
        for mod in sorted(by_module):
            names = sorted(by_module[mod])
            lines = [f"import {mod}", ""]
            lines.extend(f"#print axioms {name}" for name in names)
            audit_name = f"ProofAudit_{mod}.lean"
            (tmp_path / audit_name).write_text(
                "\n".join(lines) + "\n", encoding="utf-8"
            )
            audit_invocations += 1
            try:
                proc = subprocess.run(
                    [lean_bin, *LEAN_AUDIT_FLAGS, audit_name],
                    cwd=str(tmp_path),
                    env=env,
                    text=True,
                    stdout=subprocess.PIPE,
                    stderr=subprocess.PIPE,
                    timeout=600,
                )
            except subprocess.TimeoutExpired:
                errors.append(
                    f"kernel axiom audit Lean check timed out for {mod}.lean"
                )
                return (
                    {
                        "executed": False,
                        "allowed_axioms": sorted(manifest["allowed_axioms"]),
                        "theorems": len(theorem_names),
                        "results": [],
                        "violations": [],
                    },
                    sorted(set(errors)),
                    "",
                    compile_invocations + audit_invocations,
                )
            if proc.returncode != 0:
                detail = (proc.stderr + proc.stdout).strip().replace(
                    str(tmp_path), "<work>"
                )
                lines_d = detail.splitlines()
                detail = " | ".join(lines_d[:8])
                if len(lines_d) > 8:
                    detail += f" | ... ({len(lines_d) - 8} more lines)"
                errors.append(
                    f"kernel axiom audit Lean check failed for {mod}.lean: "
                    + detail
                )
                return (
                    {
                        "executed": False,
                        "allowed_axioms": sorted(manifest["allowed_axioms"]),
                        "theorems": len(theorem_names),
                        "results": [],
                        "violations": [],
                    },
                    sorted(set(errors)),
                    "",
                    compile_invocations + audit_invocations,
                )
            stdout_parts.append(proc.stdout)
        stdout = "".join(stdout_parts)

    # Parse each theorem's #print axioms line independently.
    raw_lines = stdout.splitlines()
    combined = "\n".join(raw_lines)
    for name in theorem_names:
        # Find the segment belonging to this theorem. Output format is one
        # quoted declaration per line; parse by searching for the quoted name.
        pattern = re.compile(
            r"'" + re.escape(name) + r"' (?:does not depend on any axioms|"
            r"depends on axioms: \[[^\]]*\])"
        )
        matches = pattern.findall(combined)
        if len(matches) != 1:
            errors.append(
                f"kernel axiom audit missing/duplicate output for {name} "
                f"(matches={len(matches)})"
            )
            violations.append(
                {"theorem": name, "kind": "missing-print-axioms-output"}
            )
            continue
        axioms, parse_err = parse_axiom_output(name, matches[0])
        if parse_err:
            errors.append(parse_err)
            violations.append({"theorem": name, "kind": "parse-error"})
            continue
        results.append(
            {
                "theorem": name,
                "module": expected_by_name[name]["module"],
                "axioms": axioms,
                "ok": all(a in allowed for a in axioms),
            }
        )
        disallowed = sorted(a for a in axioms if a not in allowed)
        if disallowed:
            violations.append(
                {
                    "theorem": name,
                    "kind": "disallowed-axiom",
                    "disallowed": disallowed,
                }
            )
            errors.append(
                f"kernel axiom audit: {name} depends on disallowed axioms: "
                + ", ".join(disallowed)
            )

    audit = {
        "executed": True,
        "allowed_axioms": sorted(manifest["allowed_axioms"]),
        "theorems": len(theorem_names),
        "results": sorted(results, key=lambda r: (r["module"], r["theorem"])),
        "violations": sorted(
            violations, key=lambda v: (v.get("theorem", ""), v["kind"])
        ),
    }
    return (
        audit,
        sorted(set(errors)),
        stdout,
        compile_invocations + audit_invocations,
    )


def _cache_receipt_base(
    root: Path, key_inputs: dict, key: str, cache_dir: Path,
    status: str, read_status: str,
) -> dict:
    return {
        "schema_version": PROOF_CACHE_RECEIPT_SCHEMA,
        "kind": PROOF_CACHE_RECEIPT_KIND,
        "enabled": status != "bypass",
        "status": status,
        "read_status": read_status,
        "rebuild_reason": None,
        "rebuilt": False,
        "cache_dir": _display_path(cache_dir, root),
        "artifact": None,
        "artifact_sha256": None,
        "key": key,
        "key_inputs": key_inputs,
        "lean_invocations": 0,
        "elaborated": status != "hit",
    }


def run_audit(
    root: Path, lean_explicit: str | None = None, *,
    cache_enabled: bool = True,
    cache_dir: Path | None = None,
    cache_report: Path | None = None,
) -> tuple[dict, int]:
    try:
        static = static_audit(root)
    except AuditError as exc:
        report = {
            "schema_version": SCHEMA_VERSION,
            "kind": "proof-audit-report",
            "ok": False,
            "errors": [str(exc)],
        }
        return report, 2

    report = static["report"]
    manifest = static["manifest"]
    modules = static["modules"]
    expected_by_name = static["expected_by_name"]
    compile_order = static["compile_order"]

    if report["errors"]:
        # Static violations are fatal; do not spawn Lean for a known-bad tree.
        return report, 1

    try:
        lean_bin, pin, version_line = resolve_lean(root, lean_explicit)
    except AuditError as exc:
        report["errors"] = sorted(set(report["errors"] + [str(exc)]))
        report["ok"] = False
        return report, 2

    report["lean_toolchain"] = {
        "pinned": pin,
        "version": version_line,
    }
    key_inputs = proof_cache_key_inputs(root, static, pin, version_line)
    key = proof_cache_key(key_inputs)
    report["proof_cache"] = {
        "format": PROOF_CACHE_FORMAT,
        "key": key,
        "key_inputs": key_inputs,
    }
    if cache_dir is None:
        cache_dir = root / PROOF_CACHE_DEFAULT_DIR

    receipt: dict | None = None
    if not cache_enabled:
        receipt = _cache_receipt_base(
            root, key_inputs, key, cache_dir, "bypass", "disabled"
        )
        audit, errors, _, invocations = run_kernel_audit(
            lean_bin, root, manifest, expected_by_name, modules, compile_order
        )
        receipt["lean_invocations"] = invocations
        report["kernel_axiom_audit"] = audit
        report["errors"] = sorted(set(report["errors"] + errors))
        report["ok"] = not report["errors"]
        rc = 0 if report["ok"] else 1
        if cache_report is not None and receipt is not None:
            write_cache_receipt(root, cache_report, receipt)
        return report, rc

    read_status = "missing"
    artifact_sha: str | None = None
    cached_audit: dict | None = None
    try:
        cached_audit, read_status, artifact_sha = load_cached_audit(
            cache_dir, key, key_inputs, manifest, expected_by_name
        )
    except AuditError as exc:
        report["errors"] = sorted(set(report["errors"] + [str(exc)]))
        report["ok"] = False
        if cache_report is not None:
            receipt = _cache_receipt_base(
                root, key_inputs, key, cache_dir, "error", "error"
            )
            receipt["rebuild_reason"] = "cache-io-error"
            receipt["error"] = str(exc)
            write_cache_receipt(root, cache_report, receipt)
        return report, 2

    if cached_audit is not None:
        audit = cached_audit
        errors: list[str] = []
        invocations = 0
        receipt = _cache_receipt_base(
            root, key_inputs, key, cache_dir, "hit", "hit"
        )
        receipt["artifact"] = _display_path(
            cache_dir / f"{key}.json", root
        )
        receipt["artifact_sha256"] = artifact_sha
        report["kernel_axiom_audit"] = audit
        report["errors"] = sorted(set(report["errors"] + errors))
        report["ok"] = not report["errors"]
        if cache_report is not None:
            write_cache_receipt(root, cache_report, receipt)
        return report, 0 if report["ok"] else 1

    receipt = _cache_receipt_base(
        root, key_inputs, key, cache_dir, "miss", read_status
    )
    receipt["rebuild_reason"] = read_status
    audit, errors, _, invocations = run_kernel_audit(
        lean_bin, root, manifest, expected_by_name, modules, compile_order
    )
    receipt["lean_invocations"] = invocations
    report["kernel_axiom_audit"] = audit
    report["errors"] = sorted(set(report["errors"] + errors))
    if not errors:
        try:
            artifact_path, artifact_sha = store_cached_audit(
                cache_dir, key, key_inputs, audit
            )
        except AuditError as exc:
            report["errors"] = sorted(set(report["errors"] + [str(exc)]))
            report["ok"] = False
            if cache_report is not None:
                receipt["status"] = "error"
                receipt["error"] = str(exc)
                write_cache_receipt(root, cache_report, receipt)
            return report, 2
        receipt["rebuilt"] = True
        receipt["artifact"] = _display_path(artifact_path, root)
        receipt["artifact_sha256"] = artifact_sha
    report["ok"] = not report["errors"]
    rc = 0 if report["ok"] else 1
    if cache_report is not None:
        write_cache_receipt(root, cache_report, receipt)
    return report, rc


def print_summary(report: dict) -> None:
    ok = "OK" if report.get("ok") else "FAIL"
    print(f"proof-audit: {ok}")
    if "modules" in report:
        print(f"  modules: {report['modules']['count']}")
    if "manifest" in report:
        print(
            "  manifest theorems: "
            f"{report['manifest']['verified']}/{report['manifest']['theorem_count']} "
            "verified"
        )
    if "forbidden_token_scan" in report:
        print(
            "  forbidden-token violations: "
            f"{len(report['forbidden_token_scan']['violations'])}"
        )
    if "theorem_graph" in report:
        print(
            "  theorem graph: "
            f"{report['theorem_graph']['node_count']} nodes, "
            f"{report['theorem_graph']['edge_count']} edges"
        )
    if "kernel_axiom_audit" in report:
        ka = report["kernel_axiom_audit"]
        state = "executed" if ka.get("executed") else "not executed"
        print(
            f"  kernel axiom audit: {state}, "
            f"{len(ka.get('results', []))} theorems, "
            f"{len(ka.get('violations', []))} violations"
        )
    if "coverage_matrix" in report:
        counts = ", ".join(
            f"{k}={v}" for k, v in report["coverage_matrix"]["status_counts"].items()
        )
        print(f"  coverage entries: {len(report['coverage_matrix']['entries'])} ({counts})")
    for err in report.get("errors", []):
        print(f"error: {err}", file=sys.stderr)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--root",
        default=str(REPO_ROOT),
        help="repository root (default: this checkout)",
    )
    parser.add_argument(
        "--report",
        default=None,
        help=f"write deterministic JSON report (default: {REPORT_DEFAULT})",
    )
    parser.add_argument(
        "--lean",
        default=None,
        help="Lean binary to use (must match proofs/lean/lean-toolchain)",
    )
    parser.add_argument(
        "--quiet",
        action="store_true",
        help="suppress human-readable summary",
    )
    cache_group = parser.add_mutually_exclusive_group()
    cache_group.add_argument(
        "--cache",
        dest="cache_enabled",
        action="store_true",
        default=None,
        help="enable deterministic proof-check cache (default)",
    )
    cache_group.add_argument(
        "--no-cache",
        dest="cache_enabled",
        action="store_false",
        help="disable proof-check cache reads and writes",
    )
    parser.add_argument(
        "--cache-dir",
        default=None,
        help=(
            "proof-check cache directory (default: "
            f"{PROOF_CACHE_DEFAULT_DIR}; env LANG_PROOF_CACHE_DIR)"
        ),
    )
    parser.add_argument(
        "--cache-report",
        default=None,
        help="write deterministic proof-cache hit/miss receipt JSON",
    )
    parser.add_argument(
        "--print-lean",
        action="store_true",
        help="print the resolved pinned Lean binary path and exit",
    )
    args = parser.parse_args(argv)
    root = Path(args.root).resolve()
    if args.print_lean:
        try:
            lean_bin, _, _ = resolve_lean(root, args.lean)
        except AuditError as exc:
            print(f"proof-audit: {exc}", file=sys.stderr)
            return 2
        print(lean_bin)
        return 0
    report_path = (
        Path(args.report)
        if args.report is not None
        else root / REPORT_DEFAULT
    )
    if not report_path.is_absolute():
        report_path = root / report_path
    try:
        if args.cache_enabled is True:
            cache_enabled = True
        elif args.cache_enabled is False:
            cache_enabled = False
        else:
            env_cache = os.environ.get("LANG_PROOF_CACHE")
            if env_cache is None or env_cache.strip() == "":
                cache_enabled = True
            else:
                normalized = env_cache.strip().lower()
                if normalized in {"1", "on", "true", "yes"}:
                    cache_enabled = True
                elif normalized in {"0", "off", "false", "no"}:
                    cache_enabled = False
                else:
                    print(
                        "proof-audit: invalid LANG_PROOF_CACHE value "
                        f"{(env_cache or '')!r} (expected 0/1/on/off/true/false)",
                        file=sys.stderr,
                    )
                    return 2
        cache_dir_raw = args.cache_dir
        if cache_dir_raw is not None and cache_dir_raw.strip() == "":
            print(
                "proof-audit: --cache-dir requires a non-empty path",
                file=sys.stderr,
            )
            return 2
        if cache_dir_raw is None:
            env_dir = os.environ.get("LANG_PROOF_CACHE_DIR")
            cache_dir_raw = env_dir if env_dir and env_dir.strip() else (
                PROOF_CACHE_DEFAULT_DIR
            )
        cache_dir = Path(cache_dir_raw)
        if not cache_dir.is_absolute():
            cache_dir = root / cache_dir
        cache_report_raw = args.cache_report
        if cache_report_raw is not None and cache_report_raw.strip() == "":
            print(
                "proof-audit: --cache-report requires a non-empty path",
                file=sys.stderr,
            )
            return 2
        if cache_report_raw is None:
            env_report = os.environ.get("LANG_PROOF_CACHE_REPORT")
            cache_report_raw = (
                env_report if env_report and env_report.strip() else None
            )
        cache_report = None
        if cache_report_raw is not None:
            cache_report = Path(cache_report_raw)
            if not cache_report.is_absolute():
                cache_report = root / cache_report
        report, rc = run_audit(
            root, args.lean,
            cache_enabled=cache_enabled,
            cache_dir=cache_dir,
            cache_report=cache_report,
        )
    except AuditError as exc:
        print(f"proof-audit: {exc}", file=sys.stderr)
        return 2
    try:
        report_path.parent.mkdir(parents=True, exist_ok=True)
        report_path.write_text(
            json.dumps(report, indent=2, sort_keys=True) + "\n",
            encoding="utf-8",
        )
    except OSError as exc:
        print(f"proof-audit: cannot write report {report_path}: {exc}", file=sys.stderr)
        return 2
    if not args.quiet:
        print_summary(report)
    elif rc != 0:
        for err in report.get("errors", []):
            print(f"proof-audit: {err}", file=sys.stderr)
    return rc


if __name__ == "__main__":
    sys.exit(main())
