#!/usr/bin/env python3
"""End-to-end tests for the Lean AArch64 assembly emitter.

For each supported .lore program this builds:
  - the reference direct ARM64 executable via
    lang build --backend=arm64
  - ir-json via lang build --emit=ir-json
  - GNU AArch64 assembly via the Lean emitter (proofs/lean/A64Emit.lean)
  - a static non-PIE AArch64 executable with clang + lld

The reference and Lean executables are run under qemu-aarch64-static.
Exit status and stdout are compared; for non-trap programs stderr is also
compared exactly.  For trap programs the first stderr diagnostic line is
compared because the direct backend appends source backtrace frames.
"""
from __future__ import annotations

import glob
import os
import shutil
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
CLANG = os.environ.get("A64_CLANG", "clang")
QEMU = os.environ.get("QEMU_AARCH64", "qemu-aarch64-static")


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


def find_lld():
    """Return an lld path/flag usable with clang, or None for clang default."""
    explicit = os.environ.get("A64_LLD")
    if explicit and os.path.exists(explicit):
        return explicit
    w = shutil.which("ld.lld")
    if w:
        return w
    candidates = []
    home = os.path.expanduser("~")
    candidates += sorted(glob.glob(os.path.join(home, ".elan", "toolchains",
                                                "*", "bin", "ld.lld")))
    candidates += sorted(glob.glob(os.path.join(home, ".rustup", "toolchains",
                                                "*", "*", "bin", "gcc-ld",
                                                "ld.lld")))
    candidates += sorted(glob.glob("/usr/lib/llvm-*/bin/ld.lld"))
    for c in candidates:
        if os.path.exists(c):
            return c
    return None


LLD = find_lld()
LINKER_FALLBACK = None


def link_cmd(objs, out):
    global LINKER_FALLBACK
    base = [CLANG, "--target=aarch64-linux-gnu", "-nostdlib", "-static",
            "-no-pie"]
    if LLD and LINKER_FALLBACK != "aarch64-ld":
        return base + [f"-fuse-ld={LLD}", *objs, "-o", out]
    if shutil.which("aarch64-linux-gnu-ld") and (
            LLD is None or LINKER_FALLBACK == "aarch64-ld"):
        LINKER_FALLBACK = "aarch64-ld"
        return [CLANG, "--target=aarch64-linux-gnu", "-nostdlib", "-static",
                f"--ld-path={shutil.which('aarch64-linux-gnu-ld')}",
                *objs, "-o", out]
    return base + [*objs, "-o", out]


def prepare_lean():
    p = run(["lean", "-o", "IrJson.olean", "IrJson.lean"], cwd=PROOFS_LEAN)
    check(p.returncode == 0, f"compiling IrJson.lean failed: {p.stderr}")
    p = run(["lean", "A64Emit.lean"], cwd=PROOFS_LEAN, env=lean_env())
    check(p.returncode == 0, f"checking A64Emit.lean failed: {p.stderr}")


def first_line(text: str) -> str:
    return text.splitlines()[0] if text.splitlines() else ""


def emit_ir(src_path: str, json_path: str):
    p = run([LANG, "build", "--emit=ir-json", src_path])
    check(p.returncode == 0, f"ir-json failed for {src_path}: {p.stderr}")
    with open(json_path, "w", encoding="utf-8") as fh:
        fh.write(p.stdout)
    return p.stdout


def emit_asm(json_path: str, asm_path: str, use_stdin: bool = False):
    if use_stdin:
        with open(json_path, "r", encoding="utf-8") as fh:
            data = fh.read()
        p = run(["lean", "--run", "A64Emit.lean"], cwd=PROOFS_LEAN,
                env=lean_env(), input=data)
        check(p.returncode == 0, f"Lean emitter failed: {p.stderr}")
        with open(asm_path, "w", encoding="utf-8") as fh:
            fh.write(p.stdout)
    else:
        p = run(["lean", "--run", "A64Emit.lean", "--",
                 "--input", json_path, "--output", asm_path],
                cwd=PROOFS_LEAN, env=lean_env())
        check(p.returncode == 0, f"Lean emitter failed: {p.stderr}")


def run_qemu(path):
    return run([QEMU, path])


def build_and_run_case(tmp: str, name: str, source: str,
                       trap: bool = False, use_stdin: bool = False,
                       extra_c: str | None = None,
                       expected_stdout: str | None = None):
    global LINKER_FALLBACK
    case_dir = os.path.join(tmp, name)
    os.makedirs(case_dir, exist_ok=True)
    src = os.path.join(case_dir, name + ".lore")
    with open(src, "w", encoding="utf-8") as fh:
        fh.write(source)

    objs = []
    if extra_c is not None:
        c_path = os.path.join(case_dir, "helper.c")
        obj_path = os.path.join(case_dir, "helper.o")
        with open(c_path, "w", encoding="utf-8") as fh:
            fh.write(extra_c)
        p = run([CLANG, "--target=aarch64-linux-gnu", "-c", "-O0", "-fno-pic",
                 "-fno-stack-protector", c_path, "-o", obj_path])
        check(p.returncode == 0, f"{name}: helper compile failed: {p.stderr}")
        objs.append(obj_path)

    direct_bin = os.path.join(case_dir, name + ".direct")
    p = run([LANG, "build", "--backend=arm64", src, *objs, "-o", direct_bin])
    check(p.returncode == 0, f"{name}: direct build failed: {p.stderr}")

    json_path = os.path.join(case_dir, name + ".json")
    asm_path = os.path.join(case_dir, name + ".s")
    lean_bin = os.path.join(case_dir, name + ".lean")
    emit_ir(src, json_path)
    emit_asm(json_path, asm_path, use_stdin=use_stdin)

    obj_path = os.path.join(case_dir, name + ".o")
    p = run([CLANG, "--target=aarch64-linux-gnu", "-c", asm_path,
             "-o", obj_path])
    check(p.returncode == 0, f"{name}: assemble failed:\n{p.stderr}")

    # Try the preferred link command, then a couple of safe fallbacks if this
    # machine lacks the matching linker plugin.
    link_attempts = []
    if LLD:
        link_attempts.append([CLANG, "--target=aarch64-linux-gnu", "-nostdlib",
                              "-static", "-no-pie", f"-fuse-ld={LLD}",
                              obj_path, *objs, "-o", lean_bin])
    if shutil.which("aarch64-linux-gnu-ld"):
        link_attempts.append([CLANG, "--target=aarch64-linux-gnu", "-nostdlib",
                              "-static", "-no-pie",
                              f"-fuse-ld={shutil.which('aarch64-linux-gnu-ld')}",
                              obj_path, *objs, "-o", lean_bin])
    link_attempts.append([CLANG, "--target=aarch64-linux-gnu", "-nostdlib",
                          "-static", "-no-pie", obj_path, *objs,
                          "-o", lean_bin])
    last = None
    linked = False
    for cmd in link_attempts:
        last = run(cmd)
        if last.returncode == 0:
            linked = True
            break
    check(linked, f"{name}: assemble/link failed:\n{last.stderr if last else ''}")

    pd = run_qemu(direct_bin)
    pl = run_qemu(lean_bin)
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
        check(first_line(pl.stderr) == first_line(pd.stderr),
              f"{name}: trap diagnostic mismatch\n"
              f" direct={pd.stderr!r}\n lean={pl.stderr!r}")
        check(pd.returncode != 0, f"{name}: expected direct trap")
    else:
        check(pl.stderr == pd.stderr,
              f"{name}: stderr mismatch\n direct={pd.stderr!r}\n lean={pl.stderr!r}")
    return case_dir


HELLO = r'''
fn main() -> i32 {
  print_str("hello, lean a64!");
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
  print_i32(shr(-7, 1)); print_nl();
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
  print_str("hello, lean a64!"); print_nl();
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

TRAP_DIV_OVERFLOW = r'''
fn dv(a: i32, b: i32) -> i32 { return a / b; }
fn main() -> i32 {
  return dv(-2147483648, -1);
}
'''

TRAP_I64_OVERFLOW = r'''
fn add(a: i64, b: i64) -> i64 { return a + b; }
fn main() -> i32 {
  print_i64(add(9223372036854775807, 1)); print_nl();
  return 0;
}
'''

EXTERN_CALL = r'''
extern "C" fn helper_add(a: i32, b: i32) -> i32;
fn main() -> i32 {
  i32 r = 0;
  unchecked "ffi" { r = helper_add(40, 2); }
  print_i32(r);
  print_nl();
  return 0;
}
'''

HELPER_C = "int helper_add(int a, int b) { return a + b; }\n"

UNSUPPORTED_F64 = r'''
fn pos(x: f64) -> bool { return x > 0.0; }
fn main() -> i32 {
  f64 x = 1.5;
  if pos(x) { return 0; }
  return 1;
}
'''

TOO_MANY_PARAMS = r'''
fn many(a: i32, b: i32, c: i32, d: i32, e: i32,
        f: i32, g: i32, h: i32, i: i32) -> i32 {
  return a + b + c + d + e + f + g + h + i;
}
fn main() -> i32 {
  return many(1, 2, 3, 4, 5, 6, 7, 8, 9);
}
'''


def main() -> int:
    if not os.path.exists(LANG):
        print(f"missing lang binary: {LANG}", file=sys.stderr)
        return 2
    if not shutil.which(CLANG):
        print("test_lean_a64: clang unavailable, skipping", file=sys.stderr)
        return 0
    if not shutil.which(QEMU):
        print("test_lean_a64: qemu-aarch64-static unavailable, skipping",
              file=sys.stderr)
        return 0
    prepare_lean()
    with tempfile.TemporaryDirectory(prefix="lore-lean-a64-") as tmp:
        build_and_run_case(tmp, "hello", HELLO, use_stdin=True,
                           expected_stdout="hello, lean a64!\n\n")
        build_and_run_case(tmp, "arith_ops", ARITH_OPS)
        build_and_run_case(tmp, "wide_ops", WIDE_OPS)
        build_and_run_case(tmp, "control_flow", CONTROL_FLOW)
        build_and_run_case(tmp, "recursion", RECURSION,
                           expected_stdout="55\n479001600\n")
        build_and_run_case(tmp, "globals", GLOBALS,
                           expected_stdout="8\n12\n7\n5\n")
        build_and_run_case(tmp, "strings", STRINGS)
        build_and_run_case(tmp, "contract_ok", CONTRACT_OK)
        build_and_run_case(tmp, "extern_call", EXTERN_CALL,
                           extra_c=HELPER_C, expected_stdout="42\n")
        build_and_run_case(tmp, "trap_assert", TRAP_ASSERT, trap=True)
        build_and_run_case(tmp, "trap_contract", TRAP_CONTRACT, trap=True)
        build_and_run_case(tmp, "trap_divzero", TRAP_DIVZERO, trap=True)
        build_and_run_case(tmp, "trap_overflow", TRAP_OVERFLOW, trap=True)
        build_and_run_case(tmp, "trap_div_overflow", TRAP_DIV_OVERFLOW,
                           trap=True)
        build_and_run_case(tmp, "trap_i64_overflow", TRAP_I64_OVERFLOW,
                           trap=True)

        # Unsupported IR features must fail with a clear diagnostic rather
        # than emitting incorrect assembly.
        src = os.path.join(tmp, "f64.lore")
        with open(src, "w", encoding="utf-8") as fh:
            fh.write(UNSUPPORTED_F64)
        json_path = os.path.join(tmp, "f64.json")
        emit_ir(src, json_path)
        p = run(["lean", "--run", "A64Emit.lean", "--",
                 "--input", json_path, "--output", os.path.join(tmp, "f64.s")],
                cwd=PROOFS_LEAN, env=lean_env())
        check(p.returncode != 0,
              "expected unsupported f64 IR to be rejected by Lean emitter")
        check("unsupported" in p.stderr,
              f"expected clear unsupported diagnostic, got: {p.stderr!r}")

        # More than 8 parameters (no stack arguments in this slice) must be
        # rejected explicitly.
        src = os.path.join(tmp, "many.lore")
        with open(src, "w", encoding="utf-8") as fh:
            fh.write(TOO_MANY_PARAMS)
        json_path = os.path.join(tmp, "many.json")
        p_ir = run([LANG, "build", "--emit=ir-json", src])
        if p_ir.returncode == 0:
            with open(json_path, "w", encoding="utf-8") as fh:
                fh.write(p_ir.stdout)
            p = run(["lean", "--run", "A64Emit.lean", "--",
                     "--input", json_path, "--output",
                     os.path.join(tmp, "many.s")],
                    cwd=PROOFS_LEAN, env=lean_env())
            check(p.returncode != 0,
                  "expected >8 params to be rejected by Lean emitter")
            check("max 8" in p.stderr or "unsupported" in p.stderr,
                  f"expected clear >8 params diagnostic, got: {p.stderr!r}")

        # The CLI must also accept JSON on stdin and write asm to stdout.
        hello_json = os.path.join(tmp, "hello", "hello.json")
        with open(hello_json, "r", encoding="utf-8") as fh:
            hello_ir = fh.read()
        p = run(["lean", "--run", "A64Emit.lean"], cwd=PROOFS_LEAN,
                env=lean_env(), input=hello_ir)
        check(p.returncode == 0 and ".text" in p.stdout,
              f"stdin/stdout CLI failed: {p.stderr!r}")

    print("test_lean_a64: all tests passed")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
