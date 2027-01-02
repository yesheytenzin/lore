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
extern "C" fn c_add_arr8(a: i32[8], bias: i32) -> i32[8];
extern "C" fn c_big_struct(b: BigStruct) -> BigStruct;
extern "C" fn c_f2_swap(a: f64[2]) -> f64[2];
extern "C" fn c_f3_scale(a: f64[3], s: f64) -> f64[3];
extern "C" fn c_f4_rev(a: f64[4]) -> f64[4];
extern "C" fn c_f5_sum(a: f64[5]) -> f64;
extern "C" fn c_f5_make(base: f64) -> f64[5];
extern "C" fn c_int_float(v: IntFloat) -> IntFloat;
extern "C" fn c_float_int(v: FloatInt) -> FloatInt;
extern "C" fn c_dot3(a: f64[3], b: f64[3]) -> f64;
extern "C" fn c_str_tail(s: str, skip: u64) -> str;
extern "C" fn c_named(n: Named) -> Named;
extern "C" fn c_str_pair(p: StrPair) -> StrPair;
extern "C" fn c_str_arr2(a: str[2]) -> str[2];
extern "C" fn c_hfa_spill(a: f64[3], b: f64[3], c: f64[3], d: f64) -> f64;
extern "C" fn c_spill_x64(a: i64, b: i64, c: i64, d: i64, e: i64,
                          p: Pair, f: i64) -> i64;
extern "C" fn c_spill_a64(a: i64, b: i64, c: i64, d: i64, e: i64,
                          f: i64, g: i64, p: Pair, h: i64) -> i64;
struct Pair { a: i32, b: i64 }
struct Mixed { flag: bool, x: i32, y: i64 }
struct BigStruct { a: i64, b: i64, c: i64, d: i32 }
struct IntFloat { a: i32, b: f64 }
struct FloatInt { a: f64, b: i32 }
struct Named { label: str, id: i32 }
struct StrPair { a: str, b: str }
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
  i32[8] a8 = [1, 2, 3, 4, 5, 6, 7, 8];
  i32[8] a8r = [0, 0, 0, 0, 0, 0, 0, 0];
  unchecked "arr8" { a8r = c_add_arr8(a8, 10); }
  print_i32(a8r[0] + a8r[7]); print_nl();
  BigStruct bs = BigStruct(100, 200, 300, 40);
  BigStruct bsr = BigStruct(0, 0, 0, 0);
  unchecked "big" { bsr = c_big_struct(bs); }
  print_i64(bsr.a + bsr.b + bsr.c + (bsr.d as i64)); print_nl();
  f64[2] f2 = [1.5, 4.5];
  f64[2] f2r = [0.0, 0.0];
  unchecked "f2" { f2r = c_f2_swap(f2); }
  print_i64((f2r[0] * 10.0) as i64); print_nl();
  print_i64((f2r[1] * 10.0) as i64); print_nl();
  f64[3] f3 = [2.0, 3.0, 4.0];
  f64[3] f3r = [0.0, 0.0, 0.0];
  unchecked "f3" { f3r = c_f3_scale(f3, 2.5); }
  print_i64((f3r[0] + f3r[1] + f3r[2]) as i64); print_nl();
  f64[4] f4 = [1.0, 2.0, 3.0, 4.0];
  f64[4] f4r = [0.0, 0.0, 0.0, 0.0];
  unchecked "f4" { f4r = c_f4_rev(f4); }
  print_i64((f4r[0] * 10.0 + f4r[3]) as i64); print_nl();
  f64[5] f5 = [1.0, 2.0, 3.0, 4.0, 5.0];
  f64 f5s = 0.0;
  unchecked "f5s" { f5s = c_f5_sum(f5); }
  print_i64(f5s as i64); print_nl();
  f64[5] f5r = [0.0, 0.0, 0.0, 0.0, 0.0];
  unchecked "f5m" { f5r = c_f5_make(10.0); }
  print_i64((f5r[0] + f5r[4]) as i64); print_nl();
  IntFloat ifv = IntFloat(11, 3.5);
  IntFloat ifr = IntFloat(0, 0.0);
  unchecked "if" { ifr = c_int_float(ifv); }
  print_i32(ifr.a); print_nl();
  print_i64((ifr.b * 2.0) as i64); print_nl();
  FloatInt fiv = FloatInt(6.5, 19);
  FloatInt fir = FloatInt(0.0, 0);
  unchecked "fi" { fir = c_float_int(fiv); }
  print_i64((fir.a * 2.0) as i64); print_nl();
  print_i32(fir.b); print_nl();
  f64 dot = 0.0;
  unchecked "dot3" { dot = c_dot3([1.0, 2.0, 3.0], [4.0, 5.0, 6.0]); }
  print_i64(dot as i64); print_nl();
  str tail = "";
  unchecked "str" { tail = c_str_tail("abcdef", 2 as u64); }
  print_str(tail); print_nl();
  Named nm = Named("hello", 7);
  Named nmr = Named("", 0);
  unchecked "named" { nmr = c_named(nm); }
  print_str(nmr.label); print_nl();
  print_i32(nmr.id); print_nl();
  StrPair sp = StrPair("left", "right");
  StrPair spr = StrPair("", "");
  unchecked "sp" { spr = c_str_pair(sp); }
  print_str(spr.a); print_str(":"); print_str(spr.b); print_nl();
  str[2] sa2 = ["alpha", "beta"];
  str[2] sa2r = ["", ""];
  unchecked "sa2" { sa2r = c_str_arr2(sa2); }
  print_str(sa2r[0]); print_str("/"); print_str(sa2r[1]); print_nl();
  f64 hs = 0.0;
  unchecked "hs" {
    hs = c_hfa_spill([1.0, 2.0, 3.0], [4.0, 5.0, 6.0], [7.0, 8.0, 9.0], 10.0);
  }
  print_i64(hs as i64); print_nl();
  i64 sx = 0;
  unchecked "sx" { sx = c_spill_x64(1, 2, 3, 4, 5, Pair(10, 20), 6); }
  print_i64(sx); print_nl();
  i64 sa = 0;
  unchecked "sa" { sa = c_spill_a64(1, 2, 3, 4, 5, 6, 7, Pair(10, 20), 8); }
  print_i64(sa); print_nl();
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
typedef struct { int32_t v[8]; } A8;
typedef struct { int64_t a; int64_t b; int64_t c; int32_t d; } BigStruct;
typedef struct { double v[2]; } F2;
typedef struct { double v[3]; } F3;
typedef struct { double v[4]; } F4;
typedef struct { double v[5]; } F5;
typedef struct { int32_t a; double b; } IntFloat;
typedef struct { double a; int32_t b; } FloatInt;
typedef struct { const char *data; uint64_t len; } Str;
typedef struct { Str label; int32_t id; } Named;
typedef struct { Str a; Str b; } StrPair;
typedef struct { Str v[2]; } StrArr2;
int32_t c_sum2(A2 a) { return a.v[0] + a.v[1]; }
A2 c_make2(int32_t a, int32_t b) { A2 r; r.v[0] = a; r.v[1] = b; return r; }
L2 c_swap64(L2 a) { L2 r; r.v[0] = a.v[1]; r.v[1] = a.v[0]; return r; }
B4 c_invert4(B4 a) { B4 r; for (int i = 0; i < 4; i++) r.v[i] = !a.v[i]; return r; }
Pair c_pair(Pair p) { Pair r; r.a = p.a + 100; r.b = p.b * 3; return r; }
Mixed c_mixed(Mixed m) { Mixed r; r.flag = !m.flag; r.x = m.x + 7; r.y = m.y - 9; return r; }
A8 c_add_arr8(A8 a, int32_t bias) {
  A8 r;
  for (int i = 0; i < 8; i++) r.v[i] = a.v[i] + bias;
  return r;
}
BigStruct c_big_struct(BigStruct b) {
  BigStruct r;
  r.a = b.a + 1; r.b = b.b + 2; r.c = b.c + 3; r.d = b.d + 4;
  return r;
}
F2 c_f2_swap(F2 a) { F2 r; r.v[0] = a.v[1]; r.v[1] = a.v[0]; return r; }
F3 c_f3_scale(F3 a, double s) {
  F3 r;
  for (int i = 0; i < 3; i++) r.v[i] = a.v[i] * s;
  return r;
}
F4 c_f4_rev(F4 a) {
  F4 r;
  for (int i = 0; i < 4; i++) r.v[i] = a.v[3 - i];
  return r;
}
double c_f5_sum(F5 a) {
  double s = 0.0;
  for (int i = 0; i < 5; i++) s += a.v[i];
  return s;
}
F5 c_f5_make(double base) {
  F5 r;
  for (int i = 0; i < 5; i++) r.v[i] = base + (double)i;
  return r;
}
IntFloat c_int_float(IntFloat v) {
  IntFloat r; r.a = v.a + 5; r.b = v.b + 1.5; return r;
}
FloatInt c_float_int(FloatInt v) {
  FloatInt r; r.a = v.a + 2.5; r.b = v.b + 6; return r;
}
double c_dot3(F3 a, F3 b) {
  return a.v[0]*b.v[0] + a.v[1]*b.v[1] + a.v[2]*b.v[2];
}
Str c_str_tail(Str s, uint64_t skip) {
  Str r;
  if (skip >= s.len) { r.data = s.data; r.len = 0; return r; }
  r.data = s.data + skip;
  r.len = s.len - skip;
  return r;
}
Named c_named(Named n) {
  Named r;
  r.label = c_str_tail(n.label, 1);
  r.id = n.id * 10;
  return r;
}
StrPair c_str_pair(StrPair p) {
  StrPair r; r.a = p.b; r.b = p.a; return r;
}
StrArr2 c_str_arr2(StrArr2 a) {
  StrArr2 r; r.v[0] = a.v[1]; r.v[1] = a.v[0]; return r;
}
double c_hfa_spill(F3 a, F3 b, F3 c, double d) {
  return (a.v[0] + a.v[1] + a.v[2]) + (b.v[0] + b.v[1] + b.v[2]) +
         (c.v[0] + c.v[1] + c.v[2]) + d;
}
int64_t c_spill_x64(int64_t a, int64_t b, int64_t c, int64_t d, int64_t e,
                    Pair p, int64_t f) {
  return a + b + c + d + e + (int64_t)p.a * 100 + p.b * 10 + f;
}
int64_t c_spill_a64(int64_t a, int64_t b, int64_t c, int64_t d, int64_t e,
                    int64_t f, int64_t g, Pair p, int64_t h) {
  return a + b + c + d + e + f + g + (int64_t)p.a * 100 + p.b * 10 + h;
}
"""

RAW_ABI_EXPECTED = (
    "42\n3\n4\n10\n0110\n107\n27\n0\n27\n31\n"
    "29\n650\n45\n15\n22\n41\n15\n24\n16\n10\n18\n25\n32\n"
    "cdef\nello\n70\nright:left\nbeta/alpha\n55\n1221\n1236\n"
)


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

        for be, args in (("direct", ["--backend=direct"]),
                         ("direct-O2", ["--backend=direct", "-O2"]),
                         ("fast", ["--backend=fast"])):
            exe = tmp / f"abi.{be}"
            proc = run([str(LANG), "build", *args, str(src),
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

        # Extended extern "C" aggregate ABI shapes: packed & unpacked enum
        # leaves, empty structs, zero-length arrays, and aggregates exceeding
        # the old 128-leaf / 64-node static caps.
        ext_src = tmp / "ext_abi.lore"
        ext_c = tmp / "ext_abi.c"
        ext_init = ", ".join(f"Leaf({i}, {i * 2})" for i in range(80))
        ext_src.write_text(
            'enum Color { Red, Green, Blue }\n'
            'enum Val { None, Num(i32), Text(str) }\n'
            'struct ColorWrap { c: Color, bias: i32 }\n'
            'struct BigWrap { v: Val, tail: i32 }\n'
            'struct Empty {}\n'
            'struct WithEmpty { before: i32, e: Empty, after: i64 }\n'
            'struct WithZero { a: i32, z: i32[0], b: i64 }\n'
            'struct Leaf { a: i32, b: i32 }\n'
            'struct Many { items: Leaf[80] }\n'
            'extern "C" fn c_color(w: ColorWrap) -> ColorWrap;\n'
            'extern "C" fn c_bigwrap(w: BigWrap) -> BigWrap;\n'
            'extern "C" fn c_numwrap() -> BigWrap;\n'
            'extern "C" fn c_empty(e: Empty, k: i32) -> i32;\n'
            'extern "C" fn c_with_empty(w: WithEmpty) -> WithEmpty;\n'
            'extern "C" fn c_with_zero(w: WithZero) -> WithZero;\n'
            'extern "C" fn c_many(m: Many) -> Many;\n'
            'fn main() -> i32 {\n'
            '  ColorWrap cw = ColorWrap(Color::Green, 5);\n'
            '  ColorWrap cwr = ColorWrap(Color::Red, 0);\n'
            '  unchecked "cw" { cwr = c_color(cw); }\n'
            '  i32 ctag = 0;\n'
            '  match cwr.c {\n'
            '    Color::Red => { ctag = 0; }\n'
            '    Color::Green => { ctag = 1; }\n'
            '    Color::Blue => { ctag = 2; }\n'
            '  }\n'
            '  print_i32(ctag); print_str(" "); print_i32(cwr.bias); print_nl();\n'
            '  BigWrap bw = BigWrap(Val::Num(41), 3);\n'
            '  BigWrap bwr = BigWrap(Val::None, 0);\n'
            '  unchecked "bw" { bwr = c_bigwrap(bw); }\n'
            '  match bwr.v {\n'
            '    Val::None => { print_str("none"); }\n'
            '    Val::Num(n) => { print_i32(n); }\n'
            '    Val::Text(s) => { print_str(s); }\n'
            '  }\n'
            '  print_str(" "); print_i32(bwr.tail); print_nl();\n'
            '  BigWrap nwr = BigWrap(Val::None, 0);\n'
            '  unchecked "nwr" { nwr = c_numwrap(); }\n'
            '  match nwr.v {\n'
            '    Val::None => { print_str("none"); }\n'
            '    Val::Num(n) => { print_i32(n); }\n'
            '    Val::Text(s) => { print_str(s); }\n'
            '  }\n'
            '  print_str(" "); print_i32(nwr.tail); print_nl();\n'
            '  i32 er = 0;\n'
            '  unchecked "em" { er = c_empty(Empty(), 17); }\n'
            '  print_i32(er); print_nl();\n'
            '  WithEmpty we = WithEmpty(10, Empty(), 200);\n'
            '  WithEmpty wer = WithEmpty(0, Empty(), 0);\n'
            '  unchecked "we" { wer = c_with_empty(we); }\n'
            '  print_i32(wer.before); print_str(" "); print_i64(wer.after); print_nl();\n'
            '  i32[0] z0 = [];\n'
            '  WithZero wz = WithZero(7, z0, 99);\n'
            '  WithZero wzr = WithZero(0, z0, 0);\n'
            '  unchecked "wz" { wzr = c_with_zero(wz); }\n'
            '  print_i32(wzr.a); print_str(" "); print_i64(wzr.b); print_nl();\n'
            f'  Many m = Many([{ext_init}]);\n'
            '  Many mr = m;\n'
            '  unchecked "many" { mr = c_many(m); }\n'
            '  print_i32(mr.items[0].a); print_str(" ");\n'
            '  print_i32(mr.items[0].b); print_str(" ");\n'
            '  print_i32(mr.items[79].a); print_str(" ");\n'
            '  print_i32(mr.items[79].b); print_nl();\n'
            '  return 0;\n'
            '}\n'
        )
        ext_c.write_text(
            '#include <stdint.h>\n'
            'void *memcpy(void *dst, const void *src, unsigned long n) {\n'
            '  volatile unsigned char *d = (volatile unsigned char *)dst;\n'
            '  const unsigned char *s = (const unsigned char *)src;\n'
            '  for (unsigned long i = 0; i < n; i++) d[i] = s[i];\n'
            '  return dst;\n'
            '}\n'
            'typedef struct { const char *data; uint64_t len; } Str;\n'
            'typedef struct { uint64_t c; int32_t bias; } ColorWrap;\n'
            'typedef struct {\n'
            '  int32_t tag;\n'
            '  struct { uint8_t pad; } v0;\n'
            '  struct { int32_t n; } v1;\n'
            '  struct { Str s; } v2;\n'
            '} Val;\n'
            'typedef struct { Val v; int32_t tail; } BigWrap;\n'
            'typedef struct { uint8_t pad; } Empty;\n'
            'typedef struct { int32_t before; Empty e; int64_t after; } WithEmpty;\n'
            'typedef struct { int32_t a; int64_t b; } WithZero;\n'
            'typedef struct { int32_t a; int32_t b; } Leaf;\n'
            'typedef struct { Leaf items[80]; } Many;\n'
            'ColorWrap c_color(ColorWrap w) {\n'
            '  ColorWrap r;\n'
            '  r.c = (w.c + 1u) % 3u;\n'
            '  r.bias = w.bias + 10;\n'
            '  return r;\n'
            '}\n'
            'BigWrap c_bigwrap(BigWrap w) {\n'
            '  BigWrap r;\n'
            '  r.v.tag = 2;\n'
            '  r.v.v0.pad = 0;\n'
            '  r.v.v1.n = 0;\n'
            '  r.v.v2.s.data = "cat";\n'
            '  r.v.v2.s.len = 3;\n'
            '  r.tail = w.tail * 10 + w.v.v1.n;\n'
            '  return r;\n'
            '}\n'
            'BigWrap c_numwrap(void) {\n'
            '  BigWrap r;\n'
            '  r.v.tag = 1;\n'
            '  r.v.v0.pad = 0x5a;\n'
            '  r.v.v1.n = 17;\n'
            '  r.v.v2.s.data = (const char *)1;\n'
            '  r.v.v2.s.len = 123;\n'
            '  r.tail = 19;\n'
            '  return r;\n'
            '}\n'
            'int32_t c_empty(Empty e, int32_t k) { (void)e; return k + 5; }\n'
            'WithEmpty c_with_empty(WithEmpty w) {\n'
            '  WithEmpty r;\n'
            '  r.before = w.before + 1;\n'
            '  r.e.pad = 0;\n'
            '  r.after = w.after + 2;\n'
            '  return r;\n'
            '}\n'
            'WithZero c_with_zero(WithZero w) {\n'
            '  WithZero r;\n'
            '  r.a = w.a + 3;\n'
            '  r.b = w.b + 4;\n'
            '  return r;\n'
            '}\n'
            'Many c_many(Many m) {\n'
            '  Many r;\n'
            '  int32_t s = 0;\n'
            '  for (int i = 0; i < 80; i++) {\n'
            '    r.items[i].a = m.items[79 - i].a;\n'
            '    r.items[i].b = m.items[79 - i].b;\n'
            '    s += r.items[i].a;\n'
            '  }\n'
            '  r.items[0].a = s;\n'
            '  return r;\n'
            '}\n'
        )
        ext_expected = "2 15\ncat 71\n17 19\n22\n11 202\n10 103\n3160 158 0 0\n"
        ext_host_obj = tmp / "ext_abi.host.o"
        proc = run([cc, "-c", "-O1", "-ffreestanding", "-fno-stack-protector",
                    "-fno-builtin", str(ext_c), "-o", str(ext_host_obj)])
        check(proc.returncode == 0, f"cc ext_abi failed: {proc.stderr}")

        ext_llvm = tmp / "ext_abi.llvm"
        proc = run([str(LANG), "build", "--backend=llvm", str(ext_src),
                    str(ext_host_obj), "-o", str(ext_llvm)])
        check(proc.returncode == 0,
              f"llvm ext_abi build failed: {proc.stderr}")
        res = run([str(ext_llvm)])
        check(res.returncode == 0 and res.stdout == ext_expected,
              f"llvm ext_abi output {res.stdout!r} rc={res.returncode}")

        for be, args in (("direct", ["--backend=direct"]),
                         ("direct-O2", ["--backend=direct", "-O2"]),
                         ("fast", ["--backend=fast"])):
            exe = tmp / f"ext_abi.{be}"
            proc = run([str(LANG), "build", *args, str(ext_src),
                        str(ext_host_obj), "-o", str(exe)])
            check(proc.returncode == 0,
                  f"{be} ext_abi build failed: {proc.stderr}")
            res = run([str(exe)])
            check(res.returncode == 0 and res.stdout == ext_expected,
                  f"{be} ext_abi output {res.stdout!r} rc={res.returncode}")

        if have_arm_c:
            ext_arm_obj = tmp / "ext_abi.a64.o"
            proc = run([clang, "--target=aarch64-linux-gnu", "-c", "-O1",
                        "-ffreestanding", "-fno-stack-protector",
                        "-fno-builtin", str(ext_c), "-o", str(ext_arm_obj)])
            if proc.returncode == 0 and ext_arm_obj.exists():
                qemu = shutil.which("qemu-aarch64-static") or shutil.which(
                    "qemu-aarch64")
                for be, args in (("arm64", ["--backend=arm64"]),
                                 ("fast-arm64", ["--backend=fast",
                                                 "--target=aarch64"])):
                    exe = tmp / f"ext_abi.{be}"
                    proc = run([str(LANG), "build", *args, str(ext_src),
                                str(ext_arm_obj), "-o", str(exe)])
                    check(proc.returncode == 0,
                          f"{be} ext_abi build failed: {proc.stderr}")
                    if qemu is not None:
                        res = run([qemu, str(exe)])
                        check(res.returncode == 0 and
                              res.stdout == ext_expected,
                              f"{be} ext_abi output {res.stdout!r} "
                              f"rc={res.returncode}")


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
