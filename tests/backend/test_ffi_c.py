#!/usr/bin/env python3
"""FFI @repr(c), deterministic C header emission, and C layout tests."""
from __future__ import annotations

import json
import shutil
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
LANG = ROOT / "build" / "lang"


def run(cmd: list[str], cwd: Path | None = None) -> subprocess.CompletedProcess[str]:
    return subprocess.run(cmd, cwd=str(cwd if cwd is not None else ROOT),
                          text=True, stdout=subprocess.PIPE,
                          stderr=subprocess.PIPE, timeout=120)


def check(cond: bool, msg: str) -> None:
    if not cond:
        raise AssertionError(msg)


FFI_SRC = """@repr(c)
struct Point { x: i32, y: i64, flag: bool }

@repr(c)
struct Node { next: ptr[Node], value: i32, arr: i32[2] }

@repr(c, u32)
enum Color { Red, Green, Blue }

@repr(c, u32)
enum Maybe { None, Some(i32) }

extern "C" fn c_transform(p: Point) -> Point;
extern "C" fn c_color(c: Color) -> Color;
extern "C" fn c_arr(a: i32[2]) -> i32[2];
extern "C" fn c_str(s: str) -> str;

fn main() -> i32 {
  Point p = Point(7, 9, true);
  Point r = Point(0, 0, false);
  unchecked "call" { r = c_transform(p); }
  print_i32(r.x); print_str(" "); print_i64(r.y); print_str(" ");
  print_i32(r.flag as i32); print_nl();
  Color c = Color::Red;
  Color cr = Color::Red;
  unchecked "color" { cr = c_color(c); }
  i32 tag = 0;
  match cr {
    Color::Red => { tag = 0; }
    Color::Green => { tag = 1; }
    Color::Blue => { tag = 2; }
  }
  print_i32(tag); print_nl();
  i32[2] a = [3, 4];
  i32[2] ar = [0, 0];
  unchecked "arr" { ar = c_arr(a); }
  print_i32(ar[0]); print_str(" "); print_i32(ar[1]); print_nl();
  str tail = "";
  unchecked "str" { tail = c_str("hello"); }
  print_str(tail); print_nl();
  return 0;
}
"""

HOST_C = """#include "ffi.h"
#include <stddef.h>
_Static_assert(sizeof(Point) == 24, "Point size");
_Static_assert(offsetof(Point, x) == 0, "Point.x");
_Static_assert(offsetof(Point, y) == 8, "Point.y");
_Static_assert(offsetof(Point, flag) == 16, "Point.flag");
_Static_assert(sizeof(Color) == 8, "Color size");
_Static_assert(offsetof(Color, tag) == 0, "Color.tag");
_Static_assert(offsetof(Color, v2) == 6, "Color.v2");
_Static_assert(sizeof(Maybe) == 12, "Maybe size");
_Static_assert(offsetof(Maybe, v1) == 8, "Maybe.v1");
_Static_assert(sizeof(LangArray_i32_2) == 8, "Array wrapper");
Point c_transform(Point p) {
  Point r; r.x = p.x * 2; r.y = p.y + 1; r.flag = !p.flag; return r;
}
Color c_color(Color c) {
  (void)c;
  Color r; r.tag = 2; r.v0._empty = 0; r.v1._empty = 0; r.v2._empty = 0;
  return r;
}
LangArray_i32_2 c_arr(LangArray_i32_2 a) {
  LangArray_i32_2 r; r.v[0] = a.v[1]; r.v[1] = a.v[0]; return r;
}
LangStr c_str(LangStr s) {
  LangStr r; r.data = s.data + 1; r.len = s.len - 1; return r;
}
"""

EXPECTED_OUT = "14 10 0\n2\n4 3\nello\n"


def test_header_and_repr_c_roundtrip() -> None:
    cc = shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
    check(cc is not None, "C compiler is required for FFI layout tests")
    with tempfile.TemporaryDirectory(prefix="lang-ffi-c-") as td:
        tmp = Path(td)
        src = tmp / "ffi.lore"
        src.write_text(FFI_SRC)
        header = tmp / "ffi.h"
        proc = run([str(LANG), "build", "--emit=c-header", str(src),
                    "-o", str(header)])
        check(proc.returncode == 0,
              f"emit c-header failed: {proc.stdout}{proc.stderr}")
        h1 = header.read_bytes()
        check(b"typedef struct Point Point;" in h1, "missing Point typedef")
        check(b"typedef struct LangArray_i32_2" in h1, "missing array wrapper")
        check(b"LORE_FFI_HEADER_H" in h1, "missing include guard")
        check(h1.count(b"typedef struct LangArray_i32_2") == 1,
              "duplicate array wrapper typedef")
        # Deterministic across repeated runs and different working directories.
        p2 = run([str(LANG), "build", "--emit=c-header", str(src)])
        p3 = run([str(LANG), "build", "--emit=c-header", str(src)], cwd=tmp)
        check(p2.returncode == 0 and p3.returncode == 0,
              f"stdout c-header failed: {p2.stderr}{p3.stderr}")
        check(p2.stdout == p3.stdout, "c-header output depends on cwd")
        check(p2.stdout.encode() == h1, "c-header stdout/-o differ")

        host_c = tmp / "host.c"
        host_c.write_text(HOST_C)
        host_o = tmp / "host.o"
        proc = run([cc, "-std=c11", "-O1", "-ffreestanding",
                    "-fno-stack-protector", f"-I{tmp}", "-c", str(host_c),
                    "-o", str(host_o)])
        check(proc.returncode == 0, f"C host compile failed: {proc.stderr}")

        for name, flags in (("direct", ["--backend=direct"]),
                            ("llvm", ["--backend=llvm"])):
            exe = tmp / f"ffi.{name}"
            proc = run([str(LANG), "build", *flags, str(src), str(host_o),
                        "-o", str(exe)])
            check(proc.returncode == 0,
                  f"{name} FFI build failed: {proc.stdout}{proc.stderr}")
            res = run([str(exe)])
            check(res.returncode == 0,
                  f"{name} FFI run rc={res.returncode}: {res.stderr}")
            check(res.stdout == EXPECTED_OUT,
                  f"{name} FFI output {res.stdout!r} != {EXPECTED_OUT!r}")


COMPACT_SRC = """@repr(c)
struct Fixed { flag: bool, y: i64, x: i32 }
struct Plain { flag: bool, y: i64, x: i32 }
fn main() -> i32 {
  Fixed f = Fixed(true, 1, 2);
  Plain p = Plain(false, 3, 4);
  return f.x + p.x;
}
"""


def test_repr_c_ignores_compact_layout_reorder() -> None:
    with tempfile.TemporaryDirectory(prefix="lang-repr-compact-") as td:
        tmp = Path(td)
        src = tmp / "compact.lore"
        src.write_text(COMPACT_SRC)
        proc = run([str(LANG), "build", "--layout=compact", "--emit=ir-json",
                    str(src)])
        check(proc.returncode == 0,
              f"compact ir-json failed: {proc.stdout}{proc.stderr}")
        doc = json.loads(proc.stdout)
        orders = {}
        for ty in doc["types"]:
            if ty.get("name") in ("Fixed", "Plain"):
                orders[ty["name"]] = [f["name"] for f in ty.get("fields", [])]
        check(orders.get("Fixed") == ["flag", "y", "x"],
              f"@repr(c) struct was reordered: {orders.get('Fixed')}")
        check(orders.get("Plain") == ["y", "x", "flag"],
              f"plain struct was not compacted: {orders.get('Plain')}")


def main() -> int:
    test_header_and_repr_c_roundtrip()
    test_repr_c_ignores_compact_layout_reorder()
    print("test_ffi_c: OK")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
