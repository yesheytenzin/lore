#!/usr/bin/env python3
"""Focused nested-call trap backtrace tests across native backends.

Builds the same nested divide-by-zero program with direct x86-64, fast
x86-64, direct AArch64 (run under qemu-aarch64 when available) and LLVM,
then checks that each trap backtrace names inner/middle/main with source
locations without any manual lang_rt_frame_push hooks.
"""
from __future__ import annotations

import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
LANG = ROOT / "build" / "lang"
QEMU = shutil.which("qemu-aarch64-static") or shutil.which("qemu-aarch64")

SRC = """fn inner(x: i32) -> i32 {
    return 100 / x;
}
fn middle(x: i32) -> i32 {
    return inner(x) + 1;
}
fn main() -> i32 {
    print_i32(middle(0));
    return 0;
}
"""

RAW_SRC = """extern "C" fn lang_rt_frame_reset();
extern "C" fn lang_rt_backtrace_print(fd: i32);
fn raw_inner() -> void {
    unchecked "runtime hook" {
        lang_rt_frame_reset();
        lang_rt_backtrace_print(2);
    }
}
fn raw_middle() -> void {
    raw_inner();
}
fn main() -> i32 {
    raw_middle();
    return 0;
}
"""

RAW_ORDER = ("raw_inner", "raw_middle", "main")

# Expected source locations: declaration line and first column = 1.
ORDER = ("inner", "middle", "main")
SRC_LINES = {"inner": 1, "middle": 4, "main": 7}
RAW_LINES = {"raw_inner": 3, "raw_middle": 9, "main": 12}


def run(cmd, **kw):
    return subprocess.run([str(c) for c in cmd], text=True,
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE, **kw)


def fail(msg):
    raise AssertionError(msg)


def check_backtrace(backend: str, res: subprocess.CompletedProcess[str]):
    if res.returncode != 101:
        fail(f"{backend}: expected trap exit 101, got {res.returncode}\n"
             f"stderr={res.stderr!r}")
    lines = res.stderr.splitlines()
    if not lines or "runtime error [R0003]: divide by zero" not in lines[0]:
        fail(f"{backend}: missing trap diagnostic: {res.stderr!r}")
    frames = [ln for ln in lines[1:] if ln.startswith("  at ")]
    if len(frames) < 3:
        fail(f"{backend}: expected >=3 source frames, got {frames!r}\n"
             f"stderr={res.stderr!r}")
    names = []
    for ln in frames:
        m = re.fullmatch(r"  at ([A-Za-z0-9_]+) \(([^:()]+):(\d+):(\d+)\)", ln)
        if not m:
            fail(f"{backend}: malformed source frame line {ln!r}")
        name, fname, line, col = m.group(1), m.group(2), int(m.group(3)), int(m.group(4))
        if fname != "bt_nested.lore":
            fail(f"{backend}: frame missing logical source file: {ln!r}")
        if name in SRC_LINES and line != SRC_LINES[name]:
            fail(f"{backend}: {name} frame line {line} != {SRC_LINES[name]}")
        if name in SRC_LINES and col != 1:
            fail(f"{backend}: {name} frame column {col} != 1")
        names.append(name)
    if tuple(names[:3]) != ORDER:
        fail(f"{backend}: expected innermost-first {ORDER!r}, got {names!r}")


def check_lbt1_metadata(path: Path, label: str, raw_backend: bool):
    data = path.read_bytes()
    want_flags = 0 if raw_backend else 2
    off = -1
    scan = 0
    while True:
        cand = data.find(b"LBT1", scan)
        if cand < 0:
            break
        scan = cand + 1
        if cand + 32 > len(data):
            continue
        version, flags = struct.unpack_from("<HH", data, cand + 4)
        count = struct.unpack_from("<I", data, cand + 8)[0]
        total = struct.unpack_from("<Q", data, cand + 24)[0]
        if version == 1 and flags == want_flags and 0 < count < 100000 and \
                32 <= total <= len(data) - cand:
            off = cand
            break
    if off < 0:
        fail(f"{label}: missing __lang_bt_meta LBT1 table")
    version, flags = struct.unpack_from("<HH", data, off + 4)
    count = struct.unpack_from("<I", data, off + 8)[0]
    cie_off, cie_len = struct.unpack_from("<II", data, off + 16)
    total = struct.unpack_from("<Q", data, off + 24)[0]
    if raw_backend:
        if flags != 0:
            fail(f"{label}: raw backend metadata flags {flags} != full CFI")
        if cie_len == 0 or cie_off + cie_len > total:
            fail(f"{label}: raw backend LBT1 missing CIE CFI")
        if b"\x0c" not in data[off + cie_off:off + cie_off + cie_len]:
            fail(f"{label}: raw backend CIE has no CFA opcode")
        for i in range(count):
            ent = off + 32 + 48 * i
            if ent + 48 > off + total:
                fail(f"{label}: LBT1 entry {i} outside table")
            size, cfi_off, cfi_len = struct.unpack_from("<Q", data, ent + 8)[0], \
                struct.unpack_from("<I", data, ent + 32)[0], \
                struct.unpack_from("<I", data, ent + 36)[0]
            if size == 0 or cfi_len == 0 or cfi_off + cfi_len > total:
                fail(f"{label}: LBT1 entry {i} missing range/CFI")
    else:
        if flags != 2:
            fail(f"{label}: LLVM metadata flags {flags} != symbol-only 2")
        for i in range(count):
            ent = off + 32 + 48 * i
            if ent + 48 > off + total:
                fail(f"{label}: LBT1 entry {i} outside table")
            size = struct.unpack_from("<Q", data, ent + 8)[0]
            if size != 0:
                fail(f"{label}: LLVM symbol-only entry {i} has size {size}")


def check_raw_backtrace(backend: str, res: subprocess.CompletedProcess[str]):
    if res.returncode != 0:
        fail(f"{backend} raw: expected exit 0, got {res.returncode}\n"
             f"stderr={res.stderr!r}")
    frames = [ln for ln in res.stderr.splitlines() if ln.startswith("  at ")]
    names = []
    for ln in frames:
        m = re.fullmatch(r"  at ([A-Za-z0-9_]+) \(([^:()]+):(\d+):(\d+)\)", ln)
        if m:
            name, fname, line, col = m.group(1), m.group(2), int(m.group(3)), int(m.group(4))
            if fname != "bt_raw.lore":
                fail(f"{backend} raw: bad source file in {ln!r}")
            if name in RAW_LINES and line != RAW_LINES[name]:
                fail(f"{backend} raw: {name} line {line} != "
                     f"{RAW_LINES[name]}")
            if name in RAW_LINES and col != 1:
                fail(f"{backend} raw: {name} column {col} != 1")
            names.append(name)
        elif re.fullmatch(r"  at 0x[0-9a-fA-F]+", ln):
            pass  # runtime/startup frames outside source module
        else:
            fail(f"{backend} raw: malformed frame line {ln!r}")
    # Optimizing backends may inline trivial wrappers; require the remaining
    # source frames to be an ordered subsequence of the call chain.
    if not names or names[0] != RAW_ORDER[0] or "main" not in names:
        fail(f"{backend} raw: expected ordered frames from {RAW_ORDER!r}, "
             f"got {names!r}\nstderr={res.stderr!r}")
    it = iter(RAW_ORDER)
    if not all(n in it for n in names):
        fail(f"{backend} raw: frames out of order {names!r}")
    for ln in frames:
        if " (bt_raw.lore:" in ln and "bt_raw.lore" not in ln:
            fail(f"{backend} raw: bad source frame {ln!r}")


def main() -> int:
    if not LANG.is_file():
        print("test_backtrace_native: build/lang missing; run make first")
        return 2
    if QEMU is None:
        fail("qemu-aarch64-static/qemu-aarch64 is required for ARM64 "
             "backtrace parity checks")
    with tempfile.TemporaryDirectory(prefix="lang-bt-native-") as td:
        tmp = Path(td)
        src = tmp / "bt_nested.lore"
        src.write_text(SRC, encoding="utf-8")
        cases = [
            ("direct", ["--backend=direct"], []),
            ("fast", ["--backend=fast"], []),
            ("arm64", ["--backend=arm64"], [QEMU] if QEMU else None),
            ("fast-arm64", ["--backend=fast", "--target=aarch64"],
             [QEMU] if QEMU else None),
            ("llvm", ["--backend=llvm"], []),
        ]
        modes = [
            ("default", []),
            ("pie", ["--emit=pie"]),
            ("shared-runtime", ["--runtime=shared"]),
            ("object-link", ["--emit=obj"]),
        ]
        tested = 0
        for name, flags, runner in cases:
            for mode, mode_flags in modes:
                if name == "llvm" and mode in ("pie", "object-link"):
                    continue
                label = f"{name}/{mode}"
                if mode == "object-link":
                    obj = tmp / f"bt_{name}.o"
                    exe = tmp / f"bt_{name}_{mode}"
                    b = run([LANG, "build", *flags, *mode_flags,
                             src, "-o", obj])
                    if b.returncode != 0:
                        fail(f"{label}: object build failed:\n{b.stderr}")
                    l = run([LANG, "link", "-o", exe, obj])
                    if l.returncode != 0:
                        fail(f"{label}: link failed:\n{l.stderr}")
                else:
                    exe = tmp / f"bt_{name}_{mode}"
                    b = run([LANG, "build", *flags, *mode_flags,
                             src, "-o", exe])
                    if b.returncode != 0:
                        fail(f"{label}: build failed:\n{b.stderr}")
                res = run([*runner, exe])
                check_backtrace(label, res)
                if mode == "object-link" or name == "llvm":
                    check_lbt1_metadata(exe, label, name != "llvm")
                tested += 1
                print(f"{label}: nested trap backtrace OK")
        if tested == 0:
            fail("no backend tested")
        raw_src = tmp / "bt_raw.lore"
        raw_src.write_text(RAW_SRC, encoding="utf-8")
        raw_tested = 0
        raw_modes = [
            ("default", []),
            ("shared-runtime", ["--runtime=shared"]),
        ]
        for name, flags, runner in cases:
            for mode, mode_flags in raw_modes:
                label = f"{name}/{mode}"
                exe = tmp / f"bt_raw_{name}_{mode}"
                b = run([LANG, "build", *flags, *mode_flags,
                         raw_src, "-o", exe])
                if b.returncode != 0:
                    fail(f"{label} raw: build failed:\n{b.stderr}")
                res = run([*runner, exe])
                check_raw_backtrace(label, res)
                if b"LBT1" in exe.read_bytes():
                    check_lbt1_metadata(exe, f"{label}/raw",
                                        name != "llvm")
                raw_tested += 1
                print(f"{label}: raw backtrace symbolization OK")
        if raw_tested == 0:
            fail("no backend tested for raw backtrace")
        print("ALL NATIVE BACKTRACE TESTS PASSED")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except AssertionError as exc:
        print(f"FAIL: {exc}", file=sys.stderr)
        raise SystemExit(1)
