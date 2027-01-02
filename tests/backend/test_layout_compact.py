#!/usr/bin/env python3
"""Compact layout: narrow fields/arrays, wide/niche enums, traps, and parity."""
from __future__ import annotations

import json
import re
import shutil
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
LANG = ROOT / "build" / "lang"

MAIN_SOURCE = """\
copy struct Mixed {
  a: u8,
  b: i16,
  c: i8,
  d: u16,
  e: i32,
  f: bool,
  g: i64,
}
struct Pinned { a: i8, b: u16, c: i32 }
enum Color { Red, Green, Blue }
enum OptU8 { None, Some(u8) }
enum OptI16 { No, Yes(i16) }
enum SingleWide { Only(i64) }
enum HandleOpt { Empty, Full(Box[i32]) }
enum Big { Left(i64), Right(i64) }
enum FloatEn { F(f64) }
enum Text { Empty, Word(str) }

fn take(m: Mixed) -> i64 {
  return (m.a as i64) + (m.b as i64) + (m.c as i64) + (m.d as i64)
       + (m.e as i64) + (m.f as i64) + m.g;
}

fn touch(mut p: Pinned) -> i32 {
  view mut i8 va = &mut p.a;
  *va = -5i8;
  view mut u16 vb = &mut p.b;
  *vb = 65000u16;
  return (p.a as i32) + (p.b as i32) + p.c;
}

fn main() -> i32 {
  Mixed m = Mixed(250, -1234, -7, 65530, -99999, true, 5000000000i64);
  print_i64(take(m)); print_nl();
  Mixed n = m;
  n.a = 1;
  n.b = -2;
  n.c = -3;
  n.d = 4;
  n.e = -5;
  n.f = false;
  print_i64(take(n)); print_nl();
  Mixed[2] arr = [m, n];
  arr[1].a = 9;
  print_i64(take(arr[0]) + take(arr[1])); print_nl();
  i8[4] bytes = [-127i8, -1i8, 0i8, 127i8];
  bytes[2] = bytes[0] + bytes[3];
  u16[3] halves = [65535u16, 1u16, 40000u16];
  halves[1] = halves[0] - halves[2];
  i8[9] more = [1i8, 2i8, 3i8, 4i8, 5i8, 6i8, 7i8, 8i8, 9i8];
  print_i32((bytes[0] as i32) + (bytes[1] as i32) +
            (bytes[2] as i32) + (bytes[3] as i32)); print_nl();
  print_i32((halves[0] as i32) + (halves[1] as i32) +
            (halves[2] as i32)); print_nl();
  print_i32(more[8] as i32); print_nl();
  Pinned p = Pinned(-1i8, 2u16, 3);
  print_i32(touch(p)); print_nl();
  Color col = Color::Green;
  match col {
    Color::Red => { print_i32(1); },
    Color::Green => { print_i32(2); },
    Color::Blue => { print_i32(3); },
  }
  print_nl();
  OptU8 a = OptU8::Some(200u8);
  match a {
    OptU8::None => { print_i32(-1); },
    OptU8::Some(v) => { print_i32(v as i32); },
  }
  print_nl();
  OptI16 b = OptI16::Yes(-30000i16);
  match b {
    OptI16::No => { print_i32(-2); },
    OptI16::Yes(v) => { print_i32(v as i32); },
  }
  print_nl();
  SingleWide w = SingleWide::Only(-1234567890123i64);
  match w { SingleWide::Only(v) => { print_i64(v); }, }
  print_nl();
  Box[i32] bx = box(42);
  HandleOpt h = HandleOpt::Full(bx);
  match h {
    HandleOpt::Empty => { print_i32(-3); },
    HandleOpt::Full(v) => { print_i32(*v); },
  }
  print_nl();
  HandleOpt z = HandleOpt::Empty;
  match z {
    HandleOpt::Empty => { print_i32(7); },
    HandleOpt::Full(v) => { print_i32(*v); },
  }
  print_nl();
  Big bg = Big::Left(-1234567890123i64);
  match bg {
    Big::Left(v) => { print_i64(v); },
    Big::Right(_) => { print_i64(0i64); },
  }
  print_nl();
  FloatEn fe = FloatEn::F(3.5);
  match fe { FloatEn::F(v) => { print_i32(v as i32); }, }
  print_nl();
  Text tx = Text::Word("layout");
  match tx {
    Text::Empty => { print_i32(0); },
    Text::Word(s) => { print_i32(str_len(s) as i32); },
  }
  print_nl();
  box_free(bx);
  return 0;
}
"""

EXPECTED_OUT = (
    "4999964541\n"
    "4999999995\n"
    "9999964544\n"
    "-1\n"
    "131070\n"
    "9\n"
    "64998\n"
    "2\n"
    "200\n"
    "-30000\n"
    "-1234567890123\n"
    "42\n"
    "7\n"
    "-1234567890123\n"
    "3\n"
    "6\n"
)


def run(cmd: list[str], timeout: int = 60) -> subprocess.CompletedProcess[str]:
    return subprocess.run(cmd, cwd=str(ROOT), text=True,
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                          timeout=timeout)


def check(cond: bool, msg: str) -> None:
    if not cond:
        raise AssertionError(msg)


def build(tmp: Path, name: str, src: Path, flags: list[str]) -> Path:
    exe = tmp / name
    proc = run([str(LANG), "build", "--no-cache", *flags, str(src),
                "-o", str(exe)])
    check(proc.returncode == 0,
          f"build {name} failed: {proc.stdout}{proc.stderr}")
    return exe


def run_backend(tmp: Path, name: str, src: Path, flags: list[str],
                qemu: str | None) -> subprocess.CompletedProcess[str]:
    if name.startswith("arm64") or name.startswith("fastarm"):
        if qemu is None:
            return subprocess.CompletedProcess([], 0, "", "")
        pie = tmp / f"{name}.pie"
        proc = run([str(LANG), "build", "--no-cache", *flags,
                    "--emit=pie", str(src), "-o", str(pie)])
        check(proc.returncode == 0,
              f"build {name} failed: {proc.stdout}{proc.stderr}")
        return run([qemu, str(pie)])
    exe = build(tmp, name, src, flags)
    return run([str(exe)])


def test_parity_and_metadata(tmp: Path, src: Path) -> None:
    vm = run([str(LANG), "run", "--layout=compact", str(src)])
    check(vm.returncode == 0, f"VM compact run failed: {vm.stderr}")
    check(vm.stdout == EXPECTED_OUT,
          f"VM compact output mismatch:\n{vm.stdout!r}\n!=\n{EXPECTED_OUT!r}")
    vm_decl = run([str(LANG), "run", str(src)])
    check(vm_decl.returncode == 0 and vm_decl.stdout == vm.stdout,
          "VM semantics must be layout-independent")

    qemu = shutil.which("qemu-aarch64-static") or shutil.which("qemu-aarch64")
    has_clang = shutil.which("clang") is not None
    variants: list[tuple[str, list[str]]] = [
        ("direct", ["-O0", "--layout=compact", "--backend=direct"]),
        ("fast", ["-O0", "--layout=compact", "--backend=fast"]),
    ]
    if qemu is not None:
        variants.append(
            ("arm64", ["-O0", "--layout=compact", "--backend=arm64"]))
        variants.append(
            ("fastarm", ["-O0", "--layout=compact", "--backend=fast",
                         "--target=aarch64"]))
    if has_clang:
        variants.append(
            ("llvm", ["-O0", "--layout=compact", "--backend=llvm"]))
    for name, flags in variants:
        res = run_backend(tmp, name, src, flags, qemu)
        check(res.returncode == 0,
              f"{name} compact run rc={res.returncode}: {res.stderr}")
        check(res.stdout == vm.stdout,
              f"{name} compact parity mismatch: {res.stdout!r} != {vm.stdout!r}")

    dwarfdump = shutil.which("llvm-dwarfdump")
    if dwarfdump is not None:
        exe_paths = [tmp / n for n in ("direct", "fast", "llvm")]
        exe_paths.append(tmp / "arm64.pie")
        exe_paths.append(tmp / "fastarm.pie")
        checked = 0
        for exe in exe_paths:
            if not exe.exists():
                continue
            v = run([dwarfdump, "--verify", str(exe)])
            check(v.returncode == 0,
                  f"{exe.name}: llvm-dwarfdump --verify failed: "
                  f"{v.stdout}{v.stderr}")
            di = run([dwarfdump, "--debug-info", str(exe)])
            check(di.returncode == 0,
                  f"{exe.name}: llvm-dwarfdump failed: {di.stderr}")
            start = di.stdout.find('DW_AT_name\t("Mixed")')
            check(start >= 0, f"{exe.name}: DWARF missing Mixed type")
            seg = di.stdout[start:start + 1400]
            for pattern in (
                r'DW_AT_byte_size\t\((?:24|0x18)\)',
                r'DW_AT_name\t\("g"\)',
                r'DW_AT_name\t\("e"\)',
                r'DW_AT_name\t\("b"\)',
                r'DW_AT_type\t\(0x',
                r'"i16"\)',
                r'"u16"\)',
                r'"i8"\)',
                r'"u8"\)',
                r'DW_AT_data_member_location\t\((?:12|0x0c)\)',
                r'DW_AT_data_member_location\t\((?:14|0x0e)\)',
                r'DW_AT_data_member_location\t\((?:16|0x10)\)',
                r'DW_AT_data_member_location\t\((?:17|0x11)\)',
                r'DW_AT_data_member_location\t\((?:18|0x12)\)',
            ):
                check(re.search(pattern, seg) is not None,
                      f"{exe.name}: DWARF Mixed missing {pattern!r}: "
                      f"{seg[:500]!r}")
            checked += 1
        check(checked >= 3,
              f"DWARF checks did not cover native/LLVM outputs: {checked}")

    decl_json = tmp / "decl.ir.json"
    comp_json = tmp / "compact.ir.json"
    comp_json2 = tmp / "compact2.ir.json"
    for out, flags in ((decl_json, []), (comp_json, ["--layout=compact"]),
                       (comp_json2, ["--layout=compact"])):
        p = run([str(LANG), "build", "--no-cache", "-O0",
                 "--emit=ir-json", *flags, str(src), "-o", str(out)])
        check(p.returncode == 0, f"emit ir-json failed: {p.stdout}{p.stderr}")
    check(comp_json.read_bytes() == comp_json2.read_bytes(),
          "compact IR JSON must be deterministic")
    check(comp_json.read_bytes() != decl_json.read_bytes(),
          "compact IR JSON must differ from declaration layout")

    comp = json.loads(comp_json.read_text(encoding="utf-8"))
    decl = json.loads(decl_json.read_text(encoding="utf-8"))
    types = {t["name"]: t for t in comp["types"] if t.get("name")}
    dtypes = {t["name"]: t for t in decl["types"] if t.get("name")}
    mixed = types["Mixed"]
    fields = {f["name"]: f for f in mixed["fields"]}
    expected_cw = {"a": 1, "b": 2, "c": 1, "d": 2, "e": None,
                   "f": None, "g": None}
    for name, width in expected_cw.items():
        got = fields[name].get("compact_width")
        check(got == width,
              f"Mixed.{name} compact_width {got!r} != {width!r}")
    order = [f["name"] for f in mixed["fields"]]
    check(order == ["g", "e", "b", "d", "a", "c", "f"],
          f"Mixed compact field order unexpected: {order}")
    check(mixed["layout_size"] == 24 and mixed["layout_align"] == 8,
          f"Mixed compact layout size/align mismatch: {mixed}")
    check(mixed["field_offsets"] == [0, 8, 12, 14, 16, 17, 18],
          f"Mixed compact field offsets mismatch: {mixed['field_offsets']}")
    check(dtypes["Mixed"]["layout_valid"] == 0,
          "declaration layout must not emit compact layout metadata")
    check(mixed["native_words"] == 3,
          f"Mixed native words {mixed['native_words']} != 3")
    nwidths = {}
    for f in mixed["native_fields"]:
        w = f["width"]
        check(f["offset"] % w == 0,
              f"unaligned native slot override: {f}")
        nwidths[w] = nwidths.get(w, 0) + 1
    check(nwidths.get(1) == 3 and nwidths.get(2) == 2 and
          nwidths.get(4) == 1 and nwidths.get(8) == 1,
          f"Mixed native widths mismatch: {nwidths}")
    check(types["Pinned"]["fields"][0].get("compact_width") is None,
          "address-taken i8 field must stay pinned at full width")

    array_by_shape = {
        (t["elem"], t["len"]): t for t in comp["types"]
        if t["kind"] == 8
    }
    i8_arr = array_by_shape.get((2, 4))
    u16_arr = array_by_shape.get((4, 3))
    i8_9 = array_by_shape.get((2, 9))
    check(i8_arr is not None and i8_arr.get("compact_elem_width") == 1 and
          i8_arr.get("native_elem_width") == 1,
          f"i8[4] array narrow metadata mismatch: {i8_arr}")
    check(u16_arr is not None and u16_arr.get("compact_elem_width") == 2 and
          u16_arr.get("native_elem_width") == 2,
          f"u16[3] array narrow metadata mismatch: {u16_arr}")
    check(i8_9 is not None and i8_9.get("compact_elem_width") == 1,
          f"i8[9] array narrow metadata mismatch: {i8_9}")

    check(types["Color"]["enum_packing"] == 1,
          "Color must use bool niche packing")
    check(types["OptU8"]["enum_packing"] == 3 and
          types["OptU8"]["enum_payload_bits"] == 8,
          "OptU8 must use 8-bit field packing")
    check(types["OptI16"]["enum_packing"] == 3 and
          types["OptI16"]["enum_payload_bits"] == 16,
          "OptI16 must use 16-bit field packing")
    check(types["SingleWide"]["enum_packing"] == 3 and
          types["SingleWide"]["enum_payload_bits"] == 64,
          "SingleWide must use wide 64-bit field packing")
    check(types["HandleOpt"]["enum_packing"] == 4 and
          types["HandleOpt"].get("enum_niche_nullary") == 0 and
          types["HandleOpt"].get("enum_niche_payload") == 1,
          "HandleOpt must use null-handle niche64 packing")
    for fallback in ("Big", "FloatEn", "Text"):
        check(types[fallback]["enum_packing"] == 0,
              f"{fallback} must fall back to heap enum layout")


def test_traps_and_negatives(tmp: Path) -> None:
    bounds_src = tmp / "bounds.lore"
    bounds_src.write_text(
        "fn main() -> i32 {\n"
        "  i8[2] xs = [1i8, 2i8];\n"
        "  i32 i = 2;\n"
        "  return xs[i] as i32;\n"
        "}\n", encoding="utf-8")
    cast_src = tmp / "cast.lore"
    cast_src.write_text(
        "fn main() -> i32 {\n"
        "  i32 n = 300;\n"
        "  u8 b = n as u8;\n"
        "  return b as i32;\n"
        "}\n", encoding="utf-8")
    qemu = shutil.which("qemu-aarch64-static") or shutil.which("qemu-aarch64")
    has_clang = shutil.which("clang") is not None
    trap_variants: list[tuple[str, list[str]]] = [
        ("direct", ["-O0", "--layout=compact", "--backend=direct"]),
        ("fast", ["-O0", "--layout=compact", "--backend=fast"]),
    ]
    if qemu is not None:
        trap_variants.append(
            ("arm64", ["-O0", "--layout=compact", "--backend=arm64"]))
    if has_clang:
        trap_variants.append(
            ("llvm", ["-O0", "--layout=compact", "--backend=llvm"]))
    for src, code in ((bounds_src, "R0001"), (cast_src, "R0002")):
        vm = run([str(LANG), "run", "--layout=compact", str(src)])
        check(vm.returncode == 101 and code in vm.stderr,
              f"VM trap mismatch for {src.name}: rc={vm.returncode} "
              f"err={vm.stderr!r}")
        for name, flags in trap_variants:
            res = run_backend(tmp, f"trap_{src.stem}_{name}", src, flags,
                              qemu)
            check(res.returncode == 101 and code in res.stderr,
                  f"{name} trap mismatch for {src.name}: rc={res.returncode} "
                  f"err={res.stderr!r}")

    uninit_src = tmp / "uninit.lore"
    uninit_src.write_text(
        "fn main() -> i32 { i32 x; return x; }\n", encoding="utf-8")
    d = run([str(LANG), "build", "--no-cache", "--layout=decl", str(uninit_src),
             "-o", str(tmp / "uninit_decl")])
    c = run([str(LANG), "build", "--no-cache", "--layout=compact",
             str(uninit_src), "-o", str(tmp / "uninit_compact")])
    check(d.returncode != 0 and c.returncode != 0 and
          "E0001" in c.stdout + c.stderr and
          "E0001" in d.stdout + d.stderr,
          "uninitialized local must fail closed in both layouts")

    own_src = tmp / "ownership.lore"
    own_src.write_text(
        "fn main() -> i32 {\n"
        "  Box[i32] b = box(1);\n"
        "  Box[i32] c = b;\n"
        "  box_free(c);\n"
        "  box_free(b);\n"
        "  return 0;\n"
        "}\n", encoding="utf-8")
    # Ownership rejection is engine-independent: check/own report E0301 on
    # the native default path without needing the legacy VM run engine.
    oc = run([str(LANG), "check", str(own_src)])
    oo = run([str(LANG), "own", str(own_src)])
    check(oc.returncode == 1 and oo.returncode == 1 and
          "E0301" in oc.stderr and "E0301" in oo.stderr,
          f"ownership error must be reported consistently: "
          f"check={oc.returncode}/{oc.stderr!r} "
          f"own={oo.returncode}/{oo.stderr!r}")

    riscv_src = tmp / "riscv_struct.lore"
    riscv_src.write_text(
        "struct S { a: i32, b: i32 }\n"
        "fn main() -> i32 { S s = S(1, 2); return s.a + s.b; }\n",
        encoding="utf-8")
    rv = run([str(LANG), "build", "--no-cache", "-O0", "--layout=compact",
              "--backend=riscv64", "--emit=elf",
              "-o", str(tmp / "riscv_struct"), str(riscv_src)])
    check(rv.returncode != 0 and "not supported" in rv.stderr,
          f"RISC-V aggregate layout must fail closed: rc={rv.returncode} "
          f"err={rv.stderr!r}")


def main() -> int:
    with tempfile.TemporaryDirectory(prefix="lang-layout-compact-") as td:
        tmp = Path(td)
        src = tmp / "layout_compact.lore"
        src.write_text(MAIN_SOURCE, encoding="utf-8")
        test_parity_and_metadata(tmp, src)
        test_traps_and_negatives(tmp)
    print("compact layout backend tests: OK")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
