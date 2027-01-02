#!/usr/bin/env python3
"""End-to-end tests for the pure-Lean ELF64 executable emitter.

For each supported .lore program this generates ir-json via
`lang build --emit=ir-json`, runs the Lean emitter (proofs/lean/ElfX64.lean)
to write a Linux x86-64 static ELF executable with no assembler/linker/libc,
chmods it executable, runs it directly, and compares stdout/exit status with
the reference direct backend executable.
"""
from __future__ import annotations

import os
import shutil
import stat
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
PROOFS_LEAN = os.path.join(ROOT, "proofs", "lean")
DEFAULT_LANG = "/home/tenz/development/lore/build/lang"
LANG = os.environ.get("LANG_BIN") or (
    os.path.join(ROOT, "build", "lang")
    if os.path.exists(os.path.join(ROOT, "build", "lang"))
    else DEFAULT_LANG
)


def run(cmd, **kw):
    return subprocess.run(cmd, text=True, stdout=subprocess.PIPE,
                          stderr=subprocess.PIPE, **kw)


def check(cond, msg):
    if not cond:
        raise AssertionError(msg)


def lean_env():
    env = os.environ.copy()
    env["LEAN_PATH"] = PROOFS_LEAN
    return env


def prepare_lean():
    p = run(["lean", "-o", "IrJson.olean", "IrJson.lean"], cwd=PROOFS_LEAN)
    check(p.returncode == 0, f"compiling IrJson.lean failed: {p.stderr}")
    p = run(["lean", "-o", "ElfX64Core.olean", "ElfX64Core.lean"],
            cwd=PROOFS_LEAN, env=lean_env())
    check(p.returncode == 0, f"compiling ElfX64Core.lean failed: {p.stderr}")
    p = run(["lean", "ElfX64.lean"], cwd=PROOFS_LEAN, env=lean_env())
    check(p.returncode == 0, f"checking ElfX64.lean failed: {p.stderr}")


def first_line(text: str) -> str:
    return text.splitlines()[0] if text.splitlines() else ""


def emit_ir(src_path: str, json_path: str):
    p = run([LANG, "build", "--emit=ir-json", src_path])
    check(p.returncode == 0, f"ir-json failed for {src_path}: {p.stderr}")
    with open(json_path, "w", encoding="utf-8") as fh:
        fh.write(p.stdout)
    return p.stdout


def emit_elf(json_path: str, elf_path: str):
    p = run(["lean", "--run", "ElfX64.lean", "--",
             "--input", json_path, "--output", elf_path],
            cwd=PROOFS_LEAN, env=lean_env())
    check(p.returncode == 0,
          f"ElfX64 failed for {json_path}: {p.stderr}")
    check(os.path.exists(elf_path), f"emitter did not write {elf_path}")


def verify_elf(elf_path: str):
    with open(elf_path, "rb") as fh:
        data = fh.read()
    check(data[:4] == b"\x7fELF", "bad ELF magic")
    check(data[4] == 2, "not ELF64")
    check(data[5] == 1, "not little-endian")
    e_type = int.from_bytes(data[16:18], "little")
    e_machine = int.from_bytes(data[18:20], "little")
    e_entry = int.from_bytes(data[24:32], "little")
    e_phoff = int.from_bytes(data[32:40], "little")
    e_phentsize = int.from_bytes(data[54:56], "little")
    e_phnum = int.from_bytes(data[56:58], "little")
    check(e_type == 2, f"expected ET_EXEC, got {e_type}")
    check(e_machine == 62, f"expected EM_X86_64, got {e_machine}")
    check(e_entry != 0, "zero entry point")
    check(e_phentsize == 56 and e_phnum >= 2,
          f"unexpected program headers: entsize={e_phentsize} num={e_phnum}")
    segments = []
    for i in range(e_phnum):
        off = e_phoff + i * e_phentsize
        p_type = int.from_bytes(data[off:off + 4], "little")
        p_flags = int.from_bytes(data[off + 4:off + 8], "little")
        p_offset = int.from_bytes(data[off + 8:off + 16], "little")
        p_vaddr = int.from_bytes(data[off + 16:off + 24], "little")
        p_filesz = int.from_bytes(data[off + 32:off + 40], "little")
        p_memsz = int.from_bytes(data[off + 40:off + 48], "little")
        p_align = int.from_bytes(data[off + 48:off + 56], "little")
        if p_type == 1:
            segments.append((p_flags, p_offset, p_vaddr,
                             p_filesz, p_memsz, p_align))
            check(p_memsz >= p_filesz, "PT_LOAD memsz < filesz")
            check((p_flags & 1) == 0 or (p_flags & 2) == 0,
                  "W^X violation: segment is both writable and executable")
            check(p_align == 0x1000, f"unexpected PT_LOAD align {p_align}")
            check(p_offset % p_align == p_vaddr % p_align,
                  "PT_LOAD offset/vaddr not congruent modulo align")
            check(p_offset + p_filesz <= len(data),
                  "PT_LOAD extends past end of file")
    rx = [s for s in segments if s[0] == 5]
    rw = [s for s in segments if s[0] == 6]
    check(len(rx) >= 1, "missing RX load segment")
    check(len(rw) >= 1, "missing RW load segment")
    for _, off, vaddr, filesz, memsz, align in segments:
        if memsz > filesz:
            pass
        check(align == 0x1000, "bad alignment")

    readelf = shutil.which("readelf")
    if readelf:
        p = run([readelf, "-W", "-l", elf_path])
        check(p.returncode == 0, f"readelf failed: {p.stderr}")
        check("LOAD" in p.stdout, "readelf shows no LOAD segment")
        check("R E" in p.stdout, "readelf shows no R E segment")
        check("RW " in p.stdout, "readelf shows no RW segment")
        h = run([readelf, "-W", "-h", elf_path])
        check(h.returncode == 0, f"readelf -h failed: {h.stderr}")
        check("EXEC" in h.stdout, "readelf does not report EXEC")


def build_and_run_case(tmp: str, name: str, source: str,
                       trap: bool = False,
                       expected_stdout: str | None = None):
    case_dir = os.path.join(tmp, name)
    os.makedirs(case_dir, exist_ok=True)
    src = os.path.join(case_dir, name + ".lore")
    with open(src, "w", encoding="utf-8") as fh:
        fh.write(source)

    direct_bin = os.path.join(case_dir, name + ".direct")
    p = run([LANG, "build", "--backend=direct", src, "-o", direct_bin])
    check(p.returncode == 0, f"{name}: direct build failed: {p.stderr}")

    json_path = os.path.join(case_dir, name + ".json")
    elf_path = os.path.join(case_dir, name + ".elf")
    emit_ir(src, json_path)
    emit_elf(json_path, elf_path)
    os.chmod(elf_path, os.stat(elf_path).st_mode | stat.S_IXUSR |
             stat.S_IXGRP | stat.S_IXOTH)
    verify_elf(elf_path)

    pd = run([direct_bin])
    pl = run([elf_path])
    if expected_stdout is not None:
        check(pd.stdout == expected_stdout,
              f"{name}: direct output mismatch: {pd.stdout!r}")
        check(pl.stdout == expected_stdout,
              f"{name}: lean output mismatch: {pl.stdout!r}")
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
    return case_dir


HELLO = r'''
fn main() -> i32 {
  print_str("hello, elf x64!");
  print_nl();
  print_str("");
  print_nl();
  return 0;
}
'''

ARITH_OPS = r'''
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
fn le(a: i32, b: i32) -> bool { return a <= b; }
fn gt(a: i32, b: i32) -> bool { return a > b; }
fn ge(a: i32, b: i32) -> bool { return a >= b; }
fn eq(a: i32, b: i32) -> bool { return a == b; }
fn ne(a: i32, b: i32) -> bool { return a != b; }
fn nbool(a: bool) -> bool { return !a; }
fn beq(a: bool, b: bool) -> bool { return a == b; }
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
  print_i32(shr(-7, 3)); print_nl();
  print_bool(lt(-7, 3)); print_nl();
  print_bool(le(3, 3)); print_nl();
  print_bool(gt(-7, 3)); print_nl();
  print_bool(ge(-7, 3)); print_nl();
  print_bool(eq(3, 3)); print_nl();
  print_bool(ne(3, 3)); print_nl();
  print_bool(nbool(false)); print_nl();
  print_bool(beq(true, false)); print_nl();
  return 0;
}
'''

WIDE_OPS = r'''
fn uadd(a: u32, b: u32) -> u32 { return a + b; }
fn usub(a: u32, b: u32) -> u32 { return a - b; }
fn umul(a: u32, b: u32) -> u32 { return a * b; }
fn udiv(a: u32, b: u32) -> u32 { return a / b; }
fn umod(a: u32, b: u32) -> u32 { return a % b; }
fn ult(a: u32, b: u32) -> bool { return a < b; }
fn ugt(a: u32, b: u32) -> bool { return a > b; }
fn iadd(a: i64, b: i64) -> i64 { return a + b; }
fn isub(a: i64, b: i64) -> i64 { return a - b; }
fn imul(a: i64, b: i64) -> i64 { return a * b; }
fn idiv(a: i64, b: i64) -> i64 { return a / b; }
fn imod(a: i64, b: i64) -> i64 { return a % b; }
fn ineg(a: i64) -> i64 { return -a; }
fn ishr(a: i64, b: i64) -> i64 { return a >> b; }
fn ilt(a: i64, b: i64) -> bool { return a < b; }
fn u64add(a: u64, b: u64) -> u64 { return a + b; }
fn u64div(a: u64, b: u64) -> u64 { return a / b; }
fn u64mod(a: u64, b: u64) -> u64 { return a % b; }
fn u64shl(a: u64, b: u64) -> u64 { return a << b; }
fn u64lt(a: u64, b: u64) -> bool { return a < b; }
fn main() -> i32 {
  print_u32(uadd(4000000000u32, 500000000u32)); print_nl();
  print_u32(usub(3u32, 7u32)); print_nl();
  print_u32(umul(100000u32, 100000u32)); print_nl();
  print_u32(udiv(4000000000u32, 3u32)); print_nl();
  print_u32(umod(4000000000u32, 3u32)); print_nl();
  print_bool(ult(3u32, 7u32)); print_nl();
  print_bool(ugt(3u32, 7u32)); print_nl();
  print_i64(iadd(-5000000000, 7)); print_nl();
  print_i64(isub(-5000000000, 7)); print_nl();
  print_i64(imul(-50000, 70000)); print_nl();
  print_i64(idiv(-5000000000, 7)); print_nl();
  print_i64(imod(-5000000000, 7)); print_nl();
  print_i64(ineg(5000000000)); print_nl();
  print_i64(ishr(-5000000000, 3)); print_nl();
  print_bool(ilt(-5000000000, 7)); print_nl();
  print_u64(u64add(18000000000000000000u64, 100000000000000000u64)); print_nl();
  print_u64(u64div(18000000000000000000u64, 3u64)); print_nl();
  print_u64(u64mod(18000000000000000000u64, 7u64)); print_nl();
  print_u64(u64shl(3u64, 4u64)); print_nl();
  print_bool(u64lt(3u64, 7u64)); print_nl();
  return 0;
}
'''

CONTROL_FLOW = r'''
fn classify(n: i32) -> i32 {
  i32 out = 0;
  if n < 0 {
    out = -1;
  } else if n == 0 {
    out = 0;
  } else {
    out = 1;
  }
  return out;
}
fn main() -> i32 {
  i32 i = 0;
  i32 sum = 0;
  while i < 10 {
    if i == 5 {
      i = i + 1;
      continue;
    }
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

UNSUPPORTED_F64 = r'''
fn pos(x: f64) -> bool { return x > 0.0; }
fn main() -> i32 {
  f64 x = 1.5;
  if pos(x) { return 0; }
  return 1;
}
'''


def main() -> int:
    if not os.path.exists(LANG):
        print(f"missing lang binary: {LANG}", file=sys.stderr)
        return 2
    prepare_lean()
    with tempfile.TemporaryDirectory(prefix="lore-lean-elf-") as tmp:
        build_and_run_case(tmp, "hello", HELLO,
                           expected_stdout="hello, elf x64!\n\n")
        build_and_run_case(tmp, "arith_ops", ARITH_OPS)
        build_and_run_case(tmp, "wide_ops", WIDE_OPS)
        build_and_run_case(tmp, "control_flow", CONTROL_FLOW)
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

        # Unsupported IR features must return an explicit error.
        src = os.path.join(tmp, "f64.lore")
        with open(src, "w", encoding="utf-8") as fh:
            fh.write(UNSUPPORTED_F64)
        json_path = os.path.join(tmp, "f64.json")
        emit_ir(src, json_path)
        p = run(["lean", "--run", "ElfX64.lean", "--",
                 "--input", json_path, "--output",
                 os.path.join(tmp, "f64.elf")],
                cwd=PROOFS_LEAN, env=lean_env())
        check(p.returncode != 0,
              "expected unsupported f64 IR to be rejected by ElfX64")
        check("unsupported" in p.stderr,
              f"expected clear unsupported diagnostic, got: {p.stderr!r}")

    print("test_lean_elf: all tests passed")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
