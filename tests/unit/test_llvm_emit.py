#!/usr/bin/env python3
"""End-to-end tests for the deterministic LLVM IR backend (src/codegen/emit_llvm).

The test builds a small driver from the compiler library sources, emits textual
LLVM IR for representative Lang programs, then compiles and runs that IR with
clang (and checks assembly emission with llc when available).

Run from the repository root:

    python3 tests/unit/test_llvm_emit.py
"""
from __future__ import annotations

import glob
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]

DRIVER_C = r"""
#include "frontend/parser.h"
#include "frontend/sema.h"
#include "frontend/ast.h"
#include "frontend/diag.h"
#include "ir/ir.h"
#include "ir/optimize.h"
#include "ir/verify.h"
#include "codegen/emit_llvm.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char *read_file(const char *path, size_t *out_len) {
  FILE *f = fopen(path, "rb");
  if (!f) return NULL;
  if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
  long sz = ftell(f);
  if (sz < 0) { fclose(f); return NULL; }
  if (fseek(f, 0, SEEK_SET) != 0) { fclose(f); return NULL; }
  char *buf = (char *)malloc((size_t)sz + 1u);
  if (!buf) { fclose(f); return NULL; }
  size_t got = fread(buf, 1, (size_t)sz, f);
  fclose(f);
  buf[got] = '\0';
  *out_len = got;
  return buf;
}

int main(int argc, char **argv) {
  if (argc < 3) {
    fprintf(stderr, "usage: emit_driver <src.lore> <out.ll> [opt_level]\n");
    return 2;
  }
  int opt_level = argc >= 4 ? atoi(argv[3]) : 0;
  size_t len = 0;
  char *src = read_file(argv[1], &len);
  if (!src) { fprintf(stderr, "cannot read %s\n", argv[1]); return 2; }
  LangDiag diag;
  lang_diag_init(&diag);
  LangModule *mod = NULL;
  if (lang_parse_source(argv[1], src, len, &mod, &diag) != 0) {
    fprintf(stderr, "parse failed: %s [%s]\n", diag.message, diag.code);
    free(src);
    return 1;
  }
  if (lang_ir_inject_builtins(mod) != 0) {
    fprintf(stderr, "inject builtins failed\n");
    lang_module_free(mod);
    free(src);
    return 1;
  }
  if (lang_check_module(mod, &diag) != 0) {
    fprintf(stderr, "check failed: %s [%s]\n", diag.message, diag.code);
    lang_module_free(mod);
    free(src);
    return 1;
  }
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  LangIrModule *irm = NULL;
  if (lang_ir_lower_module(mod, src, len, &irm, &issues) != 0) {
    lang_ir_issues_print(stderr, &issues, argv[1], 0);
    lang_ir_issues_free(&issues);
    lang_module_free(mod);
    free(src);
    return 1;
  }
  lang_module_free(mod);
  lang_ir_issues_free(&issues);
  lang_ir_issues_init(&issues);
  if (lang_ir_verify_module(irm, &issues) != 0) {
    lang_ir_issues_print(stderr, &issues, argv[1], 0);
    lang_ir_issues_free(&issues);
    lang_ir_module_free(irm);
    free(src);
    return 1;
  }
  if (opt_level >= 1) {
    if (lang_ir_optimize_module(irm, opt_level, &issues) != 0) {
      lang_ir_issues_print(stderr, &issues, argv[1], 0);
      lang_ir_issues_free(&issues);
      lang_ir_module_free(irm);
      free(src);
      return 1;
    }
  }
  FILE *out = fopen(argv[2], "wb");
  if (!out) { perror("open out"); return 2; }
  int rc = lang_emit_llvm(irm, out, opt_level, &issues);
  if (rc != 0) {
    lang_ir_issues_print(stderr, &issues, argv[1], 0);
  }
  if (fclose(out) != 0 && rc == 0) rc = 1;
  lang_ir_issues_free(&issues);
  lang_ir_module_free(irm);
  free(src);
  return rc;
}
"""

HELLO = """
fn main() -> i32 {
  print_str("hello");
  print_nl();
  return 0;
}
"""

RECURSION = """
fn fib(n: i32) -> i32 {
  if n < 2 { return n; }
  return fib(n - 1) + fib(n - 2);
}

fn fact(n: i64) -> i64 {
  if n <= 1 { return 1i64; }
  return n * fact(n - 1i64);
}

fn main() -> i32 {
  print_i32(fib(10));
  print_nl();
  print_i64(fact(6));
  print_nl();
  return 0;
}
"""

AGGREGATES = """
const LIMIT: i32 = 3;
global total: i32 = 5;
global name: str = "init";

struct Point { x: i32, y: i64 }

enum Shape {
  Empty,
  Circle(i32),
  Rect(i32, i32),
}

fn area_code(s: Shape) -> i32 {
  match s {
    Shape::Empty => { return 0; }
    Shape::Circle => { return 1; }
    Shape::Rect => { return 2; }
  }
  return -1;
}

fn main() -> i32 {
  print_str("hello");
  print_nl();
  print_str(name);
  print_nl();
  print_i32(LIMIT + total);
  print_nl();
  print_i64(-123i64);
  print_nl();
  print_u32(42u32);
  print_nl();
  print_u64(18446744073709551615u64);
  print_nl();
  print_bool(true);
  print_str(" ");
  print_bool(false);
  print_nl();
  eprint_str("err");
  eprint_nl();

  i32[4] a = [1, 2, 3, 4];
  a[2] = 30;
  i32 sum = 0;
  for v in a { sum = sum + v; }
  assert(sum == 37);
  print_i32(sum);
  print_nl();

  str s = str_concat("ab", "cd");
  assert(str_len(s) == 4);
  assert(s == "abcd");
  assert(s != "abce");
  assert(s < "b");
  assert("abc" <= "abc");
  assert("zz" > "aa");
  assert(s[1] == 98u8);
  str big = str_concat(str_concat(s, "|"), "xyz");
  print_str(big);
  print_nl();
  assert(str_len(big) == 8);

  Point p = Point(3, -4i64);
  p.x = p.x + 2;
  assert(p.x == 5 && p.y == -4i64);
  print_i32(p.x);
  print_nl();

  Shape e0 = Shape::Empty;
  Shape e1 = Shape::Circle(7);
  Shape e2 = Shape::Rect(2, 9);
  assert(area_code(e0) == 0);
  assert(area_code(e1) == 1);
  assert(area_code(e2) == 2);

  f64 f = 1.5 + 2.25;
  assert(f == 3.75);
  assert(f * 2.0 == 7.5);
  assert(f - 1.0 == 2.75);
  assert(f / 3.0 == 1.25);
  assert(-f == -3.75);
  assert(f > 1.0 && f < 4.0 && f >= 3.75 && f <= 3.75);
  i32 fi = f as i32;
  assert(fi == 3);
  f64 back = 2 as f64;
  assert(back == 2.0);
  f64 nan = 0.0 / 0.0;
  assert(nan != nan);
  assert(!(nan == nan));
  assert(!(nan < 1.0));
  assert(!(nan > 1.0));

  assert(7 / 2 == 3);
  assert(-7 / 2 == -3);
  assert(7 % 3 == 1);
  assert(7u32 / 2u32 == 3u32);
  assert(0u32 - 1u32 == 4294967295u32);
  assert((5 & 3) == 1 && (5 | 2) == 7 && (5 ^ 1) == 4);
  assert((1 << 4) == 16 && (16 >> 2) == 4);
  assert((-16 >> 2) == -4);
  assert(!false || true);
  assert(true && !false);
  i32 neg = -5;
  assert(neg < 0);
  u32 u = 4294967295u32;
  assert(u > 0u32);
  i64 maxv = 9223372036854775807i64;
  assert(maxv > 0i64);
  i64 minv = -9223372036854775807i64 - 1i64;
  assert(minv < 0i64);
  i64 w = 5i64;
  assert(w == 5i64);
  u64 uu = u as u64;
  assert(uu == 4294967295u64);
  i32 narrow = 300 as u8 as i32;
  assert(narrow == 44);
  i32 sn = 255 as i8 as i32;
  assert(sn == -1);
  u32 us = 65535 as u16 as u32;
  assert(us == 65535u32);
  return 0;
}
"""

AGGREGATES_OUT = (
    "hello\ninit\n8\n-123\n42\n18446744073709551615\ntrue false\n37\n"
    "abcd|xyz\n5\n"
)
AGGREGATES_ERR = "err\n"

TRAPS = [
    (
        "overflow",
        "fn main() -> i32 { i32 x = 2147483647; return x + 1; }",
        101,
        "R0002",
        "integer overflow",
    ),
    (
        "bounds",
        "fn main() -> i32 { i32[2] a = [1, 2]; return a[5]; }",
        101,
        "R0001",
        "index out of bounds",
    ),
    (
        "divzero",
        "fn main() -> i32 { return 10 / 0; }",
        101,
        "R0003",
        "divide by zero",
    ),
    (
        "assert",
        "fn main() -> i32 { assert(false); return 0; }",
        1,
        "",
        "assertion failed",
    ),
    (
        "str_bounds",
        'fn main() -> i32 { str s = "ab"; u8 c = s[2]; return 0; }',
        101,
        "R0001",
        "index out of bounds",
    ),
]


def run(cmd: list[str], **kwargs: object) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        cmd,
        cwd=str(REPO),
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        timeout=60,
        **kwargs,
    )


def build_driver(tmp: Path) -> Path:
    cc = os.environ.get("CC", "cc")
    driver_c = tmp / "emit_driver.c"
    driver_c.write_text(DRIVER_C)
    sources = [
        str(driver_c),
        str(REPO / "src/frontend/lexer.c"),
        str(REPO / "src/frontend/parser.c"),
        str(REPO / "src/frontend/ast.c"),
        str(REPO / "src/frontend/diag.c"),
        str(REPO / "src/frontend/sema.c"),
        str(REPO / "src/ir/ir.c"),
        str(REPO / "src/ir/verify.c"),
        str(REPO / "src/ir/optimize.c"),
        str(REPO / "src/codegen/emit_llvm.c"),
    ]
    exe = tmp / "emit_driver"
    cc_res = run(
        [
            cc,
            "-std=c11",
            f"-I{REPO / 'src'}",
            "-D_POSIX_C_SOURCE=200809L",
            "-D_DEFAULT_SOURCE=1",
            "-Wall",
            "-Wextra",
            *sources,
            "-o",
            str(exe),
        ]
    )
    if cc_res.returncode != 0:
        print(cc_res.stderr, file=sys.stderr)
        raise SystemExit("failed to build emit_driver")
    return exe


def emit_ir(driver: Path, tmp: Path, name: str, source: str,
            opt: int = 0) -> Path:
    src = tmp / f"{name}.lore"
    out = tmp / f"{name}.ll"
    src.write_text(source)
    res = run([str(driver), str(src), str(out), str(opt)])
    if res.returncode != 0:
        print(res.stderr, file=sys.stderr)
        raise AssertionError(f"{name}: lang_emit_llvm failed")
    if not out.exists() or out.stat().st_size == 0:
        raise AssertionError(f"{name}: emitted IR is empty")
    return out


def compile_and_run(ll: Path, name: str, tmp: Path) -> subprocess.CompletedProcess[str]:
    clang = shutil.which("clang")
    if clang is None:
        raise AssertionError("clang not found in PATH")
    exe = tmp / f"{name}.bin"
    res = run([clang, str(ll), "-o", str(exe)])
    if res.returncode != 0:
        print(res.stderr, file=sys.stderr)
        raise AssertionError(f"{name}: clang failed to compile emitted IR")
    return run([str(exe)])


def check_program(driver: Path, tmp: Path, name: str, source: str,
                  expected_out: str, expected_exit: int = 0,
                  expected_err: str | None = None, opt: int = 0) -> Path:
    ll = emit_ir(driver, tmp, name, source, opt=opt)
    res = compile_and_run(ll, name, tmp)
    if res.returncode != expected_exit:
        raise AssertionError(
            f"{name}: exit {res.returncode} != {expected_exit}\n"
            f"stdout={res.stdout!r}\nstderr={res.stderr!r}"
        )
    if res.stdout != expected_out:
        raise AssertionError(
            f"{name}: stdout {res.stdout!r} != {expected_out!r}"
        )
    if expected_err is not None and res.stderr != expected_err:
        raise AssertionError(
            f"{name}: stderr {res.stderr!r} != {expected_err!r}"
        )
    return ll


def main() -> int:
    checks = 0
    with tempfile.TemporaryDirectory(prefix="lang-llvm-test-") as td:
        tmp = Path(td)
        driver = build_driver(tmp)

        check_program(driver, tmp, "hello", HELLO, "hello\n")
        checks += 1

        check_program(driver, tmp, "recursion", RECURSION, "55\n720\n")
        checks += 1

        agg_ll = check_program(
            driver, tmp, "aggregates", AGGREGATES, AGGREGATES_OUT,
            expected_exit=0, expected_err=AGGREGATES_ERR,
        )
        checks += 1

        for name, src, code, trap_code, message in TRAPS:
            ll = emit_ir(driver, tmp, f"trap_{name}", src)
            res = compile_and_run(ll, f"trap_{name}", tmp)
            if res.returncode != code:
                raise AssertionError(
                    f"trap_{name}: exit {res.returncode} != {code}, "
                    f"stderr={res.stderr!r}"
                )
            if message not in res.stderr:
                raise AssertionError(
                    f"trap_{name}: missing {message!r} in {res.stderr!r}"
                )
            if trap_code and trap_code not in res.stderr:
                raise AssertionError(
                    f"trap_{name}: missing {trap_code!r} in {res.stderr!r}"
                )
            checks += 1

        # Determinism: two independent emissions must be byte-identical.
        ll_a = emit_ir(driver, tmp, "det_a", AGGREGATES, opt=0)
        ll_b = emit_ir(driver, tmp, "det_b", AGGREGATES, opt=0)
        if ll_a.read_bytes() != ll_b.read_bytes():
            raise AssertionError("emitted LLVM IR is not deterministic")
        checks += 1

        # The optimizer path must also emit compilable/runnable IR.
        opt_ll = check_program(
            driver, tmp, "recursion_opt", RECURSION, "55\n720\n", opt=2,
        )
        checks += 1

        # llc must accept the emitted IR (textual assembly verification).
        llc = shutil.which("llc")
        if llc is not None:
            for ll in (agg_ll, opt_ll):
                asm = tmp / (ll.stem + ".s")
                res = run([llc, str(ll), "-o", str(asm)])
                if res.returncode != 0:
                    print(res.stderr, file=sys.stderr)
                    raise AssertionError(f"llc failed on {ll.name}")
                if not asm.exists() or asm.stat().st_size == 0:
                    raise AssertionError(f"llc produced no assembly for {ll.name}")
            checks += 1

        # Every emitted IR file should declare the C ABI main wrapper and
        # the runtime trap helper.
        text = agg_ll.read_text()
        for needle in ("define i32 @main()", "@lang_rt_trap", "%lang.str"):
            if needle not in text:
                raise AssertionError(f"missing {needle!r} in emitted IR")
        checks += 1

    print(f"test_llvm_emit: {checks} checks passed")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except AssertionError as exc:
        print(f"FAIL: {exc}", file=sys.stderr)
        raise SystemExit(1)
