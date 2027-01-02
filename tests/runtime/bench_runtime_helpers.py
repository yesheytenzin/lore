#!/usr/bin/env python3
"""Reproducible shared-runtime helper microbenchmark receipt.

Assembles src/runtime/librt_x64.S (and optionally a baseline runtime source)
and tests/runtime/bench_runtime_helpers.c, runs each binary several times,
requires identical deterministic checksums across every run, and records
median wall-clock nanoseconds per operation family plus optional baseline
ratios.  Timings are informational/noisy-host measurements; only the
checksums gate correctness.  No runtime superiority claim is made.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import platform
import re
import shutil
import statistics
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
RUNTIME = ROOT / "src" / "runtime"
ASM = RUNTIME / "librt_x64.S"
BENCH_C = ROOT / "tests" / "runtime" / "bench_runtime_helpers.c"
METRICS = ("memcpy_ns", "memset_ns", "eq_ns", "cmp_ns", "concat_ns",
           "alloc_ns", "smallcopy_ns", "chan_ns", "mutex_ns")
LINE_RE = re.compile(
    r"^checksum=([0-9a-f]{16}) "
    r"memcpy_ns=(\d+) memset_ns=(\d+) eq_ns=(\d+) cmp_ns=(\d+) "
    r"concat_ns=(\d+) alloc_ns=(\d+) smallcopy_ns=(\d+) chan_ns=(\d+) "
    r"mutex_ns=(\d+)$")


def sha256(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def fail(msg: str) -> None:
    print(f"bench_runtime_helpers: FAIL: {msg}", file=sys.stderr)
    raise SystemExit(1)


def build_and_run(tmp: Path, name: str, asm_path: Path, repeats: int,
                  cc: str, as_bin: str) -> dict:
    obj = tmp / f"{name}.o"
    exe = tmp / f"{name}.bin"
    res = subprocess.run(
        [as_bin, "--64", "--fatal-warnings", "-o", str(obj), str(asm_path)],
        capture_output=True, text=True)
    if res.returncode != 0:
        fail(f"assemble {name} failed:\n{res.stdout}{res.stderr}")
    res = subprocess.run(
        [cc, "-std=c11", "-O2", "-Wall", "-Wextra", "-Wpedantic", "-Werror",
         "-I", str(RUNTIME), str(BENCH_C), str(obj), "-o", str(exe)],
        capture_output=True, text=True)
    if res.returncode != 0:
        fail(f"compile {name} failed:\n{res.stdout}{res.stderr}")
    checksums = []
    samples = {m: [] for m in METRICS}
    for _ in range(repeats):
        res = subprocess.run([str(exe)], capture_output=True, text=True,
                             timeout=180)
        if res.returncode != 0:
            fail(f"{name} run failed ({res.returncode}): {res.stderr}")
        if res.stderr:
            fail(f"{name} unexpected stderr: {res.stderr!r}")
        m = LINE_RE.match(res.stdout.strip())
        if not m:
            fail(f"{name} unexpected output: {res.stdout!r}")
        checksums.append(m.group(1))
        for idx, key in enumerate(METRICS):
            samples[key].append(int(m.group(idx + 2)))
    if len(set(checksums)) != 1:
        fail(f"{name} deterministic checksum drift: {checksums}")
    medians = {key: int(statistics.median(samples[key])) for key in METRICS}
    return {
        "source_sha256": sha256(asm_path),
        "runs": repeats,
        "checksum": checksums[0],
        "samples_ns": samples,
        "median_ns": medians,
    }


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--baseline-source", type=Path)
    ap.add_argument("--repeats", type=int, default=5)
    ap.add_argument("--json", type=Path)
    args = ap.parse_args(argv)
    if args.repeats < 1:
        fail("--repeats must be >= 1")
    if not (sys.platform.startswith("linux") and
            platform.machine().lower() in ("x86_64", "amd64")):
        fail("requires Linux x86-64")
    cc = os.environ.get("CC") or shutil.which("cc") or shutil.which("gcc")
    as_bin = os.environ.get("AS", "as")
    if not cc or not shutil.which(as_bin):
        fail("requires a C compiler and GNU as")
    with tempfile.TemporaryDirectory(prefix="lang-runtime-bench-") as tmp_s:
        tmp = Path(tmp_s)
        current = build_and_run(tmp, "current", ASM, args.repeats, cc, as_bin)
        receipt = {
            "schema_version": 1,
            "kind": "runtime-helpers-bench",
            "arch": "x86-64",
            "bench_source_sha256": sha256(BENCH_C),
            "current": current,
            "note": "median wall-clock nanoseconds on the current host are "
                    "informational; identical deterministic checksums gate "
                    "correctness and are not a superiority claim",
        }
        if args.baseline_source is not None:
            if not args.baseline_source.is_file():
                fail(f"missing baseline source {args.baseline_source}")
            baseline = build_and_run(tmp, "baseline",
                                     args.baseline_source, args.repeats,
                                     cc, as_bin)
            if baseline["checksum"] != current["checksum"]:
                fail(f"baseline/current checksum mismatch: "
                     f"{baseline['checksum']} vs {current['checksum']}")
            ratios = {}
            for key in METRICS:
                base_ns = baseline["median_ns"][key]
                cur_ns = current["median_ns"][key]
                ratios[key] = (base_ns / cur_ns) if cur_ns > 0 else None
            receipt["baseline"] = baseline
            receipt["speedup_baseline_over_current"] = ratios
        text = json.dumps(receipt, sort_keys=True, indent=2) + "\n"
        if args.json is not None:
            args.json.parent.mkdir(parents=True, exist_ok=True)
            args.json.write_text(text, encoding="utf-8")
        line = "bench_runtime_helpers: OK checksum=" + current["checksum"]
        for key in METRICS:
            line += f" {key[:-3]}={current['median_ns'][key] / 1e6:.2f}ms"
        if args.baseline_source is not None:
            line += " speedups=" + ",".join(
                f"{key[:-3]}:{receipt['speedup_baseline_over_current'][key]:.2f}x"
                for key in METRICS)
        print(line)
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main(sys.argv[1:]))
    except subprocess.TimeoutExpired as exc:
        fail(f"timeout: {exc}")
