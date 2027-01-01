#!/usr/bin/env python3
"""Array return types across VM/direct/fast/LLVM/ARM64 and IR/asm/obj emit."""
from __future__ import annotations

import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
LANG = ROOT / "build" / "lang"
FIXTURE = ROOT / "tests" / "conformance" / "array_returns.lore"
EXPECTED_OUT = "99\n6\n30\n60\n71910\n"


def run(cmd: list[str]) -> subprocess.CompletedProcess[str]:
    return subprocess.run(cmd, cwd=str(ROOT), text=True,
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                          timeout=60)


def check(cond: bool, msg: str) -> None:
    if not cond:
        raise AssertionError(msg)


def build_and_run(tmp: Path, name: str, flags: list[str]) -> None:
    exe = tmp / name
    proc = run([str(LANG), "build", *flags, str(FIXTURE), "-o", str(exe)])
    check(proc.returncode == 0,
          f"build {name} failed: {proc.stdout}{proc.stderr}")
    res = run([str(exe)])
    check(res.returncode == 0, f"run {name} rc={res.returncode}: {res.stderr}")
    check(res.stdout == EXPECTED_OUT,
          f"run {name} output {res.stdout!r} != {EXPECTED_OUT!r}")


def test_extern_c_array_abi() -> None:
    """Fixed-size arrays cross the LLVM extern C ABI as C struct aggregates."""
    cc = shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
    if cc is None:
        return
    with tempfile.TemporaryDirectory(prefix="lang-array-extern-") as td:
        tmp = Path(td)
        src = tmp / "ext.lore"
        src.write_text(
            'extern "C" fn c_sum(a: i32[2]) -> i32;\n'
            'extern "C" fn c_make(a: i32, b: i32) -> i32[2];\n'
            'fn main() -> i32 {\n'
            '  i32[2] x = [17, 25];\n'
            '  i32 s = 0;\n'
            '  unchecked "c sum" { s = c_sum(x); }\n'
            '  i32[2] y = [0, 0];\n'
            '  unchecked "c make" { y = c_make(s, 3); }\n'
            '  print_i32(y[0]); print_nl();\n'
            '  print_i32(y[1]); print_nl();\n'
            '  return 0;\n'
            '}\n'
        )
        csrc = tmp / "ext.c"
        csrc.write_text(
            '#include <stdint.h>\n'
            'typedef struct { int32_t v[2]; } A2;\n'
            'int32_t c_sum(A2 a) { return a.v[0] + a.v[1]; }\n'
            'A2 c_make(int32_t a, int32_t b) { A2 r; r.v[0]=a; r.v[1]=b; return r; }\n'
        )
        cobj = tmp / "ext.o"
        proc = run([cc, "-c", str(csrc), "-o", str(cobj)])
        check(proc.returncode == 0, f"cc failed: {proc.stderr}")
        exe = tmp / "ext"
        proc = run([str(LANG), "build", "--backend=llvm", str(src),
                    str(cobj), "-o", str(exe)])
        check(proc.returncode == 0,
              f"llvm extern array build failed: {proc.stderr}")
        res = run([str(exe)])
        check(res.returncode == 0, f"extern array run rc={res.returncode}")
        check(res.stdout == "42\n3\n", f"extern array output {res.stdout!r}")


def main() -> int:
    if not LANG.exists():
        print("test_array_returns: build/lang missing", file=sys.stderr)
        return 1
    test_extern_c_array_abi()
    vm = run([str(LANG), "run", str(FIXTURE)])
    check(vm.returncode == 0, f"VM run failed: {vm.stderr}")
    check(vm.stdout == EXPECTED_OUT,
          f"VM output {vm.stdout!r} != {EXPECTED_OUT!r}")

    with tempfile.TemporaryDirectory(prefix="lang-array-returns-") as td:
        tmp = Path(td)
        for backend in ("direct", "fast", "llvm"):
            for opt in (0, 2):
                build_and_run(tmp, f"{backend}_O{opt}",
                              [f"--backend={backend}", f"-O{opt}"])
        build_and_run(tmp, "direct_min", ["--min-size"])
        build_and_run(tmp, "fast_min", ["--backend=fast", "--min-size"])
        build_and_run(tmp, "direct_shared",
                      ["--backend=direct", "--runtime=shared"])
        build_and_run(tmp, "fast_shared",
                      ["--backend=fast", "--runtime=shared"])

        arm = tmp / "arm64"
        proc = run([str(LANG), "build", "--backend=arm64", str(FIXTURE),
                    "-o", str(arm)])
        check(proc.returncode == 0, f"arm64 build failed: {proc.stderr}")
        qemu = shutil.which("qemu-aarch64-static") or shutil.which("qemu-aarch64")
        if qemu:
            res = run([qemu, str(arm)])
            check(res.returncode == 0, f"arm64 run rc={res.returncode}: {res.stderr}")
            check(res.stdout == EXPECTED_OUT,
                  f"arm64 output {res.stdout!r} != {EXPECTED_OUT!r}")

        for fmt in ("ir", "asm", "obj"):
            out = tmp / f"out.{fmt}"
            proc = subprocess.run(
                [str(LANG), "build", f"--emit={fmt}", str(FIXTURE)],
                cwd=str(ROOT), stdout=subprocess.PIPE,
                stderr=subprocess.PIPE, timeout=60,
            )
            check(proc.returncode == 0,
                  f"emit {fmt} failed: {proc.stderr.decode('utf-8', 'replace')}")
            check(len(proc.stdout) > 0, f"emit {fmt} produced no output")

    print("test_array_returns: OK")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
