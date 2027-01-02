#!/usr/bin/env python3
"""Positive and failure-path tests for the Lean x86-64 backend wrapper and CLI.

Covers `scripts/lean-x64-backend.py` (source and real ir-json input, isolated
PATH emission, determinism, unsupported-IR exit 3, malformed IR, missing
toolchain/compiler, wrong pinned Lean version) and
`lang build --backend=lean-x64` (executable output, repeated-build
determinism, backend-independent ir-json emission, unsupported IR failure,
rejected flag combinations, missing Lean environment, and normal direct builds
without Lean on PATH).
"""
from __future__ import annotations

import json
import os
import shutil
import stat
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SCRIPT = ROOT / "scripts" / "lean-x64-backend.py"
LANG = ROOT / "build" / "lang"
FIB = ROOT / "tests" / "vm" / "fib.lore"
CHECKS = 0

UNSUPPORTED_SUBSET = (
    'fn main() -> i32 {\n'
    '  str a = "x";\n'
    '  str b = "y";\n'
    '  str c = a + b;\n'
    '  return 0;\n'
    '}\n'
)


def check(cond, msg):
    global CHECKS
    if not cond:
        raise AssertionError(msg)
    CHECKS += 1


def run(cmd, env=None, timeout=180):
    return subprocess.run([str(c) for c in cmd], cwd=str(ROOT), env=env,
                          text=True, stdout=subprocess.PIPE,
                          stderr=subprocess.PIPE, timeout=timeout)


def verify_elf(path: Path) -> None:
    data = path.read_bytes()
    check(data[:4] == b"\x7fELF", "bad ELF magic")
    check(data[4] == 2 and data[5] == 1, "not little-endian ELF64")
    check(int.from_bytes(data[16:18], "little") == 2, "not ET_EXEC")
    check(int.from_bytes(data[18:20], "little") == 62, "not EM_X86_64")
    check(len(data) >= 176, "ELF shorter than header+phdrs")
    e_phoff = int.from_bytes(data[32:40], "little")
    e_phentsize = int.from_bytes(data[54:56], "little")
    e_phnum = int.from_bytes(data[56:58], "little")
    check(e_phnum == 2 and e_phentsize == 56, "expected two program headers")
    flags = []
    for i in range(e_phnum):
        off = e_phoff + i * e_phentsize
        check(int.from_bytes(data[off:off + 4], "little") == 1,
              "program header is not PT_LOAD")
        p_flags = int.from_bytes(data[off + 4:off + 8], "little")
        check((p_flags & 3) != 3, "W^X violation in PT_LOAD")
        flags.append(p_flags)
    check(flags == [5, 6], f"expected RX,RW segments, got {flags}")


def expect_rc(proc, rc, *needles):
    check(proc.returncode == rc,
          f"expected rc {rc}, got {proc.returncode}: "
          f"stdout={proc.stdout!r} stderr={proc.stderr!r}")
    for needle in needles:
        check(needle in (proc.stderr + proc.stdout),
              f"missing {needle!r} in output: {proc.stderr!r}")


def main() -> int:
    if not LANG.exists():
        raise SystemExit(f"missing compiler binary: {LANG}")
    if not SCRIPT.is_file():
        raise SystemExit(f"missing backend script: {SCRIPT}")
    with tempfile.TemporaryDirectory(prefix="lean-x64-cli-") as td:
        tmp = Path(td)

        # Script: source input emits a runnable ELF64 and keeps real ir-json.
        exe = tmp / "fib.source.elf"
        kept = tmp / "fib.ir.json"
        p = run([sys.executable, SCRIPT, "--source", FIB, "-o", exe,
                 "--lang", LANG, "--keep-ir", kept])
        expect_rc(p, 0)
        check(exe.is_file() and os.access(exe, os.X_OK),
              "script did not install executable output")
        verify_elf(exe)
        rp = run([exe])
        check(rp.returncode == 0 and rp.stdout == "55\n",
              f"unexpected script executable output: {rp!r}")
        ir_text = kept.read_text(encoding="utf-8")
        check(json.loads(ir_text)["schema"] == "lore-ir",
              "kept ir-json is not lore-ir")

        # Script: real compiler ir-json, isolated PATH, byte determinism.
        ir_path = tmp / "fib.emit.json"
        p = run([LANG, "build", "--emit=ir-json", "-O0", str(FIB),
                 "-o", ir_path])
        expect_rc(p, 0)
        lean = run([sys.executable, ROOT / "scripts" / "proof_audit.py",
                    "--print-lean"])
        expect_rc(lean, 0)
        lean_exe = lean.stdout.strip().splitlines()[-1]
        exe2 = tmp / "fib.ir.elf"
        env = os.environ.copy()
        env["PATH"] = "/nonexistent"
        p = run([sys.executable, SCRIPT, "--ir-json", ir_path, "-o", exe2,
                 "--lean", lean_exe], env=env)
        expect_rc(p, 0)
        verify_elf(exe2)
        check(exe2.read_bytes() == exe.read_bytes(),
              "script output is not deterministic across source/ir input")
        rp = run([exe2])
        check(rp.returncode == 0 and rp.stdout == "55\n",
              f"unexpected isolated executable output: {rp!r}")

        # Script failure: unsupported IR feature (exit 3, loud, no output).
        unsup = tmp / "unsupported_subset.lore"
        unsup.write_text(UNSUPPORTED_SUBSET, encoding="utf-8")
        bad_out = tmp / "unsupported.elf"
        p = run([sys.executable, SCRIPT, unsup, "-o", bad_out,
                 "--lang", LANG])
        expect_rc(p, 3, "rejected unsupported IR",
                  "outside the bounded Lean x86-64 backend subset")
        check(not bad_out.exists(),
              "failed Lean backend left an output artifact")

        # Script success: f64/casts/arrays/structs/enums/memory are supported.
        supported_cases = {
            "f64": (
                "fn main() -> i32 { f64 x = 1.5; print_bool(x > 1.0); "
                "print_nl(); return 0; }\n",
                "true\n"),
            "array": (
                "fn main() -> i32 { i32[3] a = [1, 2, 3]; "
                "print_i32(a[1]); print_nl(); return 0; }\n",
                "2\n"),
            "struct": (
                "struct P { x: i32, y: i64 }\n"
                "fn main() -> i32 { P p = P(3, 4); p.x = 7; "
                "print_i32(p.x); print_nl(); return 0; }\n",
                "7\n"),
            "memory": (
                "fn main() -> i32 { Box[i32] b = box(1); *b = 7; "
                "print_i32(*b); print_nl(); box_free(b); return 0; }\n",
                "7\n"),
        }
        for name, (text, want) in supported_cases.items():
            src = tmp / f"supported_{name}.lore"
            src.write_text(text, encoding="utf-8")
            out = tmp / f"supported_{name}.elf"
            p = run([sys.executable, SCRIPT, src, "-o", out,
                     "--lang", LANG])
            expect_rc(p, 0)
            verify_elf(out)
            rp = run([out])
            check(rp.returncode == 0 and rp.stdout == want,
                  f"{name} supported case mismatch: {rp!r}")

        # Result cache: miss then hit, corrupt entry recovery, bypass.
        cache_dir = tmp / "result-cache"
        rep1 = tmp / "rep1.json"
        rep2 = tmp / "rep2.json"
        rep3 = tmp / "rep3.json"
        rep4 = tmp / "rep4.json"
        c1 = tmp / "cached1.elf"
        c2 = tmp / "cached2.elf"
        c3 = tmp / "cached3.elf"
        c4 = tmp / "cached4.elf"
        p = run([sys.executable, SCRIPT, "--source", FIB, "-o", c1,
                 "--lang", LANG, "--cache-dir", cache_dir,
                 "--cache-report", rep1])
        expect_rc(p, 0)
        r1 = json.loads(rep1.read_text(encoding="utf-8"))
        check(r1["status"] == "miss" and r1["artifact_size"] > 0, r1)
        p = run([sys.executable, SCRIPT, "--source", FIB, "-o", c2,
                 "--lang", LANG, "--cache-dir", cache_dir,
                 "--cache-report", rep2])
        expect_rc(p, 0)
        r2 = json.loads(rep2.read_text(encoding="utf-8"))
        check(r2["status"] == "hit" and r2["key"] == r1["key"] and
              r2["artifact_sha256"] == r1["artifact_sha256"], r2)
        check(c1.read_bytes() == c2.read_bytes(),
              "result cache hit changed ELF bytes")
        cached_files = list((cache_dir / "results").glob("*.elf"))
        check(len(cached_files) == 1, f"unexpected cache files {cached_files}")
        cached_files[0].write_bytes(b"corrupt")
        p = run([sys.executable, SCRIPT, "--source", FIB, "-o", c3,
                 "--lang", LANG, "--cache-dir", cache_dir,
                 "--cache-report", rep3])
        expect_rc(p, 0)
        r3 = json.loads(rep3.read_text(encoding="utf-8"))
        check(r3["status"] == "miss", r3)
        p = run([sys.executable, SCRIPT, "--source", FIB, "-o", c4,
                 "--lang", LANG, "--cache-dir", cache_dir,
                 "--cache-report", rep4, "--no-cache"])
        expect_rc(p, 0)
        r4 = json.loads(rep4.read_text(encoding="utf-8"))
        check(r4["status"] == "bypass", r4)
        check(c4.read_bytes() == c1.read_bytes(),
              "--no-cache output changed ELF bytes")

        # Script failure: malformed ir-json input.
        malformed = tmp / "malformed.json"
        malformed.write_text("{", encoding="utf-8")
        bad_out2 = tmp / "malformed.elf"
        p = run([sys.executable, SCRIPT, "--ir-json", malformed,
                 "-o", bad_out2])
        expect_rc(p, 1, "realbackendx64:")
        check(not bad_out2.exists(), "malformed IR left an output artifact")

        # Script failure: usage and environment errors fail loudly.
        p = run([sys.executable, SCRIPT, tmp / "missing.lore",
                 "-o", tmp / "x.elf"])
        expect_rc(p, 2, "missing or not a file")
        p = run([sys.executable, SCRIPT, FIB, "-o", tmp / "x.elf",
                 "--lang", tmp / "no-lang"])
        expect_rc(p, 2, "compiler binary not found")
        p = run([sys.executable, SCRIPT, FIB, "-o", tmp / "x.elf",
                 "--lean", tmp / "no-lean"])
        expect_rc(p, 2, "missing or not executable")
        fake_lean = tmp / "fake_lean"
        fake_lean.write_text(
            "#!/bin/sh\necho 'Lean (version 4.37.1, x86_64, Release)'\n",
            encoding="utf-8")
        fake_lean.chmod(fake_lean.stat().st_mode | stat.S_IXUSR)
        p = run([sys.executable, SCRIPT, FIB, "-o", tmp / "x.elf",
                 "--lean", fake_lean])
        expect_rc(p, 2, "reports version 4.37.1", "pins 4.10.0")
        p = run([sys.executable, SCRIPT, FIB, "--ir-json", malformed,
                 "-o", tmp / "x.elf"])
        expect_rc(p, 2, "provide exactly one")
        p = run([sys.executable, SCRIPT, FIB, "-o", FIB])
        expect_rc(p, 2, "distinct from the input")

        # CLI: --backend=lean-x64 positive, deterministic executable output.
        cli_exe = tmp / "fib.cli.elf"
        p = run([LANG, "build", "--backend=lean-x64", FIB, "-o", cli_exe])
        expect_rc(p, 0)
        verify_elf(cli_exe)
        rp = run([cli_exe])
        check(rp.returncode == 0 and rp.stdout == "55\n",
              f"unexpected CLI executable output: {rp!r}")
        cli_exe2 = tmp / "fib.cli2.elf"
        p = run([LANG, "build", "--backend=lean-x64", FIB, "-o", cli_exe2])
        expect_rc(p, 0)
        check(cli_exe.read_bytes() == cli_exe2.read_bytes(),
              "--backend=lean-x64 output is not deterministic")

        # CLI: ir-json emission remains backend-independent with lean-x64.
        p = run([LANG, "build", "--backend=lean-x64", "--emit=ir-json",
                 "-O0", FIB])
        expect_rc(p, 0)
        check(json.loads(p.stdout)["schema"] == "lore-ir",
              "lean-x64 --emit=ir-json did not emit lore-ir")

        # CLI failure: unsupported features fail loudly with no fallback.
        cli_bad = tmp / "cli_unsupported.elf"
        p = run([LANG, "build", "--backend=lean-x64", unsup, "-o", cli_bad])
        expect_rc(p, 1, "outside the bounded Lean x86-64 backend subset")
        check(not cli_bad.exists(),
              "failed lean-x64 CLI build left an output artifact")

        # CLI: auto selects the verified Lean backend for supported programs.
        auto_exe = tmp / "fib.auto.elf"
        p = run([LANG, "build", "--backend=auto", FIB, "-o", auto_exe])
        expect_rc(p, 0)
        verify_elf(auto_exe)
        check(auto_exe.read_bytes() == cli_exe.read_bytes(),
              "--backend=auto output differs from verified lean-x64 output")
        rp = run([auto_exe])
        check(rp.returncode == 0 and rp.stdout == "55\n",
              f"unexpected auto executable output: {rp!r}")

        # CLI: auto fails closed without explicit fallback, and falls back
        # natively only when explicitly requested.
        auto_bad = tmp / "auto_unsupported.elf"
        p = run([LANG, "build", "--backend=auto", unsup, "-o", auto_bad])
        expect_rc(p, 1, "outside the bounded Lean x86-64 backend subset")
        check(not auto_bad.exists(),
              "failed auto build without fallback left an output")
        auto_fb = tmp / "auto_fallback.elf"
        p = run([LANG, "build", "--backend=auto", "--fallback=native",
                 unsup, "-o", auto_fb])
        expect_rc(p, 0)
        verify_elf(auto_fb)
        rp = run([auto_fb])
        check(rp.returncode == 0,
              f"fallback executable failed: {rp!r}")
        p = run([LANG, "build", "--backend=auto", "--fallback=none",
                 unsup, "-o", tmp / "auto_none.elf"])
        expect_rc(p, 1, "outside the bounded Lean x86-64 backend subset")
        p = run([LANG, "build", "--backend=direct", "--fallback=native",
                 FIB, "-o", tmp / "bad_fb.elf"])
        expect_rc(p, 2, "only valid with --backend=auto")
        p = run([LANG, "build", "--backend=auto", "--fallback=weird",
                 FIB, "-o", tmp / "bad_fb2.elf"])
        expect_rc(p, 2, "unknown --fallback value")
        p = run([LANG, "build", "--backend=auto", "--emit=ir-json",
                 FIB, "-o", tmp / "auto_ir.json"])
        expect_rc(p, 0)
        p = run([LANG, "build", "--backend=auto", "--emit=obj", FIB,
                 "-o", tmp / "auto.o"])
        expect_rc(p, 2, "not supported with --backend=lean-x64/auto")

        # CLI failure: rejected option combinations are exit 2.
        p = run([LANG, "build", "--backend=lean-x64", "--emit=obj", FIB,
                 "-o", tmp / "x.o"])
        expect_rc(p, 2, "not supported with --backend=lean-x64")
        p = run([LANG, "build", "--backend=lean-x64", "--runtime=shared",
                 FIB, "-o", tmp / "x.elf"])
        expect_rc(p, 2, "--runtime=shared is not supported with "
                       "--backend=lean-x64")
        p = run([LANG, "build", "--backend=lean-x64", "--target=x86_64",
                 FIB, "-o", tmp / "x.elf"])
        expect_rc(p, 2, "--target is not supported with --backend=lean-x64")

        # CLI failure: missing pinned Lean environment fails loudly.
        env_bad = os.environ.copy()
        env_bad["LANG_LEAN"] = str(tmp / "missing-lean")
        cli_env_out = tmp / "cli_env.elf"
        p = run([LANG, "build", "--backend=lean-x64", FIB,
                 "-o", cli_env_out], env=env_bad)
        expect_rc(p, 2, "missing or not executable")
        check(not cli_env_out.exists(),
              "missing-Lean lean-x64 build left an output artifact")

        # Normal direct builds do not require Lean (even off PATH).
        direct_out = tmp / "fib.direct"
        env_no_lean = os.environ.copy()
        env_no_lean["PATH"] = "/usr/bin:/bin"
        env_no_lean.pop("LANG_LEAN", None)
        p = run([LANG, "build", "--backend=direct", FIB,
                 "-o", direct_out], env=env_no_lean)
        expect_rc(p, 0)
        rp = run([direct_out])
        check(rp.returncode == 0 and rp.stdout == "55\n",
              f"unexpected direct executable output: {rp!r}")

    print(f"test_lean_backend_cli: {CHECKS} checks passed")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except AssertionError as exc:
        print(f"FAIL: {exc}", file=sys.stderr)
        raise SystemExit(1)
