#!/usr/bin/env python3
"""Differential tests for the Lean IR interpreter (proofs/lean/Interp.lean).

Each test case is a small real Lore program.  The test:

  1. compiles the program with the existing C frontend/backend direct executable,
  2. compiles the same program to real `ir-json` with `lang build --emit=ir-json`,
  3. runs `lean --run Interp.lean` on that JSON, and
  4. checks stdout, stderr, process exit status, and the --exit-code-file value
     against the direct executable.

Only Python's standard library is used.
"""

from __future__ import annotations

import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import textwrap

REPO_ROOT = Path(__file__).resolve().parents[2]
PROOFS_LEAN = REPO_ROOT / "proofs" / "lean"
INTERP = PROOFS_LEAN / "Interp.lean"
IRJSON = PROOFS_LEAN / "IrJson.lean"
IRJSON_OLEAN = PROOFS_LEAN / "IrJson.olean"
DEFAULT_LANG = Path("/home/tenz/development/lore/build/lang")
LANG_BIN = Path(
    os.environ.get(
        "LORE_LANG_BIN",
        str(REPO_ROOT / "build" / "lang" if (REPO_ROOT / "build" / "lang").exists() else DEFAULT_LANG),
    )
)

CASES: list[tuple[str, str]] = [
    (
        "hello_strings",
        r'''
        fn main() -> i32 {
          print_str("hello, lore\n");
          print_str("tab:\t backslash:\\ quote:\" nul:");
          print_str("a\x00b");
          print_nl();
          str a = "foo";
          str b = str_concat(a, "-bar");
          print_str(b);
          print_nl();
          print_u64(str_len(b) as u64);
          print_nl();
          print_bool(a == "foo");
          print_nl();
          print_bool(a < b);
          print_nl();
          print_bool(a > b);
          print_nl();
          return 0;
        }
        ''',
    ),
    (
        "arithmetic",
        r'''
        fn main() -> i32 {
          i32 a = 12345;
          i32 b = 67;
          print_i32(a + b); print_nl();
          print_i32(a - b); print_nl();
          print_i32(a * b); print_nl();
          print_i32(a / b); print_nl();
          print_i32(a % b); print_nl();
          print_i32((a & 255) | 16); print_nl();
          print_i32(a ^ b); print_nl();
          print_i32(1 << 10); print_nl();
          print_i32(-1024 >> 3); print_nl();
          print_i32(~a); print_nl();
          print_i32(-a); print_nl();
          i64 x = 10000000000i64;
          i64 y = 333i64;
          print_i64(x + y); print_nl();
          print_i64(x / y); print_nl();
          print_i64(x % y); print_nl();
          print_i64(x << 3); print_nl();
          print_i64(x >> 4); print_nl();
          u32 u = 4294967295u32;
          u64 v = 18446744073709551615u64;
          print_u32(u - 5u32); print_nl();
          print_u64(v - 7u64); print_nl();
          print_u64(v / 3u64); print_nl();
          print_u64(1u64 << 63); print_nl();
          return 0;
        }
        ''',
    ),
    (
        "negative_i64",
        r'''
        fn main() -> i32 {
          i64 low = -9223372036854775807i64 - 1i64;
          i64 neg = -123456789012345i64;
          print_i64(low); print_nl();
          print_i64(neg); print_nl();
          print_i64(neg * 2i64); print_nl();
          print_i64(low / 2i64); print_nl();
          print_i64(-7i64 / 2i64); print_nl();
          print_i64(-7i64 % 2i64); print_nl();
          print_i64(7i64 / -2i64); print_nl();
          print_i64(7i64 % -2i64); print_nl();
          print_i64(low >> 60); print_nl();
          return 0;
        }
        ''',
    ),
    (
        "bool_compare",
        r'''
        fn main() -> i32 {
          print_bool(true); print_nl();
          print_bool(false); print_nl();
          print_bool(!true); print_nl();
          print_bool(!false); print_nl();
          print_bool(3 < 4); print_nl();
          print_bool(4 <= 4); print_nl();
          print_bool(5 > 4); print_nl();
          print_bool(5 >= 6); print_nl();
          print_bool(5 == 5); print_nl();
          print_bool(5 != 5); print_nl();
          print_bool((-1i64) < 0i64); print_nl();
          print_bool(4294967295u32 > 0u32); print_nl();
          bool ok = (5 >= 5) && !(2 == 3);
          print_bool(ok); print_nl();
          bool alt = (1 == 2) || (7 < 8);
          print_bool(alt); print_nl();
          return 0;
        }
        ''',
    ),
    (
        "loops",
        r'''
        fn main() -> i32 {
          i32 sum = 0;
          i32 i = 0;
          while i < 10 {
            if i % 2 == 0 {
              sum = sum + i;
            }
            i = i + 1;
          }
          print_i32(sum); print_nl();
          i64 prod = 1i64;
          i32 n = 1;
          while n <= 6 {
            prod = prod * (n as i64);
            n = n + 1;
          }
          print_i64(prod); print_nl();
          return 0;
        }
        ''',
    ),
    (
        "branching",
        r'''
        fn classify(x: i32) -> i32 {
          if x < 0 {
            return -1;
          } else if x == 0 {
            return 0;
          } else {
            return 1;
          }
        }
        fn main() -> i32 {
          print_i32(classify(-5)); print_nl();
          print_i32(classify(0)); print_nl();
          print_i32(classify(9)); print_nl();
          i32 a = 4;
          i32 r = 0;
          if a < 3 { r = 10; } else if a < 6 { r = 20; } else { r = 30; }
          print_i32(r); print_nl();
          return 0;
        }
        ''',
    ),
    (
        "calls_recursion",
        r'''
        fn fib(n: i64) -> i64 {
          if n < 2i64 { return n; }
          return fib(n - 1i64) + fib(n - 2i64);
        }
        fn mix(a: i32, b: i32, c: i32) -> i32 {
          return a * 100 + b * 10 + c;
        }
        fn add3(a: i32, b: i32, c: i32) -> i32 {
          return a + b + c;
        }
        fn main() -> i32 {
          print_i64(fib(12i64)); print_nl();
          print_i32(mix(1, 2, 3)); print_nl();
          print_i32(add3(10, 20, 30)); print_nl();
          return 0;
        }
        ''',
    ),
    (
        "globals",
        r'''
        global count: i32 = 5;
        global label: str = "init";
        fn bump() -> i32 {
          count = count + 1;
          return count;
        }
        fn main() -> i32 {
          print_i32(count); print_nl();
          print_str(label); print_nl();
          label = str_concat(label, "!");
          print_str(label); print_nl();
          print_i32(bump()); print_nl();
          print_i32(bump()); print_nl();
          return 0;
        }
        ''',
    ),
    (
        "assert_contract",
        r'''
        fn bump(x: i32) -> i32
          requires x >= 0
          ensures result == x + 1
        {
          return x + 1;
        }
        fn checked(x: i32) -> i32
          requires x > 0
          invariant x > 0
          decreases x
          ensures result >= x
        {
          return x;
        }
        fn main() -> i32 {
          assert(bump(4) == 5);
          assert(checked(2) == 2);
          assert(true);
          if bump(4) != 5 { return 1; }
          if checked(2) != 2 { return 1; }
          print_str("ok"); print_nl();
          return 0;
        }
        ''',
    ),
    (
        "f64_arith",
        r'''
        fn main() -> i32 {
          f64 a = 1.5;
          f64 b = a * 2.0;
          f64 c = b / 4.0;
          f64 d = -a;
          bool ok = a == 1.5 && b != a && a < c && a <= c && c > a && c >= a && d < a && c > 0.0;
          if ok { print_str("f64-ok"); } else { print_str("f64-bad"); }
          print_nl();
          return 0;
        }
        ''',
    ),
    (
        "arrays_basic",
        r'''
        fn main() -> i32 {
          i32[3] a = [1, 2, 3];
          a[1] = 9;
          i32[2] b = [4, 5];
          print_i32(a[0] + a[1] + a[2]); print_nl();
          print_i32(b[0] * b[1]); print_nl();
          return 0;
        }
        ''',
    ),
    (
        "casts_eprint",
        r'''
        fn main() -> i32 {
          eprint_str("stderr-line"); eprint_nl();
          i64 a = 300;
          u16 b = a as u16;
          i32 c = 42;
          i64 d = c as i64;
          u32 e = 7u32;
          i64 f = e as i64;
          i64 neg = -5i64;
          u8 wrapped = 0u8;
          unchecked "wrap" { wrapped = neg as u8; }
          i64 small = 200i64;
          i8 s8 = 0i8;
          unchecked "s8" { s8 = small as i8; }
          print_i64(b as i64); print_nl();
          print_i64(d); print_nl();
          print_i64(f); print_nl();
          print_i64(wrapped as i64); print_nl();
          print_i64(s8 as i64); print_nl();
          return 0;
        }
        ''',
    ),
]


def run(cmd: list[str], *, cwd: Path | None = None, env: dict[str, str] | None = None,
        input_bytes: bytes | None = None) -> subprocess.CompletedProcess[bytes]:
    return subprocess.run(cmd, cwd=cwd, env=env, input=input_bytes,
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE)


def ensure_irjson_olean() -> None:
    if IRJSON_OLEAN.exists() and IRJSON_OLEAN.stat().st_mtime >= IRJSON.stat().st_mtime:
        return
    proc = run(["lean", "-o", "IrJson.olean", "IrJson.lean"],
               cwd=PROOFS_LEAN, env=lean_env())
    if proc.returncode != 0:
        sys.stderr.write(proc.stdout.decode(errors="replace"))
        sys.stderr.write(proc.stderr.decode(errors="replace"))
        raise SystemExit("failed to build proofs/lean/IrJson.olean")


def lean_env() -> dict[str, str]:
    env = os.environ.copy()
    old = env.get("LEAN_PATH")
    env["LEAN_PATH"] = str(PROOFS_LEAN) if not old else f"{PROOFS_LEAN}:{old}"
    return env


def check_case(name: str, source: str, tmp: Path) -> list[str]:
    failures: list[str] = []
    src = tmp / f"{name}.lore"
    src.write_text(textwrap.dedent(source).lstrip())

    exe = tmp / f"{name}.direct"
    json_path = tmp / f"{name}.ir.json"
    code_path = tmp / f"{name}.exit"

    p = run([str(LANG_BIN), "build", str(src), "-o", str(exe)])
    if p.returncode != 0:
        raise RuntimeError(f"{name}: direct build failed:\n{p.stdout.decode()}\n{p.stderr.decode()}")
    p = run([str(LANG_BIN), "build", "--emit=ir-json", str(src), "-o", str(json_path)])
    if p.returncode != 0:
        raise RuntimeError(f"{name}: ir-json build failed:\n{p.stdout.decode()}\n{p.stderr.decode()}")

    direct = run([str(exe)])
    ir_bytes = json_path.read_bytes()

    interp_cmd = [
        "lean", "--run", str(INTERP), "--",
        "--exit-code-file", str(code_path),
    ]
    interp = run(interp_cmd, cwd=PROOFS_LEAN, env=lean_env(), input_bytes=ir_bytes)

    if b"lang-interp: error:" in interp.stderr:
        failures.append(
            f"interpreter reported an internal error: {interp.stderr.decode(errors='replace').strip()}"
        )
    if not code_path.exists():
        failures.append("interpreter did not write the --exit-code-file")
        code_text = None
    else:
        code_text = code_path.read_text().strip()

    if interp.returncode != direct.returncode:
        failures.append(
            f"process exit status mismatch: interpreter={interp.returncode}, direct={direct.returncode}"
        )
    if code_text is not None and code_text != str(direct.returncode):
        failures.append(
            f"--exit-code-file mismatch: interpreter={code_text!r}, direct={direct.returncode}"
        )
    if interp.stdout != direct.stdout:
        failures.append(
            "stdout mismatch:\n"
            f"  interpreter={interp.stdout!r}\n"
            f"  direct     ={direct.stdout!r}"
        )
    if interp.stderr != direct.stderr:
        failures.append(
            "stderr mismatch:\n"
            f"  interpreter={interp.stderr!r}\n"
            f"  direct     ={direct.stderr!r}"
        )
    return failures


def main() -> int:
    if not LANG_BIN.exists():
        raise SystemExit(f"missing compiler binary: {LANG_BIN}")
    if shutil.which("lean") is None:
        raise SystemExit("lean executable not found on PATH")

    # The Lean compiler resolves `import IrJson` through .olean files; build
    # the decoder's olean if the checkout does not have a fresh one.
    ensure_irjson_olean()

    all_failures: list[str] = []
    with tempfile.TemporaryDirectory(prefix="lore-lean-interp-") as td:
        tmp = Path(td)
        for name, source in CASES:
            failures = check_case(name, source, tmp)
            if failures:
                print(f"FAIL {name}")
                for failure in failures:
                    print(f"  {failure}")
                all_failures.append(name)
            else:
                print(f"PASS {name}")

    if all_failures:
        print(f"\n{len(all_failures)}/{len(CASES)} tests failed: {', '.join(all_failures)}")
        return 1
    print(f"\n{len(CASES)}/{len(CASES)} tests passed")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
