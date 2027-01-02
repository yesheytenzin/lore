#!/usr/bin/env python3
"""Deterministic golden snapshot runner for Lore compiler outputs.

The corpus is described by `tests/golden/cases.json` and covers:

  * diagnostics (rendered text and `lang check --json`),
  * typed IR text (`lang build --emit=ir`),
  * typed IR JSON (`lang build --emit=ir-json`),
  * direct x86-64 and AArch64 assembly (`--emit=asm`),
  * relocatable objects and linked ELFs (`--emit=obj|elf`) as exact bytes
    plus deterministic ELF metadata and SHA-256 hashes.

Every text artifact passes through `normalize_text`, which replaces the
repository root, working directory, temporary directory, and timestamps with
stable placeholders.  Binary snapshots are keyed by target architecture and
are emitted from repository-relative inputs, so they do not embed host paths.

Modes:

  verify (default)    compare artifacts with snapshots; fail on any mismatch,
                      missing snapshot, wrong exit code, or unexpected output.
  --update-goldens    rewrite snapshots for changed artifacts, printing the
                      diff for review; still fail if a command misbehaves.

A deterministic JSON receipt (default `build/golden-receipt.json`) records
case and snapshot outcomes without timestamps or machine paths.
"""
from __future__ import annotations

import argparse
import difflib
import hashlib
import json
import os
import re
import struct
import subprocess
import sys
import tempfile
from pathlib import Path
from typing import Any

SCRIPT_ROOT = Path(__file__).resolve().parents[2]
DEFAULT_CORPUS = Path("tests/golden/cases.json")
DEFAULT_SNAPSHOTS = Path("tests/golden/snapshots")
DEFAULT_RECEIPT = Path("build/golden-receipt.json")
DEFAULT_LANG = Path("build/lang")
TIMEOUT_SECONDS = 60.0
SUPPORTED_ARCHES = ("x86_64", "aarch64")
PLACEHOLDERS = {"{source}", "{source_abs}", "{output}"}
PLACEHOLDER_RE = re.compile(r"\{[^{}]*\}")
TIMESTAMP_RE = re.compile(
    r"\b\d{4}-\d{2}-\d{2}[T ]\d{2}:\d{2}:\d{2}"
    r"(?:\.\d+)?(?:Z|[+-]\d{2}:?\d{2})?\b"
)

ELF_MAGIC = b"\x7fELF"
ELF_CLASS64 = 2
ELF_DATA_LSB = 1
ELF_TYPES = {0: "NONE", 1: "REL", 2: "EXEC", 3: "DYN", 4: "CORE"}
ELF_MACHINES = {0: "none", 3: "x86", 40: "arm", 62: "x86_64",
                183: "aarch64", 243: "riscv"}
ELF_SECTION_TYPES = {
    0: "NULL", 1: "PROGBITS", 2: "SYMTAB", 3: "STRTAB", 4: "RELA",
    5: "HASH", 6: "DYNAMIC", 7: "NOTE", 8: "NOBITS", 9: "REL",
    11: "DYNSYM", 14: "INIT_ARRAY", 15: "FINI_ARRAY", 16: "PREINIT_ARRAY",
    17: "GROUP", 18: "SYMTAB_SHNDX",
}
ELF_PROGRAM_TYPES = {
    0: "NULL", 1: "LOAD", 2: "DYNAMIC", 3: "INTERP", 4: "NOTE",
    5: "SHLIB", 6: "PHDR", 7: "TLS", 0x6474E550: "GNU_EH_FRAME",
    0x6474E551: "GNU_STACK", 0x6474E552: "GNU_RELRO",
}
ELF_SYMBOL_BINDS = {0: "LOCAL", 1: "GLOBAL", 2: "WEAK"}
ELF_SYMBOL_TYPES = {0: "NOTYPE", 1: "OBJECT", 2: "FUNC", 3: "SECTION",
                    4: "FILE", 5: "COMMON", 6: "TLS"}


class GoldenError(Exception):
    """A loud, user-facing golden harness failure."""


def sha256_hex(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def normalize_text(text: str, root: Path, cwd: Path | None = None,
                   tmp: Path | None = None) -> str:
    """Replace machine-specific paths and timestamps with stable markers."""
    text = text.replace("\r\n", "\n").replace("\r", "\n")
    replacements: list[tuple[str, str]] = []
    for marker, path in (("<ROOT>", root), ("<CWD>", cwd), ("<TMP>", tmp)):
        if path is None:
            continue
        variants = {str(path), os.path.realpath(path)}
        for variant in variants:
            if not variant:
                continue
            replacements.append((variant, marker))
            escaped = json.dumps(variant)[1:-1]
            if escaped != variant:
                replacements.append((escaped, marker))
    # Longest first so a temp dir nested under root is replaced precisely.
    for needle, marker in sorted(replacements, key=lambda item: len(item[0]),
                                 reverse=True):
        text = text.replace(needle, marker)
    return TIMESTAMP_RE.sub("<TIMESTAMP>", text)


def normalized_bytes(data: bytes, root: Path, tmp: Path | None) -> bytes:
    try:
        text = data.decode("utf-8")
    except UnicodeDecodeError as exc:
        raise GoldenError(f"output is not valid UTF-8: {exc}") from exc
    return normalize_text(text, root=root, cwd=root, tmp=tmp).encode("utf-8")


def parse_elf_metadata(data: bytes) -> dict[str, Any]:
    """Parse stable ELF64 LE metadata without relying on host binutils."""
    if len(data) < 64 or data[:4] != ELF_MAGIC:
        raise GoldenError("emitted file is not an ELF image")
    if data[4] != ELF_CLASS64 or data[5] != ELF_DATA_LSB:
        raise GoldenError("expected ELF64 little-endian image")
    (e_type, e_machine, e_version, e_entry, e_phoff, e_shoff, e_flags,
     e_ehsize, e_phentsize, e_phnum, e_shentsize, e_shnum,
     e_shstrndx) = struct.unpack_from("<HHIQQQIHHHHHH", data, 16)
    machine = ELF_MACHINES.get(e_machine, f"machine_{e_machine}")
    etype = ELF_TYPES.get(e_type, f"type_{e_type}")

    if e_shnum and e_shentsize < 64:
        raise GoldenError(f"invalid section header entry size {e_shentsize}")
    if e_phnum and e_phentsize < 56:
        raise GoldenError(f"invalid program header entry size {e_phentsize}")
    if e_shoff + e_shnum * e_shentsize > len(data):
        raise GoldenError("ELF section header table exceeds file size")
    if e_phoff + e_phnum * e_phentsize > len(data):
        raise GoldenError("ELF program header table exceeds file size")

    raw_sections: list[tuple[int, ...]] = []
    for idx in range(e_shnum):
        off = e_shoff + idx * e_shentsize
        (sh_name, sh_type, sh_flags, sh_addr, sh_offset, sh_size, sh_link,
         sh_info, sh_addralign, sh_entsize) = struct.unpack_from(
             "<IIQQQQIIQQ", data, off)
        raw_sections.append(
            (sh_name, sh_type, sh_flags, sh_addr, sh_offset, sh_size,
             sh_link, sh_info, sh_addralign, sh_entsize))

    def section_bytes(section: tuple[int, ...]) -> bytes:
        sh_offset = section[4]
        sh_size = section[5]
        if sh_offset + sh_size > len(data):
            raise GoldenError("ELF section exceeds file size")
        return data[sh_offset:sh_offset + sh_size]

    shstr = b""
    if e_shstrndx < len(raw_sections):
        shstr = section_bytes(raw_sections[e_shstrndx])

    def cstring(table: bytes, offset: int) -> str:
        if offset >= len(table):
            return ""
        end = table.find(b"\0", offset)
        if end < 0:
            end = len(table)
        return table[offset:end].decode("utf-8", errors="replace")

    sections: list[dict[str, Any]] = []
    for idx, sec in enumerate(raw_sections):
        (sh_name, sh_type, sh_flags, sh_addr, sh_offset, sh_size, sh_link,
         sh_info, sh_addralign, sh_entsize) = sec
        flags = ""
        for bit, letter in ((0x1, "W"), (0x2, "A"), (0x4, "X"),
                            (0x10, "M"), (0x20, "S"), (0x40, "I"),
                            (0x80, "L"), (0x100, "O"), (0x200, "G"),
                            (0x400, "T")):
            if sh_flags & bit:
                flags += letter
        sections.append({
            "index": idx,
            "name": cstring(shstr, sh_name),
            "type": ELF_SECTION_TYPES.get(sh_type, f"type_{sh_type}"),
            "flags": flags,
            "addr": sh_addr,
            "offset": sh_offset,
            "size": sh_size,
            "link": sh_link,
            "info": sh_info,
            "align": sh_addralign,
            "entsize": sh_entsize,
        })

    program_headers: list[dict[str, Any]] = []
    for idx in range(e_phnum):
        off = e_phoff + idx * e_phentsize
        (p_type, p_flags, p_offset, p_vaddr, p_paddr, p_filesz, p_memsz,
         p_align) = struct.unpack_from("<IIQQQQQQ", data, off)
        flags = ""
        if p_flags & 0x4:
            flags += "R"
        if p_flags & 0x2:
            flags += "W"
        if p_flags & 0x1:
            flags += "X"
        program_headers.append({
            "index": idx,
            "type": ELF_PROGRAM_TYPES.get(p_type, f"type_{p_type}"),
            "flags": flags,
            "offset": p_offset,
            "vaddr": p_vaddr,
            "paddr": p_paddr,
            "filesz": p_filesz,
            "memsz": p_memsz,
            "align": p_align,
        })

    symbols: list[dict[str, Any]] = []
    for sec in sections:
        if sec["type"] != "SYMTAB":
            continue
        symtab = raw_sections[sec["index"]]
        strtab_idx = sec["link"]
        if strtab_idx >= len(raw_sections):
            raise GoldenError("ELF symbol table has invalid string table link")
        strtab = section_bytes(raw_sections[strtab_idx])
        raw_symtab = section_bytes(symtab)
        entsize = sec["entsize"] or 24
        if entsize < 24:
            raise GoldenError("ELF symbol entry size is too small")
        count = len(raw_symtab) // entsize
        for idx in range(count):
            (st_name, st_info, st_other, st_shndx, st_value,
             st_size) = struct.unpack_from("<IBBHQQ", raw_symtab,
                                           idx * entsize)
            name = cstring(strtab, st_name)
            if not name:
                continue
            bind = st_info >> 4
            stype = st_info & 0xF
            symbols.append({
                "name": name,
                "bind": ELF_SYMBOL_BINDS.get(bind, f"bind_{bind}"),
                "type": ELF_SYMBOL_TYPES.get(stype, f"type_{stype}"),
                "visibility": st_other & 0x3,
                "shndx": st_shndx,
                "value": st_value,
                "size": st_size,
            })
    return {
        "format": "elf64-le",
        "type": etype,
        "machine": machine,
        "arch": machine if machine in SUPPORTED_ARCHES else "other",
        "version": e_version,
        "entry": e_entry,
        "flags": e_flags,
        "ehsize": e_ehsize,
        "phentsize": e_phentsize,
        "phnum": e_phnum,
        "shentsize": e_shentsize,
        "shnum": e_shnum,
        "shstrndx": e_shstrndx,
        "sha256": sha256_hex(data),
        "size": len(data),
        "sections": sections,
        "program_headers": program_headers,
        "symbols": symbols,
    }


def validate_rel_path(value: Any, what: str) -> str:
    if not isinstance(value, str) or not value:
        raise GoldenError(f"{what} must be a non-empty string")
    path = Path(value)
    if path.is_absolute() or ".." in path.parts:
        raise GoldenError(f"{what} must be a relative in-tree path: {value!r}")
    return path.as_posix()


def resolve_under(base: Path, rel: str, what: str) -> Path:
    base_resolved = base.resolve()
    target = (base_resolved / rel).resolve()
    try:
        target.relative_to(base_resolved)
    except ValueError as exc:
        raise GoldenError(f"{what} escapes its directory: {rel!r}") from exc
    return target


def load_manifest(corpus_path: Path, root: Path,
                  snapshots_dir: Path) -> list[dict[str, Any]]:
    try:
        manifest = json.loads(corpus_path.read_text(encoding="utf-8"))
    except OSError as exc:
        raise GoldenError(f"cannot read corpus {corpus_path}: {exc}") from exc
    except json.JSONDecodeError as exc:
        raise GoldenError(f"invalid corpus JSON {corpus_path}: {exc}") from exc
    if not isinstance(manifest, dict):
        raise GoldenError("corpus root must be a JSON object")
    if manifest.get("schema_version") != 1:
        raise GoldenError("corpus schema_version must be 1")
    raw_cases = manifest.get("cases")
    if not isinstance(raw_cases, list) or not raw_cases:
        raise GoldenError("corpus must contain a non-empty cases list")

    seen_ids: set[str] = set()
    seen_snapshots: set[str] = set()
    cases: list[dict[str, Any]] = []
    for index, raw in enumerate(raw_cases):
        if not isinstance(raw, dict):
            raise GoldenError(f"case #{index} must be an object")
        case = dict(raw)
        case_id = case.get("id")
        if not isinstance(case_id, str) or not case_id:
            raise GoldenError(f"case #{index} has no valid id")
        if case_id in seen_ids:
            raise GoldenError(f"duplicate case id {case_id!r}")
        seen_ids.add(case_id)
        kind = case.get("kind")
        if kind not in ("text", "binary"):
            raise GoldenError(f"{case_id}: kind must be 'text' or 'binary'")
        source = validate_rel_path(case.get("source"), f"{case_id}: source")
        source_path = resolve_under(root, source, f"{case_id}: source")
        if not source_path.is_file():
            raise GoldenError(f"{case_id}: missing source fixture {source}")
        command = case.get("command")
        if (not isinstance(command, list) or not command or
                any(not isinstance(arg, str) or not arg for arg in command)):
            raise GoldenError(f"{case_id}: command must be a non-empty string list")
        tokens: set[str] = set()
        for arg in command:
            for token in PLACEHOLDER_RE.findall(arg):
                if token not in PLACEHOLDERS:
                    raise GoldenError(
                        f"{case_id}: unknown placeholder {token} in command")
                tokens.add(token)
        expect_exit = case.get("expect_exit")
        if type(expect_exit) is not int or not 0 <= expect_exit <= 255:
            raise GoldenError(f"{case_id}: expect_exit must be an int 0..255")
        if kind == "text":
            if "{output}" in tokens:
                raise GoldenError(f"{case_id}: text case cannot use {{output}}")
            if case.get("stream") not in ("stdout", "stderr"):
                raise GoldenError(f"{case_id}: stream must be stdout or stderr")
            snap = validate_rel_path(case.get("snapshot"),
                                     f"{case_id}: snapshot")
            if snap in seen_snapshots:
                raise GoldenError(f"duplicate snapshot path {snap!r}")
            seen_snapshots.add(snap)
            resolve_under(snapshots_dir, snap, f"{case_id}: snapshot")
        else:
            if "{output}" not in tokens:
                raise GoldenError(f"{case_id}: binary case must use {{output}}")
            arch = case.get("arch")
            if arch not in SUPPORTED_ARCHES:
                raise GoldenError(
                    f"{case_id}: arch must be one of {', '.join(SUPPORTED_ARCHES)}")
            binary_snap = validate_rel_path(case.get("binary_snapshot"),
                                            f"{case_id}: binary_snapshot")
            meta_snap = validate_rel_path(case.get("metadata_snapshot"),
                                          f"{case_id}: metadata_snapshot")
            for snap in (binary_snap, meta_snap):
                if snap in seen_snapshots:
                    raise GoldenError(f"duplicate snapshot path {snap!r}")
                seen_snapshots.add(snap)
                resolve_under(snapshots_dir, snap, f"{case_id}: snapshot")
        cases.append(case)
    return sorted(cases, key=lambda item: item["id"])


def expand_command(case: dict[str, Any], root: Path, output: Path | None) -> list[str]:
    source = case["source"]
    substitutions = {
        "{source}": source,
        "{source_abs}": str(root / source),
        "{output}": str(output) if output is not None else "",
    }
    expanded: list[str] = []
    for arg in case["command"]:
        for token in ("{source_abs}", "{source}", "{output}"):
            arg = arg.replace(token, substitutions[token])
        expanded.append(arg)
    return expanded


def atomic_write(path: Path, data: bytes) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    fd, tmp_name = tempfile.mkstemp(prefix=f".{path.name}.", dir=str(path.parent))
    try:
        with os.fdopen(fd, "wb") as fh:
            fh.write(data)
            fh.flush()
            os.fsync(fh.fileno())
        os.chmod(tmp_name, 0o644)
        os.replace(tmp_name, path)
    except BaseException:
        try:
            os.unlink(tmp_name)
        except OSError:
            pass
        raise


def write_snapshot(target: Path, data: bytes, rel: str) -> None:
    try:
        atomic_write(target, data)
    except OSError as exc:
        raise GoldenError(f"cannot write snapshot {rel}: {exc}") from exc


def text_diff(rel: str, expected: bytes | None, actual: bytes) -> str:
    old_lines = [] if expected is None else expected.decode(
        "utf-8", errors="replace").splitlines(keepends=True)
    new_lines = actual.decode("utf-8", errors="replace").splitlines(keepends=True)
    fromfile = f"expected/{rel}" if expected is not None else "/dev/null"
    diff = difflib.unified_diff(old_lines, new_lines, fromfile=fromfile,
                                tofile=f"actual/{rel}", lineterm="\n")
    return "".join(diff)


def binary_diff(rel: str, expected: bytes | None, actual: bytes) -> str:
    lines = [f"binary snapshot {rel}"]
    if expected is None:
        lines.append("  expected: <missing>")
        lines.append(f"  actual:   {len(actual)} bytes sha256={sha256_hex(actual)}")
        return "\n".join(lines) + "\n"
    lines.append(
        f"  expected: {len(expected)} bytes sha256={sha256_hex(expected)}")
    lines.append(f"  actual:   {len(actual)} bytes sha256={sha256_hex(actual)}")
    limit = min(len(expected), len(actual))
    offset = next((i for i in range(limit) if expected[i] != actual[i]), limit)
    lines.append(f"  first difference at byte offset {offset}")
    start = max(0, offset - 8)
    end = min(max(len(expected), len(actual)), offset + 16)
    exp_slice = expected[start:end].hex()
    act_slice = actual[start:end].hex()
    lines.append(f"  expected[{start}:{end}] = {exp_slice}")
    lines.append(f"  actual[{start}:{end}]   = {act_slice}")
    return "\n".join(lines) + "\n"


def snapshot_status(rel: str, actual: bytes, snapshots_dir: Path,
                    mode: str, is_binary: bool) -> tuple[dict[str, Any], list[str]]:
    target = resolve_under(snapshots_dir, rel, f"snapshot {rel}")
    expected: bytes | None = None
    if target.exists():
        if not target.is_file():
            raise GoldenError(f"snapshot path is not a file: {rel}")
        try:
            expected = target.read_bytes()
        except OSError as exc:
            raise GoldenError(f"cannot read snapshot {rel}: {exc}") from exc
    else:
        expected = None
    actual_sha = sha256_hex(actual)
    expected_sha = sha256_hex(expected) if expected is not None else None
    record: dict[str, Any] = {
        "path": rel,
        "actual_sha256": actual_sha,
        "actual_bytes": len(actual),
        "expected_sha256": expected_sha,
        "expected_bytes": len(expected) if expected is not None else None,
    }
    lines: list[str] = []
    if expected is not None and expected == actual:
        record["status"] = "matched"
        return record, lines
    if expected is None:
        if mode == "update-goldens":
            write_snapshot(target, actual, rel)
            record["status"] = "created"
            lines.append(f"UPDATE (new) {rel}\n")
            diff = (binary_diff(rel, None, actual) if is_binary else
                    text_diff(rel, None, actual))
            lines.append(diff)
        else:
            record["status"] = "missing"
            lines.append(f"MISSING {rel}: expected snapshot does not exist\n")
            diff = (binary_diff(rel, None, actual) if is_binary else
                    text_diff(rel, None, actual))
            lines.append(diff)
        return record, lines
    if mode == "update-goldens":
        write_snapshot(target, actual, rel)
        record["status"] = "updated"
        lines.append(f"UPDATE {rel}\n")
    else:
        record["status"] = "mismatch"
        lines.append(f"MISMATCH {rel}\n")
    diff = (binary_diff(rel, expected, actual) if is_binary else
            text_diff(rel, expected, actual))
    lines.append(diff)
    return record, lines


def run_case(case: dict[str, Any], root: Path, lang: Path,
             snapshots_dir: Path, mode: str, work_dir: Path) -> dict[str, Any]:
    case_id = case["id"]
    output_path = work_dir / (case_id.replace("/", "__") + ".out")
    if case.get("kind") == "binary":
        try:
            output_path.unlink()
        except FileNotFoundError:
            pass
    args = expand_command(case, root, output_path if case.get("kind") == "binary"
                          else None)
    env = os.environ.copy()
    env.update({
        "LC_ALL": "C",
        "LANG": "C",
        "LANGUAGE": "C",
        "TZ": "UTC",
        "SOURCE_DATE_EPOCH": "0",
        "NO_COLOR": "1",
        # Fresh store per case: check diagnostics must not depend on a warm
        # `.lang/store` cache or write hidden state into the source tree.
        "LANG_STORE": str(work_dir / ("store-" + case_id.replace("/", "_"))),
    })
    result_record: dict[str, Any] = {
        "id": case_id,
        "kind": case["kind"],
        "status": "error",
        "snapshots": [],
    }
    messages: list[str] = []
    try:
        proc = subprocess.run(
            [str(lang), *args], cwd=str(root), env=env,
            stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            timeout=TIMEOUT_SECONDS, check=False,
        )
    except subprocess.TimeoutExpired:
        result_record["message"] = f"command timed out after {TIMEOUT_SECONDS}s"
        return result_record
    except OSError as exc:
        result_record["message"] = f"cannot execute compiler: {exc}"
        return result_record

    if proc.returncode != case["expect_exit"]:
        detail = normalize_text(
            f"exit code {proc.returncode}, expected {case['expect_exit']}\n"
            f"stdout:\n{proc.stdout.decode('utf-8', errors='replace')}"
            f"stderr:\n{proc.stderr.decode('utf-8', errors='replace')}",
            root=root, cwd=root, tmp=work_dir,
        )
        result_record["message"] = detail
        return result_record

    snapshot_records: list[dict[str, Any]] = []
    diffs: list[str] = []
    try:
        if case["kind"] == "text":
            stream = case["stream"]
            captured = proc.stdout if stream == "stdout" else proc.stderr
            other = proc.stderr if stream == "stdout" else proc.stdout
            if other:
                other_name = "stderr" if stream == "stdout" else "stdout"
                raise GoldenError(
                    normalize_text(
                        f"unexpected {other_name} output: "
                        + other.decode("utf-8", errors="replace"),
                        root=root, cwd=root, tmp=work_dir))
            actual = normalized_bytes(captured, root, work_dir)
            rec, lines = snapshot_status(case["snapshot"], actual,
                                         snapshots_dir, mode, is_binary=False)
            snapshot_records.append(rec)
            diffs.extend(lines)
        else:
            if not output_path.is_file():
                raise GoldenError(
                    f"command succeeded but did not create {output_path.name}")
            if proc.stdout or proc.stderr:
                raise GoldenError(
                    normalize_text(
                        "unexpected output during binary emit: "
                        + (proc.stdout + proc.stderr).decode(
                            "utf-8", errors="replace"),
                        root=root, cwd=root, tmp=work_dir))
            binary = output_path.read_bytes()
            metadata = parse_elf_metadata(binary)
            if metadata["arch"] != case["arch"]:
                raise GoldenError(
                    f"emitted arch {metadata['arch']!r} does not match "
                    f"case arch {case['arch']!r}")
            meta_bytes = (json.dumps(metadata, indent=2, sort_keys=True) +
                          "\n").encode("utf-8")
            bin_rec, bin_lines = snapshot_status(
                case["binary_snapshot"], binary, snapshots_dir, mode,
                is_binary=True)
            meta_rec, meta_lines = snapshot_status(
                case["metadata_snapshot"], meta_bytes, snapshots_dir, mode,
                is_binary=False)
            snapshot_records.extend([bin_rec, meta_rec])
            diffs.extend(bin_lines + meta_lines)
    except (GoldenError, OSError) as exc:
        result_record["message"] = normalize_text(
            str(exc), root=root, cwd=root, tmp=work_dir)
        return result_record

    snapshot_records.sort(key=lambda item: item["path"])
    result_record["snapshots"] = snapshot_records
    statuses = {item["status"] for item in snapshot_records}
    if "mismatch" in statuses:
        result_record["status"] = "mismatch"
    elif "missing" in statuses:
        result_record["status"] = "missing"
    elif statuses & {"updated", "created"}:
        result_record["status"] = "updated"
    else:
        result_record["status"] = "pass"
    result_record["_diffs"] = diffs
    return result_record


def write_receipt(path: Path, receipt: dict[str, Any]) -> None:
    data = (json.dumps(receipt, indent=2, sort_keys=True) + "\n").encode("utf-8")
    atomic_write(path, data)


def build_receipt(mode: str, selected: list[str], results: list[dict[str, Any]],
                  ok: bool) -> dict[str, Any]:
    clean_cases: list[dict[str, Any]] = []
    totals: dict[str, int] = {
        "cases": len(results),
        "passed": 0,
        "mismatched": 0,
        "missing": 0,
        "errors": 0,
        "updated": 0,
        "snapshots": 0,
        "snapshots_matched": 0,
        "snapshots_changed": 0,
    }
    for result in sorted(results, key=lambda item: item["id"]):
        status = result["status"]
        if status == "pass":
            totals["passed"] += 1
        elif status == "mismatch":
            totals["mismatched"] += 1
        elif status == "missing":
            totals["missing"] += 1
        elif status == "updated":
            totals["updated"] += 1
        else:
            totals["errors"] += 1
        snaps = sorted(result.get("snapshots", []),
                       key=lambda item: item["path"])
        totals["snapshots"] += len(snaps)
        for snap in snaps:
            if snap["status"] == "matched":
                totals["snapshots_matched"] += 1
            else:
                totals["snapshots_changed"] += 1
        clean_case: dict[str, Any] = {
            "id": result["id"],
            "kind": result["kind"],
            "status": status,
            "snapshots": snaps,
        }
        if "message" in result:
            clean_case["message"] = result["message"]
        clean_cases.append(clean_case)
    return {
        "schema_version": 1,
        "kind": "golden",
        "mode": mode,
        "ok": ok,
        "selected_cases": sorted(selected),
        "totals": totals,
        "cases": clean_cases,
    }


def parse_args(argv: list[str] | None) -> argparse.Namespace:
    parser = argparse.ArgumentParser(
        description="Verify or update deterministic Lore golden snapshots.")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--verify", dest="mode", action="store_const",
                      const="verify", help="verify snapshots (default)")
    mode.add_argument("--update-goldens", dest="mode", action="store_const",
                      const="update-goldens",
                      help="rewrite changed snapshots and print diffs")
    parser.set_defaults(mode="verify")
    parser.add_argument("--root", default=str(SCRIPT_ROOT),
                        help="repository root (default: this checkout)")
    parser.add_argument("--lang", default=None,
                        help="compiler binary (default: <root>/build/lang)")
    parser.add_argument("--corpus", default=None,
                        help="corpus manifest (default: <root>/tests/golden/cases.json)")
    parser.add_argument("--snapshots", default=None,
                        help="snapshot directory (default: <root>/tests/golden/snapshots)")
    parser.add_argument("--receipt", default=None,
                        help="receipt path (default: <root>/build/golden-receipt.json)")
    parser.add_argument("--case", action="append", default=[],
                        help="run only the given case id (repeatable)")
    return parser.parse_args(argv)


def main(argv: list[str] | None = None) -> int:
    args = parse_args(argv)
    root = Path(args.root).resolve()
    if not root.is_dir():
        print(f"golden: error: repository root not found: {root}",
              file=sys.stderr)
        return 2
    lang = Path(args.lang).resolve() if args.lang else root / DEFAULT_LANG
    corpus = Path(args.corpus).resolve() if args.corpus else root / DEFAULT_CORPUS
    snapshots = (Path(args.snapshots).resolve() if args.snapshots
                 else root / DEFAULT_SNAPSHOTS)
    receipt_path = (Path(args.receipt).resolve() if args.receipt
                    else root / DEFAULT_RECEIPT)
    if not lang.is_file() or not os.access(lang, os.X_OK):
        print(f"golden: error: compiler binary not found or not executable: {lang}",
              file=sys.stderr)
        return 2
    try:
        cases = load_manifest(corpus, root, snapshots)
    except GoldenError as exc:
        print(f"golden: error: {exc}", file=sys.stderr)
        return 2
    by_id = {case["id"]: case for case in cases}
    selected = sorted(set(args.case)) if args.case else [c["id"] for c in cases]
    for case_id in selected:
        if case_id not in by_id:
            print(f"golden: error: unknown case {case_id!r}", file=sys.stderr)
            return 2
    cases = [by_id[case_id] for case_id in selected]
    if not cases:
        print("golden: error: no cases selected", file=sys.stderr)
        return 2

    results: list[dict[str, Any]] = []
    with tempfile.TemporaryDirectory(prefix="lore-golden-") as td:
        work_dir = Path(td)
        for case in cases:
            result = run_case(case, root, lang, snapshots, args.mode, work_dir)
            diffs = result.pop("_diffs", [])
            results.append(result)
            print(f"[{result['status']}] {case['id']}")
            if "message" in result:
                print(result["message"].rstrip())
            for diff in diffs:
                sys.stdout.write(diff)
                if not diff.endswith("\n"):
                    sys.stdout.write("\n")

    ok = all(item["status"] in ("pass", "updated") for item in results)
    receipt = build_receipt(args.mode, args.case, results, ok)
    try:
        write_receipt(receipt_path, receipt)
    except OSError as exc:
        print(f"golden: error: cannot write receipt {receipt_path}: {exc}",
              file=sys.stderr)
        return 2
    totals = receipt["totals"]
    if ok:
        print(f"golden: OK ({totals['cases']} cases, "
              f"{totals['snapshots']} snapshots, mode={args.mode})")
        return 0
    print(f"golden: FAILED ({totals['mismatched']} mismatched, "
          f"{totals['missing']} missing, {totals['errors']} errors, "
          f"mode={args.mode})", file=sys.stderr)
    return 1


if __name__ == "__main__":
    raise SystemExit(main())
