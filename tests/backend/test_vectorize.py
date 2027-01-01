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
        check("divpd" in asm and "unpcklpd" in asm and "movdqu" in asm,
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
            check(st.get("loops_vectorized") == 1 and
                  st.get("vector_packed_elements") == n - n % 2 and
                  st.get("vector_tail_elements") == n % 2,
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
                       ["pmuludq", "%xmm8", "%xmm9"])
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

        print("vectorization execution/trap/differential/determinism/size "
              "receipts: OK")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
