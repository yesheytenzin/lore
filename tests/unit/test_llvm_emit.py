#!/usr/bin/env python3
"""End-to-end tests for the deterministic LLVM IR backend (src/codegen/emit_llvm).

The test builds a small driver from the compiler library sources, emits textual
LLVM IR for representative Lang programs, then links that IR with the shared
ABI v5 runtime (`src/runtime/librt_x64.S`) and runs it (and checks assembly
emission with llc when available). It also verifies with nm/readelf that the
emitted IR defines no strong `lang_rt_*` symbols, that runtime helpers are
actually referenced and provided by the shared runtime, and that linking the
IR with librt_x64.S has no duplicate strong `lang_rt_*` definitions.

Run from the repository root:

    python3 tests/unit/test_llvm_emit.py
"""
from __future__ import annotations

import glob
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
RUNTIME_S = REPO / "src/runtime/librt_x64.S"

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
  lang_ir_module_set_source_path(irm, argv[1]);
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
  unchecked "test-only truncating casts" {
    i32 narrow = 300 as u8 as i32;
    assert(narrow == 44);
    i32 sn = 255 as i8 as i32;
    assert(sn == -1);
    u32 us = 65535 as u16 as u32;
    assert(us == 65535u32);
  }
  return 0;
}
"""

PATTERNS = """
enum Option { None, Some(i32) }
enum Shape { Empty, Circle(i32), Rect(i32, i32) }
enum Msg { Text(str), Empty }

fn unwrap(o: Option, d: i32) -> i32 {
  match o {
    Option::None => { return d; }
    Option::Some(x) => { return x; }
  }
  return -1;
}
fn area(s: Shape) -> i32 {
  match s {
    Shape::Empty => { return 0; }
    Shape::Circle(r) => { return r * r; }
    Shape::Rect(w, h) => { return w * h; }
  }
  return -1;
}
fn classify(s: str) -> i32 {
  match s {
    "hello" => { return 1; }
    "a\\nb" => { return 2; }
    _ => { return 9; }
  }
  return -1;
}
fn msg_code(m: Msg) -> i32 {
  match m {
    Msg::Empty => { return 0; }
    Msg::Text("hi") => { return 1; }
    Msg::Text(s) => { return 3 + (str_len(s) as i32); }
  }
  return -1;
}
fn main() -> i32 {
  print_i32(unwrap(Option::Some(7), 0)); print_nl();
  print_i32(unwrap(Option::None, 4)); print_nl();
  print_i32(area(Shape::Rect(3, 4))); print_nl();
  print_i32(classify("a\\nb")); print_nl();
  print_i32(msg_code(Msg::Text("hi"))); print_nl();
  return 0;
}
"""

PATTERNS_OUT = "7\n4\n12\n2\n1\n"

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
    (
        "contract_requires",
        "fn positive(x: i32) -> i32 requires x > 0 { return x; }\n"
        "fn main() -> i32 { return positive(0); }",
        101,
        "R0004",
        "contract violation",
    ),
    (
        "contract_ensures",
        "fn unchanged(x: i32) -> i32 ensures result > x { return x; }\n"
        "fn main() -> i32 { return unchanged(3); }",
        101,
        "R0004",
        "contract violation",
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
        str(REPO / "src/frontend/mono.c"),
        str(REPO / "src/frontend/marker.c"),
        str(REPO / "src/ir/ir.c"),
        str(REPO / "src/ir/verify.c"),
        str(REPO / "src/ir/optimize.c"),
        str(REPO / "src/ir/profile.c"),
        str(REPO / "src/ir/profile_layout.c"),
        str(REPO / "src/ir/ssa.c"),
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
    if not RUNTIME_S.is_file():
        raise AssertionError(f"shared runtime source missing: {RUNTIME_S}")
    exe = tmp / f"{name}.bin"
    # The emitted IR declares the shared ABI v5 helpers and defines none of
    # them, so every executable build links the shared runtime assembly.
    res = run([clang, str(ll), str(RUNTIME_S), "-o", str(exe)])
    if res.returncode != 0:
        print(res.stderr, file=sys.stderr)
        raise AssertionError(f"{name}: clang failed to compile emitted IR")
    return run([str(exe)])


def symbol_tool() -> tuple[str, str] | None:
    nm = shutil.which("nm") or shutil.which("llvm-nm")
    if nm is not None:
        return (nm, "nm")
    readelf = shutil.which("readelf")
    if readelf is not None:
        return (readelf, "readelf")
    return None


def parse_nm_symbols(text: str) -> list[tuple[str, str]]:
    symbols: list[tuple[str, str]] = []
    for line in text.splitlines():
        parts = line.split()
        if len(parts) >= 2 and len(parts[-2]) == 1:
            symbols.append((parts[-1], parts[-2]))
        elif len(parts) == 2:
            symbols.append((parts[1], parts[0]))
    return symbols


def parse_readelf_symbols(text: str) -> list[tuple[str, str]]:
    symbols: list[tuple[str, str]] = []
    for line in text.splitlines():
        parts = line.split()
        if len(parts) < 8 or not parts[0].rstrip(":").isdigit():
            continue
        # Num: Value Size Type Bind Vis Ndx Name
        name = parts[7]
        bind = parts[4]
        typ = parts[3]
        symbols.append((name.split("@")[0], f"{typ}:{bind}"))
    return symbols


def defined_symbols(obj: Path) -> dict[str, list[str]]:
    tool = symbol_tool()
    if tool is None:
        raise AssertionError("neither nm nor readelf is available")
    path, kind = tool
    if kind == "nm":
        res = run([path, "-g", "--defined-only", str(obj)])
        pairs = parse_nm_symbols(res.stdout)
    else:
        res = run([path, "-sW", str(obj)])
        pairs = parse_readelf_symbols(res.stdout)
    if res.returncode != 0:
        raise AssertionError(f"{kind} failed on {obj}: {res.stderr}")
    out: dict[str, list[str]] = {}
    for name, info in pairs:
        out.setdefault(name, []).append(info)
    return out


def undefined_symbols(obj: Path) -> set[str]:
    tool = symbol_tool()
    if tool is None:
        raise AssertionError("neither nm nor readelf is available")
    path, kind = tool
    if kind == "nm":
        res = run([path, "-u", str(obj)])
        if res.returncode != 0:
            raise AssertionError(f"nm failed on {obj}: {res.stderr}")
        return {line.split()[-1] for line in res.stdout.splitlines()
                if line.split()}
    res = run([path, "-sW", str(obj)])
    if res.returncode != 0:
        raise AssertionError(f"readelf failed on {obj}: {res.stderr}")
    undef: set[str] = set()
    for line in res.stdout.splitlines():
        parts = line.split()
        if len(parts) < 8 or not parts[0].rstrip(":").isdigit():
            continue
        if parts[6] == "UND":
            undef.add(parts[7].split("@")[0])
    return undef


def check_shared_runtime_link(ll: Path, tmp: Path, name: str) -> None:
    clang = shutil.which("clang")
    if clang is None:
        raise AssertionError("clang not found in PATH")
    if not RUNTIME_S.is_file():
        raise AssertionError(f"shared runtime source missing: {RUNTIME_S}")
    ir_obj = tmp / f"{name}.ir.o"
    rt_obj = tmp / f"{name}.librt.o"
    exe = tmp / f"{name}.symbols.bin"
    res = run([clang, "-c", "-x", "ir", str(ll), "-o", str(ir_obj)])
    if res.returncode != 0:
        raise AssertionError(f"failed compiling {ll.name} to object: {res.stderr}")
    res = run([clang, "-c", "-x", "assembler-with-cpp", str(RUNTIME_S),
               "-o", str(rt_obj)])
    if res.returncode != 0:
        raise AssertionError(f"failed assembling {RUNTIME_S}: {res.stderr}")
    # Linking must succeed without duplicate strong lang_rt_* definitions.
    res = run([clang, str(ll), str(RUNTIME_S), "-o", str(exe)])
    if res.returncode != 0:
        raise AssertionError(
            f"{name}: linking IR + librt_x64.S failed (duplicate/missing "
            f"lang_rt_* symbols?):\n{res.stderr}"
        )

    ir_defined = defined_symbols(ir_obj)
    ir_lang_rt = {sym for sym in ir_defined if sym.startswith("lang_rt_")}
    if ir_lang_rt:
        raise AssertionError(
            f"{name}: emitted IR defines strong lang_rt_* symbols: "
            f"{sorted(ir_lang_rt)}"
        )
    rt_defined = defined_symbols(rt_obj)
    rt_lang_rt = {sym for sym in rt_defined if sym.startswith("lang_rt_")}
    overlap = ir_lang_rt & rt_lang_rt
    if overlap:
        raise AssertionError(
            f"{name}: duplicate strong lang_rt_* definitions: {sorted(overlap)}"
        )
    used = {sym for sym in undefined_symbols(ir_obj)
            if sym.startswith("lang_rt_")}
    if not used:
        raise AssertionError(f"{name}: IR does not reference the shared runtime")
    missing = used - rt_lang_rt
    if missing:
        raise AssertionError(
            f"{name}: referenced lang_rt_* symbols missing from "
            f"librt_x64.S: {sorted(missing)}"
        )
    # Runtime functions must be actually used: the linked executable contains
    # their definitions and the IR object references them.
    linked_defined = defined_symbols(exe)
    for sym in used:
        if sym not in linked_defined:
            raise AssertionError(
                f"{name}: linked executable lacks runtime symbol {sym}"
            )
        if len(linked_defined[sym]) != 1:
            raise AssertionError(
                f"{name}: runtime symbol {sym} defined multiple times"
            )
    text = ll.read_text()
    for needle in ("@lang_rt_print_str", "@lang_rt_assert", "@lang_rt_bounds",
                   "@lang_rt_str_eq", "@lang_rt_str_cmp"):
        if needle not in text:
            raise AssertionError(f"{name}: missing {needle!r} in emitted IR")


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

        check_program(
            driver, tmp, "contracts",
            "fn bump(x: i32) -> i32 requires x >= 0 ensures result == x + 1\n"
            "{ return x + 1; }\n"
            "fn main() -> i32 { print_i32(bump(4)); print_nl(); return 0; }\n",
            "5\n",
        )
        checks += 1

        agg_ll = check_program(
            driver, tmp, "aggregates", AGGREGATES, AGGREGATES_OUT,
            expected_exit=0, expected_err=AGGREGATES_ERR,
        )
        checks += 1

        pat_ll = check_program(
            driver, tmp, "patterns", PATTERNS, PATTERNS_OUT,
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
            if trap_code:
                expected_stderr = (
                    f"lang: runtime error [{trap_code}]: {message}\n"
                )
                # Automatic shadow frames append source backtrace lines.
                lines = res.stderr.splitlines(keepends=True)
                ok = bool(lines) and lines[0] == expected_stderr and all(
                    ln.startswith("  at ") and ln.endswith("\n")
                    for ln in lines[1:]
                )
                if not ok:
                    raise AssertionError(
                        f"trap_{name}: stderr {res.stderr!r} does not start "
                        f"with {expected_stderr!r} plus source backtrace lines"
                    )
            else:
                expected_stderr = f"lang: runtime error: {message}\n"
                # Fatal paths (e.g. assertion failure) may append source
                # backtrace lines from automatic shadow frames.
                lines = res.stderr.splitlines(keepends=True)
                ok = bool(lines) and lines[0] == expected_stderr and all(
                    ln.startswith("  at ") and ln.endswith("\n")
                    for ln in lines[1:]
                )
                if not ok:
                    raise AssertionError(
                        f"trap_{name}: stderr {res.stderr!r} != "
                        f"{expected_stderr!r} plus optional backtrace lines"
                    )
            checks += 1

        # Determinism: two independent emissions from the same source path
        # (even to different output names) must be byte-identical.
        det_src = tmp / "det.lore"
        det_src.write_text(AGGREGATES)
        ll_a = tmp / "det_a.ll"
        ll_b = tmp / "det_b.ll"
        for out_path in (ll_a, ll_b):
            dr = run([str(driver), str(det_src), str(out_path), "0"])
            if dr.returncode != 0:
                print(dr.stderr, file=sys.stderr)
                raise AssertionError("det emit_driver failed")
        if ll_a.read_bytes() != ll_b.read_bytes():
            raise AssertionError("emitted LLVM IR is not deterministic")
        checks += 1

        # DWARF debug metadata: every emitted module carries a compile unit,
        # a file, per-function subprograms and instruction-level line
        # locations so objects expose `.debug_line` (AutoFDO/symbolization).
        dbg_ll = emit_ir(driver, tmp, "dbg_meta", RECURSION, opt=0)
        dbg_text = dbg_ll.read_text()
        for needle in ("!llvm.dbg.cu = !{!0}", "!llvm.module.flags =",
                       "!DICompileUnit(language: DW_LANG_C99",
                       "!DIFile(filename: \"", "directory:",
                       "!DISubprogram(name: \"fib\"",
                       "!DISubroutineType(types: !",
                       "!DIBasicType(name: \"i32\"",
                       "!DILocalVariable(name: \"n\", arg: 1",
                       "declare void @llvm.dbg.declare(metadata, metadata, "
                       "metadata)",
                       "call void @llvm.dbg.declare(metadata ptr %l0",
                       "!DILocation(line:", "spFlags: DISPFlagDefinition",
                       "call void @llvm.dbg.value(metadata i32",
                       "declare void @llvm.dbg.value(metadata, metadata, "
                       "metadata)"):
            if needle not in dbg_text:
                raise AssertionError(f"debug metadata missing {needle!r}")
        if re.search(r'!DIFile\(filename: "/', dbg_text) is not None:
            raise AssertionError("DIFile uses an absolute source path")
        if "!dbg !" not in dbg_text:
            raise AssertionError("no !dbg attachments in emitted IR")
        if not any(
            line.startswith("define ") and "!dbg !" in line
            for line in dbg_text.splitlines()
        ):
            raise AssertionError("function definitions lack !dbg scopes")
        # Locations must reference the subprogram scope of their function.
        if "!DILocation(line:" in dbg_text and "scope: !" not in dbg_text:
            raise AssertionError("DILocation missing scope")
        # Absolute out-of-tree source paths keep the leaf file name and use
        # an empty directory so builds stay independent of the host checkout
        # directory (determinism across working directories).
        if '!DIFile(filename: "dbg_meta.lore", directory: "")' not in dbg_text:
            raise AssertionError(
                "DIFile absolute path not normalised: "
                f"{[l for l in dbg_text.splitlines() if 'DIFile' in l]}"
            )
        checks += 1

        # Real variable/type debug metadata on a program with aggregates,
        # strings, arrays, structs and enums: DIBasicType, DIDerivedType
        # (members + pointer-typed strings), DICompositeType (structs,
        # arrays, enums), DILocalVariable and llvm.dbg.declare declarations.
        agg_dbg_ll = emit_ir(driver, tmp, "agg_dbg_meta", AGGREGATES, opt=0)
        agg_text = agg_dbg_ll.read_text()
        for needle in ("!DIBasicType(name: \"f64\"",
                       "!DIBasicType(name: \"i32\"",
                       "!DIDerivedType(tag: DW_TAG_pointer_type, "
                       "name: \"str\"",
                       "!DIDerivedType(tag: DW_TAG_member, name:",
                       "!DICompositeType(tag: DW_TAG_structure_type",
                       "!DICompositeType(tag: DW_TAG_array_type",
                       "!DICompositeType(tag: DW_TAG_enumeration_type",
                       "!DISubrange(count:", "!DIEnumerator(name:",
                       "DW_TAG_variant_part", "DW_TAG_member",
                       "discriminator: !", "extraData: i32",
                       "!DILocalVariable(name:", ", type: !"):
            if needle not in agg_text:
                raise AssertionError(
                    f"aggregate debug metadata missing {needle!r}"
                )
        checks += 1

        # Full source path handling: a relative source path with directory
        # components must land in DIFile.directory (leaf in filename), and
        # the emitted IR must stay deterministic across runs.
        rel_dir = tmp / "nested" / "dir"
        rel_dir.mkdir(parents=True, exist_ok=True)
        rel_src = rel_dir / "paths.lore"
        rel_src.write_text(RECURSION)
        path_ll = tmp / "paths.ll"
        rel_path = os.path.relpath(rel_src, os.getcwd())
        pr = run([str(driver), rel_path, str(path_ll), "0"])
        if pr.returncode != 0:
            print(pr.stderr, file=sys.stderr)
            raise AssertionError("emit_driver failed for relative path")
        ptext = path_ll.read_text()
        expect_dir = os.path.dirname(rel_path).replace("\\", "/")
        if f'!DIFile(filename: "paths.lore", directory: "{expect_dir}")' \
                not in ptext:
            raise AssertionError(
                f"DIFile missing full relative directory: "
                f"{[l for l in ptext.splitlines() if 'DIFile' in l]}"
            )
        path_ll2 = tmp / "paths2.ll"
        run([str(driver), rel_path, str(path_ll2), "0"])
        if path_ll.read_bytes() != path_ll2.read_bytes():
            raise AssertionError("debug metadata with directory is not "
                                 "deterministic")
        checks += 1

        # Debug metadata must survive into a real object's line table.
        clang_bin = shutil.which("clang")
        if clang_bin is not None and RUNTIME_S.is_file():
            obj = tmp / "dbg_meta.o"
            cr = run([clang_bin, "-c", str(dbg_ll), "-o", str(obj)])
            if cr.returncode != 0:
                print(cr.stderr, file=sys.stderr)
                raise AssertionError("clang failed to compile IR with debug info")
            readelf = shutil.which("readelf") or shutil.which("llvm-readelf")
            dwarfdump = shutil.which("llvm-dwarfdump")
            if readelf is not None:
                sec = run([readelf, "-S", str(obj)])
                if ".debug_line" not in sec.stdout:
                    raise AssertionError(
                        f"object missing .debug_line section: {sec.stdout}"
                    )
                checks += 1
            if dwarfdump is not None:
                dl = run([dwarfdump, "--debug-line", str(obj)])
                if dl.returncode == 0:
                    if not re.search(r"\.lore\"", dl.stdout.split("Address")[0]):
                        raise AssertionError(
                            f"line table lacks source file: {dl.stdout[:400]}"
                        )
                    checks += 1
                # Real DWARF variable/type info: DIEs for the subprogram,
                # named formal parameters/locals, and basic/composite types.
                di = run([dwarfdump, "--debug-info", str(obj)])
                if di.returncode == 0:
                    for needle in ("DW_TAG_subprogram",
                                   "DW_TAG_formal_parameter",
                                   "DW_TAG_base_type",
                                   "DW_AT_name"):
                        if needle not in di.stdout:
                            raise AssertionError(
                                f"debug_info missing {needle!r}: "
                                f"{di.stdout[:400]}"
                            )
                    # The parameter n must be described as a named formal
                    # parameter of fib with its i32 type.
                    if 'DW_AT_name\t("n")' not in di.stdout:
                        raise AssertionError(
                            f"debug_info lacks named parameter: "
                            f"{di.stdout[:400]}"
                        )
                    checks += 1
                # Aggregate/string program: real variable + composite type
                # DIEs (structure, array, enum, pointer, member).
                agg_obj = tmp / "agg_dbg_meta.o"
                ar = run([clang_bin, "-c", str(agg_dbg_ll), "-o",
                          str(agg_obj)])
                if ar.returncode != 0:
                    print(ar.stderr, file=sys.stderr)
                    raise AssertionError("clang failed on aggregate debug IR")
                adi = run([dwarfdump, "--debug-info", str(agg_obj)])
                if adi.returncode == 0:
                    for needle in ("DW_TAG_variable",
                                   "DW_TAG_structure_type",
                                   "DW_TAG_member",
                                   "DW_TAG_array_type",
                                   "DW_TAG_enumeration_type",
                                   "DW_TAG_pointer_type"):
                        if needle not in adi.stdout:
                            raise AssertionError(
                                f"aggregate debug_info missing {needle!r}: "
                                f"{adi.stdout[:400]}"
                            )
                    checks += 1
        else:
            print("skip: clang debug_line verification (clang not found)")

        # The optimizer path must also emit compilable/runnable IR.
        opt_ll = check_program(
            driver, tmp, "recursion_opt", RECURSION, "55\n720\n", opt=2,
        )
        checks += 1

        # Range-proof elision in the LLVM emitter: masked index and bounded
        # divisor checks disappear, while dynamically unsafe programs keep
        # the shared runtime trap calls and execute parity.
        PROOF_RANGE = """
fn masked_index(v: i32) -> i32 {
  i32[5] a = [10, 20, 30, 40, 50];
  i32 idx = v & 3;
  i32 idx2 = idx + 1;
  return a[idx2];
}
fn safe_arith(v: i32) -> i32 {
  i32 d = (v & 7) + 1;
  i32 q = v / d;
  i32 r = v % d;
  return q + r + d;
}
fn main() -> i32 {
  print_i32(masked_index(7)); print_nl();
  print_i32(masked_index(-1)); print_nl();
  print_i32(safe_arith(100)); print_nl();
  print_i32(safe_arith(-100)); print_nl();
  return 0;
}
"""
        proof_ll = check_program(driver, tmp, "proof_range", PROOF_RANGE,
                                 "50\n50\n25\n-15\n", opt=0)
        proof_text = proof_ll.read_text()
        if "call void @lang_rt_bounds" in proof_text:
            raise AssertionError("LLVM emitter kept provably redundant bounds call")
        if "call i32 @lang_rt_div_i32" in proof_text:
            raise AssertionError("LLVM emitter kept provably safe div call")
        checks += 1

        # llc must accept the emitted IR (textual assembly verification).
        llc = shutil.which("llc")
        if llc is not None:
            for ll in (agg_ll, pat_ll, opt_ll, proof_ll):
                asm = tmp / (ll.stem + ".s")
                res = run([llc, str(ll), "-o", str(asm)])
                if res.returncode != 0:
                    print(res.stderr, file=sys.stderr)
                    raise AssertionError(f"llc failed on {ll.name}")
                if not asm.exists() or asm.stat().st_size == 0:
                    raise AssertionError(f"llc produced no assembly for {ll.name}")
            checks += 1

        # Every emitted IR file should declare the C ABI main wrapper and
        # the shared runtime ABI helpers without defining any of them. Private
        # LLVM-only helpers must stay under __lang_llvm_*.
        text = agg_ll.read_text()
        for needle in ("define i32 @main()", "@lang_rt_trap", "%lang.str"):
            if needle not in text:
                raise AssertionError(f"missing {needle!r} in emitted IR")
        for line in text.splitlines():
            stripped = line.strip()
            if stripped.startswith("define ") and "@lang_rt_" in stripped:
                raise AssertionError(
                    f"emitted IR defines shared runtime symbol: {stripped}"
                )
        for needle in ("@lang_rt_str_eq", "@lang_rt_str_cmp"):
            if needle not in text:
                raise AssertionError(f"shared runtime string helper missing: {needle}")
        checks += 1

        # Symbol-level checks: no duplicate strong lang_rt_* definitions when
        # linking emitted IR with librt_x64.S; runtime helpers are used and
        # defined exactly once in the linked executable.
        check_shared_runtime_link(agg_ll, tmp, "aggregates")
        checks += 1
        trap_ll = tmp / "trap_overflow.ll"
        check_shared_runtime_link(trap_ll, tmp, "trap_overflow")
        checks += 1

    print(f"test_llvm_emit: {checks} checks passed")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except AssertionError as exc:
        print(f"FAIL: {exc}", file=sys.stderr)
        raise SystemExit(1)
