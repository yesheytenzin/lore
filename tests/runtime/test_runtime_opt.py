#!/usr/bin/env python3
"""Safety and trap-parity tests for runtime fast-path helpers.

Assembles src/runtime/librt_x64.S, compiles tests/runtime/runtime_opt_harness.c
against it, and runs the deterministic boundary/canary/trap harness twice,
requiring byte-identical output and exit 0.  This complements
test_librt_receipt.py (allocator/channel stress) with exhaustive short/long
length and alignment coverage for memcpy/memset/str_eq/str_cmp/str_concat and
fork-checked trap/fatal exit codes.
"""
from __future__ import annotations

import os
import platform
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
RUNTIME = ROOT / "src" / "runtime"
ASM = RUNTIME / "librt_x64.S"
HARNESS = ROOT / "tests" / "runtime" / "runtime_opt_harness.c"


def fail(msg: str) -> None:
    print(f"test_runtime_opt: FAIL: {msg}", file=sys.stderr)
    raise SystemExit(1)


def main() -> int:
    if not (sys.platform.startswith("linux") and
            platform.machine().lower() in ("x86_64", "amd64")):
        fail("requires Linux x86-64")
    cc = os.environ.get("CC") or shutil.which("cc") or shutil.which("gcc")
    as_bin = os.environ.get("AS", "as")
    if not cc or not shutil.which(as_bin):
        fail("requires a C compiler and GNU as")
    with tempfile.TemporaryDirectory(prefix="lang-runtime-opt-") as tmp:
        tmp_path = Path(tmp)
        obj = tmp_path / "librt.o"
        exe = tmp_path / "runtime_opt_harness"
        res = subprocess.run(
            [as_bin, "--64", "--fatal-warnings", "-o", str(obj), str(ASM)],
            capture_output=True, text=True)
        if res.returncode != 0:
            fail(f"assembling librt_x64.S failed:\n{res.stdout}{res.stderr}")
        res = subprocess.run(
            [cc, "-std=c11", "-O2", "-Wall", "-Wextra", "-Wpedantic",
             "-Werror", "-I", str(RUNTIME), str(HARNESS), str(obj),
             "-o", str(exe)],
            capture_output=True, text=True)
        if res.returncode != 0:
            fail(f"compiling harness failed:\n{res.stdout}{res.stderr}")
        outputs = []
        for _ in range(2):
            res = subprocess.run([str(exe)], capture_output=True, text=True,
                                 timeout=120)
            if res.returncode != 0:
                fail(f"harness failed ({res.returncode}):\n"
                     f"{res.stdout}{res.stderr}")
            if res.stderr:
                fail(f"harness unexpected stderr: {res.stderr!r}")
            outputs.append(res.stdout)
        if outputs[0] != outputs[1]:
            fail(f"deterministic output drift: {outputs[0]!r} vs "
                 f"{outputs[1]!r}")
        if not outputs[0].startswith("runtime-opt: OK checksum="):
            fail(f"unexpected harness output: {outputs[0]!r}")
        print(f"test_runtime_opt: OK — {outputs[0].strip()}")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except subprocess.TimeoutExpired as exc:
        fail(f"timeout: {exc}")
