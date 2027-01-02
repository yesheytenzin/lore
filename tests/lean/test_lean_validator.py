#!/usr/bin/env python3
"""Tests for the verified Lean IR-JSON validators.

Three executable bridges are covered against real `lang build --emit=ir-json`
output:

* `Validate.lean` — scalar core subset (`Semantics.Program`);
* `ValidateExtended.lean` — strings, f64, 32/64-bit casts and arrays
  (`SemanticsExtended.Program`);
* `ValidateAggregate.lean` — structs, arrays, enums and pattern-lowering
  primitives (`AggregateSemantics.Program`), including aggregate globals and
  aggregate/scalar calls/results;
* `ValidateMemory.lean` — memory/box/pointer/view operations
  (`MemoryIrSemantics.Program`).

For each in-subset .lore program the matching validator must accept the real
IR.  Malformed/schema-invalid/stack-ill-typed JSON and constructs outside each
validator's subset must be rejected with an explicit error and nonzero exit
status.  Acceptor/rejector coverage is intentionally per-bridge: a string or
struct program is rejected by the scalar bridge but accepted by the appropriate
extended/aggregate bridge.

Only Python's standard library is used.
"""

from __future__ import annotations

import copy
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import textwrap

REPO_ROOT = Path(__file__).resolve().parents[2]
PROOFS_LEAN = REPO_ROOT / "proofs" / "lean"
VALIDATE = PROOFS_LEAN / "Validate.lean"
VALIDATE_OLEAN = PROOFS_LEAN / "Validate.olean"
VALIDATE_EXTENDED = PROOFS_LEAN / "ValidateExtended.lean"
VALIDATE_EXTENDED_OLEAN = PROOFS_LEAN / "ValidateExtended.olean"
VALIDATE_EXTENDED_CORE = PROOFS_LEAN / "ValidateExtendedCore.lean"
VALIDATE_EXTENDED_CORE_OLEAN = PROOFS_LEAN / "ValidateExtendedCore.olean"
VALIDATE_AGGREGATE = PROOFS_LEAN / "ValidateAggregate.lean"
VALIDATE_AGGREGATE_OLEAN = PROOFS_LEAN / "ValidateAggregate.olean"
VALIDATE_AGGREGATE_CORE = PROOFS_LEAN / "ValidateAggregateCore.lean"
VALIDATE_AGGREGATE_CORE_OLEAN = PROOFS_LEAN / "ValidateAggregateCore.olean"
VALIDATE_MEMORY = PROOFS_LEAN / "ValidateMemory.lean"
VALIDATE_MEMORY_OLEAN = PROOFS_LEAN / "ValidateMemory.olean"
VALIDATE_MEMORY_CORE = PROOFS_LEAN / "ValidateMemoryCore.lean"
VALIDATE_MEMORY_CORE_OLEAN = PROOFS_LEAN / "ValidateMemoryCore.olean"
MEMORY_IR = PROOFS_LEAN / "MemoryIrSemantics.lean"
MEMORY_IR_OLEAN = PROOFS_LEAN / "MemoryIrSemantics.olean"
MEMORY_IR_SAFETY = PROOFS_LEAN / "MemoryIrSafety.lean"
MEMORY_IR_SAFETY_OLEAN = PROOFS_LEAN / "MemoryIrSafety.olean"
IRJSON = PROOFS_LEAN / "IrJson.lean"
IRJSON_OLEAN = PROOFS_LEAN / "IrJson.olean"
SAFETY = PROOFS_LEAN / "Safety.lean"
SAFETY_OLEAN = PROOFS_LEAN / "Safety.olean"
SEMANTICS_EXTENDED = PROOFS_LEAN / "SemanticsExtended.lean"
SEMANTICS_EXTENDED_OLEAN = PROOFS_LEAN / "SemanticsExtended.olean"
SAFETY_EXTENDED = PROOFS_LEAN / "SafetyExtended.lean"
SAFETY_EXTENDED_OLEAN = PROOFS_LEAN / "SafetyExtended.olean"
AGGREGATE_SEMANTICS = PROOFS_LEAN / "AggregateSemantics.lean"
AGGREGATE_SEMANTICS_OLEAN = PROOFS_LEAN / "AggregateSemantics.olean"
AGGREGATE_SAFETY = PROOFS_LEAN / "AggregateSafety.lean"
AGGREGATE_SAFETY_OLEAN = PROOFS_LEAN / "AggregateSafety.olean"
DEFAULT_LANG = Path("/home/tenz/development/lore/build/lang")
LANG_BIN = Path(
    os.environ.get(
        "LORE_LANG_BIN",
        str(REPO_ROOT / "build" / "lang" if (REPO_ROOT / "build" / "lang").exists() else DEFAULT_LANG),
    )
)

ACCEPT_CASES: list[tuple[str, str]] = [
    (
        "minimal_main",
        r'''
        fn main() -> i32 {
          return 7;
        }
        ''',
    ),
    (
        "arithmetic_core",
        r'''
        fn add(a: i32, b: i32) -> i32 { return a + b; }
        fn main() -> i32 {
          i32 x = 10;
          i32 y = 3;
          i32 z = x + y * 2 - (x / y) % 7;
          z = (z & 255) | 8;
          z = z ^ (1 << 2);
          z = z + (-x) + (~y);
          i64 a = 10000000000i64;
          i64 b = 33i64;
          i64 c = (a + b) * 2i64 - a / b + (a >> 3i64);
          u32 u = 4000000000u32;
          u32 v = (u - 5u32) | (1u32 << 31u32);
          u64 w = 18446744073709551615u64;
          u64 t = w - 7u64;
          bool p = (x < y) || (x >= y) && (x != 0);
          bool q = !p && (a > b) && (u > v) && (w >= t);
          if q {
            return add(z, 1);
          } else {
            return add(z, 2);
          }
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
        fn main() -> i32 {
          i64 f = fib(8i64);
          i32 m = mix(1, 2, 3);
          if f > 0i64 { return m; }
          return 0;
        }
        ''',
    ),
    (
        "globals_and_branches",
        r'''
        global count: i32 = 5;
        global ticks: i64 = 9i64;
        fn bump(x: i32) -> i32 {
          count = count + x;
          return count;
        }
        fn main() -> i32 {
          i32 a = bump(2);
          ticks = ticks + 1i64;
          i32 sum = 0;
          i32 i = 0;
          while i < 6 {
            if i % 2 == 0 { sum = sum + i; } else { sum = sum - 1; }
            i = i + 1;
          }
          if sum > a { return sum; } else { return a; }
        }
        ''',
    ),
    (
        "void_helper_and_builtins",
        r'''
        fn noop(x: i32) {
          i32 y = x + 1;
        }
        fn main() -> i32 {
          noop(4);
          print_i32(42);
          print_i64(-7i64);
          print_u32(9u32);
          print_u64(11u64);
          print_bool(true);
          print_nl();
          assert(3 < 4);
          return 0;
        }
        ''',
    ),
]

EXTENDED_ACCEPT_CASES: list[tuple[str, str]] = [
    (
        "ext_strings",
        r'''
        fn main() -> i32 {
          str a = "foo";
          str b = str_concat(a, "-bar");
          print_str(b);
          print_nl();
          u64 n = str_len(b) as u64;
          bool eq = a == "foo";
          bool lt = a < b;
          i32 count = 0;
          for c in b {
            if c == 45u8 { count = count + 1; }
          }
          if eq && lt && n == 8u64 && count == 1 { return 0; }
          return 1;
        }
        ''',
    ),
    (
        "ext_casts",
        r'''
        fn main() -> i32 {
          i32 c = 42;
          i64 d = c as i64;
          i32 back = d as i32;
          u32 e = 7u32;
          u64 f = e as u64;
          u32 back2 = f as u32;
          i64 neg = -5i64;
          u32 wrapped = 0u32;
          unchecked "wrap" { wrapped = neg as u32; }
          return back + (back2 as i32) + (wrapped as i32) - 56;
        }
        ''',
    ),
    (
        "ext_f64",
        r'''
        fn main() -> i32 {
          f64 a = 1.5;
          f64 b = -a;
          f64 c = a * 2.0;
          f64 d = c / 4.0;
          bool p = a == 1.5;
          bool q = a != c;
          bool r = a < c;
          bool s = a <= c;
          bool t = c > a;
          bool u = c >= a;
          i32 res = 0;
          if p && q && r && s && t && u && b < a && d > 0.0 { res = 7; }
          return res;
        }
        ''',
    ),
    (
        "ext_arrays",
        r'''
        fn main() -> i32 {
          i32[3] a = [1, 2, 3];
          a[1] = 9;
          i32 i = 0;
          i32 sum = 0;
          while i < 3 {
            sum = sum + a[i];
            i = i + 1;
          }
          return sum;
        }
        ''',
    ),
    (
        "ext_narrow_casts",
        r'''
        fn main() -> i32 {
          i64 a = 300;
          u16 b = a as u16;
          i8 c = 200 as i8;
          u8 d = 20 as u8;
          i16 e = 40 as i16;
          i64 w = 70000;
          unchecked "wrap" { b = w as u16; }
          return (b as i32) + (c as i32) + (d as i32) + (e as i32);
        }
        ''',
    ),
    (
        "ext_string_get_narrow_cast",
        r'''
        fn main() -> i32 {
          str t = "hi";
          u32 c = t[0u32] as u32;
          return c as i32;
        }
        ''',
    ),
]

MEMORY_ACCEPT_CASES: list[tuple[str, str]] = [
    (
        "mem_box_ops",
        r'''
        fn main() -> i32 {
          Box[i32] b = box(1);
          *b = 7;
          i32 y = *b;
          box_free(b);
          return y;
        }
        ''',
    ),
    (
        "mem_pointer_ops",
        r'''
        fn main() -> i32 {
          i32 x = 1;
          ptr[i32] p = ptr_null[i32]();
          bool is_null = p == ptr_null[i32]();
          unchecked "raw" {
            p = &x;
            *p = 41;
            i32 v = *p;
            if v == 41 { return v; }
          }
          return 0;
        }
        ''',
    ),
    (
        "mem_view_ops",
        r'''
        struct P { x: i32, y: i64 }
        fn main() -> i32 {
          P p = P(1, 2i64);
          view mut i32 vx = &mut p.x;
          *vx = 10;
          i32[3] a = [1, 2, 3];
          view [i32] s = &a;
          view mut i32 e = &mut a[1];
          *e = 9;
          view i32 elem = &s[2];
          i32 q = *elem;
          view P vp = &p;
          return (*vp).x + s[0] + a[1] + q;
        }
        ''',
    ),
    (
        "mem_pointer_field_array",
        r'''
        struct P { x: i32, y: i32 }
        fn main() -> i32 {
          P p = P(1, 2);
          i32[3] arr = [5, 6, 7];
          ptr[P] pp = ptr_null[P]();
          ptr[i32] ap = ptr_null[i32]();
          unchecked "raw" {
            pp = &p;
            (*pp).x = 10;
            (*pp).y = 20;
            ap = &arr[0] + 1;
            *ap = 60;
          }
          return p.x + p.y;
        }
        ''',
    ),
]

MEMORY_REJECT_CASES: list[tuple[str, str]] = [
    (
        "mem_f64_unsupported",
        r'''
        fn main() -> i32 {
          f64 x = 1.5;
          return 0;
        }
        ''',
    ),
    (
        "mem_string_unsupported",
        r'''
        fn main() -> i32 {
          str s = "x";
          print_str(s);
          return 0;
        }
        ''',
    ),
    (
        "mem_enum_unsupported",
        r'''
        enum E { A, B }
        fn main() -> i32 {
          E e = E::A;
          return 0;
        }
        ''',
    ),
    (
        "mem_narrow_cast_unsupported",
        r'''
        fn main() -> i32 {
          i64 a = 300;
          u16 b = a as u16;
          return b as i32;
        }
        ''',
    ),
]

EXTENDED_REJECT_CASES: list[tuple[str, str]] = [
    (
        "ext_bool_cast_unsupported",
        r'''
        fn main() -> i32 {
          bool b = true;
          i32 x = b as i32;
          return x;
        }
        ''',
    ),
    (
        "ext_struct_unsupported",
        r'''
        struct P { x: i32, y: i64 }
        fn main() -> i32 {
          P p = P(1, 2i64);
          return p.x;
        }
        ''',
    ),
]

AGGREGATE_ACCEPT_CASES: list[tuple[str, str]] = [
    (
        "agg_struct_hetero",
        r'''
        struct P { x: i32, y: i64 }
        fn main() -> i32 {
          P p = P(7, 9i64);
          p.x = 3;
          return p.x;
        }
        ''',
    ),
    (
        "agg_array_loop",
        r'''
        fn main() -> i32 {
          i32[3] a = [1, 2, 3];
          a[1] = 5;
          i32 i = 0;
          i32 sum = 0;
          while i < 3 {
            sum = sum + a[i];
            i = i + 1;
          }
          return sum;
        }
        ''',
    ),
    (
        "agg_enum_pattern",
        r'''
        enum E { A, B(i32, i64), C }
        fn main() -> i32 {
          E e = E::B(11, 13i64);
          i32 r = 0;
          match e {
            E::A => { r = 0; }
            E::B(x, y) => { r = x + 1; }
            E::C => { r = 2; }
          }
          return r;
        }
        ''',
    ),
    (
        "agg_nested_struct",
        r'''
        struct P { x: i32, y: i64 }
        struct Q { p: P, z: i32 }
        fn main() -> i32 {
          Q q = Q(P(4, 5i64), 6);
          return q.p.x + q.z;
        }
        ''',
    ),
    (
        "agg_globals_and_calls",
        r'''
        global g: i32 = 3;
        struct P { x: i32, y: i64 }
        fn get(p: P) -> i32 { return p.x + g; }
        fn make(a: i32) -> P { P p = P(a, 9i64); return p; }
        fn main() -> i32 {
          P q = make(4);
          g = g + 1;
          i32 r = get(q);
          return r;
        }
        ''',
    ),
    (
        "agg_function_result_types",
        r'''
        enum E { A, B(i32, i64) }
        struct P { x: i32, y: i32 }
        fn mkE(a: i32) -> E { return E::B(a, 5i64); }
        fn mkP(a: i32) -> P { return P(a, 2); }
        fn main() -> i32 {
          E e = mkE(7);
          P p = mkP(3);
          i32 r = p.x;
          match e { E::A => { r = 0; } E::B(x, y) => { r = r + x; } }
          return r;
        }
        ''',
    ),
]

AGGREGATE_REJECT_CASES: list[tuple[str, str]] = [
    (
        "agg_global_f64_unsupported",
        r'''
        global g: f64 = 1.5;
        fn main() -> i32 { return 0; }
        ''',
    ),
    (
        "agg_extern_call_unsupported",
        r'''
        extern "C" fn puts(s: i32) -> i32;
        fn main() -> i32 { return 0; }
        ''',
    ),
    (
        "agg_f64_field_unsupported",
        r'''
        struct F { v: f64 }
        fn main() -> i32 {
          F f = F(1.5);
          return 0;
        }
        ''',
    ),
    (
        "agg_string_local_unsupported",
        r'''
        fn main() -> i32 {
          str s = "x";
          return 0;
        }
        ''',
    ),
    (
        "agg_cast_unsupported",
        r'''
        fn main() -> i32 {
          i64 y = 2i64;
          return y as i32;
        }
        ''',
    ),
]

REJECT_CASES: list[tuple[str, str]] = [
    (
        "f64",
        r'''
        fn main() -> i32 {
          f64 x = 1.5;
          return 0;
        }
        ''',
    ),
    (
        "strings",
        r'''
        fn main() -> i32 {
          str s = "hi";
          print_str(s);
          return 0;
        }
        ''',
    ),
    (
        "arrays",
        r'''
        fn main() -> i32 {
          i32[3] a = [1, 2, 3];
          return a[0];
        }
        ''',
    ),
    (
        "structs",
        r'''
        struct P { x: i32, y: i32 }
        fn main() -> i32 {
          P p = P(1, 2);
          return p.x;
        }
        ''',
    ),
    (
        "enums",
        r'''
        enum Choice { Yes(i32), No }
        fn main() -> i32 {
          Choice c = Choice::Yes(3);
          match c {
            Choice::Yes(x) => { return x; }
            Choice::No => { return 0; }
          }
          return 0;
        }
        ''',
    ),
]

BAD_JSON_CASES: list[tuple[str, str]] = [
    ("malformed_json", "{"),
    ("empty_input", ""),
    ("wrong_schema", json.dumps({"schema": "not-lore-ir", "version": 1})),
    ("wrong_version", json.dumps({"schema": "lore-ir", "version": 2})),
    ("missing_fields", json.dumps({"schema": "lore-ir", "version": 1})),
]


def run(cmd: list[str], *, cwd: Path | None = None, env: dict[str, str] | None = None,
        input_bytes: bytes | None = None) -> subprocess.CompletedProcess[bytes]:
    return subprocess.run(cmd, cwd=cwd, env=env, input=input_bytes,
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE)


def lean_env() -> dict[str, str]:
    env = os.environ.copy()
    env["LEAN_PATH"] = str(PROOFS_LEAN)
    return env


def ensure_oleans() -> None:
    for src, olean in (
        (IRJSON, IRJSON_OLEAN),
        (SAFETY, SAFETY_OLEAN),
        (SEMANTICS_EXTENDED, SEMANTICS_EXTENDED_OLEAN),
        (SAFETY_EXTENDED, SAFETY_EXTENDED_OLEAN),
        (AGGREGATE_SEMANTICS, AGGREGATE_SEMANTICS_OLEAN),
        (AGGREGATE_SAFETY, AGGREGATE_SAFETY_OLEAN),
        (MEMORY_IR, MEMORY_IR_OLEAN),
        (MEMORY_IR_SAFETY, MEMORY_IR_SAFETY_OLEAN),
        (VALIDATE, VALIDATE_OLEAN),
        (VALIDATE_EXTENDED_CORE, VALIDATE_EXTENDED_CORE_OLEAN),
        (VALIDATE_EXTENDED, VALIDATE_EXTENDED_OLEAN),
        (VALIDATE_AGGREGATE_CORE, VALIDATE_AGGREGATE_CORE_OLEAN),
        (VALIDATE_AGGREGATE, VALIDATE_AGGREGATE_OLEAN),
        (VALIDATE_MEMORY_CORE, VALIDATE_MEMORY_CORE_OLEAN),
        (VALIDATE_MEMORY, VALIDATE_MEMORY_OLEAN),
    ):
        if olean.exists() and olean.stat().st_mtime >= src.stat().st_mtime:
            continue
        proc = run(["lean", "-o", olean.name, src.name],
                   cwd=PROOFS_LEAN, env=lean_env())
        if proc.returncode != 0:
            sys.stderr.write(proc.stdout.decode(errors="replace"))
            sys.stderr.write(proc.stderr.decode(errors="replace"))
            raise SystemExit(f"failed to build proofs/lean/{olean.name}")


def check_no_forbidden_tokens() -> list[str]:
    import re
    failures: list[str] = []
    pattern = re.compile(r"\b(sorry|admit|axiom|native_decide|unsafe)\b")
    for path in (VALIDATE_EXTENDED, VALIDATE_AGGREGATE,
                 VALIDATE_MEMORY, MEMORY_IR, MEMORY_IR_SAFETY,
                 SEMANTICS_EXTENDED, SAFETY_EXTENDED,
                 AGGREGATE_SEMANTICS, AGGREGATE_SAFETY):
        for lineno, line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
            if pattern.search(line):
                failures.append(f"{path.name}:{lineno}: forbidden token")
    return failures


def emit_ir(source: str, name: str, tmp: Path) -> bytes:
    src = tmp / f"{name}.lore"
    out = tmp / f"{name}.ir.json"
    src.write_text(textwrap.dedent(source).lstrip())
    proc = run([str(LANG_BIN), "build", "-O0", "--emit=ir-json",
                str(src), "-o", str(out)])
    if proc.returncode != 0:
        raise RuntimeError(
            f"{name}: ir-json build failed:\n"
            f"{proc.stdout.decode(errors='replace')}\n"
            f"{proc.stderr.decode(errors='replace')}"
        )
    return out.read_bytes()


WRAPPERS: dict[Path, Path] = {}


def run_validator(data: bytes, script: Path = VALIDATE) -> subprocess.CompletedProcess[bytes]:
    wrapper = WRAPPERS[script]
    return run(["lean", "--run", str(wrapper)], cwd=PROOFS_LEAN,
               env=lean_env(), input_bytes=data)


def check_accept(name: str, data: bytes, script: Path = VALIDATE) -> list[str]:
    proc = run_validator(data, script)
    failures: list[str] = []
    out = proc.stdout.decode(errors="replace")
    err = proc.stderr.decode(errors="replace")
    if proc.returncode != 0:
        failures.append(f"expected accept, got exit {proc.returncode}; stderr={err.strip()!r}")
    if "accept:" not in out:
        failures.append(f"expected accept marker on stdout, got {out!r}")
    return failures


def check_reject(name: str, data: bytes, script: Path = VALIDATE) -> list[str]:
    proc = run_validator(data, script)
    failures: list[str] = []
    out = proc.stdout.decode(errors="replace")
    err = proc.stderr.decode(errors="replace")
    if proc.returncode == 0:
        failures.append(f"expected reject, got exit 0; stdout={out.strip()!r}")
    if "reject:" not in err:
        failures.append(f"expected reject diagnostic on stderr, got stderr={err!r}")
    return failures


def mutate_add_type(data: bytes) -> bytes:
    mod = json.loads(data.decode("utf-8"))
    targeted = False
    for fn in mod["functions"]:
        if fn.get("name") == "add":
            for ins in fn["instrs"]:
                if ins["op"] == 23:  # add
                    ins["type"] = 3   # i64 while operands/locals are i32
                    targeted = True
                    break
    if not targeted:
        raise RuntimeError("mutation helper: no add instruction found")
    return json.dumps(mod).encode("utf-8")


def mutate_push_type(data: bytes) -> bytes:
    mod = json.loads(data.decode("utf-8"))
    for fn in mod["functions"]:
        if fn.get("name") == "main":
            for ins in fn["instrs"]:
                if ins["op"] == 2:  # push.i32
                    ins["type"] = 3   # wrong declared push type
                    return json.dumps(mod).encode("utf-8")
    raise RuntimeError("mutation helper: no push.i32 instruction found")


def mutate_instr_field(data: bytes, op: int, field: str, value, *,
                       occurrence: int = 0, where: str | None = None) -> bytes:
    mod = json.loads(data.decode("utf-8"))
    seen = 0
    for fn in mod["functions"]:
        if where is not None and fn.get("name") != where:
            continue
        for ins in fn["instrs"]:
            if ins["op"] == op:
                if seen == occurrence:
                    ins[field] = value
                    return json.dumps(mod).encode("utf-8")
                seen += 1
    raise RuntimeError(f"mutation helper: no op {op} occurrence {occurrence}")


def mutate_string_hex(data: bytes, hex_value: str) -> bytes:
    mod = json.loads(data.decode("utf-8"))
    if not mod["strings"]:
        raise RuntimeError("mutation helper: module has no strings")
    mod["strings"][0]["hex"] = hex_value
    return json.dumps(mod).encode("utf-8")


def main() -> int:
    if not LANG_BIN.exists():
        raise SystemExit(f"missing compiler binary: {LANG_BIN}")
    if shutil.which("lean") is None:
        raise SystemExit("lean executable not found on PATH")

    ensure_oleans()

    all_failures: list[str] = []
    total = 0

    for failure in check_no_forbidden_tokens():
        all_failures.append("forbidden_tokens")
        print(f"FAIL forbidden_tokens: {failure}")
    with tempfile.TemporaryDirectory(prefix="lore-lean-validator-") as td:
        tmp = Path(td)
        for script, mod in ((VALIDATE, "Validate"),
                            (VALIDATE_EXTENDED, "ValidateExtended"),
                            (VALIDATE_AGGREGATE, "ValidateAggregate"),
                            (VALIDATE_MEMORY, "ValidateMemory")):
            wrapper = tmp / f"{mod}Cli.lean"
            wrapper.write_text(f"import {mod}\n", encoding="utf-8")
            WRAPPERS[script] = wrapper

        for name, source in ACCEPT_CASES:
            total += 1
            data = emit_ir(source, name, tmp)
            failures = check_accept(name, data)
            if failures:
                print(f"FAIL {name}")
                for f in failures:
                    print(f"  {f}")
                all_failures.append(name)
            else:
                print(f"PASS {name}")

        # Pretty-printed multi-line JSON must also be accepted via stdin.
        total += 1
        data = emit_ir(ACCEPT_CASES[0][1], "minimal_main_pretty", tmp)
        pretty = json.dumps(json.loads(data.decode("utf-8")), indent=2).encode("utf-8")
        failures = check_accept("minimal_main_pretty", pretty)
        if failures:
            print("FAIL minimal_main_pretty")
            for f in failures:
                print(f"  {f}")
            all_failures.append("minimal_main_pretty")
        else:
            print("PASS minimal_main_pretty")

        for name, source in REJECT_CASES:
            total += 1
            data = emit_ir(source, name, tmp)
            failures = check_reject(name, data)
            if failures:
                print(f"FAIL {name}")
                for f in failures:
                    print(f"  {f}")
                all_failures.append(name)
            else:
                print(f"PASS {name}")

        for name, payload in BAD_JSON_CASES:
            total += 1
            failures = check_reject(name, payload.encode("utf-8"))
            if failures:
                print(f"FAIL {name}")
                for f in failures:
                    print(f"  {f}")
                all_failures.append(name)
            else:
                print(f"PASS {name}")

        # Stack/type-flow errors in otherwise well-formed real ir-json.
        arith = emit_ir(ACCEPT_CASES[1][1], "mut_arith", tmp)
        for name, mutated in (
            ("stack_type_arith_mismatch", mutate_add_type(arith)),
            ("stack_type_push_mismatch", mutate_push_type(
                emit_ir(ACCEPT_CASES[0][1], "mut_minimal", tmp))),
        ):
            total += 1
            failures = check_reject(name, mutated)
            if failures:
                print(f"FAIL {name}")
                for f in failures:
                    print(f"  {f}")
                all_failures.append(name)
            else:
                print(f"PASS {name}")

        # Extended bridge: strings, casts, f64, arrays.
        for name, source in EXTENDED_ACCEPT_CASES:
            total += 1
            data = emit_ir(source, name, tmp)
            failures = check_accept(name, data, VALIDATE_EXTENDED)
            if failures:
                print(f"FAIL {name}")
                for f in failures:
                    print(f"  {f}")
                all_failures.append(name)
            else:
                print(f"PASS {name}")

        ext_strings = emit_ir(EXTENDED_ACCEPT_CASES[0][1], "ext_strings_ir", tmp)
        ext_f64 = emit_ir(EXTENDED_ACCEPT_CASES[2][1], "ext_f64_ir", tmp)
        ext_casts = emit_ir(EXTENDED_ACCEPT_CASES[1][1], "ext_casts_ir", tmp)
        ext_mutations = [
            ("ext_push_f64_wrong_type",
             mutate_instr_field(ext_f64, 7, "type", 5)),
            ("ext_cast_target_kind_mismatch",
             mutate_instr_field(ext_casts, 19, "a", 9)),
            ("ext_string_bad_hex_odd",
             mutate_string_hex(ext_strings, "6")),
            ("ext_string_bad_hex_digit",
             mutate_string_hex(ext_strings, "zz")),
            ("ext_unsupported_box_opcode",
             mutate_instr_field(ext_strings, 2, "op", 53)),
        ]
        for name, mutated in ext_mutations:
            total += 1
            failures = check_reject(name, mutated, VALIDATE_EXTENDED)
            if failures:
                print(f"FAIL {name}")
                for f in failures:
                    print(f"  {f}")
                all_failures.append(name)
            else:
                print(f"PASS {name}")

        for name, source in EXTENDED_REJECT_CASES:
            total += 1
            data = emit_ir(source, name, tmp)
            failures = check_reject(name, data, VALIDATE_EXTENDED)
            if failures:
                print(f"FAIL {name}")
                for f in failures:
                    print(f"  {f}")
                all_failures.append(name)
            else:
                print(f"PASS {name}")

        # Aggregate bridge: structs, arrays, enums, pattern lowering.
        for name, source in AGGREGATE_ACCEPT_CASES:
            total += 1
            data = emit_ir(source, name, tmp)
            failures = check_accept(name, data, VALIDATE_AGGREGATE)
            if failures:
                print(f"FAIL {name}")
                for f in failures:
                    print(f"  {f}")
                all_failures.append(name)
            else:
                print(f"PASS {name}")

        agg_struct = emit_ir(AGGREGATE_ACCEPT_CASES[0][1], "agg_struct_ir", tmp)
        agg_array = emit_ir(AGGREGATE_ACCEPT_CASES[1][1], "agg_array_ir", tmp)
        agg_enum = emit_ir(AGGREGATE_ACCEPT_CASES[2][1], "agg_enum_ir", tmp)
        agg_mutations = [
            ("agg_struct_get_oob_field",
             mutate_instr_field(agg_struct, 48, "a", 99)),
            ("agg_struct_get_wrong_type",
             mutate_instr_field(agg_struct, 48, "type", 2)),
            ("agg_array_new_count_mismatch",
             mutate_instr_field(agg_array, 14, "a", 99)),
            ("agg_array_set_wrong_type",
             mutate_instr_field(agg_array, 16, "type", 2)),
            ("agg_enum_payload_oob_index",
             mutate_instr_field(agg_enum, 52, "b", 99)),
            ("agg_enum_new_variant_oob",
             mutate_instr_field(agg_enum, 50, "a", 99)),
            ("agg_unsupported_pointer_opcode",
             mutate_instr_field(agg_struct, 2, "op", 53)),
        ]
        for name, mutated in agg_mutations:
            total += 1
            failures = check_reject(name, mutated, VALIDATE_AGGREGATE)
            if failures:
                print(f"FAIL {name}")
                for f in failures:
                    print(f"  {f}")
                all_failures.append(name)
            else:
                print(f"PASS {name}")

        for name, source in AGGREGATE_REJECT_CASES:
            total += 1
            data = emit_ir(source, name, tmp)
            failures = check_reject(name, data, VALIDATE_AGGREGATE)
            if failures:
                print(f"FAIL {name}")
                for f in failures:
                    print(f"  {f}")
                all_failures.append(name)
            else:
                print(f"PASS {name}")

        # Memory bridge: boxes, pointers, views, structural field/array paths.
        for name, source in MEMORY_ACCEPT_CASES:
            total += 1
            data = emit_ir(source, name, tmp)
            failures = check_accept(name, data, VALIDATE_MEMORY)
            if failures:
                print(f"FAIL {name}")
                for f in failures:
                    print(f"  {f}")
                all_failures.append(name)
            else:
                print(f"PASS {name}")

        mem_box = emit_ir(MEMORY_ACCEPT_CASES[0][1], "mem_box_ir", tmp)
        mem_view = emit_ir(MEMORY_ACCEPT_CASES[2][1], "mem_view_ir", tmp)
        mem_ptr = emit_ir(MEMORY_ACCEPT_CASES[1][1], "mem_ptr_ir", tmp)
        mem_mutations = [
            ("mem_unsupported_opcode",
             mutate_instr_field(mem_box, 2, "op", 9)),
            ("mem_box_get_oob_type",
             mutate_instr_field(mem_box, 54, "type", 3)),
            ("mem_view_new_bad_mut_flag",
             mutate_instr_field(mem_view, 63, "b", 2)),
            ("mem_laddr_local_oob",
             mutate_instr_field(mem_ptr, 57, "a", 99)),
            ("mem_builtin_unsupported_id",
             mutate_instr_field(mem_ptr, 2, "op", 45)),
        ]
        for name, mutated in mem_mutations:
            total += 1
            failures = check_reject(name, mutated, VALIDATE_MEMORY)
            if failures:
                print(f"FAIL {name}")
                for f in failures:
                    print(f"  {f}")
                all_failures.append(name)
            else:
                print(f"PASS {name}")

        for name, source in MEMORY_REJECT_CASES:
            total += 1
            data = emit_ir(source, name, tmp)
            failures = check_reject(name, data, VALIDATE_MEMORY)
            if failures:
                print(f"FAIL {name}")
                for f in failures:
                    print(f"  {f}")
                all_failures.append(name)
            else:
                print(f"PASS {name}")

    if all_failures:
        print(f"\n{len(all_failures)}/{total} tests failed: {', '.join(all_failures)}")
        return 1
    print(f"\n{total}/{total} tests passed")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
