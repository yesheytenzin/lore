#!/usr/bin/env python3
"""Safe SSE2 packed loop vectorization tests for the direct x86-64 backend.

Verifies execution, scalar-tail and fallback behaviour, trap semantics,
differential parity with the VM/LLVM backends, determinism, and deterministic
vectorization/size receipts.
"""
from __future__ import annotations

import os
import re
import subprocess
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SRC = ROOT / "src"
LANG = ROOT / "build" / "lang"
HARNESS_SRC = ROOT / "tests" / "backend" / "direct_harness.c"

CFLAGS = [
    "-std=c11", f"-I{SRC}", "-D_POSIX_C_SOURCE=200809L",
    "-D_DEFAULT_SOURCE=1", "-Wall", "-Wextra", "-Wpedantic", "-Wshadow",
    "-Wconversion", "-Wcast-qual", "-Wstrict-prototypes",
    "-Wmissing-prototypes", "-Wvla", "-Wformat=2", "-fno-common",
    "-Werror=implicit-function-declaration", "-Werror",
]


def run(cmd, **kw):
    return subprocess.run(cmd, text=True, stdout=subprocess.PIPE,
                          stderr=subprocess.PIPE, **kw)


def check(cond, msg):
    if not cond:
        raise AssertionError(msg)


def compile_harness(tmp: Path) -> Path:
    cc = os.environ.get("CC", "cc")
    out = tmp / "direct_harness"
    sources = [HARNESS_SRC, SRC / "backend" / "direct_x64.c",
               SRC / "backend" / "vector_loop.c",
               SRC / "backend" / "dwarf_line.c",
               SRC / "backend" / "dwarf_info.c",
               SRC / "backend" / "size_pass.c"]
    sources += sorted((SRC / "frontend").glob("*.c"))
    sources += sorted((SRC / "ir").glob("*.c"))
    cmd = [cc, *CFLAGS, *[str(p) for p in sources], "-o", str(out)]
    res = subprocess.run(cmd, capture_output=True, text=True)
    check(res.returncode == 0, f"harness build failed:\n{res.stderr}")
    check(not res.stderr.strip(), f"harness warnings:\n{res.stderr}")
    return out


def parse_kv(text: str):
    out = {}
    for m in re.finditer(r"(\w+)=(\d+)", text):
        out[m.group(1)] = int(m.group(2))
    return out


def f64_literal_list(vals):
    return "[" + ", ".join(vals) + "]"


def build_direct(src: Path, out: Path, opt: int):
    r = run([str(LANG), "build", f"-O{opt}", str(src), "-o", str(out)])
    check(r.returncode == 0, f"direct build failed O{opt}: {r.stderr}")


def run_ok(path: Path) -> str:
    r = run([str(path)])
    check(r.returncode == 0, f"program failed: rc={r.returncode} "
          f"out={r.stdout!r} err={r.stderr!r}")
    return r.stdout


def emit_asm(src: Path, opt: int) -> str:
    r = run([str(LANG), "build", f"-O{opt}", "--emit=asm", str(src)])
    check(r.returncode == 0, f"asm emit failed: {r.stderr}")
    return r.stdout


def vm_output(src: Path) -> str:
    r = run([str(LANG), "run", str(src)])
    check(r.returncode == 0, f"VM run failed: {r.stderr}")
    return r.stdout


def main() -> int:
    import tempfile
    with tempfile.TemporaryDirectory(prefix="lang-vectorize-") as td:
        tmp = Path(td)
        harness = compile_harness(tmp)

        # 1. Vectorizable f64 map with odd tail (N=17): add/mul/sub tree.
        vals = [f"{i + 1}.0" for i in range(17)]
        bvals = [f"{2 * (i + 1)}.0" for i in range(17)]
        cvals = [str(0.5 * (i + 1)) for i in range(17)]
        src = tmp / "f64_map.lore"
        src.write_text(
            "fn main() -> i32 {\n"
            f"  f64[17] a = {f64_literal_list(vals)};\n"
            f"  f64[17] b = {f64_literal_list(bvals)};\n"
            f"  f64[17] c = {f64_literal_list(cvals)};\n"
            "  i32 i = 0;\n"
            "  while i < 17 {\n"
            "    a[i] = (a[i] + b[i]) * c[i] - b[i];\n"
            "    i = i + 1;\n"
            "  }\n"
            "  i32 k = 0;\n"
            "  while k < 17 {\n"
            "    print_i32(a[k] as i32); print_nl();\n"
            "    k = k + 1;\n"
            "  }\n"
            "  return 0;\n"
            "}\n")
        want = vm_output(src)
        for opt in (0, 1, 2):
            exe = tmp / f"f64_map_o{opt}"
            build_direct(src, exe, opt)
            check(run_ok(exe) == want, f"f64 map O{opt} output mismatch")
        asm1 = emit_asm(src, 1)
        check("addpd" in asm1 and "mulpd" in asm1 and "subpd" in asm1 and
              "movdqu" in asm1, "expected packed f64 instructions at -O1")
        check("addsd" in asm1, "expected scalar tail at -O1")
        # Stats receipt at -O1: 16 packed elements + 1 scalar tail = 17.
        stf = tmp / "f64_map.stats"
        r1 = run([str(harness), "emit-exe-stats", str(src), str(stf), "1"])
        r2 = run([str(harness), "emit-exe-stats", str(src), str(stf), "1"])
        check(r1.returncode == 0, r1.stderr)
        check(r1.stdout == r2.stdout, "vector stats not deterministic")
        st = parse_kv(r1.stdout)
        check(st.get("loops_vectorized") == 1, f"expected one vector loop: {st}")
        check(st.get("vector_packed_elements") == 16, f"packed receipt: {st}")
        check(st.get("vector_tail_elements") == 1, f"tail receipt: {st}")
        check(st.get("vector_loop_bytes", 0) > 0, f"size receipt: {st}")
        # Vectorized executable is deterministic.
        e1 = tmp / "f64_map.e1"
        e2 = tmp / "f64_map.e2"
        for out in (e1, e2):
            rr = run([str(harness), "emit-exe-stats", str(src), str(out), "1"])
            check(rr.returncode == 0, rr.stderr)
        check(e1.read_bytes() == e2.read_bytes(), "vector ELF not deterministic")
        # Min-size executable carries the same deterministic vector receipts.
        env = dict(os.environ)
        env["DIRECT_MINSIZE_STATS"] = "1"
        m1 = tmp / "f64_map.m1"
        m2 = tmp / "f64_map.m2"
        mr1 = run([str(harness), "emit-exe-min", str(src), str(m1), "1"],
                  env=env)
        mr2 = run([str(harness), "emit-exe-min", str(src), str(m2), "1"],
                  env=env)
        check(mr1.returncode == 0 and mr1.stdout == mr2.stdout and
              m1.read_bytes() == m2.read_bytes(),
              "min-size vector stats/ELF not deterministic")
        mst = parse_kv(mr1.stdout)
        check(mst.get("loops_vectorized") == 1 and
              mst.get("vector_packed_elements") == 16 and
              mst.get("vector_tail_elements") == 1 and
              mst.get("vector_loop_bytes", 0) > 0,
              f"min-size vector receipt: {mst}")

        # 2. f64 division and constant broadcast (no division traps).
        src = tmp / "f64_div.lore"
        src.write_text(
            "fn main() -> i32 {\n"
            + f"  f64[16] a = {f64_literal_list([f'{i + 9}.0' for i in range(16)])};\n"
            + f"  f64[16] b = {f64_literal_list([f'{i + 1}.0' for i in range(16)])};\n"
            "  i32 i = 0;\n"
            "  while i < 16 {\n"
            "    a[i] = a[i] / b[i] + 0.5;\n"
            "    i = i + 1;\n"
            "  }\n"
            "  i32 k = 0;\n"
            "  while k < 16 {\n"
            "    print_i32(a[k] as i32); print_nl();\n"
            "    k = k + 1;\n"
            "  }\n"
            "  return 0;\n"
            "}\n")
        want = vm_output(src)
        exe = tmp / "f64_div"
        build_direct(src, exe, 1)
        check(run_ok(exe) == want, "f64 div/const output mismatch")
        asm = emit_asm(src, 1)
        check("divpd" in asm and
              ("unpcklpd" in asm or "vpbroadcastq" in asm) and
              "movdqu" in asm,
              "expected divpd + broadcast constant lowering")
        # -O2 partial 2x unroll is recognized as paired lanes (no tail).
        exe2 = tmp / "f64_div_o2"
        build_direct(src, exe2, 2)
        check(run_ok(exe2) == want, "f64 div O2 output mismatch")
        asm2 = emit_asm(src, 2)
        check("divpd" in asm2, "expected packed loop under 2x partial unroll")
        st2f = tmp / "f64_div_o2.stats"
        r2 = run([str(harness), "emit-exe-stats", str(src), str(st2f), "2"])
        check(r2.returncode == 0, r2.stderr)
        st2 = parse_kv(r2.stdout)
        check(st2.get("loops_vectorized") == 1 and
              st2.get("vector_packed_elements") == 16 and
              st2.get("vector_tail_elements") == 0,
              f"-O2 paired-lane receipt: {st2}")

        # 3. Element copy for i32 / i64 arrays (no arithmetic traps).
        src = tmp / "copy_i32.lore"
        src.write_text(
            "fn main() -> i32 {\n"
            "  i32[17] a = [0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0];\n"
            "  i32[17] b = [3,1,4,1,5,9,2,6,5,3,5,8,9,7,9,3,2];\n"
            "  i32 i = 0;\n"
            "  while i < 17 {\n"
            "    a[i] = b[i];\n"
            "    i = i + 1;\n"
            "  }\n"
            "  i32 k = 0;\n"
            "  while k < 17 {\n"
            "    print_i32(a[k]); print_nl();\n"
            "    k = k + 1;\n"
            "  }\n"
            "  return 0;\n"
            "}\n")
        want = vm_output(src)
        exe = tmp / "copy_i32"
        build_direct(src, exe, 1)
        check(run_ok(exe) == want, "i32 copy output mismatch")
        asm = emit_asm(src, 1)
        check("movdqu" in asm and "addpd" not in asm,
              "expected packed copy instructions")

        # 4. Alias snapshot semantics: b = a must keep the old array intact.
        src = tmp / "alias.lore"
        src.write_text(
            "fn main() -> i32 {\n"
            + f"  f64[16] a = {f64_literal_list([f'{i + 1}.0' for i in range(16)])};\n"
            "  f64[16] b = a;\n"
            "  i32 i = 0;\n"
            "  while i < 16 {\n"
            "    a[i] = a[i] + b[i];\n"
            "    i = i + 1;\n"
            "  }\n"
            "  print_i32(a[0] as i32); print_nl();\n"
            "  print_i32(a[15] as i32); print_nl();\n"
            "  print_i32(b[0] as i32); print_nl();\n"
            "  print_i32(b[15] as i32); print_nl();\n"
            "  return 0;\n"
            "}\n")
        want = vm_output(src)
        exe = tmp / "alias"
        build_direct(src, exe, 1)
        check(run_ok(exe) == want, "alias snapshot output mismatch")
        check(run_ok(exe) == "2\n32\n1\n16\n", "alias output wrong")

        # 5. Integer u64 wrapping sub and i64 add with packed overflow trap.
        src = tmp / "u64_sub.lore"
        src.write_text(
            "fn main() -> i32 {\n"
            + f"  u64[16] a = {f64_literal_list([str(100 - i) for i in range(16)])};\n"
            + f"  u64[16] b = {f64_literal_list([str(i + 1) for i in range(16)])};\n"
            "  i32 i = 0;\n"
            "  while i < 16 {\n"
            "    a[i] = a[i] - b[i];\n"
            "    i = i + 1;\n"
            "  }\n"
            "  print_u64(a[0]); print_nl();\n"
            "  print_u64(a[15]); print_nl();\n"
            "  return 0;\n"
            "}\n")
        want = vm_output(src)
        exe = tmp / "u64_sub"
        build_direct(src, exe, 1)
        check(run_ok(exe) == want, "u64 sub output mismatch")
        check("psubq" in emit_asm(src, 1), "expected psubq lowering")

        src = tmp / "i64_trap.lore"
        av = [str(i + 1) for i in range(16)]
        bv = ["1"] * 16
        av[1] = "9223372036854775807"
        src.write_text(
            "fn main() -> i32 {\n"
            + f"  i64[16] a = {f64_literal_list(av)};\n"
            + f"  i64[16] b = {f64_literal_list(bv)};\n"
            "  i32 i = 0;\n"
            "  while i < 16 {\n"
            "    a[i] = a[i] + b[i];\n"
            "    i = i + 1;\n"
            "  }\n"
            "  print_i64(a[0]); print_nl();\n"
            "  return 0;\n"
            "}\n")
        exe = tmp / "i64_trap"
        build_direct(src, exe, 1)
        check("paddq" in emit_asm(src, 1) and "movmskpd" in emit_asm(src, 1),
              "expected packed i64 overflow check lowering")
        r = run([str(exe)])
        check(r.returncode == 101 and "R0002" in r.stderr,
              f"packed i64 overflow trap mismatch: {r!r}")
        vr = run([str(LANG), "run", str(src)])
        check(vr.returncode == 101 and "R0002" in vr.stderr,
              f"VM i64 overflow trap mismatch: {vr!r}")

        # 5b. Broader packed integer ops: i32 add/sub/bitwise with checked
        # overflow, u32 add/sub/mul/bitwise/shift, i64 shl, u64 shl/shr.
        def packed_int_case(name, ty, av, bv, body, expect_ops,
                            tail=False):
            print_fn = {"i32": "print_i32", "u32": "print_u32",
                        "i64": "print_i64", "u64": "print_u64"}[ty]
            n = len(av)
            csrc = tmp / f"{name}.lore"
            csrc.write_text(
                "fn main() -> i32 {\n"
                f"  {ty}[{n}] a = [" + ", ".join(str(x) for x in av) + "];\n"
                f"  {ty}[{n}] b = [" + ", ".join(str(x) for x in bv) + "];\n"
                "  i32 i = 0;\n"
                f"  while i < {n} {{\n"
                f"    a[i] = {body};\n"
                "    i = i + 1;\n"
                "  }\n"
                "  i32 k = 0;\n"
                f"  while k < {n} {{\n"
                f"    {print_fn}(a[k]); print_nl();\n"
                "    k = k + 1;\n"
                "  }\n"
                "  return 0;\n"
                "}\n")
            # -O1/-O2 output must match -O0.  -O0 is vectorized too, so this
            # is a consistency check; exact_case adds independent values.
            base = tmp / f"{name}_o0"
            build_direct(csrc, base, 0)
            ref = run([str(base)])
            check(ref.returncode == 0, f"{name} scalar ref failed: {ref!r}")
            for opt in (1, 2):
                cexe = tmp / f"{name}_o{opt}"
                build_direct(csrc, cexe, opt)
                got = run([str(cexe)])
                check((got.returncode, got.stdout) ==
                      (ref.returncode, ref.stdout),
                      f"{name} O{opt} packed/scalar mismatch: {got!r} vs "
                      f"{ref!r}")
            casm = emit_asm(csrc, 1)
            for op in expect_ops:
                check(op in casm, f"{name}: expected {op} lowering")
            vres = run([str(LANG), "run", str(csrc)])
            if vres.returncode == 0:
                check(vres.stdout == ref.stdout,
                      f"{name}: VM parity mismatch")
            return csrc

        n16 = list(range(16))
        packed_int_case("i32_add", "i32", [v + 1 for v in n16],
                        [3 * (v + 1) for v in n16], "a[i] + b[i]",
                        ["paddq", "movmskpd"])
        packed_int_case("i32_sub_const", "i32", [100 - v for v in n16],
                        [1] * 16, "a[i] - 7", ["psubq", "movmskpd"])
        packed_int_case("i32_bitwise", "i32", [0x1234 + v for v in n16],
                        [0xF0F0 + v for v in n16], "a[i] & b[i]", ["pand"])
        packed_int_case("i32_mul", "i32", [-1000 + v * 37 for v in n16],
                        [300 - v * 11 for v in n16], "a[i] * b[i]",
                        ["pmuludq", "pcmpeqd", "psubq", "movmskpd"])
        packed_int_case("i32_mul_odd", "i32",
                        [-999 + v * 13 for v in range(17)],
                        [77 - v * 5 for v in range(17)], "a[i] * b[i]",
                        ["pmuludq", "pcmpeqd"], tail=True)
        packed_int_case("i32_shl", "i32", [-5000 + v * 17 for v in n16],
                        [0] * 16, "a[i] << 3", ["psllq"])
        packed_int_case("u32_mul", "u32", [1000 + v for v in n16],
                        [700 + v for v in n16], "a[i] * b[i]",
                        ["pmuludq", "pand"])
        packed_int_case("u32_shr", "u32", [0xFFFF0000 + v for v in n16],
                        [0] * 16, "a[i] >> 5", ["psrlq"])
        packed_int_case("u32_shl_wrap", "u32", [4000000000 + v for v in n16],
                        [0] * 16, "a[i] << 3", ["psllq", "pand"])
        # Packed u64 multiply wraps modulo 2^64 and must match the scalar
        # imulq path, including cross-term carries into high 32 bits.
        packed_int_case("u64_mul", "u64",
                        [(1 << 33) + v * 12345 for v in n16],
                        [(1 << 34) + v * 54321 for v in n16], "a[i] * b[i]",
                        ["pmuludq", "psrlq", "paddq"])
        packed_int_case("u64_mul_odd", "u64",
                        [(1 << 63) - 97 + v * 7919 for v in range(17)],
                        [(1 << 40) + v * 104729 for v in range(17)],
                        "a[i] * b[i]", ["pmuludq", "psrlq", "paddq"],
                        tail=True)
        packed_int_case("i64_shl", "i64", [-(1 << 40) + v for v in n16],
                        [0] * 16, "a[i] << 7", ["psllq"])
        packed_int_case("u64_shr", "u64", [(1 << 60) + v for v in n16],
                        [0] * 16, "a[i] >> 9", ["psrlq"])
        packed_int_case("u64_xor", "u64", [(1 << 50) + v for v in n16],
                        [(1 << 52) + v for v in n16], "a[i] ^ b[i]",
                        ["pxor"])
        # Odd count (N=17) exercises the packed body plus scalar tail for
        # integer element types.
        packed_int_case("i32_add_odd", "i32", [v + 1 for v in range(17)],
                        [3 * (v + 1) for v in range(17)], "a[i] + b[i]",
                        ["paddq"], tail=True)
        packed_int_case("u64_sub_odd", "u64", [100 - v for v in range(17)],
                        [v + 1 for v in range(17)], "a[i] - b[i]",
                        ["psubq"], tail=True)
        # Signed arithmetic right shifts: i32 uses packed psrad on canonical
        # sign-extended slots; i64 emulates 64-bit arithmetic shift with
        # psrlq + pshufd sign mask + psllq + por.  Negative lanes and an odd
        # scalar tail must match the scalar/O0 reference and the VM.
        packed_int_case("i32_sar", "i32",
                        [-100000 + v * 3000 for v in range(16)], [0] * 16,
                        "a[i] >> 5", ["psrad"])
        packed_int_case("i32_sar_odd", "i32",
                        [-99999 + v * 12345 for v in range(17)], [0] * 17,
                        "a[i] >> 7", ["psrad"], tail=True)
        packed_int_case("i64_sar", "i64",
                        [-1000000000 + v * 70000000 for v in range(16)],
                        [0] * 16, "a[i] >> 13",
                        ["psrlq", "pshufd", "psllq", "por"])
        packed_int_case("i64_sar_odd", "i64",
                        [-777777777 + v * 99999999 for v in range(17)],
                        [0] * 17, "a[i] >> 9",
                        ["psrlq", "pshufd", "psllq", "por"], tail=True)

        # 5c. Packed i32 overflow trap parity (R0002 on any lane overflow).
        src = tmp / "i32_trap.lore"
        i32av = [str(v + 1) for v in range(16)]
        i32av[3] = "2147483647"
        src.write_text(
            "fn main() -> i32 {\n"
            "  i32[16] a = [" + ", ".join(i32av) + "];\n"
            "  i32[16] b = [" + ", ".join(["1"] * 16) + "];\n"
            "  i32 i = 0;\n"
            "  while i < 16 {\n"
            "    a[i] = a[i] + b[i];\n"
            "    i = i + 1;\n"
            "  }\n"
            "  print_i32(a[0]); print_nl();\n"
            "  return 0;\n"
            "}\n")
        exe = tmp / "i32_trap"
        build_direct(src, exe, 1)
        r = run([str(exe)])
        check(r.returncode == 101 and "R0002" in r.stderr,
              f"packed i32 overflow trap mismatch: {r!r}")
        check("paddq" in emit_asm(src, 1) and
              "movmskpd" in emit_asm(src, 1),
              "expected packed i32 overflow check lowering")
        vr = run([str(LANG), "run", str(src)])
        check(vr.returncode == 101 and "R0002" in vr.stderr,
              f"VM i32 overflow trap mismatch: {vr!r}")

        # Packed i32 multiply overflow trap parity: one lane overflows
        # (46341*46341 > INT32_MAX), so the packed pcmpeqd check must jump to
        # the ordinary R0002 stub with the same diagnostic and exit code.
        mul_trap = tmp / "i32_mul_trap.lore"
        mul_trap.write_text(
            "fn main() -> i32 {\n"
            "  i32[16] a = [2, 3, 4, 46341, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17];\n"
            "  i32[16] b = [5, 5, 5, 46341, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5];\n"
            "  i32 i = 0;\n"
            "  while i < 16 {\n"
            "    a[i] = a[i] * b[i];\n"
            "    i = i + 1;\n"
            "  }\n"
            "  print_i32(a[0]); print_nl();\n"
            "  return 0;\n"
            "}\n")
        mt_exe = tmp / "i32_mul_trap_o1"
        build_direct(mul_trap, mt_exe, 1)
        mt = run([str(mt_exe)])
        mtv = run([str(LANG), "run", str(mul_trap)])
        check(mt.returncode == 101 and "R0002" in mt.stderr and
              mtv.returncode == 101 and "R0002" in mtv.stderr,
              f"packed i32 mul trap mismatch: {mt!r} vs {mtv!r}")
        check("pcmpeqd" in emit_asm(mul_trap, 1),
              "expected packed i32 multiply overflow check lowering")

        # 5d. Signed i64 multiply and chained integer trees.  -O0 also runs
        # the vectorizer, so these compare with values computed in Python
        # rather than relying on -O0 as a scalar reference.
        def loop_stats(csrc):
            out = tmp / (csrc.stem + ".stats")
            first = run([str(harness), "emit-exe-stats", str(csrc), str(out),
                         "1"])
            again = run([str(harness), "emit-exe-stats", str(csrc), str(out),
                         "1"])
            check(first.returncode == 0, first.stderr)
            check(first.stdout == again.stdout,
                  f"{csrc.stem}: stats not deterministic")
            return parse_kv(first.stdout)

        def exact_case(name, ty, av, bv, body, fn, ops):
            csrc = packed_int_case(name, ty, av, bv, body, ops)
            bits = int(ty[1:])
            lo, hi = ((-(1 << (bits - 1)), (1 << (bits - 1)) - 1)
                      if ty[0] == "i" else (0, (1 << bits) - 1))
            vals = [fn(x, y) for x, y in zip(av, bv)]
            if ty[0] == "u":
                vals = [v & hi for v in vals]
            check(all(lo <= v <= hi for v in vals), f"{name}: bad test data")
            want = "".join(f"{v}\n" for v in vals)
            for opt in (0, 1, 2):
                got = run_ok(tmp / f"{name}_o{opt}")
                check(got == want, f"{name} O{opt}: {got!r} != {want!r}")
            if ty[0] == "i":
                check(vm_output(csrc) == want, f"{name}: VM mismatch")
            st = loop_stats(csrc)
            n = len(av)
            avx = st.get("vector_avx2_loops", 0) > 0
            lanes = 4 if avx else 2
            check(st.get("loops_vectorized") == 1 and
                  st.get("vector_packed_elements") == n - n % lanes and
                  st.get("vector_tail_elements") == n % lanes,
                  f"{name} receipt: {st}")

        imax = (1 << 63) - 1
        mul_pairs = [
            (-(1 << 32), 1 << 31),          # exactly INT64_MIN
            (1 << 32, (1 << 31) - 1),
            (-3037000499, 3037000499), (3037000499, 3037000499),
            (imax, -1), (-1, imax), (1, imax), (-imax, 1), (-imax, -1),
            (0, -imax), (-7, -9), (5, -1),
            (123456789012, -74000000), (-123456789012, -74000000),
            ((1 << 32) - 1, (1 << 31) - 1),
            (-(1 << 32) + 1, -(1 << 31) + 1), (-(1 << 32), 1)]
        mul_ops = ["pmuludq", "pcmpeqd", "movmskpd"]
        exact_case("i64_mul", "i64", [p[0] for p in mul_pairs],
                   [p[1] for p in mul_pairs], "a[i] * b[i]",
                   lambda x, y: x * y, mul_ops)
        # Same pairs shifted by one element, so each also hits the other lane.
        rot = mul_pairs[1:] + mul_pairs[:1]
        exact_case("i64_mul_rot", "i64", [p[0] for p in rot],
                   [p[1] for p in rot], "a[i] * b[i]",
                   lambda x, y: x * y, mul_ops)

        def trap_case(name, ty, av, bv, stmt, expect_loops=None):
            n = len(av)
            csrc = tmp / f"{name}.lore"
            csrc.write_text(
                "fn main() -> i32 {\n"
                f"  {ty}[{n}] a = [" + ", ".join(map(str, av)) + "];\n"
                f"  {ty}[{n}] b = [" + ", ".join(map(str, bv)) + "];\n"
                "  i32 i = 0;\n"
                f"  while i < {n} {{\n"
                f"    {stmt}\n"
                "    i = i + 1;\n"
                "  }\n"
                f"  print_{ty}(a[0]); print_nl();\n"
                "  return 0;\n"
                "}\n")
            runs = [("vm", run([str(LANG), "run", str(csrc)]))]
            for opt in (0, 1, 2):
                cexe = tmp / f"{name}_o{opt}"
                build_direct(csrc, cexe, opt)
                runs.append((f"O{opt}", run([str(cexe)])))
            for who, res in runs:
                check(res.returncode == 101 and "R0002" in res.stderr and
                      res.stdout == "", f"{name} {who} trap: {res!r}")
            if expect_loops is not None:
                st = loop_stats(csrc)
                check(st.get("loops_vectorized") == expect_loops,
                      f"{name} receipt: {st}")

        # Overflow in lane 0, lane 1 and the scalar tail.  (2^62 * 4 has a
        # zero low half, and +2^63 only differs from INT64_MIN in the high
        # half, so a low-half-only check would miss them.)
        overflow_pairs = [
            (1 << 32, 1 << 31), (3037000500, 3037000500), (1 << 62, 4),
            (-imax, 2), (-(1 << 32), (1 << 31) + 1), (-(1 << 62), -2)]
        for pi, (x, y) in enumerate(overflow_pairs):
            for pos in (2, 3, 16):
                av = [v + 1 for v in range(17)]
                bv = [3] * 17
                av[pos], bv[pos] = x, y
                trap_case(f"i64_mul_trap_{pi}_{pos}", "i64", av, bv,
                          "a[i] = a[i] * b[i];", 1)

        # Chained trees: left-deep, right-deep, and both operands nested
        # (saved operands), with negative intermediates and odd tails.
        sa = [(-1) ** v * (v * 37 + 5) for v in range(17)]
        sb = [(-1) ** (v // 2) * (v * 11 + 3) for v in range(17)]

        def nested(x, y):
            return (x + y) * (x - y) + ((x ^ y) - (x & y) * y)

        nested_src = ("(a[i] + b[i]) * (a[i] - b[i]) + "
                      "((a[i] ^ b[i]) - (a[i] & b[i]) * b[i])")
        for ty in ("i32", "i64"):
            exact_case(f"{ty}_chain_left", ty, sa, sb,
                       "((a[i] - b[i]) * a[i] + b[i]) >> 2",
                       lambda x, y: ((x - y) * x + y) >> 2, ["pmuludq"])
            exact_case(f"{ty}_chain_right", ty, sa, sb,
                       "a[i] - (b[i] - (a[i] * b[i]))",
                       lambda x, y: x - (y - x * y), ["pmuludq"])
            exact_case(f"{ty}_chain_nested", ty, sa, sb, nested_src, nested,
                       ["pmuludq"])
        nested_asm = emit_asm(tmp / "i64_chain_nested.lore", 1)
        check(re.search(r"%[xy]mm8", nested_asm) is not None,
              "expected saved nested operand register")
        # VM traps on unsigned wrap-around; native code wraps (docs).
        ua = [(1 << 32) - 1 - v * 977 for v in range(17)]
        ub = [v * 65537 + 9 for v in range(17)]
        for ty in ("u32", "u64"):
            exact_case(f"{ty}_chain_nested", ty, ua, ub, nested_src, nested,
                       ["pmuludq", "%xmm8", "%xmm9"])
            exact_case(f"{ty}_chain_shift", ty, ua, ub,
                       "((a[i] - b[i]) << 3) >> 5",
                       lambda x, y, b=int(ty[1:]):
                       (((x - y) << 3) & ((1 << b) - 1)) >> 5,
                       ["psllq", "psrlq"])

        # i64 arithmetic shift must fill with the sign, not with low bits of
        # the high dword: needs magnitudes of at least 2^32 in both lanes.
        big = [(-1) ** (v // 2) * ((1 << 40) + v * 123456789123)
               for v in range(17)]
        for sh in (1, 13, 32, 45, 63):
            exact_case(f"i64_sar_big_{sh}", "i64", big, [0] * 17,
                       f"a[i] >> {sh}", lambda x, _y, s=sh: x >> s,
                       ["psrlq", "pshufd", "psrad"])

        # An intermediate node traps even though the final value would fit.
        for pos in (2, 3, 16):
            for ty, top in (("i32", (1 << 31) - 1), ("i64", imax)):
                av = [v + 1 for v in range(17)]
                av[pos] = top
                trap_case(f"{ty}_chain_trap_{pos}", ty, av, [1] * 17,
                          "a[i] = (a[i] + b[i]) - b[i];", 1)
        # A trapping temporary that never reaches the stored value must still
        # trap, so that loop stays scalar.
        av = [v + 1 for v in range(16)]
        av[5] = imax
        trap_case("i64_dead_trap", "i64", av, [2] * 16,
                  "i64 t = a[i] * b[i]; a[i] = b[i];", 0)

        # 5e. f64 reductions stay scalar: the sum below is 1 in source order
        # but 8 with two independent lanes.
        src = tmp / "f64_reduce.lore"
        svals = ["10000000000000000.0", "1.0", "-10000000000000000.0",
                 "1.0"] * 4
        mvals = [f"{(v * 7) % 16 - 5}.0" for v in range(16)]
        src.write_text(
            "fn main() -> i32 {\n"
            f"  f64[16] a = {f64_literal_list(svals)};\n"
            f"  f64[16] b = {f64_literal_list(mvals)};\n"
            "  f64 s = 0.0;\n"
            "  i32 i = 0;\n"
            "  while i < 16 {\n"
            "    s = s + a[i];\n"
            "    i = i + 1;\n"
            "  }\n"
            "  f64 m = b[0];\n"
            "  i32 j = 0;\n"
            "  while j < 16 {\n"
            "    if b[j] < m { m = b[j]; }\n"
            "    j = j + 1;\n"
            "  }\n"
            "  print_i32(s as i32); print_nl();\n"
            "  print_i32(m as i32); print_nl();\n"
            "  return 0;\n"
            "}\n")
        check(vm_output(src) == "1\n-5\n", "f64 reduction VM output")
        for opt in (0, 1, 2):
            exe = tmp / f"f64_reduce_o{opt}"
            build_direct(src, exe, opt)
            check(run_ok(exe) == "1\n-5\n", f"f64 reduction O{opt} output")
        check(loop_stats(src).get("loops_vectorized") == 0,
              "f64 reductions must stay scalar")

        # 6. Conservative scalar fallback: dynamic bound and an i32 tree
        # containing an unsupported op (division).
        src = tmp / "fallback.lore"
        src.write_text(
            "fn work(n: i32) -> i32 {\n"
            "  f64[16] a = [1.0,2.0,3.0,4.0,5.0,6.0,7.0,8.0,9.0,10.0,11.0,12.0,13.0,14.0,15.0,16.0];\n"
            "  f64[16] b = [1.0,2.0,3.0,4.0,5.0,6.0,7.0,8.0,9.0,10.0,11.0,12.0,13.0,14.0,15.0,16.0];\n"
            "  i32 i = 0;\n"
            "  while i < n {\n"
            "    a[i] = a[i] + b[i];\n"
            "    i = i + 1;\n"
            "  }\n"
            "  return a[0] as i32;\n"
            "}\n"
            "fn main() -> i32 {\n"
            "  i32[16] x = [1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1];\n"
            "  i32[16] y = [2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2];\n"
            "  i32 i = 0;\n"
            "  while i < 16 {\n"
            "    x[i] = x[i] + y[i] / y[i];\n"
            "    i = i + 1;\n"
            "  }\n"
            "  print_i32(work(16)); print_nl();\n"
            "  print_i32(x[15]); print_nl();\n"
            "  return 0;\n"
            "}\n")
        want = vm_output(src)
        exe = tmp / "fallback"
        build_direct(src, exe, 1)
        check(run_ok(exe) == want, "fallback output mismatch")
        stf = tmp / "fallback.stats"
        rs = run([str(harness), "emit-exe-stats", str(src), str(stf), "1"])
        check(rs.returncode == 0, rs.stderr)
        fst = parse_kv(rs.stdout)
        check(fst.get("loops_vectorized") == 0 and
              fst.get("vector_packed_elements") == 0 and
              fst.get("vector_tail_elements") == 0 and
              fst.get("vector_loop_bytes") == 0,
              f"fallback must not vectorize: {fst}")

        # 7. Trap ordering fallback: bounds trap after observable side effects.
        src = tmp / "bounds_trap.lore"
        src.write_text(
            "fn main() -> i32 {\n"
            "  i32[4] a = [1, 2, 3, 4];\n"
            "  i32 i = 0;\n"
            "  while i < 20 {\n"
            "    print_i32(a[i]);\n"
            "    i = i + 1;\n"
            "  }\n"
            "  return 0;\n"
            "}\n")
        exe = tmp / "bounds_trap"
        build_direct(src, exe, 1)
        r = run([str(exe)])
        check(r.returncode == 101 and "R0001" in r.stderr and
              r.stdout == "1234", f"bounds trap ordering: {r!r}")
        check("movdqu" not in emit_asm(src, 1),
              "bounds trap loop must stay scalar")

        # 8. Packed unary NEG / BITNOT: signed checked overflow, unsigned
        # wrapping, f64 sign-bit flip, scalar tails and receipts.
        ua = [v + 11 for v in range(17)]
        ub = [0] * 17
        exact_case("i32_unary_neg", "i32", [-1000 + v * 73 for v in range(17)],
                   ub, "-a[i]", lambda x, _y: -x, ["psubq", "movmskpd"])
        exact_case("i32_unary_bitnot", "i32",
                   [-5000 + v * 91 for v in range(16)], ub[:16], "~a[i]",
                   lambda x, _y: ~x, ["pcmpeqd", "pxor"])
        exact_case("u32_unary_neg", "u32", ua, ub, "-a[i]",
                   lambda x, _y: (-x) & 0xFFFFFFFF, ["psubq", "pand"])
        exact_case("u32_unary_bitnot", "u32",
                   [0xF0F00000 + v * 17 for v in range(17)], ub, "~a[i]",
                   lambda x, _y: (~x) & 0xFFFFFFFF, ["pcmpeqd", "pxor"])
        exact_case("i64_unary_neg", "i64",
                   [(-1) ** v * (v * 123456789 + 7) for v in range(17)], ub,
                   "-a[i]", lambda x, _y: -x, ["psubq", "movmskpd"])
        exact_case("i64_unary_bitnot", "i64",
                   [(-1) ** v * ((1 << 40) + v * 99991) for v in range(16)],
                   ub[:16], "~a[i]", lambda x, _y: ~x,
                   ["pcmpeqd", "pxor"])
        exact_case("u64_unary_neg", "u64",
                   [(1 << 50) + v * 1234567 for v in range(17)], ub, "-a[i]",
                   lambda x, _y: (-x) & 0xFFFFFFFFFFFFFFFF,
                   ["psubq", "pxor"])
        exact_case("u64_unary_bitnot", "u64",
                   [(1 << 52) + v * 7654321 for v in range(17)], ub, "~a[i]",
                   lambda x, _y: (~x) & 0xFFFFFFFFFFFFFFFF,
                   ["pcmpeqd", "pxor"])
        # Signed unary NEG traps R0002 in packed lanes and the scalar tail.
        for pos in (2, 3, 16):
            av = [v + 1 for v in range(17)]
            av[pos] = -(1 << 31)
            trap_case(f"i32_unary_neg_trap_{pos}", "i32", av, ub,
                      "a[i] = -a[i];", 1)
        av = [v + 1 for v in range(16)]
        av[5] = -(1 << 31)
        trap_case("i32_dead_neg_trap", "i32", av, [2] * 16,
                  "i32 t = -a[i]; a[i] = b[i];", 0)
        for pos in (1, 16):
            name = f"i64_unary_neg_trap_{pos}"
            csrc = tmp / f"{name}.lore"
            av = [v + 1 for v in range(17)]
            csrc.write_text(
                "fn main() -> i32 {\n"
                "  i64[17] a = [" + ", ".join(map(str, av)) + "];\n"
                f"  a[{pos}] = -9223372036854775807 - 1;\n"
                "  i32 i = 0;\n"
                "  while i < 17 {\n"
                "    a[i] = -a[i];\n"
                "    i = i + 1;\n"
                "  }\n"
                "  print_i64(a[0]); print_nl();\n"
                "  return 0;\n"
                "}\n")
            vres = run([str(LANG), "run", str(csrc)])
            check(vres.returncode == 101 and "R0002" in vres.stderr and
                  vres.stdout == "", f"{name} vm trap: {vres!r}")
            for opt in (0, 1, 2):
                cexe = tmp / f"{name}_o{opt}"
                build_direct(csrc, cexe, opt)
                got = run([str(cexe)])
                check(got.returncode == 101 and "R0002" in got.stderr and
                      got.stdout == "", f"{name} O{opt} trap: {got!r}")
            check(loop_stats(csrc).get("loops_vectorized") == 1,
                  f"{name}: expected vectorized loop")
        # f64 NEG flips the sign bit with packed XOR on 16 lanes + 1 tail.
        src = tmp / "f64_unary_neg.lore"
        svals = ["1.0", "-2.0", "0.0", "3.0", "-4.0", "5.0", "-6.0", "7.0",
                 "-8.0", "9.0", "-10.0", "11.0", "-12.0", "13.0", "-14.0",
                 "15.0", "-16.0"]
        src.write_text(
            "fn main() -> i32 {\n"
            f"  f64[17] a = {f64_literal_list(svals)};\n"
            "  i32 i = 0;\n"
            "  while i < 17 {\n"
            "    a[i] = -a[i];\n"
            "    i = i + 1;\n"
            "  }\n"
            "  i32 k = 0;\n"
            "  while k < 17 {\n"
            "    print_i64(a[k] as i64); print_nl();\n"
            "    k = k + 1;\n"
            "  }\n"
            "  return 0;\n"
            "}\n")
        want = vm_output(src)
        for opt in (0, 1, 2):
            exe = tmp / f"f64_unary_neg_o{opt}"
            build_direct(src, exe, opt)
            check(run_ok(exe) == want,
                  f"f64 unary neg O{opt} output mismatch")
        asm = emit_asm(src, 1)
        check("pxor" in asm and
              ("unpcklpd" in asm or "vpbroadcastq" in asm) and
              "movdqu" in asm,
              "expected packed f64 neg sign-mask lowering")
        st = loop_stats(src)
        check(st.get("loops_vectorized") == 1 and
              st.get("vector_packed_elements") == 16 and
              st.get("vector_tail_elements") == 1,
              f"f64 unary neg receipt: {st}")

        # 9. Constant broadcast stores (additional SSE2 packed op) for i32
        # and f64 with odd tails, exact receipts and deterministic ELF.
        src = tmp / "const_fill.lore"
        src.write_text(
            "fn main() -> i32 {\n"
            "  i32[17] a = [0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0];\n"
            "  i32 i = 0;\n"
            "  while i < 17 { a[i] = 7; i = i + 1; }\n"
            "  f64[17] b = [1.0,1.0,1.0,1.0,1.0,1.0,1.0,1.0,1.0,1.0,"
            "1.0,1.0,1.0,1.0,1.0,1.0,1.0];\n"
            "  i32 j = 0;\n"
            "  while j < 17 { b[j] = 2.5; j = j + 1; }\n"
            "  i32 k = 0;\n"
            "  while k < 17 {\n"
            "    print_i32(a[k]); print_nl();\n"
            "    print_i32(b[k] as i32); print_nl();\n"
            "    k = k + 1;\n"
            "  }\n"
            "  return 0;\n"
            "}\n")
        want = vm_output(src)
        for opt in (0, 1, 2):
            exe = tmp / f"const_fill_o{opt}"
            build_direct(src, exe, opt)
            check(run_ok(exe) == want, f"const fill O{opt} output mismatch")
        asm = emit_asm(src, 1)
        bcast = re.findall(r"\b(?:unpcklpd|vpbroadcastq)\b", asm)
        check(len(bcast) >= 2 and asm.count("movdqu") >= 2,
              "expected packed constant splat lowering")
        st = loop_stats(src)
        check(st.get("loops_vectorized") == 2 and
              st.get("vector_packed_elements") == 32 and
              st.get("vector_tail_elements") == 2 and
              st.get("vector_loop_bytes", 0) > 0,
              f"const fill receipt mismatch: {st}")
        e1 = tmp / "const_fill.e1"
        e2 = tmp / "const_fill.e2"
        for out in (e1, e2):
            rr = run([str(harness), "emit-exe-stats", str(src), str(out), "1"])
            check(rr.returncode == 0, rr.stderr)
        check(e1.read_bytes() == e2.read_bytes(),
              "const fill ELF not deterministic")

        # 10. AVX2 runtime dispatch, deterministic receipts, explicit ISA
        # override (LANG_X64_VECTOR_ISA) and non-AVX2 SSE2 fallback.
        def env_run(cmd, extra):
            env = dict(os.environ)
            env.update(extra)
            return run(cmd, env=env)

        dispatch = tmp / "dispatch.lore"
        dispatch.write_text(
            "fn main() -> i32 {\n"
            "  i32[16] a = [" + ",".join(str(i + 1) for i in range(16)) + "];\n"
            "  i32[16] b = [" + ",".join(str(3 * (i + 1)) for i in range(16)) + "];\n"
            "  f64[16] x = [" + ",".join(f"{i + 1}.5" for i in range(16)) + "];\n"
            "  f64[16] y = [" + ",".join(f"{i + 2}.25" for i in range(16)) + "];\n"
            "  i32 i = 0;\n"
            "  while i < 16 { a[i] = a[i] + b[i]; i = i + 1; }\n"
            "  i32 j = 0;\n"
            "  while j < 16 { x[j] = x[j] * y[j]; j = j + 1; }\n"
            "  i32 k = 0;\n"
            "  while k < 16 { print_i32(a[k]); print_nl(); "
            "print_i32(x[k] as i32); print_nl(); k = k + 1; }\n"
            "  return 0;\n"
            "}\n")
        dispatch_want = vm_output(dispatch)

        def stats_env(csrc, tag, extra):
            env = dict(os.environ)
            env.update(extra)
            out = tmp / f"{csrc.stem}.{tag}.exe"
            r = run([str(harness), "emit-exe-stats", str(csrc), str(out), "1"],
                    env=env)
            if r.returncode == 0 and out.exists():
                out.chmod(0o755)
            return r, out

        def asm_env(csrc, extra):
            env = dict(os.environ)
            env.update(extra)
            return run([str(harness), "emit-asm", str(csrc), "1"], env=env)

        r_auto, out_auto = stats_env(dispatch, "auto", {"LANG_X64_VECTOR_ISA": "auto"})
        check(r_auto.returncode == 0, r_auto.stderr)
        st_auto = parse_kv(r_auto.stdout)
        host_avx2 = st_auto.get("vector_avx2_loops", 0) > 0
        check(st_auto.get("loops_vectorized") == 2,
              f"dispatch auto receipt: {st_auto}")
        check(run_ok(out_auto) == dispatch_want,
              "dispatch auto output mismatch")
        if host_avx2:
            check(st_auto.get("vector_avx2_loops") == 2 and
                  st_auto.get("vector_avx2_packed_elements") == 32 and
                  st_auto.get("vector_avx2_loop_bytes", 0) > 0,
                  f"dispatch avx2 receipt: {st_auto}")
            check(st_auto.get("vector_tail_elements") == 0,
                  f"dispatch avx2 tail receipt: {st_auto}")
        r_auto2, out_auto2 = stats_env(dispatch, "auto2", {"LANG_X64_VECTOR_ISA": "auto"})
        check(r_auto2.returncode == 0 and r_auto2.stdout == r_auto.stdout and
              out_auto2.read_bytes() == out_auto.read_bytes(),
              "auto vector stats/ELF not deterministic")
        asm_auto = asm_env(dispatch, {"LANG_X64_VECTOR_ISA": "auto"})
        check(asm_auto.returncode == 0, asm_auto.stderr)
        if host_avx2:
            check("vmovdqu" in asm_auto.stdout and
                  "vpbroadcastq" in asm_auto.stdout and
                  "vpaddq" in asm_auto.stdout and
                  "vmulpd" in asm_auto.stdout,
                  "expected VEX/AVX2 packed instructions")
        else:
            check("vmovdqu" not in asm_auto.stdout and
                  "vpbroadcastq" not in asm_auto.stdout,
                  "non-AVX2 host emitted VEX instructions")

        # Forced SSE2 fallback is deterministic, executes identically, and
        # records zero AVX2 receipts.
        r_sse, out_sse = stats_env(dispatch, "sse2",
                                   {"LANG_X64_VECTOR_ISA": "sse2"})
        check(r_sse.returncode == 0, r_sse.stderr)
        st_sse = parse_kv(r_sse.stdout)
        check(st_sse.get("loops_vectorized") == 2 and
              st_sse.get("vector_avx2_loops") == 0 and
              st_sse.get("vector_avx2_packed_elements") == 0 and
              st_sse.get("vector_avx2_loop_bytes") == 0 and
              st_sse.get("vector_packed_elements") == 32,
              f"forced SSE2 receipt: {st_sse}")
        check(run_ok(out_sse) == dispatch_want,
              "forced SSE2 output mismatch")
        asm_sse = asm_env(dispatch, {"LANG_X64_VECTOR_ISA": "sse2"})
        check(asm_sse.returncode == 0, asm_sse.stderr)
        for tok in ("vmovdqu", "vpbroadcastq", "vpaddq", "vaddpd", "vmulpd"):
            check(tok not in asm_sse.stdout,
                  f"forced SSE2 emitted {tok}")
        check("movdqu" in asm_sse.stdout and "mulpd" in asm_sse.stdout and
              "paddq" in asm_sse.stdout,
              "forced SSE2 did not emit baseline packed instructions")
        r_sse2, out_sse2 = stats_env(dispatch, "sse2_b",
                                     {"LANG_X64_VECTOR_ISA": "sse2"})
        check(r_sse2.returncode == 0 and r_sse2.stdout == r_sse.stdout and
              out_sse2.read_bytes() == out_sse.read_bytes(),
              "forced SSE2 stats/ELF not deterministic")

        # Explicit avx2 override succeeds only when the host supports it;
        # otherwise it fails closed with E0000 (never emits illegal code).
        r_avx, out_avx = stats_env(dispatch, "avx2",
                                   {"LANG_X64_VECTOR_ISA": "avx2"})
        if host_avx2:
            check(r_avx.returncode == 0, r_avx.stderr)
            st_avx = parse_kv(r_avx.stdout)
            check(st_avx.get("vector_avx2_loops") == 2,
                  f"forced AVX2 receipt: {st_avx}")
            check(run_ok(out_avx) == dispatch_want,
                  "forced AVX2 output mismatch")
            check(out_avx.read_bytes() == out_auto.read_bytes(),
                  "forced AVX2 ELF differs from auto AVX2")
        else:
            check(r_avx.returncode != 0 and "E0000" in r_avx.stderr,
                  f"unsupported forced AVX2 must fail loudly: {r_avx!r}")

        # Invalid ISA selector fails loudly.
        r_bad, _ = stats_env(dispatch, "bad",
                             {"LANG_X64_VECTOR_ISA": "bogus-isa"})
        check(r_bad.returncode != 0 and "E0000" in r_bad.stderr and
              "LANG_X64_VECTOR_ISA" in r_bad.stderr,
              f"invalid ISA selector must fail loudly: {r_bad!r}")

        # Min-size stats expose the same AVX2/fallback receipts.
        env_ms = dict(os.environ)
        env_ms["DIRECT_MINSIZE_STATS"] = "1"
        env_ms["LANG_X64_VECTOR_ISA"] = "sse2"
        ms_out = tmp / "dispatch.min"
        r_ms = run([str(harness), "emit-exe-min", str(dispatch),
                    str(ms_out), "1"], env=env_ms)
        check(r_ms.returncode == 0, r_ms.stderr)
        mst = parse_kv(r_ms.stdout)
        check(mst.get("loops_vectorized") == 2 and
              mst.get("vector_avx2_loops") == 0,
              f"min-size forced SSE2 receipt: {mst}")

        # 11. AVX2 packed comparisons (i32/i64/f64 EQ/NE/LT/LE/GT/GE) with
        # odd scalar tails, bool array results and VM parity.  SSE2 hosts
        # fall back to the exact scalar loop (no compare vectorization).
        def compare_case(name, ty, op, av, bv, expect_asm, want_trap=None,
                         body_expr=None):
            n = len(av)
            if ty == "f64":
                al = ", ".join(av)
                bl = ", ".join(bv)
            else:
                al = ", ".join(str(x) for x in av)
                bl = ", ".join(str(x) for x in bv)
            csrc = tmp / f"cmp_{name}.lore"
            csrc.write_text(
                "fn main() -> i32 {\n"
                f"  {ty}[{n}] a = [{al}];\n"
                f"  {ty}[{n}] b = [{bl}];\n"
                f"  bool[{n}] c = [" + ",".join(["false"] * n) + "];\n"
                "  i32 i = 0;\n"
                f"  while i < {n} {{\n"
                f"    c[i] = {body_expr if body_expr else f'a[i] {op} b[i]'};\n"
                "    i = i + 1;\n"
                "  }\n"
                "  i32 k = 0;\n"
                f"  while k < {n} {{\n"
                "    if c[k] { print_i32(1); } else { print_i32(0); }\n"
                "    print_nl();\n"
                "    k = k + 1;\n"
                "  }\n"
                "  return 0;\n"
                "}\n")
            vm = run([str(LANG), "run", str(csrc)])
            if want_trap is not None:
                check(vm.returncode == want_trap and "R0002" in vm.stderr,
                      f"{name}: VM trap mismatch: {vm!r}")
            else:
                check(vm.returncode == 0, f"{name}: VM failed: {vm!r}")
            for opt in (0, 1):
                exe = tmp / f"cmp_{name}_o{opt}"
                build_direct(csrc, exe, opt)
                got = run([str(exe)])
                check((got.returncode, got.stdout, tuple(
                    re.findall(r"R\d{4}", got.stderr))) ==
                      (vm.returncode, vm.stdout, tuple(
                          re.findall(r"R\d{4}", vm.stderr))),
                      f"{name} O{opt} mismatch: {got!r} vs {vm!r}")
            r_a, out_a = stats_env(csrc, "auto", {"LANG_X64_VECTOR_ISA": "auto"})
            check(r_a.returncode == 0, r_a.stderr)
            st_a = parse_kv(r_a.stdout)
            if want_trap is None:
                check(run_ok(out_a) == vm.stdout,
                      f"{name}: auto executable mismatch")
            else:
                got_a = run([str(out_a)])
                check(got_a.returncode == want_trap and
                      "R0002" in got_a.stderr,
                      f"{name}: auto trap mismatch: {got_a!r}")
            r_s, out_s = stats_env(csrc, "sse2",
                                   {"LANG_X64_VECTOR_ISA": "sse2"})
            check(r_s.returncode == 0, r_s.stderr)
            st_s = parse_kv(r_s.stdout)
            check(st_s.get("loops_vectorized") == 0 and
                  st_s.get("vector_avx2_loops") == 0,
                  f"{name}: SSE2 compare must stay scalar: {st_s}")
            if want_trap is None:
                check(run_ok(out_s) == vm.stdout,
                      f"{name}: SSE2 compare output mismatch")
            else:
                got_s = run([str(out_s)])
                check(got_s.returncode == want_trap and
                      "R0002" in got_s.stderr,
                      f"{name}: SSE2 trap mismatch: {got_s!r}")
            if host_avx2:
                check(st_a.get("loops_vectorized") == 1 and
                      st_a.get("vector_avx2_loops") == 1 and
                      st_a.get("vector_packed_elements") == n - n % 4 and
                      st_a.get("vector_tail_elements") == n % 4,
                      f"{name}: AVX2 compare receipt: {st_a}")
                aa = asm_env(csrc, {"LANG_X64_VECTOR_ISA": "auto"})
                check(aa.returncode == 0, aa.stderr)
                check(expect_asm in aa.stdout,
                      f"{name}: expected {expect_asm} lowering")
                as_s = asm_env(csrc, {"LANG_X64_VECTOR_ISA": "sse2"})
                check(as_s.returncode == 0, as_s.stderr)
                check(expect_asm not in as_s.stdout,
                      f"{name}: SSE2 must not emit {expect_asm}")
            else:
                check(st_a.get("loops_vectorized") == 0 and
                      st_a.get("vector_avx2_loops") == 0,
                      f"{name}: non-AVX2 host must fall back scalar: {st_a}")

        i32a = [1, 5, 3, 9, 2, 7, 4, 8, 0, 6, 10, -1, 12, 15, 14, 13, 11]
        i32b = [2, 4, 3, 10, 2, 6, 8, 7, 1, 5, 10, -2, 13, 14, 15, 12, 11]
        i64a = [1, 5, 3, 9000000000, 2, 7, 4, 8, 0, 6, 10, -1, 12, 15,
                14, 13, -11]
        i64b = [2, 4, 3, 10000000000, 2, 6, 8, 7, 1, 5, 10, -2, 13, 14,
                15, 12, -12]
        f64a = ["1.0", "-5.5", "3.0", "9.25", "2.0", "7.0", "4.0", "-8.0",
                "0.0", "6.0", "10.0", "-1.5", "12.0", "15.0", "14.0",
                "13.0", "11.0"]
        f64b = ["2.0", "-4.5", "3.0", "10.5", "2.0", "6.0", "8.0", "-7.0",
                "1.0", "5.0", "10.0", "-2.5", "13.0", "14.0", "15.0",
                "12.0", "11.0"]
        for op, tag in (("<", "lt"), ("<=", "le"), (">", "gt"),
                        (">=", "ge"), ("==", "eq"), ("!=", "ne")):
            compare_case(f"i32_{tag}", "i32", op, i32a, i32b,
                         "vpcmpgtq" if tag in ("lt", "le", "gt", "ge")
                         else "vpcmpeqq")
            compare_case(f"i64_{tag}", "i64", op, i64a, i64b,
                         "vpcmpgtq" if tag in ("lt", "le", "gt", "ge")
                         else "vpcmpeqq")
            compare_case(f"f64_{tag}", "f64", op, f64a, f64b, "vcmppd")
        # Tail sizes 2 and 3 for AVX2 4-lane loops.
        for n, tag in ((18, "n18"), (19, "n19")):
            av = i32a[:16] + [5 + i for i in range(n - 16)]
            bv = i32b[:16] + [6 + i for i in range(n - 16)]
            compare_case(f"i32_lt_{tag}", "i32", "<", av, bv, "vpcmpgtq")
            if host_avx2:
                st_tail = parse_kv(stats_env(
                    tmp / f"cmp_i32_lt_{tag}.lore", "auto", {"LANG_X64_VECTOR_ISA": "auto"})[0].stdout)
                check(st_tail.get("vector_tail_elements") == n % 4,
                      f"{tag}: tail receipt mismatch: {st_tail}")
        # Trapping arithmetic inside a comparison operand still traps R0002
        # in packed lanes and scalar tails.
        for pos in (3, 16):
            ta = [1] * 17
            taut = [2] * 17
            ta[pos] = (1 << 31) - 1
            taut[pos] = 1
            compare_case(f"i32_compare_trap_{pos}", "i32", ">", ta, taut,
                         "vpcmpgtq", want_trap=101,
                         body_expr="(a[i] + b[i]) > 0")

        # 12. AVX2 f64 comparison NaN semantics (ordered EQ/LT/LE/GT/GE,
        # unordered NE) match scalar ucomisd and the VM on both ISA paths.
        nan_src = tmp / "cmp_f64_nan.lore"
        nan_ops = (("lt", "<"), ("eq", "=="), ("ne", "!="), ("ge", ">="))
        nan_code = [
            "fn main() -> i32 {",
            "  f64 z = 0.0;",
            "  f64[16] n = [" + ",".join(["z / z"] * 16) + "];",
            "  f64[16] a = [" + ",".join(["0.0"] * 16) + "];",
        ]
        for nm, _op in nan_ops:
            nan_code.append("  bool[16] " + nm + " = [" +
                            ",".join(["false"] * 16) + "];")
        for idx, (nm, op) in enumerate(nan_ops):
            nan_code += [
                f"  i32 i{idx} = 0;",
                f"  while i{idx} < 16 {{",
                f"    {nm}[i{idx}] = n[i{idx}] {op} a[i{idx}];",
                f"    i{idx} = i{idx} + 1;",
                "  }",
            ]
        nan_code += [
            "  i32 k = 0;",
            "  while k < 16 {",
        ]
        for nm, _op in nan_ops:
            nan_code.append(
                f"    if {nm}[k] {{ print_i32(1); }} else {{ print_i32(0); }}")
        nan_code += [
            "    print_nl();",
            "    k = k + 1;",
            "  }",
            "  return 0;",
            "}",
        ]
        nan_src.write_text("\n".join(nan_code) + "\n")
        nan_vm = vm_output(nan_src).splitlines()
        check(all(line == "0010" for line in nan_vm) and len(nan_vm) == 16,
              f"f64 NaN VM compare semantics: {nan_vm}")
        for tag, extra in (("auto", {"LANG_X64_VECTOR_ISA": "auto"}),
                           ("sse2", {"LANG_X64_VECTOR_ISA": "sse2"})):
            rr, oo = stats_env(nan_src, tag, extra)
            check(rr.returncode == 0, rr.stderr)
            check(run_ok(oo) == "\n".join(nan_vm) + "\n",
                  f"f64 NaN {tag} compare mismatch")
            stn = parse_kv(rr.stdout)
            if host_avx2 and tag == "auto":
                check(stn.get("vector_avx2_loops") == 4 and
                      stn.get("loops_vectorized") == 4,
                      f"f64 NaN AVX2 compare receipt: {stn}")
                an = asm_env(nan_src, extra)
                check(an.returncode == 0 and an.stdout.count("vcmppd") >= 4,
                      "expected packed f64 NaN vcmppd lowering")
            else:
                check(stn.get("vector_avx2_loops") == 0,
                      f"f64 NaN {tag} unexpected AVX2 receipt: {stn}")

        # 13. Packed AVX2 integer min/max reductions, scalar tails, exact
        # receipts, forced-SSE2 scalar fallback and non-associative f64
        # reductions staying scalar.
        red_types = {
            "i32": ("print_i32", 17, "-7", "9",
                    [3, 1, 4, -1, 5, 9, 2, 6, 5, 3, 5, 8, 9, 7, 9, 3, -7],
                    "100", "-100"),
            "u32": ("print_u32", 17, "1", "4294967200",
                    [3, 1, 4294967200, 1, 5, 9, 2, 6, 5, 3, 5, 8, 9, 7, 9,
                     3, 4000000000],
                    "100u32", "0u32"),
            "i64": ("print_i64", 17, "-7", "4000000000000000000",
                    [3, 1, 4000000000000000000, -1, 5, 9, 2, 6, 5, 3, 5,
                     9, 2, 6, 5, 3, -7],
                    "100", "-100"),
            "u64": ("print_u64", 17, "1", "18446744073709551600",
                    [3, 1, 18446744073709551600, 1, 5, 9, 2, 6, 5, 3, 5,
                     8, 9, 7, 9, 3, 4000000000000000000],
                    "100u64", "0u64"),
        }
        for ty, (pfn, n, minv, maxv, vals, min_init, max_init) in red_types.items():
            lit = ", ".join(str(v) + ty for v in vals)
            rsrc = tmp / f"reduce_{ty}.lore"
            rsrc.write_text(
                "fn main() -> i32 {\n"
                f"  {ty}[{n}] a = [{lit}];\n"
                f"  {ty} mn = {min_init};\n"
                "  i32 i = 0;\n"
                f"  while i < {n} {{\n"
                "    if a[i] < mn { mn = a[i]; }\n"
                "    i = i + 1;\n"
                "  }\n"
                f"  {ty} mx = {max_init};\n"
                "  i32 j = 0;\n"
                f"  while j < {n} {{\n"
                "    if a[j] > mx { mx = a[j]; }\n"
                "    j = j + 1;\n"
                "  }\n"
                f"  {pfn}(mn); print_nl();\n"
                f"  {pfn}(mx); print_nl();\n"
                "  return 0;\n"
                "}\n")
            want = f"{minv}\n{maxv}\n"
            check(vm_output(rsrc) == want, f"reduction {ty}: VM output")
            for opt in (0, 1, 2):
                rexe = tmp / f"reduce_{ty}_o{opt}"
                build_direct(rsrc, rexe, opt)
                check(run_ok(rexe) == want,
                      f"reduction {ty} O{opt} output mismatch")
            r_auto, o_auto = stats_env(rsrc, "auto",
                                       {"LANG_X64_VECTOR_ISA": "auto"})
            check(r_auto.returncode == 0, r_auto.stderr)
            st_red = parse_kv(r_auto.stdout)
            r_sse, o_sse = stats_env(rsrc, "sse2",
                                     {"LANG_X64_VECTOR_ISA": "sse2"})
            check(r_sse.returncode == 0, r_sse.stderr)
            check(run_ok(o_auto) == want and run_ok(o_sse) == want,
                  f"reduction {ty}: auto/sse2 output mismatch")
            st_red_sse = parse_kv(r_sse.stdout)
            check(st_red_sse.get("loops_vectorized") == 0 and
                  st_red_sse.get("vector_avx2_loops") == 0 and
                  st_red_sse.get("vector_reduction_loops") == 0 and
                  st_red_sse.get("vector_reduction_elements") == 0,
                  f"reduction {ty}: SSE2 must stay scalar: {st_red_sse}")
            if host_avx2:
                check(st_red.get("loops_vectorized") == 2 and
                      st_red.get("vector_avx2_loops") == 2 and
                      st_red.get("vector_packed_elements") == 32 and
                      st_red.get("vector_tail_elements") == 2 and
                      st_red.get("vector_reduction_loops") == 2 and
                      st_red.get("vector_reduction_elements") == 34,
                      f"reduction {ty}: AVX2 receipt: {st_red}")
                ra = asm_env(rsrc, {"LANG_X64_VECTOR_ISA": "auto"})
                check(ra.returncode == 0, ra.stderr)
                for tok in ("vpcmpgtq", "vpandn", "vextracti128",
                            "vpextrq"):
                    check(tok in ra.stdout,
                          f"reduction {ty}: expected {tok} lowering")
                ras = asm_env(rsrc, {"LANG_X64_VECTOR_ISA": "sse2"})
                check(ras.returncode == 0, ras.stderr)
                check("vpcmpgtq" not in ras.stdout and
                      "vextracti128" not in ras.stdout,
                      f"reduction {ty}: SSE2 emitted AVX2 instructions")
            else:
                check(st_red.get("loops_vectorized") == 0 and
                      st_red.get("vector_reduction_loops") == 0,
                      f"reduction {ty}: non-AVX2 host must fall back: {st_red}")

        # Condition orientation (m > a[i] / m < a[i]) and <= / >= forms.
        orient = tmp / "reduce_orient.lore"
        orient.write_text(
            "fn main() -> i32 {\n"
            "  i32[17] a = [3,1,4,1,5,9,2,6,5,3,5,8,9,7,9,3,-7];\n"
            "  i32 mn = 100;\n  i32 i = 0;\n"
            "  while i < 17 { if mn > a[i] { mn = a[i]; } i = i + 1; }\n"
            "  i32 mx = -100;\n  i32 j = 0;\n"
            "  while j < 17 { if mx < a[j] { mx = a[j]; } j = j + 1; }\n"
            "  i32 mn2 = 100;\n  i32 k = 0;\n"
            "  while k < 17 { if a[k] <= mn2 { mn2 = a[k]; } k = k + 1; }\n"
            "  i32 mx2 = -100;\n  i32 q = 0;\n"
            "  while q < 17 { if mx2 <= a[q] { mx2 = a[q]; } q = q + 1; }\n"
            "  print_i32(mn); print_nl(); print_i32(mx); print_nl();\n"
            "  print_i32(mn2); print_nl(); print_i32(mx2); print_nl();\n"
            "  return 0;\n}\n")
        owant = vm_output(orient)
        check(owant == "-7\n9\n-7\n9\n", f"orient VM: {owant!r}")
        for opt in (0, 1, 2):
            oexe = tmp / f"reduce_orient_o{opt}"
            build_direct(orient, oexe, opt)
            check(run_ok(oexe) == owant,
                  f"orient O{opt} output mismatch")
        if host_avx2:
            ost = parse_kv(stats_env(orient, "auto",
                                     {"LANG_X64_VECTOR_ISA": "auto"})[0].stdout)
            check(ost.get("vector_reduction_loops") == 4 and
                  ost.get("vector_reduction_elements") == 68,
                  f"orient reduction receipt: {ost}")

        # Tail sizes 2/3 vectorize on AVX2; below four stays scalar.
        for n, tail in ((18, 2), (19, 3)):
            ts = tmp / f"reduce_tail{n}.lore"
            vals = [str(v) for v in range(n)]
            ts.write_text(
                "fn main() -> i32 {\n"
                f"  i32[{n}] a = [{', '.join(vals)}];\n"
                "  i32 mn = 999;\n  i32 i = 0;\n"
                f"  while i < {n} {{ if a[i] < mn {{ mn = a[i]; }} i = i + 1; }}\n"
                "  print_i32(mn); print_nl();\n  return 0;\n}\n")
            tst = parse_kv(stats_env(ts, "auto",
                                     {"LANG_X64_VECTOR_ISA": "auto"})[0].stdout)
            if host_avx2:
                check(tst.get("vector_reduction_loops") == 1 and
                      tst.get("vector_tail_elements") == tail,
                      f"reduce tail{n} receipt: {tst}")
        small = tmp / "reduce_small.lore"
        small.write_text(
            "fn main() -> i32 {\n"
            "  i32[3] a = [7,2,9];\n  i32 mn = 100;\n  i32 i = 0;\n"
            "  while i < 3 { if a[i] < mn { mn = a[i]; } i = i + 1; }\n"
            "  print_i32(mn); print_nl();\n  return 0;\n}\n")
        check(vm_output(small) == "2\n", "small reduction VM output")
        sst = parse_kv(stats_env(small, "auto",
                                 {"LANG_X64_VECTOR_ISA": "auto"})[0].stdout)
        check(sst.get("loops_vectorized") == 0 and
              sst.get("vector_reduction_loops") == 0,
              f"count<4 reduction must stay scalar: {sst}")

        # ARRAY_MIN/MAX: runtime determinism and min-size receipts.
        if host_avx2:
            msred = tmp / "reduce_min_size.lore"
            msred.write_text((tmp / "reduce_i32.lore").read_text())
            env_mr = dict(os.environ)
            env_mr["DIRECT_MINSIZE_STATS"] = "1"
            env_mr["LANG_X64_VECTOR_ISA"] = "auto"
            mo1 = tmp / "reduce.min1"
            mo2 = tmp / "reduce.min2"
            mr1 = run([str(harness), "emit-exe-min", str(msred), str(mo1),
                       "1"], env=env_mr)
            mr2 = run([str(harness), "emit-exe-min", str(msred), str(mo2),
                       "1"], env=env_mr)
            check(mr1.returncode == 0 and mr1.stdout == mr2.stdout and
                  mo1.read_bytes() == mo2.read_bytes(),
                  "min-size reduction stats/ELF not deterministic")
            mst_r = parse_kv(mr1.stdout)
            check(mst_r.get("vector_reduction_loops") == 2 and
                  mst_r.get("vector_reduction_elements") == 34,
                  f"min-size reduction receipt: {mst_r}")

        print("vectorization execution/trap/differential/determinism/size "
              "receipts: OK")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
