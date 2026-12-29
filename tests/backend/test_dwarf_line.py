#!/usr/bin/env python3
"""Tests for the deterministic DWARF v4 .debug_line builder.

Compiles a strict C harness, emits `.debug_line` images, wraps them in a
minimal ELF64 relocatable object, and cross-checks the mapping with
`readelf --debug-dump=decodedline` (plus `llvm-dwarfdump --debug-line`
when available). Also parses the raw DWARF v4 header to verify zero
timestamps/file lengths, deterministic sorted tables and byte identity.
"""
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SRC = ROOT / "src"
BACKEND = SRC / "backend" / "dwarf_line.c"
HARNESS = ROOT / "tests" / "backend" / "dwarf_line_harness.c"
BOUNDS_HARNESS = (ROOT / "tests" / "backend" /
                  "dwarf_line_bounds_harness.c")

CFLAGS = [
    "-std=c11",
    f"-I{SRC}",
    "-D_POSIX_C_SOURCE=200809L",
    "-D_DEFAULT_SOURCE=1",
    "-Wall", "-Wextra", "-Wpedantic", "-Wshadow", "-Wconversion",
    "-Wcast-qual", "-Wstrict-prototypes", "-Wmissing-prototypes",
    "-Wvla", "-Wformat=2", "-fno-common",
    "-Werror=implicit-function-declaration", "-Werror",
]

STANDARD_OPCODE_LENGTHS = [0, 1, 1, 1, 1, 0, 0, 0, 1, 0, 0, 1]


def fail(msg):
    raise AssertionError(msg)


def compile_harness(tmp: Path) -> Path:
    cc = os.environ.get("CC", "cc")
    out = tmp / "dwarf_line_harness"
    cmd = [cc, *CFLAGS, str(BACKEND), str(HARNESS), "-o", str(out)]
    print("compile:", " ".join(cmd))
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        print(res.stdout)
        print(res.stderr)
        fail("harness compilation failed (warnings are errors)")
    if res.stderr.strip():
        fail(f"compiler emitted warnings:\n{res.stderr}")
    return out


def compile_bounds_harness(tmp: Path) -> Path:
    cc = os.environ.get("CC", "cc")
    out = tmp / "dwarf_line_bounds_harness"
    cmd = [cc, *CFLAGS, str(BACKEND), str(BOUNDS_HARNESS), "-o", str(out)]
    print("compile:", " ".join(cmd))
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        print(res.stdout)
        print(res.stderr)
        fail("bounds harness compilation failed (warnings are errors)")
    if res.stderr.strip():
        fail(f"compiler emitted warnings:\n{res.stderr}")
    return out


def run_harness(harness: Path, args):
    res = subprocess.run([str(harness), *args], capture_output=True, text=True)
    if res.returncode != 0:
        fail(f"harness {' '.join(args)} failed: {res.stderr}")


def read_uleb(data: bytes, off: int):
    value = 0
    shift = 0
    while True:
        if off >= len(data):
            fail("truncated ULEB128")
        byte = data[off]
        off += 1
        value |= (byte & 0x7F) << shift
        if (byte & 0x80) == 0:
            return value, off
        shift += 7
        if shift > 70:
            fail("ULEB128 too long")


def read_cstr(data: bytes, off: int):
    end = data.find(b"\0", off)
    if end < 0:
        fail("unterminated string")
    return data[off:end], end + 1


def parse_debug_line(data: bytes):
    if len(data) < 16:
        fail("debug_line shorter than DWARF v4 unit header")
    unit_len = struct.unpack_from("<I", data, 0)[0]
    if unit_len + 4 != len(data):
        fail(f"unit_length={unit_len}, file size={len(data)}")
    version = struct.unpack_from("<H", data, 4)[0]
    if version != 4:
        fail(f"version={version}, expected 4")
    header_len = struct.unpack_from("<I", data, 6)[0]
    header_start = 10
    header_end = header_start + header_len
    if header_end > len(data):
        fail("header_length extends past section")

    off = header_start
    min_inst = data[off]
    max_ops = data[off + 1]
    default_is_stmt = data[off + 2]
    line_base = struct.unpack_from("<b", data, off + 3)[0]
    line_range = data[off + 4]
    opcode_base = data[off + 5]
    off += 6
    if (min_inst, max_ops, default_is_stmt, line_base, line_range,
            opcode_base) != (1, 1, 1, -5, 14, 13):
        fail("unexpected DWARF v4 line header parameters")
    std_lengths = list(data[off:off + opcode_base - 1])
    off += opcode_base - 1
    if std_lengths != STANDARD_OPCODE_LENGTHS:
        fail(f"standard_opcode_lengths={std_lengths}")

    dirs = []
    while True:
        value, off = read_cstr(data, off)
        if value == b"":
            break
        dirs.append(value.decode("utf-8"))

    files = []
    while True:
        name_raw, off = read_cstr(data, off)
        if name_raw == b"":
            break
        name = name_raw.decode("utf-8")
        dir_index, off = read_uleb(data, off)
        mtime, off = read_uleb(data, off)
        length, off = read_uleb(data, off)
        if mtime != 0:
            fail(f"file {name!r} has non-zero timestamp {mtime}")
        if length != 0:
            fail(f"file {name!r} has non-zero file length {length}")
        if dir_index > len(dirs):
            fail(f"file {name!r} has bad dir_index {dir_index}")
        full = name if dir_index == 0 else f"{dirs[dir_index - 1]}/{name}"
        files.append({
            "name": name,
            "dir_index": dir_index,
            "full": full,
            "mtime": mtime,
            "length": length,
        })
    if off != header_end:
        fail(f"header parsing ended at {off}, expected {header_end}")

    for path in dirs + [f["full"] for f in files]:
        if path.startswith("/") or path.startswith("\\"):
            fail(f"absolute path leaked into .debug_line: {path!r}")
        if re.match(r"^[A-Za-z]:", path):
            fail(f"drive path leaked into .debug_line: {path!r}")

    program = data[header_end:]
    if len(program) < 3:
        fail("empty/invalid line number program")
    return {
        "unit_length": unit_len,
        "version": version,
        "header_length": header_len,
        "dirs": dirs,
        "files": files,
        "program": program,
    }


def make_elf_object(debug_line: bytes) -> bytes:
    """Minimal ELF64 x86-64 relocatable object with .text/.debug_line."""
    shstr = b"\0.text\0.debug_line\0.shstrtab\0"
    text = b"\x90" * 0x120
    sections = [
        (1, 1, 0x6, text, 16),       # .text
        (7, 1, 0, debug_line, 1),    # .debug_line
        (19, 3, 0, shstr, 1),        # .shstrtab
    ]
    out = bytearray(b"\0" * 64)
    off = 64
    placed = []
    for _name, _typ, _flags, payload, align in sections:
        while off % align != 0:
            out.append(0)
            off += 1
        placed.append((off, len(payload)))
        out.extend(payload)
        off += len(payload)
    while off % 8 != 0:
        out.append(0)
        off += 1
    shoff = off
    out.extend(b"\0" * 64)  # SHT_NULL
    for (name, typ, flags, _payload, align), (offset, size) in zip(
            sections, placed):
        out.extend(struct.pack("<IIQQQQIIQQ", name, typ, flags, 0,
                               offset, size, 0, 0, align, 0))
    e_ident = b"\x7fELF" + bytes([2, 1, 1, 0]) + b"\0" * 8
    header = struct.pack("<16sHHIQQQIHHHHHH", e_ident, 1, 62, 1, 0, 0,
                         shoff, 0, 64, 0, 0, 64, 4, 3)
    out[:64] = header
    return bytes(out)


def parse_decodedline(text: str):
    rows = {}
    current_heading = None
    for raw in text.splitlines():
        line = raw.rstrip()
        if not line:
            continue
        m = re.match(
            r"^(\S+)\s+(\d+|-)\s+(0x[0-9A-Fa-f]+|0)(?:\s|$)", line)
        if not m:
            stripped = line.strip()
            if stripped.endswith(":") or stripped.endswith(":[++]"):
                current_heading = stripped.rstrip(":").removesuffix("[++]")
            continue
        fname, lineno = m.group(1), m.group(2)
        addr = (int(m.group(3), 16) if m.group(3).startswith("0x")
                else int(m.group(3), 10))
        rows[addr] = (fname, lineno, current_heading)
    return rows


def parse_llvm_line(text: str):
    rows = {}
    for raw in text.splitlines():
        m = re.match(
            r"^0x([0-9a-fA-F]+)\s+(\d+)\s+(\d+)\s+(\d+)\s+\d+\s+\d+\s+\d+"
            r"(.*)$", raw.strip())
        if not m:
            continue
        addr = int(m.group(1), 16)
        line = int(m.group(2))
        column = int(m.group(3))
        file_idx = int(m.group(4))
        is_end = "end_sequence" in m.group(5)
        rows[addr] = {
            "line": line,
            "column": column,
            "file_index": file_idx,
            "end_sequence": is_end,
        }
    return rows


def main():
    tmp = Path(tempfile.mkdtemp(prefix="lang-dwarf-line-test-"))
    try:
        harness = compile_harness(tmp)
        run_harness(harness, ["self-check"])

        # DWARF32 unit_length overflow guard boundary checks.
        bounds_harness = compile_bounds_harness(tmp)
        bounds_res = subprocess.run([str(bounds_harness)],
                                    capture_output=True, text=True)
        sys.stdout.write(bounds_res.stdout)
        sys.stderr.write(bounds_res.stderr)
        if bounds_res.returncode != 0:
            fail("dwarf_line bounds harness failed")
        if "checks passed" not in bounds_res.stdout:
            fail(f"unexpected bounds harness output: {bounds_res.stdout!r}")

        raw_path = tmp / "sample.debug_line"
        alt_path = tmp / "sample-alt.debug_line"
        raw2_path = tmp / "sample2.debug_line"
        raw_line_path = tmp / "raw.debug_line"
        run_harness(harness, ["emit", str(raw_path)])
        run_harness(harness, ["emit", str(raw2_path)])
        run_harness(harness, ["emit-alt", str(alt_path)])
        run_harness(harness, ["emit-raw", str(raw_line_path)])

        data = raw_path.read_bytes()
        if data != raw2_path.read_bytes():
            fail("identical builds are not byte-identical")
        if data != alt_path.read_bytes():
            fail("file registration order changed emitted bytes")
        print(f".debug_line sample size: {len(data)} bytes")

        parsed = parse_debug_line(data)
        if parsed["dirs"] != ["src"]:
            fail(f"unexpected directory table: {parsed['dirs']}")
        full_paths = [f["full"] for f in parsed["files"]]
        expected_paths = [
            "src/caf\u00e9.lore",
            "src/main.lore",
            "src/util.lore",
            "top.lore",
        ]
        if full_paths != expected_paths:
            fail(f"file table {full_paths} != {expected_paths}")
        dir_indices = [f["dir_index"] for f in parsed["files"]]
        if dir_indices != [1, 1, 1, 0]:
            fail(f"dir_indices {dir_indices}")
        if parsed["program"][:2] != b"\x00\x09" or parsed["program"][2] != 2:
            fail("program does not begin with extended set_address")
        if b"\x00\x01\x01" not in parsed["program"]:
            fail("program lacks extended end_sequence")

        # Raw emit (normalization off) still produces valid relative tables.
        raw_parsed = parse_debug_line(raw_line_path.read_bytes())
        if raw_parsed["files"][0]["full"] != "src/raw.lore":
            fail(f"raw path not preserved: {raw_parsed['files']}")
        if raw_parsed["files"][0]["dir_index"] != 1:
            fail("raw path directory index mismatch")

        obj = tmp / "sample.o"
        obj.write_bytes(make_elf_object(data))

        readelf = shutil.which("readelf")
        if readelf is None:
            fail("readelf not found; required to verify .debug_line")
        res = subprocess.run(
            [readelf, "--debug-dump=decodedline", str(obj)],
            capture_output=True)
        text = res.stdout.decode("utf-8", errors="replace")
        if res.returncode != 0:
            fail(f"readelf decodedline failed: {res.stderr!r}")

        rows = parse_decodedline(text)
        expected_rows = {
            0x400078: ("main.lore", "10"),
            0x40007C: ("util.lore", "20"),
            0x400080: ("top.lore", "1"),
            0x400088: ("main.lore", "11"),
            0x40008C: ("caf\u00e9.lore", "100"),
            0x400100: ("util.lore", "42"),
            0x400108: ("util.lore", "43"),
        }
        for addr, (fname, lineno) in expected_rows.items():
            if addr not in rows:
                fail(f"readelf decodedline missing row {addr:#x}: {text}")
            got_name, got_line, _heading = rows[addr]
            if got_name != fname or got_line != lineno:
                fail(f"readelf row {addr:#x}: got {got_name}/{got_line}, "
                     f"wanted {fname}/{lineno}")
        # Directory headings from readelf verify directory + basename mapping.
        for heading in ("src/main.lore", "src/util.lore", "src/caf\u00e9.lore"):
            if heading not in text:
                fail(f"readelf decodedline missing path heading {heading}")
        print("readelf --debug-dump=decodedline: OK")

        rawdump = subprocess.run(
            [readelf, "--debug-dump=rawline", str(obj)],
            capture_output=True, text=True)
        if rawdump.returncode != 0:
            fail(f"readelf rawline failed: {rawdump.stderr}")
        if "DWARF Version:               4" not in rawdump.stdout:
            fail("readelf rawline did not report DWARF v4")
        for file_entry in parsed["files"]:
            entry_line = re.search(
                rf"^\s*\d+\s+\d+\s+{file_entry['mtime']}\s+"
                rf"{file_entry['length']}\s+{re.escape(file_entry['name'])}$",
                rawdump.stdout, re.MULTILINE)
            if entry_line is None:
                fail(f"rawline file table mismatch for {file_entry['name']}")

        llvm = shutil.which("llvm-dwarfdump")
        if llvm is not None:
            res = subprocess.run(
                [llvm, "--debug-line", str(obj)],
                capture_output=True, text=True)
            if res.returncode != 0:
                fail(f"llvm-dwarfdump failed: {res.stderr}")
            lrows = parse_llvm_line(res.stdout)
            expected_full = {
                0x400078: (10, 3, 2),
                0x40007C: (20, 0, 3),
                0x400080: (1, 1, 4),
                0x400088: (11, 5, 2),
                0x40008C: (100, 2, 1),
                0x400100: (42, 5, 3),
                0x400108: (43, 5, 3),
            }
            for addr, (line, col, fidx) in expected_full.items():
                if addr not in lrows:
                    fail(f"llvm-dwarfdump missing row {addr:#x}")
                got = lrows[addr]
                if (got["line"], got["column"], got["file_index"]) != (
                        line, col, fidx):
                    fail(f"llvm row {addr:#x}: {got}, wanted "
                         f"line={line} col={col} file={fidx}")
            if lrows[0x400090]["end_sequence"] is not True:
                fail("llvm-dwarfdump missing end_sequence at 0x400090")
            if lrows[0x400109]["end_sequence"] is not True:
                fail("llvm-dwarfdump missing auto-closed end_sequence "
                     "at 0x400109")
            print("llvm-dwarfdump --debug-line: OK")
        else:
            print("llvm-dwarfdump not found; skipped optional column check")

        # Raw object gets decoded too (0-based object offsets).
        raw_obj = tmp / "raw.o"
        raw_obj.write_bytes(make_elf_object(raw_line_path.read_bytes()))
        res = subprocess.run(
            [readelf, "--debug-dump=decodedline", str(raw_obj)],
            capture_output=True)
        if res.returncode != 0:
            fail(f"readelf raw object failed: {res.stderr!r}")
        rtext = res.stdout.decode("utf-8", errors="replace")
        rrows = parse_decodedline(rtext)
        if rrows.get(0, (None, None, None))[:2] != ("raw.lore", "7"):
            fail(f"raw object decodedline mismatch:\n{rtext}")

        # No timestamp/path leakage in textual tool output either.
        for needle in ("/home/", "/tmp/", str(Path.home())):
            if needle and needle in text:
                fail(f"host path leaked into decoded output: {needle}")

        print("ALL DWARF LINE TESTS PASSED")
        return 0
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    try:
        sys.exit(main())
    except AssertionError as exc:
        print(f"FAIL: {exc}", file=sys.stderr)
        sys.exit(1)
