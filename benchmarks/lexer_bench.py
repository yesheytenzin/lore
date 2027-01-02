#!/usr/bin/env python3
"""Reproducible lexer SIMD/microbenchmark and compile-timing receipt.

Builds the C microbenchmark harness in `benchmarks/lexer/lexer_bench.c`
against the production `src/frontend/lexer.c`/`diag.c`, runs the same
deterministic `stdlib/*.lore` + generated synthetic corpus under the scalar
reference, SSE2, AVX2, and auto ISA paths, verifies the token/diagnostic hash
is identical across every available ISA, and records tokens/sec, bytes/sec,
scan counters, and targeted `lang check` compile timing per forced
`LANG_LEX_ISA` mode.

Unsupported ISAs are reported explicitly as `available: false` (they are
never silently emulated); setup, build, parity, and corpus failures exit
non-zero with a diagnostic.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import platform
import shutil
import statistics
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
HARNESS = ROOT / "benchmarks" / "lexer" / "lexer_bench.c"
LEXER = ROOT / "src" / "frontend" / "lexer.c"
DIAG = ROOT / "src" / "frontend" / "diag.c"
ISA_NAMES = ("scalar", "sse2", "avx2", "auto")
CFLAGS = [
    "-std=c11", "-O2", "-Isrc", "-D_POSIX_C_SOURCE=200809L",
    "-Wall", "-Wextra", "-Wpedantic", "-Wshadow", "-Wconversion",
    "-Wcast-qual", "-Wstrict-prototypes", "-Wmissing-prototypes", "-Wvla",
    "-Wformat=2", "-Werror=implicit-function-declaration",
]


class BenchError(Exception):
    """Setup or build failure (exit 2)."""


def sha256_file(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def synthetic_source() -> str:
    lines: list[str] = []
    for i in range(400):
        idx = i % 17
        lines.append(" " * (idx * 4) +
                     f"fn hot_function_{i:04d}_with_a_long_descriptive_"
                     f"identifier_0123456789() -> i32 {{")
        lines.append("    // ascii comment " +
                     "abcdefghijklmnopqrstuvwxyz " * (2 + (i % 5)))
        lines.append("    // unicode comment héllo column check")
        lines.append("    i32 value = 0x" + "0" * 24 + f"{i:08x}" +
                     " + 0b1010101010101010101010101010 + "
                     "0o00000000001234567012;")
        lines.append("    f64 ratio = "
                     "3.141592653589793238462643383279502884e+12345f64;")
        lines.append("    str s = \"escaped\\n\\t\\x41\\u{42} literal "
                     "text with unicode héllo\";")
        lines.append("    return value;")
        lines.append("}")
        lines.append("")
    return "\n".join(lines) + "\n"


def find_cc(explicit: str | None) -> str:
    candidates = [explicit] if explicit else []
    if not explicit:
        env_cc = os.environ.get("CC")
        if env_cc:
            candidates.append(env_cc)
        for name in ("cc", "gcc", "clang"):
            candidates.append(shutil.which(name) or "")
    for cand in candidates:
        if not cand:
            continue
        if shutil.which(cand) is not None or Path(cand).is_file():
            return cand
    raise BenchError("no C compiler found (use --cc or CC)")


def build_harness(cc: str, out: Path) -> None:
    for src in (HARNESS, LEXER, DIAG):
        if not src.is_file():
            raise BenchError(f"missing source: {src}")
    out.parent.mkdir(parents=True, exist_ok=True)
    cmd = [cc, *CFLAGS, str(HARNESS), str(LEXER), str(DIAG), "-o", str(out)]
    proc = subprocess.run(cmd, cwd=str(ROOT), text=True,
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    if proc.returncode != 0:
        raise BenchError("harness build failed:\n" + proc.stdout + proc.stderr)


def run_json(cmd: list[str], env: dict[str, str] | None = None,
             timeout: int = 120) -> dict:
    proc = subprocess.run(cmd, cwd=str(ROOT), text=True, env=env,
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                          timeout=timeout)
    if proc.returncode != 0:
        raise BenchError(
            f"command failed (rc={proc.returncode}): {' '.join(cmd)}\n"
            f"{proc.stdout}{proc.stderr}")
    try:
        return json.loads(proc.stdout)
    except json.JSONDecodeError as exc:
        raise BenchError(f"invalid JSON from {cmd[0]}: {exc}\n{proc.stdout}")


def probe_isa(binary: Path, isa: str) -> dict:
    return run_json([str(binary), "--isa", isa, "--probe"])


def run_bench(binary: Path, isa: str, files: list[str], repeat: int,
              warmup: int) -> dict:
    return run_json([str(binary), "--isa", isa, "--repeat", str(repeat),
                     "--warmup", str(warmup), *files])


def compile_timing(lang_bin: Path, source: Path, isas: list[str],
                   runs: int) -> dict:
    if not lang_bin.is_file() or not os.access(lang_bin, os.X_OK):
        raise BenchError(f"compiler binary not executable: {lang_bin}")
    results: dict[str, dict] = {}
    reference_stdout: bytes | None = None
    for isa in isas:
        env = os.environ.copy()
        env["LANG_LEX_ISA"] = isa
        cmd = [str(lang_bin), "check", "--no-cache", "--json", str(source)]
        for _ in range(1):
            warm = subprocess.run(cmd, cwd=str(ROOT), env=env,
                                  stdout=subprocess.PIPE,
                                  stderr=subprocess.PIPE, timeout=120)
            if warm.returncode != 0:
                raise BenchError(
                    f"compile timing warmup failed for {isa}:\n"
                    f"{warm.stdout.decode(errors='replace')}"
                    f"{warm.stderr.decode(errors='replace')}")
        samples: list[float] = []
        for _ in range(runs):
            t0 = time.perf_counter_ns()
            proc = subprocess.run(cmd, cwd=str(ROOT), env=env,
                                  stdout=subprocess.PIPE,
                                  stderr=subprocess.PIPE, timeout=120)
            elapsed_ms = (time.perf_counter_ns() - t0) / 1e6
            if proc.returncode != 0:
                raise BenchError(
                    f"compile timing failed for {isa} (rc={proc.returncode}):"
                    f"\n{proc.stdout.decode(errors='replace')}"
                    f"{proc.stderr.decode(errors='replace')}")
            if reference_stdout is None:
                reference_stdout = proc.stdout
            elif proc.stdout != reference_stdout:
                raise BenchError(
                    f"compile timing JSON output differs for ISA {isa}")
            samples.append(elapsed_ms)
        results[isa] = {
            "runs": runs,
            "median_ms": round(statistics.median(samples), 3),
            "min_ms": round(min(samples), 3),
            "max_ms": round(max(samples), 3),
            "samples_ms": [round(x, 3) for x in samples],
        }
    return {"command": "lang check --no-cache --json", "modes": results}


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--cc")
    ap.add_argument("--lang-bin", default=str(ROOT / "build" / "lang"))
    ap.add_argument("--repeat", type=int, default=8)
    ap.add_argument("--warmup", type=int, default=2)
    ap.add_argument("--compile-runs", type=int, default=5)
    ap.add_argument("--no-compile-timing", action="store_true")
    ap.add_argument("--json", default=str(ROOT / "build" / "lexer-bench.json"))
    ap.add_argument("--workdir", default=str(ROOT / "build" / "lexer-bench"))
    args = ap.parse_args()
    if args.repeat <= 0 or args.warmup < 0 or args.compile_runs <= 0:
        print("lexer_bench: repeat/compile-runs must be > 0 and warmup >= 0",
              file=sys.stderr)
        return 2
    workdir = Path(args.workdir)
    if not workdir.is_absolute():
        workdir = ROOT / workdir
    try:
        workdir.mkdir(parents=True, exist_ok=True)
        cc = find_cc(args.cc)
        binary = workdir / "lexer_bench"
        build_harness(cc, binary)

        synthetic = workdir / "synthetic_hot.lore"
        synthetic.write_text(synthetic_source(), encoding="utf-8")
        corpus = sorted(str(p.relative_to(ROOT))
                        for p in (ROOT / "stdlib").glob("*.lore"))
        valid_fixture = ROOT / "tests" / "frontend" / "valid.lore"
        if not valid_fixture.is_file():
            raise BenchError(f"missing corpus fixture: {valid_fixture}")
        corpus.append(str(valid_fixture.relative_to(ROOT)))
        try:
            corpus.append(str(synthetic.relative_to(ROOT)))
        except ValueError:
            corpus.append(str(synthetic))

        availability: dict[str, dict] = {}
        for isa in ISA_NAMES:
            availability[isa] = probe_isa(binary, isa)
        available = [isa for isa in ISA_NAMES
                     if availability[isa]["supported"] and isa != "auto"]
        if not available:
            raise BenchError("no supported lexer ISA (scalar must exist)")

        results: dict[str, dict] = {}
        for isa in available + ["auto"]:
            if isa == "auto" and not availability["auto"]["supported"]:
                continue
            res = run_bench(binary, isa, corpus, args.repeat, args.warmup)
            if res.get("diag_errors") != 0:
                raise BenchError(
                    f"benchmark corpus has lex errors under ISA {isa}")
            results[isa] = res

        reference = results["scalar"]
        parity_fields = ("files", "bytes_per_pass", "tokens_per_pass",
                         "token_hash", "diag_errors")
        parity_ok = True
        for isa, res in results.items():
            for field in parity_fields:
                if res[field] != reference[field]:
                    parity_ok = False
                    print(f"lexer_bench: parity mismatch {isa}.{field}: "
                          f"{res[field]} != {reference[field]}",
                          file=sys.stderr)
        if not parity_ok:
            raise BenchError("SIMD/scalar lexer parity mismatch")

        compile_receipt = None
        if not args.no_compile_timing:
            compile_isas = [isa for isa in ("scalar", "auto")
                            if isa in results]
            if len(compile_isas) == 2:
                compile_receipt = compile_timing(
                    Path(args.lang_bin), synthetic, compile_isas,
                    args.compile_runs)

        receipt = {
            "schema_version": 1,
            "host": {
                "machine": platform.machine(),
                "system": platform.system(),
                "cpu_count": os.cpu_count(),
            },
            "compiler": cc,
            "availability": availability,
            "corpus": {
                "files": len(corpus),
                "paths": corpus,
                "synthetic_sha256": sha256_file(synthetic),
                "lexer_sha256": sha256_file(LEXER),
            },
            "config": {
                "repeat": args.repeat,
                "warmup": args.warmup,
                "compile_runs": args.compile_runs,
            },
            "parity": parity_ok,
            "results": results,
            "compile_timing": compile_receipt,
        }
        out = Path(args.json)
        if not out.is_absolute():
            out = ROOT / out
        out.parent.mkdir(parents=True, exist_ok=True)
        out.write_text(json.dumps(receipt, indent=2, sort_keys=True) + "\n",
                       encoding="utf-8")
        scalar_tps = reference["tokens_per_sec"]
        simd_best = max((results[i]["tokens_per_sec"]
                         for i in results if i != "scalar"), default=scalar_tps)
        print(f"lexer_bench: parity=ok corpus={len(corpus)} files "
              f"{reference['bytes_per_pass']} bytes "
              f"{reference['tokens_per_pass']} tokens")
        print(f"lexer_bench: scalar={scalar_tps:.0f} tok/s "
              f"best_auto_simd={simd_best:.0f} tok/s "
              f"speedup={simd_best / scalar_tps:.3f}x")
        if compile_receipt is not None:
            modes = compile_receipt["modes"]
            print(f"lexer_bench: compile median scalar="
                  f"{modes['scalar']['median_ms']:.3f}ms auto="
                  f"{modes['auto']['median_ms']:.3f}ms")
        print(f"lexer_bench: receipt {out}")
        return 0
    except BenchError as exc:
        print(f"lexer_bench: {exc}", file=sys.stderr)
        return 2
    except (OSError, subprocess.SubprocessError) as exc:
        print(f"lexer_bench: {exc}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
