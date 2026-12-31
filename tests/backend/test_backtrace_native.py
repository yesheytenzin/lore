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

# Expected source locations: declaration line and first column = 1.
ORDER = ("inner", "middle", "main")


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
        names.append(m.group(1))
    if tuple(names[:3]) != ORDER:
        fail(f"{backend}: expected innermost-first {ORDER!r}, got {names!r}")
    for ln in frames[:3]:
        if "bt_nested.lore" not in ln:
            fail(f"{backend}: frame missing logical source file: {ln!r}")


def main() -> int:
    if not LANG.is_file():
        print("test_backtrace_native: build/lang missing; run make first")
        return 2
    with tempfile.TemporaryDirectory(prefix="lang-bt-native-") as td:
        tmp = Path(td)
        src = tmp / "bt_nested.lore"
        src.write_text(SRC, encoding="utf-8")
        cases = [
            ("direct", ["--backend=direct"], []),
            ("fast", ["--backend=fast"], []),
            ("arm64", ["--backend=arm64"], [QEMU] if QEMU else None),
            ("llvm", ["--backend=llvm"], []),
        ]
        tested = 0
        for name, flags, runner in cases:
            if runner is None:
                print(f"{name}: qemu-aarch64 not found; skipped")
                continue
            exe = tmp / f"bt_{name}"
            b = run([LANG, "build", *flags, src, "-o", exe])
            if b.returncode != 0:
                fail(f"{name}: build failed:\n{b.stderr}")
            res = run([*runner, exe])
            check_backtrace(name, res)
            tested += 1
            print(f"{name}: nested trap backtrace OK")
        if tested == 0:
            fail("no backend tested")
        print("ALL NATIVE BACKTRACE TESTS PASSED")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except AssertionError as exc:
        print(f"FAIL: {exc}", file=sys.stderr)
        raise SystemExit(1)
