#!/usr/bin/env python3
"""Tests for the deterministic IR-level `--min-size` pass (src/ir/min_size.*).

Part 1 compiles and runs the strict C unit harness `tests/unit/test_min_size.c`
with warnings-as-errors.  Part 2 builds a small end-to-end driver around the
frontend + direct x86-64 backend and proves that enabling the IR min-size pass:

  - reports reduced function/global/instruction counts via its public stats;
  - folds identical functions (including structurally identical recursive
    clones) and removes dead globals;
  - preserves program output and exit status byte-for-byte on execution;
  - reduces emitted assembly and executable size;
  - is deterministic across repeated runs.

Run from the repository root:

    python3 tests/backend/test_min_size.py
"""
from __future__ import annotations

import os
import platform
import re
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SRC = ROOT / "src"
UNIT_TEST = ROOT / "tests" / "unit" / "test_min_size.c"
HARNESS = ROOT / "tests" / "backend" / "min_size_harness.c"

FRONTEND_SRCS = sorted((SRC / "frontend").glob("*.c"))
IR_SRCS = sorted((SRC / "ir").glob("*.c"))
DIRECT_X64 = SRC / "backend" / "direct_x64.c"
VECTOR_LOOP = SRC / "backend" / "vector_loop.c"

CFLAGS = [
    "-std=c11",
    f"-I{SRC}",
    "-D_POSIX_C_SOURCE=200809L",
    "-D_DEFAULT_SOURCE=1",
    "-Wall", "-Wextra", "-Wpedantic", "-Wshadow", "-Wconversion",
    "-Wcast-qual", "-Wstrict-prototypes", "-Wmissing-prototypes",
    "-Wvla", "-Wformat=2", "-fno-common",
    "-Werror=implicit-function-declaration", "-Werror",
]

PROGRAM = r"""
global live: i32 = 10;
global dead: i32 = 7;

fn add_a(x: i32) -> i32 { return x * 2 + live; }
fn add_b(x: i32) -> i32 { return x * 2 + live; }
fn add_c(y: i32) -> i32 { return y * 2 + live; }

fn rec_a(n: i32) -> i32 {
  if n <= 0 { return 0; }
  return 1 + rec_a(n - 1);
}

fn rec_b(n: i32) -> i32 {
  if n <= 0 { return 0; }
  return 1 + rec_b(n - 1);
}

fn main() -> i32 {
  dead = 1 + 2;
  4 + 5;
  print_i32(add_a(1));
  print_nl();
  print_i32(add_b(2));
  print_nl();
  print_i32(add_c(3));
  print_nl();
  print_i32(rec_a(4));
  print_nl();
  print_i32(rec_b(5));
  print_nl();
  return 0;
}
"""

EXPECTED_OUTPUT = "12\n14\n16\n4\n5\n"


def check(cond, msg):
    if not cond:
        raise AssertionError(msg)


def compile_binary(cc: str, sources, output: Path, label: str):
    cmd = [cc, *CFLAGS, *[str(s) for s in sources], "-o", str(output)]
    print(f"compile {label}:", " ".join(cmd))
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        print(res.stdout)
        print(res.stderr)
        raise AssertionError(f"{label} compilation failed (warnings are errors)")
    if res.stderr.strip():
        raise AssertionError(f"{label} compiler emitted warnings:\n{res.stderr}")
    return output


def run_cmd(cmd, **kwargs):
    return subprocess.run([str(c) for c in cmd], capture_output=True,
                          text=True, **kwargs)


def parse_stats(text: str):
    stats = {}
    for key, value in re.findall(r"([a-z_]+)=(\d+)", text):
        stats[key] = int(value)
    return stats


def main() -> int:
    cc = os.environ.get("CC", "cc")
    with tempfile.TemporaryDirectory(prefix="lang-min-size-test-") as td:
        tmp = Path(td)

        # 1. Strict unit tests.
        unit_bin = compile_binary(
            cc,
            [SRC / "ir" / "min_size.c", SRC / "ir" / "ir.c",
             SRC / "ir" / "verify.c", *FRONTEND_SRCS, UNIT_TEST],
            tmp / "test_min_size",
            "unit tests",
        )
        unit = run_cmd([unit_bin])
        sys.stdout.write(unit.stdout)
        sys.stderr.write(unit.stderr)
        check(unit.returncode == 0,
              f"unit tests failed with rc {unit.returncode}")
        check("checks passed" in unit.stdout,
              f"unexpected unit test output: {unit.stdout!r}")

        # 2. End-to-end driver with direct x86-64 backend.
        harness = compile_binary(
            cc,
            [*IR_SRCS, *FRONTEND_SRCS, DIRECT_X64, VECTOR_LOOP,
             SRC / "backend" / "size_pass.c", HARNESS],
            tmp / "min_size_harness",
            "end-to-end harness",
        )

        src = tmp / "program.lore"
        src.write_text(PROGRAM, encoding="utf-8")

        # Stats before/after and expected reductions.
        st_res = run_cmd([harness, "stats", src, 1, 0])
        check(st_res.returncode == 0, f"stats failed: {st_res.stderr}")
        st = parse_stats(st_res.stdout)
        check(st, f"no stats parsed from {st_res.stdout!r}")
        check(st["functions_folded"] >= 3,
              f"expected >=3 folded functions, got {st}")
        check(st["functions_dead"] == 0,
              f"source lowering already removed unreachable functions: {st}")
        check(st["functions_after"] == st["functions_before"] - st["functions_folded"],
              f"function stats inconsistent: {st}")
        check(st["functions_after"] < st["functions_before"],
              f"function count not reduced: {st}")
        check(st["globals_removed"] == 1 and st["globals_after"] == 1,
              f"expected one dead global removed: {st}")
        check(st["dead_global_stores"] == 2,
              f"expected init+main stores to dead global rewritten: {st}")
        check(st["instrs_removed"] > 0,
              f"expected instruction count reduction: {st}")
        check(st.get("types_before") == 8 and st.get("types_after") == 8
              and st.get("types_removed") == 0,
              f"primitive type table should be preserved: {st}")
        check(st.get("locals_removed") ==
              st.get("locals_before") - st.get("locals_after"),
              f"locals stats inconsistent: {st}")
        check(st.get("locals_removed") ==
              st["functions_folded"] + st["functions_dead"],
              f"folded function parameters should account for locals: {st}")
        st_res2 = run_cmd([harness, "stats", src, 1, 0])
        check(st_res2.returncode == 0 and st_res2.stdout == st_res.stdout,
              "min-size stats not deterministic")

        # Emit original and min-size executables, compare execution.
        orig_exe = tmp / "orig.elf"
        opt_exe = tmp / "opt.elf"
        r = run_cmd([harness, "emit-exe", src, orig_exe, 0, 0])
        check(r.returncode == 0, f"original emit failed: {r.stderr}")
        r = run_cmd([harness, "emit-exe", src, opt_exe, 1, 0])
        check(r.returncode == 0, f"min-size emit failed: {r.stderr}")

        orig_bytes = orig_exe.read_bytes()
        opt_bytes = opt_exe.read_bytes()
        check(len(opt_bytes) < len(orig_bytes),
              f"optimized ELF not smaller: {len(opt_bytes)} vs "
              f"{len(orig_bytes)}")

        if platform.system() == "Linux" and platform.machine() in (
            "x86_64", "AMD64"
        ):
            os.chmod(orig_exe, 0o755)
            os.chmod(opt_exe, 0o755)
            po = run_cmd([orig_exe])
            pn = run_cmd([opt_exe])
            check(po.returncode == 0,
                  f"original run failed: rc={po.returncode} stderr={po.stderr!r}")
            check(pn.returncode == po.returncode,
                  f"exit mismatch: original={po.returncode} min={pn.returncode}")
            check(po.stdout == EXPECTED_OUTPUT,
                  f"unexpected original output: {po.stdout!r}")
            check(pn.stdout == po.stdout,
                  f"output mismatch: original={po.stdout!r} min={pn.stdout!r}")
        else:
            print(f"skipping ELF execution on {platform.system()}/"
                  f"{platform.machine()}")

        # Determinism across repeated runs.
        opt_exe2 = tmp / "opt2.elf"
        r = run_cmd([harness, "emit-exe", src, opt_exe2, 1, 0])
        check(r.returncode == 0, f"second min-size emit failed: {r.stderr}")
        check(opt_exe2.read_bytes() == opt_bytes,
              "min-size ELF output not deterministic")

        # Assembly is deterministic, smaller, and drops folded symbols.
        asm_orig = run_cmd([harness, "emit-asm", src, 0, 0])
        asm_opt1 = run_cmd([harness, "emit-asm", src, 1, 0])
        asm_opt2 = run_cmd([harness, "emit-asm", src, 1, 0])
        check(asm_orig.returncode == 0 and asm_opt1.returncode == 0 and
              asm_opt2.returncode == 0, "asm emission failed")
        check(asm_opt1.stdout == asm_opt2.stdout,
              "min-size assembly not deterministic")
        check(len(asm_opt1.stdout) < len(asm_orig.stdout),
              "min-size assembly not smaller")
        check("add_b" not in asm_opt1.stdout and
              "add_c" not in asm_opt1.stdout,
              "folded function symbols still present in assembly")
        check("main" in asm_opt1.stdout and "add_a" in asm_opt1.stdout,
              "expected representative/main symbols missing from assembly")

        # Freestanding `--min-size` hello: the compact size_pass layout
        # packs code/rodata into the R+X segment, immutable string
        # descriptors stay read-only, and the ELF needs no R+W page.
        # Assert the 4 KiB binary-size budget with a traceable stats/ELF
        # receipt (D5: 4112 -> 248 bytes, -3864 bytes).
        hello_src = tmp / "hello.lore"
        hello_src.write_text(
            'fn main() -> i32 {\n'
            '  print_str("hello\\n");\n'
            '  return 0;\n'
            '}\n',
            encoding="utf-8",
        )
        hello_min = tmp / "hello_min.elf"
        hr = run_cmd([harness, "emit-exe-min", hello_src, hello_min, 1, 0])
        check(hr.returncode == 0, f"hello min-size emit failed: {hr.stderr}")
        hbytes = hello_min.read_bytes()
        check(len(hbytes) <= 4096,
              f"freestanding hello {len(hbytes)} B exceeds 4096 B budget")
        hst = parse_stats(hr.stdout)
        check(hst.get("output_data_bytes") == 0,
              f"hello min-size still has writable data bytes: {hst}")
        check(hst.get("output_rodata_bytes", 0) >= 16,
              f"hello string descriptor not in rodata: {hst}")
        check(0 < hst.get("output_image_bytes", 0) < len(hbytes),
              f"hello size report inconsistent with ELF size: {hst}")
        # One R+X PT_LOAD, no writable load: W^X preserved without an R+W page.
        phoff = int.from_bytes(hbytes[32:40], "little")
        phentsize = int.from_bytes(hbytes[54:56], "little")
        phnum = int.from_bytes(hbytes[56:58], "little")
        check(phnum == 1, f"hello expected one PT_LOAD, got {phnum}")
        p_type = int.from_bytes(hbytes[phoff:phoff + 4], "little")
        p_flags = int.from_bytes(hbytes[phoff + 4:phoff + 8], "little")
        check(p_type == 1 and p_flags == 5,
              f"hello segment type/flags wrong: {p_type}/{p_flags}")
        check(phentsize == 56, f"unexpected phentsize {phentsize}")
        hello_min2 = tmp / "hello_min2.elf"
        hr2 = run_cmd([harness, "emit-exe-min", hello_src, hello_min2, 1, 0])
        check(hr2.returncode == 0 and hr2.stdout == hr.stdout,
              "hello min-size stats not deterministic")
        check(hello_min2.read_bytes() == hbytes,
              "hello min-size ELF not deterministic")
        if platform.system() == "Linux" and platform.machine() in (
            "x86_64", "AMD64"
        ):
            os.chmod(hello_min, 0o755)
            hp = run_cmd([hello_min])
            check(hp.returncode == 0 and hp.stdout == "hello\n",
                  f"hello min-size run wrong: rc={hp.returncode} "
                  f"out={hp.stdout!r}")

        # Hot-cold layout: early-return and if/else cold arms are moved out
        # of the hot fallthrough path, with deterministic stats and exact
        # execution parity.
        cold_src = tmp / "cold.lore"
        cold_src.write_text(
            "fn order(x: i32, y: i32) -> i32 {\n"
            "  if x < 0 { return 0; }\n"
            "  if x == 5 { return 10; }\n"
            "  if !(x == 7) { return x + y; }\n"
            "  return 42;\n"
            "}\n"
            "fn pick(a: i32, b: i32) -> i32 {\n"
            "  if a == 0 { return b + 1; } else { return b * 3; }\n"
            "}\n"
            "fn main() -> i32 {\n"
            "  print_i32(order(-1, 2)); print_nl();\n"
            "  print_i32(order(5, 2)); print_nl();\n"
            "  print_i32(order(8, 2)); print_nl();\n"
            "  print_i32(order(7, 2)); print_nl();\n"
            "  print_i32(pick(0, 4)); print_nl();\n"
            "  print_i32(pick(1, 4)); print_nl();\n"
            "  return 0;\n"
            "}\n",
            encoding="utf-8",
        )
        cold_want = "0\n10\n10\n42\n5\n12\n"
        cr = run_cmd([harness, "stats", cold_src, 1, 0])
        check(cr.returncode == 0, f"cold stats failed: {cr.stderr}")
        cst = parse_stats(cr.stdout)
        check(cst.get("cold_blocks_moved", 0) >= 1,
              f"expected cold blocks moved: {cst}")
        check(cst.get("cold_branch_inversions", 0) >= 1,
              f"expected cold branch inversions: {cst}")
        check(cst.get("branches_inverted", 0) >= 1,
              f"expected NOT;JZ inversion: {cst}")
        cr2 = run_cmd([harness, "stats", cold_src, 1, 0])
        check(cr.returncode == 0 and cr2.stdout == cr.stdout,
              "cold-layout stats not deterministic")
        cold_orig = tmp / "cold_orig.elf"
        cold_min = tmp / "cold_min.elf"
        r = run_cmd([harness, "emit-exe", cold_src, cold_orig, 0, 0])
        check(r.returncode == 0, f"cold orig emit failed: {r.stderr}")
        r = run_cmd([harness, "emit-exe", cold_src, cold_min, 1, 0])
        check(r.returncode == 0, f"cold min emit failed: {r.stderr}")
        if platform.system() == "Linux" and platform.machine() in (
            "x86_64", "AMD64"
        ):
            os.chmod(cold_orig, 0o755)
            os.chmod(cold_min, 0o755)
            co = run_cmd([cold_orig])
            cm = run_cmd([cold_min])
            check(co.returncode == 0 and co.stdout == cold_want,
                  f"cold orig output: {co.returncode} {co.stdout!r}")
            check(cm.returncode == co.returncode and cm.stdout == co.stdout,
                  f"cold min parity mismatch: {cm!r} vs {co!r}")

        # Local -Oz IR peepholes (compound-assign tail, identity local
        # round-trip, double NOT, constant branch) shrink code with a
        # deterministic byte-estimate receipt and exact execution parity.
        peep_src = tmp / "peep.lore"
        peep_src.write_text(
            "fn main() -> i32 {\n"
            "  i32 x = 5;\n"
            "  x = x;\n"
            "  bool b = true;\n"
            "  b = !b;\n"
            "  bool c = !(!b);\n"
            "  if b { print_i32(x); print_nl(); }\n"
            "  if false { print_i32(99); }\n"
            "  return 0;\n"
            "}\n",
            encoding="utf-8",
        )
        pr = run_cmd([harness, "stats", peep_src, 1, 0])
        check(pr.returncode == 0, f"peephole stats failed: {pr.stderr}")
        pst = parse_stats(pr.stdout)
        check(pst.get("peepholes_applied", 0) >= 4,
              f"expected local peepholes applied: {pst}")
        check(pst.get("peephole_estimated_bytes_saved", 0) >= 10,
              f"expected deterministic byte receipt: {pst}")
        pr2 = run_cmd([harness, "stats", peep_src, 1, 0])
        check(pr2.returncode == 0 and pr2.stdout == pr.stdout,
              "peephole stats not deterministic")
        peep_plain = tmp / "peep_plain.elf"
        peep_min = tmp / "peep_min.elf"
        r = run_cmd([harness, "emit-exe", peep_src, peep_plain, 0, 0])
        check(r.returncode == 0, f"peephole plain emit failed: {r.stderr}")
        r = run_cmd([harness, "emit-exe", peep_src, peep_min, 1, 0])
        check(r.returncode == 0, f"peephole min emit failed: {r.stderr}")
        check(len(peep_min.read_bytes()) <= len(peep_plain.read_bytes()),
              "peephole min executable grew")
        if platform.system() == "Linux" and platform.machine() in (
            "x86_64", "AMD64"
        ):
            for p in (peep_plain, peep_min):
                os.chmod(p, 0o755)
            pp = run_cmd([peep_plain])
            pm = run_cmd([peep_min])
            check(pp.returncode == 0 and pp.stdout == "",
                  f"peephole plain output wrong: {pp.returncode} {pp.stdout!r}")
            check(pm.returncode == pp.returncode and pm.stdout == pp.stdout,
                  f"peephole min parity mismatch: {pm!r} vs {pp!r}")

        # No-op safety on a normal program with nothing to fold.
        fib_src = ROOT / "tests" / "vm" / "fib.lore"
        if fib_src.exists():
            fib_orig = tmp / "fib_orig.elf"
            fib_opt = tmp / "fib_opt.elf"
            r1 = run_cmd([harness, "emit-exe", fib_src, fib_orig, 0, 0])
            r2 = run_cmd([harness, "emit-exe", fib_src, fib_opt, 1, 0])
            check(r1.returncode == 0 and r2.returncode == 0,
                  "fib emit failed")
            if platform.system() == "Linux" and platform.machine() in (
                "x86_64", "AMD64"
            ):
                os.chmod(fib_orig, 0o755)
                os.chmod(fib_opt, 0o755)
                p1 = run_cmd([fib_orig])
                p2 = run_cmd([fib_opt])
                check(p1.returncode == p2.returncode and
                      p1.stdout == p2.stdout,
                      f"fib mismatch: {p1!r} vs {p2!r}")

        # Optimizer (-O0..-O3) + min-size execution parity on a fixture with
        # dead stores, identities, constant branches and a loop-invariant
        # pure expression; also keep a trapping loop to check trap semantics.
        opt_src = tmp / "opt_loop.lore"
        opt_src.write_text(
            "fn side(v: i32) -> i32 {\n"
            "  print_i32(v); print_nl(); return v;\n"
            "}\n"
            "fn calc(n: i32, lim: i32) -> i32 {\n"
            "  i32 i = 0; i32 s = 0;\n"
            "  i32 dead = side(5); dead = side(6); dead = 7;\n"
            "  i32 k = (n * 1) + 0;\n"
            "  i32 m = (n & 255) | 0;\n"
            "  if true { print_i32(k); print_nl(); }\n"
            "  else { print_i32(999); print_nl(); }\n"
            "  while i < lim {\n"
            "    s = s + ((n & 255) + i);\n"
            "    i = i + 1;\n"
            "  }\n"
            "  return s + k + m + dead;\n"
            "}\n"
            "fn main() -> i32 {\n"
            "  print_i32(calc(7, 5)); print_nl();\n"
            "  print_i32(calc(300, 3)); print_nl();\n"
            "  return 0;\n"
            "}\n",
            encoding="utf-8",
        )
        trap_src = tmp / "opt_trap.lore"
        trap_src.write_text(
            "fn main() -> i32 {\n"
            "  i32 i = 0; i32 n = -1; i32 s = 0;\n"
            "  while i < 0 { s = s + ((n & 255) + (100 / i)); i = i + 1; }\n"
            "  print_i32(s); print_nl();\n"
            "  i32 j = 0;\n"
            "  while j < 3 { s = s + (n & 255); j = j + 1; }\n"
            "  print_i32(s); print_nl();\n"
            "  print_i32(10 / (j - 3)); print_nl();\n"
            "  return 0;\n"
            "}\n",
            encoding="utf-8",
        )
        if platform.system() == "Linux" and platform.machine() in (
            "x86_64", "AMD64"
        ):
            for label, src_path, want_rc, want_out in (
                ("opt", opt_src, 0, "5\n6\n7\n66\n5\n6\n300\n486\n"),
                ("trap", trap_src, 101, "0\n765\n"),
            ):
                ref_out = None
                ref_rc = None
                for opt in range(4):
                    for minsize in (0, 1):
                        exe = tmp / f"{label}_o{opt}_m{minsize}.elf"
                        r = run_cmd([harness, "emit-exe", src_path, exe,
                                     minsize, opt])
                        check(r.returncode == 0,
                              f"{label} emit failed opt={opt} "
                              f"min={minsize}: {r.stderr}")
                        os.chmod(exe, 0o755)
                        p = run_cmd([exe])
                        if ref_out is None:
                            ref_out = p.stdout
                            ref_rc = p.returncode
                            check(ref_rc == want_rc,
                                  f"{label} ref rc={ref_rc} want={want_rc}")
                            check(ref_out == want_out,
                                  f"{label} ref stdout={ref_out!r} "
                                  f"want={want_out!r}")
                        else:
                            check(p.returncode == ref_rc and
                                  p.stdout == ref_out,
                                  f"{label} mismatch opt={opt} min={minsize}: "
                                  f"rc={p.returncode}/{ref_rc} "
                                  f"out={p.stdout!r}/{ref_out!r}")
        else:
            print(f"skipping optimizer/min-size ELF parity on "
                  f"{platform.system()}/{platform.machine()}")

    print("min_size tests OK")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except AssertionError as exc:
        print(f"FAIL: {exc}", file=sys.stderr)
        raise SystemExit(1)
