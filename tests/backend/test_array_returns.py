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


RAW_ABI_SRC = """extern "C" fn c_sum2(a: i32[2]) -> i32;
extern "C" fn c_make2(a: i32, b: i32) -> i32[2];
extern "C" fn c_swap64(a: i64[2]) -> i64[2];
extern "C" fn c_invert4(a: bool[4]) -> bool[4];
extern "C" fn c_pair(p: Pair) -> Pair;
extern "C" fn c_mixed(m: Mixed) -> Mixed;
struct Pair { a: i32, b: i64 }
struct Mixed { flag: bool, x: i32, y: i64 }
fn main() -> i32 {
  i32[2] x = [17, 25];
  i32 s = 0;
  unchecked "sum" { s = c_sum2(x); }
  i32[2] y = [0, 0];
  unchecked "make" { y = c_make2(s, 3); }
  print_i32(y[0]); print_nl();
  print_i32(y[1]); print_nl();
  i64[2] l = [10, 4];
  i64[2] lr = [0, 0];
  unchecked "swap" { lr = c_swap64(l); }
  print_i64(lr[0]); print_nl();
  print_i64(lr[1]); print_nl();
  bool[4] b = [true, false, false, true];
  bool[4] br = [false, false, false, false];
  unchecked "invert" { br = c_invert4(b); }
  print_i32(br[0] as i32); print_i32(br[1] as i32);
  print_i32(br[2] as i32); print_i32(br[3] as i32); print_nl();
  Pair p = Pair(7, 9);
  Pair pr = Pair(0, 0);
  unchecked "pair" { pr = c_pair(p); }
  print_i32(pr.a); print_nl();
  print_i64(pr.b); print_nl();
  Mixed m = Mixed(true, 20, 40);
  Mixed mr = Mixed(false, 0, 0);
  unchecked "mixed" { mr = c_mixed(m); }
  print_i32(mr.flag as i32); print_nl();
  print_i32(mr.x); print_nl();
  print_i64(mr.y); print_nl();
  return 0;
}
"""

RAW_ABI_C = """#include <stdint.h>
#include <stdbool.h>
typedef struct { int32_t v[2]; } A2;
typedef struct { int64_t v[2]; } L2;
typedef struct { bool v[4]; } B4;
typedef struct { int32_t a; int64_t b; } Pair;
typedef struct { bool flag; int32_t x; int64_t y; } Mixed;
int32_t c_sum2(A2 a) { return a.v[0] + a.v[1]; }
A2 c_make2(int32_t a, int32_t b) { A2 r; r.v[0] = a; r.v[1] = b; return r; }
L2 c_swap64(L2 a) { L2 r; r.v[0] = a.v[1]; r.v[1] = a.v[0]; return r; }
B4 c_invert4(B4 a) { B4 r; for (int i = 0; i < 4; i++) r.v[i] = !a.v[i]; return r; }
Pair c_pair(Pair p) { Pair r; r.a = p.a + 100; r.b = p.b * 3; return r; }
Mixed c_mixed(Mixed m) { Mixed r; r.flag = !m.flag; r.x = m.x + 7; r.y = m.y - 9; return r; }
"""

RAW_ABI_EXPECTED = ("42\n3\n4\n10\n0110\n107\n27\n0\n27\n31\n")


def test_extern_c_aggregate_abi_backends() -> None:
    """Direct/fast/ARM64 raw backends marshal small integer aggregates like
    LLVM and the C SysV/AAPCS64 ABI, linked against real C helper objects."""
    cc = shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
    if cc is None:
        return
    with tempfile.TemporaryDirectory(prefix="lang-raw-array-extern-") as td:
        tmp = Path(td)
        src = tmp / "abi.lore"
        src.write_text(RAW_ABI_SRC)
        csrc = tmp / "abi.c"
        csrc.write_text(RAW_ABI_C)
        host_obj = tmp / "abi.host.o"
        proc = run([cc, "-c", "-O1", "-ffreestanding", "-fno-stack-protector",
                    str(csrc), "-o", str(host_obj)])
        check(proc.returncode == 0, f"cc failed: {proc.stderr}")

        # LLVM remains the parity oracle.
        llvm_exe = tmp / "abi.llvm"
        proc = run([str(LANG), "build", "--backend=llvm", str(src),
                    str(host_obj), "-o", str(llvm_exe)])
        check(proc.returncode == 0,
              f"llvm extern array build failed: {proc.stderr}")
        res = run([str(llvm_exe)])
        check(res.returncode == 0 and res.stdout == RAW_ABI_EXPECTED,
              f"llvm extern array output {res.stdout!r} rc={res.returncode}")

        for be in ("direct", "fast"):
            exe = tmp / f"abi.{be}"
            proc = run([str(LANG), "build", f"--backend={be}", str(src),
                        str(host_obj), "-o", str(exe)])
            check(proc.returncode == 0,
                  f"{be} extern array build failed: {proc.stderr}")
            res = run([str(exe)])
            check(res.returncode == 0 and res.stdout == RAW_ABI_EXPECTED,
                  f"{be} extern array output {res.stdout!r} "
                  f"rc={res.returncode}")

        # Cross-compile the C helper for AArch64 when clang supports it.
        clang = shutil.which("clang")
        arm_obj = tmp / "abi.a64.o"
        have_arm_c = False
        if clang is not None:
            proc = run([clang, "--target=aarch64-linux-gnu", "-c", "-O1",
                        "-ffreestanding", "-fno-stack-protector", str(csrc),
                        "-o", str(arm_obj)])
            have_arm_c = proc.returncode == 0 and arm_obj.exists()
        if have_arm_c:
            qemu = shutil.which("qemu-aarch64-static") or shutil.which(
                "qemu-aarch64")
            for be, args in (("arm64", ["--backend=arm64"]),
                             ("fast-arm64", ["--backend=fast",
                                             "--target=aarch64"])):
                exe = tmp / f"abi.{be}"
                proc = run([str(LANG), "build", *args, str(src),
                            str(arm_obj), "-o", str(exe)])
                check(proc.returncode == 0,
                      f"{be} extern array build failed: {proc.stderr}")
                if qemu is not None:
                    res = run([qemu, str(exe)])
                    check(res.returncode == 0 and
                          res.stdout == RAW_ABI_EXPECTED,
                          f"{be} extern array output {res.stdout!r} "
                          f"rc={res.returncode}")

        # Unsupported large aggregates fail cleanly on raw backends.
        big = tmp / "big.lore"
        big.write_text(
            'extern "C" fn big(a: i32[8]) -> i32;\n'
            'fn main() -> i32 { i32[8] x = [0,0,0,0,0,0,0,0];\n'
            '  i32 s = 0; unchecked "big" { s = big(x); }\n'
            '  return s; }\n')
        for be in ("direct", "fast"):
            proc = run([str(LANG), "build", f"--backend={be}", str(big),
                        "-o", str(tmp / f"big.{be}")])
            check(proc.returncode != 0 and "not supported" in
                  (proc.stdout + proc.stderr),
                  f"{be} oversized extern aggregate not rejected: "
                  f"rc={proc.returncode} {proc.stderr}")


def main() -> int:
    if not LANG.exists():
        print("test_array_returns: build/lang missing", file=sys.stderr)
        return 1
    test_extern_c_array_abi()
    test_extern_c_aggregate_abi_backends()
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
