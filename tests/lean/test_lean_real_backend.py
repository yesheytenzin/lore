#!/usr/bin/env python3
"""Differential tests for the bounded verified Lean x86-64 production backend.

For each fixture this:
  * builds the native reference executable with `lang build --backend=direct`;
  * emits real IR JSON with `lang build --emit=ir-json`;
  * runs `proofs/lean/RealBackendX64.lean`, which parses the JSON, validates it
    against the formal extended IR contract plus the bounded x86-64 support
    gate, emits a static ELF64 executable directly as raw bytes (no cc/as/ld),
    and self-checks the ELF64 structure before writing it;
  * executes the Lean-emitted ELF natively and compares stdout, stderr (or
    first trap diagnostic line), and exit status against the direct backend.

It also checks malformed/stack-ill-typed/unsupported IR rejection, ELF64
header/program-header invariants, and emission with an empty PATH so no
external assembler/linker/compiler can be invoked for the emitted artifact.
"""
from __future__ import annotations

import json
import os
from pathlib import Path
import shutil
import stat
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
PROOFS_LEAN = ROOT / "proofs" / "lean"
DEFAULT_LANG = Path("/home/tenz/development/lore/build/lang")
LANG = Path(
    os.environ.get("LANG_BIN")
    or (ROOT / "build" / "lang" if (ROOT / "build" / "lang").exists()
        else DEFAULT_LANG)
)
LEAN = shutil.which("lean")

IRJSON = PROOFS_LEAN / "IrJson.lean"
SEMANTICS_EXTENDED = PROOFS_LEAN / "SemanticsExtended.lean"
SAFETY_EXTENDED = PROOFS_LEAN / "SafetyExtended.lean"
VALIDATE_EXTENDED_CORE = PROOFS_LEAN / "ValidateExtendedCore.lean"
AGGREGATE_SEMANTICS = PROOFS_LEAN / "AggregateSemantics.lean"
AGGREGATE_SAFETY = PROOFS_LEAN / "AggregateSafety.lean"
VALIDATE_AGGREGATE_CORE = PROOFS_LEAN / "ValidateAggregateCore.lean"
MEMORY_IR_SEMANTICS = PROOFS_LEAN / "MemoryIrSemantics.lean"
MEMORY_IR_SAFETY = PROOFS_LEAN / "MemoryIrSafety.lean"
VALIDATE_MEMORY_CORE = PROOFS_LEAN / "ValidateMemoryCore.lean"
ELFX64_CORE = PROOFS_LEAN / "ElfX64Core.lean"
REAL_BACKEND = PROOFS_LEAN / "RealBackendX64.lean"


def run(cmd, **kw):
    return subprocess.run(cmd, text=True, stdout=subprocess.PIPE,
                          stderr=subprocess.PIPE, **kw)


def check(cond, msg):
    if not cond:
        raise AssertionError(msg)


def lean_env() -> dict[str, str]:
    env = os.environ.copy()
    env["LEAN_PATH"] = str(PROOFS_LEAN)
    return env


def prepare_lean() -> None:
    deps = (
        (IRJSON, PROOFS_LEAN / "IrJson.olean"),
        (SEMANTICS_EXTENDED, PROOFS_LEAN / "SemanticsExtended.olean"),
        (SAFETY_EXTENDED, PROOFS_LEAN / "SafetyExtended.olean"),
        (VALIDATE_EXTENDED_CORE, PROOFS_LEAN / "ValidateExtendedCore.olean"),
        (AGGREGATE_SEMANTICS, PROOFS_LEAN / "AggregateSemantics.olean"),
        (AGGREGATE_SAFETY, PROOFS_LEAN / "AggregateSafety.olean"),
        (VALIDATE_AGGREGATE_CORE, PROOFS_LEAN / "ValidateAggregateCore.olean"),
        (MEMORY_IR_SEMANTICS, PROOFS_LEAN / "MemoryIrSemantics.olean"),
        (MEMORY_IR_SAFETY, PROOFS_LEAN / "MemoryIrSafety.olean"),
        (VALIDATE_MEMORY_CORE, PROOFS_LEAN / "ValidateMemoryCore.olean"),
        (ELFX64_CORE, PROOFS_LEAN / "ElfX64Core.olean"),
    )
    for src, olean in deps:
        if olean.exists() and olean.stat().st_mtime >= src.stat().st_mtime:
            continue
        p = run([LEAN, "-o", olean.name, src.name], cwd=PROOFS_LEAN,
                env=lean_env())
        check(p.returncode == 0,
              f"compiling {src.name} failed: {p.stderr}\n{p.stdout}")
    p = run([LEAN, REAL_BACKEND.name], cwd=PROOFS_LEAN, env=lean_env())
    check(p.returncode == 0,
          f"checking RealBackendX64.lean failed: {p.stderr}\n{p.stdout}")


def first_line(text: str) -> str:
    return text.splitlines()[0] if text.splitlines() else ""


def emit_ir(src_path: Path, json_path: Path) -> str:
    p = run([str(LANG), "build", "--emit=ir-json", str(src_path),
             "-o", str(json_path)])
    check(p.returncode == 0, f"ir-json failed for {src_path}: {p.stderr}")
    return json_path.read_text(encoding="utf-8")


def emit_elf(json_path: Path, elf_path: Path, *, isolated_path: bool = False):
    env = lean_env()
    if isolated_path:
        env["PATH"] = "/nonexistent"
    p = run([LEAN, "--run", REAL_BACKEND.name, "--",
             "--input", str(json_path), "--output", str(elf_path)],
            cwd=PROOFS_LEAN, env=env)
    return p


def verify_elf(elf_path: Path) -> None:
    data = elf_path.read_bytes()
    check(data[:4] == b"\x7fELF", "bad ELF magic")
    check(data[4] == 2, "not ELF64")
    check(data[5] == 1, "not little-endian")
    check(data[6] == 1, "bad EI_VERSION")
    e_type = int.from_bytes(data[16:18], "little")
    e_machine = int.from_bytes(data[18:20], "little")
    e_version = int.from_bytes(data[20:24], "little")
    e_entry = int.from_bytes(data[24:32], "little")
    e_phoff = int.from_bytes(data[32:40], "little")
    e_ehsize = int.from_bytes(data[52:54], "little")
    e_phentsize = int.from_bytes(data[54:56], "little")
    e_phnum = int.from_bytes(data[56:58], "little")
    check(e_type == 2, f"expected ET_EXEC, got {e_type}")
    check(e_machine == 62, f"expected EM_X86_64, got {e_machine}")
    check(e_version == 1, f"bad e_version {e_version}")
    check(e_entry != 0, "zero entry point")
    check(e_ehsize == 64 and e_phentsize == 56 and e_phnum == 2,
          f"unexpected header sizes: {e_ehsize}/{e_phentsize}/{e_phnum}")
    check(e_phoff == 64, f"unexpected e_phoff {e_phoff}")
    check(e_phoff + e_phnum * e_phentsize <= len(data),
          "program table extends past file")
    segments = []
    entry_in_rx = False
    for i in range(e_phnum):
        off = e_phoff + i * e_phentsize
        p_type = int.from_bytes(data[off:off + 4], "little")
        p_flags = int.from_bytes(data[off + 4:off + 8], "little")
        p_offset = int.from_bytes(data[off + 8:off + 16], "little")
        p_vaddr = int.from_bytes(data[off + 16:off + 24], "little")
        p_filesz = int.from_bytes(data[off + 32:off + 40], "little")
        p_memsz = int.from_bytes(data[off + 40:off + 48], "little")
        p_align = int.from_bytes(data[off + 48:off + 56], "little")
        check(p_type == 1, f"phdr {i} is not PT_LOAD")
        check((p_flags & 1) == 0 or (p_flags & 2) == 0,
              "W^X violation: segment is writable and executable")
        check(p_flags in (5, 6), f"unexpected PT_LOAD flags {p_flags}")
        check(p_align == 0x1000, f"unexpected PT_LOAD align {p_align}")
        check(p_offset % p_align == p_vaddr % p_align,
              "PT_LOAD offset/vaddr not page-congruent")
        check(p_filesz <= p_memsz, "PT_LOAD memsz < filesz")
        check(p_offset + p_filesz <= len(data),
              "PT_LOAD extends past end of file")
        if (p_flags & 1) and p_vaddr <= e_entry < p_vaddr + p_memsz:
            entry_in_rx = True
        segments.append((p_flags, p_offset, p_vaddr, p_filesz, p_memsz))
    flags = [s[0] for s in segments]
    check(flags == [5, 6], f"expected RX then RW PT_LOAD, got {flags}")
    check(entry_in_rx, f"entry {e_entry:#x} not inside RX segment")
    readelf = shutil.which("readelf")
    if readelf:
        p = run([readelf, "-W", "-l", str(elf_path)])
        check(p.returncode == 0, f"readelf failed: {p.stderr}")
        check("R E" in p.stdout and "RW " in p.stdout,
              "readelf missing RX/RW segments")
        check("LOAD" in p.stdout, "readelf shows no LOAD segment")


def build_and_run_case(tmp: Path, name: str, source: str,
                       trap: bool = False,
                       expected_stdout: str | None = None,
                       isolated_path: bool = False):
    case_dir = tmp / name
    case_dir.mkdir(parents=True, exist_ok=True)
    src = case_dir / f"{name}.lore"
    src.write_text(source, encoding="utf-8")

    direct_bin = case_dir / f"{name}.direct"
    p = run([str(LANG), "build", "--backend=direct", str(src),
             "-o", str(direct_bin)])
    check(p.returncode == 0, f"{name}: direct build failed: {p.stderr}")

    json_path = case_dir / f"{name}.json"
    elf_path = case_dir / f"{name}.elf"
    emit_ir(src, json_path)
    p = emit_elf(json_path, elf_path, isolated_path=isolated_path)
    check(p.returncode == 0, f"{name}: Lean backend failed: {p.stderr}")
    check(elf_path.exists(), f"{name}: backend did not write ELF")
    verify_elf(elf_path)
    elf_path.chmod(elf_path.stat().st_mode | stat.S_IXUSR |
                   stat.S_IXGRP | stat.S_IXOTH)

    pd = run([str(direct_bin)])
    pl = run([str(elf_path)])
    if expected_stdout is not None:
        check(pd.stdout == expected_stdout,
              f"{name}: direct stdout mismatch: {pd.stdout!r}")
        check(pl.stdout == expected_stdout,
              f"{name}: lean stdout mismatch: {pl.stdout!r}")
    check(pl.returncode == pd.returncode,
          f"{name}: exit mismatch direct={pd.returncode} lean={pl.returncode}\n"
          f"direct stderr={pd.stderr!r}\nlean stderr={pl.stderr!r}")
    check(pl.stdout == pd.stdout,
          f"{name}: stdout mismatch\n direct={pd.stdout!r}\n lean={pl.stdout!r}")
    if trap:
        check(pd.returncode != 0, f"{name}: expected direct trap")
        check(first_line(pl.stderr) == first_line(pd.stderr),
              f"{name}: trap diagnostic mismatch\n"
              f" direct={pd.stderr!r}\n lean={pl.stderr!r}")
    else:
        check(pl.stderr == pd.stderr,
              f"{name}: stderr mismatch\n direct={pd.stderr!r}\n lean={pl.stderr!r}")
    return json_path


HELLO = r'''
fn main() -> i32 {
  print_str("hello, real lean x64!");
  print_nl();
  print_str("");
  print_nl();
  return 0;
}
'''

ARITH = r'''
fn add(a: i32, b: i32) -> i32 { return a + b; }
fn sub(a: i32, b: i32) -> i32 { return a - b; }
fn mul(a: i32, b: i32) -> i32 { return a * b; }
fn dv(a: i32, b: i32) -> i32 { return a / b; }
fn md(a: i32, b: i32) -> i32 { return a % b; }
fn neg(a: i32) -> i32 { return -a; }
fn bn(a: i32) -> i32 { return ~a; }
fn band(a: i32, b: i32) -> i32 { return a & b; }
fn bor(a: i32, b: i32) -> i32 { return a | b; }
fn bxor(a: i32, b: i32) -> i32 { return a ^ b; }
fn shl(a: i32, b: i32) -> i32 { return a << b; }
fn shr(a: i32, b: i32) -> i32 { return a >> b; }
fn lt(a: i32, b: i32) -> bool { return a < b; }
fn ge(a: i32, b: i32) -> bool { return a >= b; }
fn eq(a: i32, b: i32) -> bool { return a == b; }
fn main() -> i32 {
  print_i32(add(-7, 3)); print_nl();
  print_i32(sub(-7, 3)); print_nl();
  print_i32(mul(-7, 3)); print_nl();
  print_i32(dv(-7, 3)); print_nl();
  print_i32(md(-7, 3)); print_nl();
  print_i32(neg(7)); print_nl();
  print_i32(bn(0)); print_nl();
  print_i32(band(6, 3)); print_nl();
  print_i32(bor(6, 3)); print_nl();
  print_i32(bxor(6, 3)); print_nl();
  print_i32(shl(-7, 2)); print_nl();
  print_i32(shr(-7, 1)); print_nl();
  print_bool(lt(-7, 3)); print_nl();
  print_bool(ge(3, 3)); print_nl();
  print_bool(eq(3, 3)); print_nl();
  return 0;
}
'''

WIDE = r'''
fn uadd(a: u32, b: u32) -> u32 { return a + b; }
fn idiv(a: i64, b: i64) -> i64 { return a / b; }
fn u64xor(a: u64, b: u64) -> u64 { return a ^ b; }
fn main() -> i32 {
  print_u32(uadd(4000000000u32, 500000000u32)); print_nl();
  print_i64(idiv(-5000000000, 7)); print_nl();
  print_u64(u64xor(18000000000000000000u64, 7u64)); print_nl();
  return 0;
}
'''

CONTROL = r'''
fn classify(n: i32) -> i32 {
  i32 out = 0;
  if n < 0 { out = -1; } else if n == 0 { out = 0; } else { out = 1; }
  return out;
}
fn main() -> i32 {
  i32 i = 0;
  i32 sum = 0;
  while i < 10 {
    if i == 5 { i = i + 1; continue; }
    sum = sum + i;
    i = i + 1;
  }
  print_i32(sum); print_nl();
  print_i32(classify(-9)); print_nl();
  print_i32(classify(0)); print_nl();
  print_i32(classify(42)); print_nl();
  return 0;
}
'''

RECURSION = r'''
fn fib(n: i32) -> i32 {
  if n < 2 { return n; }
  return fib(n - 1) + fib(n - 2);
}
fn fact(n: i64) -> i64 {
  if n <= 1 { return 1; }
  return n * fact(n - 1);
}
fn main() -> i32 {
  print_i32(fib(10)); print_nl();
  print_i64(fact(12)); print_nl();
  return 0;
}
'''

GLOBALS = r'''
global counter: i32 = 0;
global bias: i32 = 5;
fn bump(delta: i32) -> i32 {
  counter = counter + delta;
  return counter + bias;
}
fn main() -> i32 {
  print_i32(bump(3)); print_nl();
  print_i32(bump(4)); print_nl();
  print_i32(counter); print_nl();
  print_i32(bias); print_nl();
  return 0;
}
'''

STRINGS = r'''
fn nonempty(s: str) -> bool { return str_len(s) > 0; }
fn same(a: str, b: str) -> bool { return a == b; }
fn main() -> i32 {
  print_str("hello, lean x64!"); print_nl();
  print_bool(nonempty("hello")); print_nl();
  print_bool(nonempty("")); print_nl();
  print_bool(same("abc", "abc")); print_nl();
  print_bool(same("abc", "abd")); print_nl();
  print_bool("abc" < "abd"); print_nl();
  eprint_str("err"); eprint_nl();
  return 0;
}
'''

CONTRACT_OK = r'''
fn bump(x: i32) -> i32
  requires x >= 0
  ensures result == x + 1
{
  return x + 1;
}
extern "lang" fn assert(cond: bool);
fn main() -> i32 {
  print_i32(bump(4)); print_nl();
  assert(bump(4) == 5);
  return 0;
}
'''

TRAP_ASSERT = r'''
extern "lang" fn assert(cond: bool);
fn main() -> i32 {
  print_str("before"); print_nl();
  assert(false);
  return 0;
}
'''

TRAP_CONTRACT = r'''
fn positive(x: i32) -> i32
  requires x > 0
{
  return x;
}
fn main() -> i32 {
  return positive(0);
}
'''

F64_OPS = r'''
fn main() -> i32 {
  f64 a = 1.5;
  f64 b = 2.25;
  f64 c = a + b;
  print_bool(c == 3.75); print_nl();
  print_bool(c < 3.0); print_nl();
  print_bool(c > 3.0); print_nl();
  print_bool(c <= 3.75); print_nl();
  print_bool(c >= 4.0); print_nl();
  print_bool(c != a); print_nl();
  f64 d = -c;
  print_bool(d == -3.75); print_nl();
  return 0;
}
'''

CASTS = r'''
fn main() -> i32 {
  i32 x = 44;
  u8 y = x as u8;
  print_u32(y as u32); print_nl();
  i64 big = 500;
  i32 narrow = big as i32;
  print_i32(narrow); print_nl();
  u32 u = 4000000000u32;
  u64 wide = u as u64;
  print_u64(wide); print_nl();
  i32 s = 5;
  u16 q = s as u16;
  print_u32(q as u32); print_nl();
  return 0;
}
'''

ARRAYS = r'''
fn main() -> i32 {
  i32[4] a = [1, 2, 3, 4];
  a[2] = 9;
  i32 sum = a[0] + a[1] + a[2] + a[3];
  str s = "abc";
  print_i32(sum); print_nl();
  print_u32(s[1u32] as u32); print_nl();
  return 0;
}
'''

STRUCTS = r'''
struct Pair { a: i32, b: i64 }
fn main() -> i32 {
  Pair p = Pair(3, 9);
  p.a = 7;
  Pair q = p;
  q.a = 11;
  print_i32(p.a); print_nl();
  print_i32(q.a); print_nl();
  print_i64(q.b); print_nl();
  return 0;
}
'''

ENUMS = r'''
enum E { A(i32), B, C }
fn value(e: E) -> i32 {
  i32 r = 0;
  match e {
    E::A(v) => { r = v; }
    E::B => { r = 1; }
    E::C => { r = 2; }
  }
  return r;
}
fn main() -> i32 {
  E a = E::A(4);
  E b = E::B;
  E c = E::C;
  return value(a) * 100 + value(b) * 10 + value(c);
}
'''

MEMORY_OPS = r'''
struct P { x: i32, y: i64 }
fn main() -> i32 {
  i32 x = 1;
  i32 v = 0;
  ptr[i32] p = ptr_null[i32]();
  unchecked "raw" {
    p = &x;
    *p = 41;
    v = *p;
  }
  Box[i32] b = box(5);
  *b = 7;
  i32 y = *b;
  box_free(b);
  P s = P(1, 2i64);
  view mut i32 vx = &mut s.x;
  *vx = 10;
  i32[3] arr = [1, 2, 3];
  view [i32] sl = &arr;
  view mut i32 ve = &mut arr[1];
  *ve = 9;
  view i32 elem = &sl[2];
  i32 q = *elem;
  print_i32(v); print_nl();
  print_i32(y); print_nl();
  print_i32(s.x + arr[1] + q); print_nl();
  return 0;
}
'''

CALLS8 = r'''
fn sum8(a: i32, b: i32, c: i32, d: i32, e: i32, f: i32, g: i32, h: i32) -> i32 {
  return a + b*2 + c*3 + d*4 + e*5 + f*6 + g*7 + h*8;
}
fn main() -> i32 {
  print_i32(sum8(1, 2, 3, 4, 5, 6, 7, 8)); print_nl();
  return 0;
}
'''

TRAP_CAST = r'''
fn main() -> i32 {
  i32 x = 300;
  u8 y = x as u8;
  return y as i32;
}
'''

TRAP_BOUNDS = r'''
fn main() -> i32 {
  i32[2] a = [1, 2];
  i32 i = 5;
  return a[i];
}
'''

TRAP_VIEW_READONLY = r'''
fn main() -> i32 {
  i32 x = 1;
  view i32 v = &x;
  *v = 3;
  return 0;
}
'''

TRAP_DIVZERO = r'''
fn dv(a: i32, b: i32) -> i32 { return a / b; }
fn main() -> i32 {
  print_i32(10); print_nl();
  print_i32(dv(10, 0)); print_nl();
  return 0;
}
'''

TRAP_OVERFLOW = r'''
fn add(a: i32, b: i32) -> i32 { return a + b; }
fn main() -> i32 {
  print_i32(add(2147483647, 1)); print_nl();
  return 0;
}
'''

TRAP_DIV_OVERFLOW = r'''
fn dv(a: i32, b: i32) -> i32 { return a / b; }
fn main() -> i32 {
  return dv(-2147483648, -1);
}
'''

UNSUPPORTED_SUBSET = r'''
fn main() -> i32 {
  str a = "x";
  str b = "y";
  str c = a + b;
  return 0;
}
'''

EXTERN_C = r'''
extern "C" fn helper_add(a: i32, b: i32) -> i32;
fn main() -> i32 {
  i32 r = 0;
  unchecked "ffi" { r = helper_add(40, 2); }
  print_i32(r);
  print_nl();
  return 0;
}
'''


def mutate_instr(data: bytes, op: int, field: str, value) -> bytes:
    mod = json.loads(data.decode("utf-8"))
    for fn in mod["functions"]:
        for ins in fn["instrs"]:
            if ins["op"] == op:
                ins[field] = value
                return json.dumps(mod).encode("utf-8")
    raise RuntimeError(f"mutation helper: no instruction with op {op}")


def expect_reject(tmp: Path, name: str, json_path: Path,
                  data: bytes | None = None, needle: str | None = None):
    if data is not None:
        proc = run([LEAN, "--run", REAL_BACKEND.name, "--",
                    "--output", str(tmp / f"{name}.elf")],
                   cwd=PROOFS_LEAN, env=lean_env(),
                   input=data.decode("utf-8"))
    else:
        proc = emit_elf(json_path, tmp / f"{name}.elf")
    check(proc.returncode != 0, f"{name}: expected rejection, got exit 0")
    if needle is not None:
        check(needle in proc.stderr,
              f"{name}: expected {needle!r} in stderr, got {proc.stderr!r}")


def main() -> int:
    global LEAN
    if not LANG.exists():
        raise SystemExit(f"missing compiler binary: {LANG}")
    if LEAN is None:
        raise SystemExit("lean executable not found on PATH")
    prepare_lean()
    with tempfile.TemporaryDirectory(prefix="lore-real-backend-") as td:
        tmp = Path(td)
        build_and_run_case(tmp, "hello", HELLO,
                           expected_stdout="hello, real lean x64!\n\n",
                           isolated_path=True)
        build_and_run_case(tmp, "arith", ARITH)
        build_and_run_case(tmp, "wide", WIDE)
        build_and_run_case(tmp, "control", CONTROL)
        build_and_run_case(tmp, "recursion", RECURSION,
                           expected_stdout="55\n479001600\n")
        build_and_run_case(tmp, "globals", GLOBALS,
                           expected_stdout="8\n12\n7\n5\n")
        build_and_run_case(tmp, "strings", STRINGS)
        build_and_run_case(tmp, "contract_ok", CONTRACT_OK)
        build_and_run_case(tmp, "trap_assert", TRAP_ASSERT, trap=True)
        build_and_run_case(tmp, "trap_contract", TRAP_CONTRACT, trap=True)
        build_and_run_case(tmp, "trap_divzero", TRAP_DIVZERO, trap=True)
        build_and_run_case(tmp, "trap_overflow", TRAP_OVERFLOW, trap=True)
        build_and_run_case(tmp, "trap_div_overflow", TRAP_DIV_OVERFLOW,
                           trap=True)

        build_and_run_case(tmp, "f64", F64_OPS,
                           expected_stdout="true\nfalse\ntrue\ntrue\nfalse\ntrue\ntrue\n")
        build_and_run_case(tmp, "casts", CASTS,
                           expected_stdout="44\n500\n4000000000\n5\n")
        build_and_run_case(tmp, "arrays", ARRAYS,
                           expected_stdout="16\n98\n")
        build_and_run_case(tmp, "structs", STRUCTS,
                           expected_stdout="7\n11\n9\n")
        build_and_run_case(tmp, "enums", ENUMS)
        build_and_run_case(tmp, "memory", MEMORY_OPS,
                           expected_stdout="41\n7\n22\n")
        build_and_run_case(tmp, "calls8", CALLS8,
                           expected_stdout="204\n")
        build_and_run_case(tmp, "trap_cast", TRAP_CAST, trap=True)
        build_and_run_case(tmp, "trap_bounds", TRAP_BOUNDS, trap=True)
        build_and_run_case(tmp, "trap_view_readonly", TRAP_VIEW_READONLY,
                           trap=True)

        # Formal IR stack/type validation rejects mutated real IR.
        arith_json = tmp / "arith" / "arith.json"
        mutated = mutate_instr(arith_json.read_bytes(), 23, "type", 3)
        expect_reject(tmp, "bad_stack_type", arith_json, data=mutated,
                      needle="realbackendx64:")

        # Unsupported IR is rejected before emission rather than miscompiled.
        src = tmp / "unsupported_subset.lore"
        src.write_text(UNSUPPORTED_SUBSET, encoding="utf-8")
        sup_json = tmp / "unsupported_subset.json"
        emit_ir(src, sup_json)
        expect_reject(tmp, "unsupported_subset", sup_json,
                      needle="outside the bounded Lean x86-64 backend subset")

        # Unsupported opcode injected into an otherwise valid module.
        unsupported = mutate_instr(arith_json.read_bytes(), 23, "op", 53)
        expect_reject(tmp, "unsupported_opcode", arith_json, data=unsupported,
                      needle="outside the bounded Lean x86-64 backend subset")

        src = tmp / "extern.lore"
        src.write_text(EXTERN_C, encoding="utf-8")
        extern_json = tmp / "extern.json"
        emit_ir(src, extern_json)
        expect_reject(tmp, "unsupported_extern", extern_json,
                      needle="outside the bounded Lean x86-64 backend subset")

        expect_reject(tmp, "malformed_json", json_path=tmp / "none",
                      data=b"{", needle="realbackendx64:")

        # Wrong schema/version input must fail in the shared decoder.
        expect_reject(tmp, "bad_version", json_path=tmp / "none",
                      data=b'{"schema":"lore-ir","version":2}',
                      needle="unsupported lore-ir schema version")

        # Determinism: same IR must produce byte-identical ELF output.
        json_hello = tmp / "hello" / "hello.json"
        a = tmp / "det_a.elf"
        b = tmp / "det_b.elf"
        check(emit_elf(json_hello, a).returncode == 0, "det emit a failed")
        check(emit_elf(json_hello, b).returncode == 0, "det emit b failed")
        check(a.read_bytes() == b.read_bytes(),
              "Lean backend ELF output is not deterministic")

    print("test_lean_real_backend: all tests passed")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
