#!/usr/bin/env python3
"""Deterministic ABI v6 runtime benchmark/stress receipt.

Assembles src/runtime/librt_x64.S, compiles tests/runtime/bench_librt.c
against it (x86-64 Linux, System V ABI), runs the deterministic allocator +
channel hot-path benchmark twice, verifies both runs emit byte-identical
output, and records a JSON receipt with source digests, symbol count, the
deterministic workload output, and non-gating wall-clock deltas.

Also records the results of the x64, ARM64/QEMU and TSan suites when
available so the receipt is a single reproducible stress artifact.

Usage:
    python3 tests/runtime/test_librt_receipt.py [--json OUT]
"""
import hashlib
import json
import os
import platform
import re
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
RUNTIME = ROOT / "src" / "runtime"
ASM_X64 = RUNTIME / "librt_x64.S"
HEADER = RUNTIME / "librt.h"
BENCH_C = ROOT / "tests" / "runtime" / "bench_librt.c"
TESTS = [
    "tests/runtime/test_librt.py",
    "tests/runtime/test_librt_arm64.py",
    "tests/runtime/test_tsan.py",
]


def sha256(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def fail(msg: str):
    raise AssertionError(msg)


def main(argv):
    if not (sys.platform.startswith("linux") and
            platform.machine().lower() in ("x86_64", "amd64")):
        print("test_librt_receipt: skipped (requires Linux x86-64)")
        return 0
    cc = os.environ.get("CC") or shutil.which("cc") or shutil.which("gcc")
    as_bin = os.environ.get("AS", "as")
    if not cc or not shutil.which(as_bin):
        print("test_librt_receipt: skipped (need cc/as)")
        return 0

    out_json = None
    if "--json" in argv:
        i = argv.index("--json")
        if i + 1 >= len(argv):
            fail("--json requires a path")
        out_json = Path(argv[i + 1])

    with tempfile.TemporaryDirectory(prefix="lang-librt-receipt-") as tmp:
        tmp = Path(tmp)
        rt_obj = tmp / "librt.o"
        exe = tmp / "bench_librt"
        res = subprocess.run(
            [as_bin, "--64", "--fatal-warnings", "-o", str(rt_obj),
             str(ASM_X64)], capture_output=True, text=True)
        if res.returncode != 0:
            fail(f"assembling librt_x64.S failed:\n{res.stdout}{res.stderr}")

        nm_out = subprocess.run(
            ["nm", "-g", "--defined-only", str(rt_obj)],
            capture_output=True, text=True)
        if nm_out.returncode != 0:
            fail(f"nm failed: {nm_out.stderr}")
        exports = sorted(
            line.split()[2] for line in nm_out.stdout.splitlines()
            if len(line.split()) >= 3 and line.split()[1] in ("T", "t"))

        res = subprocess.run(
            [cc, "-std=c11", "-O2", "-Wall", "-Wextra", "-Wpedantic",
             "-I", str(RUNTIME), str(BENCH_C), str(rt_obj), "-o", str(exe)],
            capture_output=True, text=True)
        if res.returncode != 0:
            fail(f"compiling bench_librt.c failed:\n{res.stdout}{res.stderr}")

        outputs = []
        elapsed = []
        for _ in range(2):
            t0 = time.perf_counter_ns()
            res = subprocess.run([str(exe)], capture_output=True, text=True,
                                 timeout=60)
            elapsed.append(time.perf_counter_ns() - t0)
            if res.returncode != 0:
                fail(f"bench_librt failed ({res.returncode}): "
                     f"{res.stdout}{res.stderr}")
            if res.stderr:
                fail(f"bench_librt unexpected stderr: {res.stderr!r}")
            outputs.append(res.stdout)
        if outputs[0] != outputs[1]:
            fail(f"deterministic bench output drift:\n{outputs[0]!r}\n"
                 f"{outputs[1]!r}")
        m = re.match(
            r"librt-bench abi=6 alloc=ok chan=ok gc=ok checksum=([0-9a-f]{16})\n$",
            outputs[0])
        if not m:
            fail(f"unexpected bench output: {outputs[0]!r}")

        suite = {}
        for rel in TESTS:
            t0 = time.perf_counter_ns()
            res = subprocess.run([sys.executable, str(ROOT / rel)],
                                 capture_output=True, text=True, timeout=180)
            dt = time.perf_counter_ns() - t0
            if res.returncode != 0:
                fail(f"{rel} failed:\n{res.stdout}{res.stderr}")
            suite[rel] = {
                "status": "ok",
                "elapsed_ns": dt,
                "summary": res.stdout.strip().splitlines()[-1]
                if res.stdout.strip() else "",
            }

        receipt = {
            "receipt_version": 1,
            "abi_version": 6,
            "arch": "x86-64",
            "sources_sha256": {
                "src/runtime/librt_x64.S": sha256(ASM_X64),
                "src/runtime/librt.h": sha256(HEADER),
                "tests/runtime/bench_librt.c": sha256(BENCH_C),
            },
            "exported_symbols": len(exports),
            "symbols": exports,
            "bench_stdout": outputs[0],
            "bench_checksum": m.group(1),
            "bench_elapsed_ns": elapsed,
            "suites": suite,
            "note": "timings are informational; only outputs/checksums gate",
        }
        text = json.dumps(receipt, sort_keys=True, indent=2) + "\n"
        if out_json is not None:
            out_json.write_text(text)
        print("test_librt_receipt: OK — "
              f"{len(exports)} symbols, checksum={m.group(1)}, "
              f"bench_elapsed_ns={elapsed}")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main(sys.argv[1:]))
    except AssertionError as exc:
        print(f"test_librt_receipt: FAIL: {exc}", file=sys.stderr)
        sys.exit(1)
    except subprocess.TimeoutExpired as exc:
        print(f"test_librt_receipt: FAIL: timeout: {exc}", file=sys.stderr)
        sys.exit(1)
