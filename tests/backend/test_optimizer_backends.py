#!/usr/bin/env python3
"""Cross-backend optimizer parity for tail-call, CSE, affine and unroll.

Builds representative fixtures at -O2 with direct x86-64, fast x86-64, LLVM
and (when qemu-aarch64-static is available) direct AArch64, then compares
stdout, exit status and registered trap codes against the VM reference. Also
checks direct -O0 vs -O2 parity on every fixture.
"""
from __future__ import annotations

import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
LANG = ROOT / "build" / "lang"
sys.path.insert(0, str(Path(__file__).resolve().parent))
import test_riscv64_direct as rv64  # noqa: E402
TRAP_RE = re.compile(r"\bR\d{4}\b")

POSITIVE = """\
global g_ro: i32 = 7;
fn tail_sum(n: i32, acc: i32) -> i32 {
  if n <= 0 { return acc; }
  return tail_sum(n - 1, acc + n);
}
fn comm(a: i32, b: i32) -> i32 {
  i32 x = a + b;
  i32 y = b + a;
  return x + y;
}
fn ro_load(x: i32) -> i32 {
  i32 a = g_ro + x;
  i32 b = g_ro * x;
  return a + b;
}
fn affine_n(n: i32) -> i32 {
  i32 i = 0;
  i32 s = 0;
  while i < n {
    s = s + i * 7;
    i = i + 1;
  }
  return s;
}
fn affine_down(n: i32) -> i32 {
  i32 i = n;
  i32 s = 0;
  while i > 0 {
    s = s + i * 3;
    i = i - 1;
  }
  return s;
}
fn affine_start(start: i32) -> i32 {
  i32 i = start;
  i32 s = 0;
  while i < 20 {
    s = s + i * 5;
    i = i + 1;
  }
  return s;
}
fn cse_f(n: i32, c: bool) -> i32 {
  i32 s = (n & 255) + (n & 255);
  if c {
    s = s + ((n & 255) * 2);
  } else {
    s = s + ((n & 255) + 3);
  }
  return s + (n & 255);
}
fn affine() -> i32 {
  i32 i = 1;
  i32 s = 0;
  while i < 100 {
    s = s + i * 7;
    i = i + 1;
  }
  return s;
}
fn nested() -> i32 {
  i32 s = 0;
  i32 i = 0;
  while i < 2 {
    i32 j = 0;
    while j < 3 {
      s = s + i * 10 + j;
      j = j + 1;
    }
    i = i + 1;
  }
  return s;
}
fn deferred(n: i32) -> i32 {
  defer { print_i32(9); print_nl(); }
  if n <= 0 { return 0; }
  return deferred(n - 1);
}
fn is_even(n: i32) -> i32 {
  if n == 0 { return 1; }
  return is_odd(n - 1);
}
fn is_odd(n: i32) -> i32 {
  if n == 0 { return 0; }
  return is_even(n - 1);
}
fn relay_b(n: i32, acc: i32) -> i32 {
  if n <= 0 { return acc; }
  return relay_a(n - 1, acc + 1);
}
fn relay_a(n: i32, acc: i32) -> i32 {
  if n <= 0 { return acc; }
  return relay_b(n - 1, acc + 1);
}
fn derived(n: i32) -> i32 {
  i32 i = 0;
  i32 j = 0;
  i32 s = 0;
  while i < n {
    s = s + j * 3;
    i = i + 1;
    j = j + 2;
  }
  return s;
}
fn symbolic(n: i32, k: i32) -> i32 {
  i32 i = 0;
  i32 s = 0;
  while i < n {
    s = s + i * k;
    i = i + 1;
  }
  return s;
}
fn main() -> i32 {
  print_i32(tail_sum(50, 0)); print_nl();
  print_i32(is_even(101)); print_nl();
  print_i32(relay_a(100, 0)); print_nl();
  print_i32(derived(10)); print_nl();
  print_i32(symbolic(10, 7)); print_nl();
  print_i32(cse_f(300, true)); print_nl();
  print_i32(cse_f(300, false)); print_nl();
  print_i32(comm(3, 4)); print_nl();
  print_i32(ro_load(5)); print_nl();
  print_i32(affine()); print_nl();
  print_i32(affine_n(100)); print_nl();
  print_i32(affine_down(10)); print_nl();
  print_i32(affine_start(7)); print_nl();
  print_i32(nested()); print_nl();
  print_i32(deferred(2)); print_nl();
  return 0;
}
"""


NATIVE_TAIL = """\
fn leaf(x: i32) -> i32 {
  return x * 3 + 1;
}
fn tail_count(n: i32, acc: i32) -> i32 {
  if n <= 0 { return acc; }
  return tail_count(n - 1, acc + 1);
}
fn call_leaf(x: i32) -> i32 {
  return leaf(x + 2);
}
fn main() -> i32 {
  print_i32(tail_count(100, 0)); print_nl();
  print_i32(call_leaf(7)); print_nl();
  return 0;
}
"""

NATIVE_TAIL_LOCAL_ADDR = """\
import std::sync;
fn main() -> i32 {
  mutex[i32] m = sync::mutex_i32_new_init(5);
  sync::LockI32 r = sync::mutex_i32_get(m);
  print_i32(r.value); print_nl();
  sync::mutex_i32_destroy(m);
  return 0;
}
"""

NATIVE_TAIL_DEEP = """\
fn leaf(x: i32) -> i32 {
  return x * 3 + 1;
}
fn tail_count(n: i32, acc: i32) -> i32 {
  if n <= 0 { return acc; }
  return tail_count(n - 1, acc + 1);
}
fn call_leaf(x: i32) -> i32 {
  return leaf(x + 2);
}
fn main() -> i32 {
  print_i32(tail_count(200000, 0)); print_nl();
  print_i32(call_leaf(7)); print_nl();
  return 0;
}
"""

RISCV_NATIVE_TAIL = """\
fn leaf(x: i32) -> i32 {
  return x * 3 + 1;
}
fn tail_count(n: i32, acc: i32) -> i32 {
  if n <= 0 { return acc; }
  return tail_count(n - 1, acc + 1);
}
fn call_leaf(x: i32) -> i32 {
  return leaf(x + 2);
}
fn chain_n(n: i32) -> i32 {
  i32 i = 0;
  i32 j = 0;
  i32 k = 0;
  i32 s = 0;
  while i < n {
    s = s + k * 3;
    i = i + 1;
    j = i * 2;
    k = j * 4;
  }
  return s;
}
fn main() -> i32 {
  print_i32(tail_count(30000, 0)); print_nl();
  print_i32(call_leaf(7)); print_nl();
  print_i32(chain_n(10)); print_nl();
  return 0;
}
"""

NATIVE_TAIL_TRAP = """\
fn tail_boom(n: i32) -> i32 {
  if n == 0 { return 10 / 0; }
  return tail_boom(n - 1);
}
fn main() -> i32 {
  print_i32(7); print_nl();
  print_i32(tail_boom(5)); print_nl();
  return 0;
}
"""

TAIL_NEGATIVE = """\
extern "C" fn c_agg(x: i32[2]) -> i32;
extern "C" fn c_id(x: i32) -> i32;
fn agg_take(x: i32[2]) -> i32 {
  return x[0] + x[1];
}
fn agg_wrap(x: i32[2]) -> i32 {
  return agg_take(x);
}
fn ext_agg_wrap(x: i32[2]) -> i32 {
  unchecked "extern aggregate" { return c_agg(x); }
}
fn ext_scalar_wrap(x: i32) -> i32 {
  unchecked "extern scalar" { return c_id(x); }
}
fn leaf2(x: i32) -> i32 {
  return x + 3;
}
fn non_tail(x: i32) -> i32 {
  return leaf2(x) + 1;
}
fn defer_tail(n: i32) -> i32 {
  defer { print_i32(9); print_nl(); }
  if n <= 0 { return 0; }
  return defer_tail(n - 1);
}
fn many9(a: i64, b: i64, c: i64, d: i64, e: i64, f: i64, g: i64,
          h: i64, i: i64) -> i64 {
  return a + b + c + d + e + f + g + h + i;
}
fn call_many() -> i64 {
  return many9(1, 2, 3, 4, 5, 6, 7, 8, 9);
}
fn main() -> i32 {
  i32[2] a = [1, 2];
  print_i32(agg_wrap(a)); print_nl();
  print_i32(ext_agg_wrap(a)); print_nl();
  print_i32(ext_scalar_wrap(5)); print_nl();
  print_i32(non_tail(4)); print_nl();
  print_i32(defer_tail(2)); print_nl();
  print_i64(call_many()); print_nl();
  return 0;
}
"""

PROFILE_SOURCE = """\
fn branchy(n: i32, cold: bool) -> i32 {
  defer { print_i32(9); print_nl(); }
  i32 s = 0;
  if cold {
    print_i32(111); print_nl();
    s = n / 0;
  } else {
    s = n + 1;
  }
  return s;
}
fn main() -> i32 {
  print_i32(branchy(5, false)); print_nl();
  print_i32(branchy(5, true)); print_nl();
  return 0;
}
"""

TAIL_TRAP = """\
fn boom(n: i32) -> i32 {
  if n == 0 { return 10 / 0; }
  return boom(n - 1);
}
fn main() -> i32 {
  print_i32(7); print_nl();
  print_i32(boom(4)); print_nl();
  return 0;
}
"""

AFFINE_TRAP = """\
fn main() -> i32 {
  i32 i = 1;
  i32 s = 0;
  print_i32(1); print_nl();
  while i < 1000 {
    s = s + i * 3000000;
    i = i + 1;
  }
  print_i32(s); print_nl();
  return 0;
}
"""

MUTUAL_TAIL_TRAP = """\
fn ta(n: i32) -> i32 {
  if n == 0 { return 10 / 0; }
  return tb(n - 1);
}
fn tb(n: i32) -> i32 {
  if n == 0 { return 20 / 0; }
  return ta(n - 1);
}
fn main() -> i32 {
  print_i32(7); print_nl();
  print_i32(ta(4)); print_nl();
  return 0;
}
"""

SYMBOLIC_TRAP = """\
fn sym(n: i32, k: i32) -> i32 {
  i32 i = 0;
  i32 s = 0;
  while i < n {
    s = s + i * k;
    i = i + 1;
  }
  return s;
}
fn main() -> i32 {
  print_i32(1); print_nl();
  print_i32(sym(100000, 100000)); print_nl();
  return 0;
}
"""

VECTOR = """\
fn main() -> i32 {
  f64[17] a = [1.0,-2.0,3.0,-4.0,5.0,-6.0,7.0,-8.0,9.0,-10.0,11.0,-12.0,13.0,-14.0,15.0,-16.0,17.0];
  f64[17] b = [2.0,4.0,6.0,8.0,10.0,12.0,14.0,16.0,18.0,20.0,22.0,24.0,26.0,28.0,30.0,32.0,34.0];
  i32 i = 0;
  while i < 17 {
    a[i] = (a[i] + b[i]) * 1.5 - b[i] / 4.0;
    i = i + 1;
  }
  i32 k = 0;
  while k < 17 {
    print_i32(a[k] as i32); print_nl();
    k = k + 1;
  }
  i64[17] x = [1,-2,3,-4,5,-6,7,-8,9,-10,11,-12,13,-14,15,-16,17];
  i64[17] y = [3,1,4,1,5,9,2,6,5,3,5,8,9,7,9,3,2];
  i32 j = 0;
  while j < 17 {
    x[j] = (x[j] * y[j] - x[j]) >> 1;
    j = j + 1;
  }
  i32 m = 0;
  while m < 17 {
    print_i64(x[m]); print_nl();
    m = m + 1;
  }
  i32[17] c = [0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0];
  i32 p = 0;
  while p < 17 {
    c[p] = -19;
    p = p + 1;
  }
  i32 n = 0;
  while n < 17 {
    print_i32(c[n]); print_nl();
    n = n + 1;
  }
  return 0;
}
"""

VECTOR_COMPARE = """\
fn main() -> i32 {
  i32[17] a = [1,5,3,9,2,7,4,8,0,6,10,-1,12,15,14,13,11];
  i32[17] b = [2,4,3,10,2,6,8,7,1,5,10,-2,13,14,15,12,11];
  bool[17] c = [false,false,false,false,false,false,false,false,false,false,false,false,false,false,false,false,false];
  i32 i = 0;
  while i < 17 { c[i] = a[i] < b[i]; i = i + 1; }
  i32 k = 0;
  while k < 17 {
    if c[k] { print_i32(1); } else { print_i32(0); }
    print_nl();
    k = k + 1;
  }
  f64[17] x = [1.0,-2.0,3.0,-4.0,5.0,-6.0,7.0,-8.0,9.0,-10.0,11.0,-12.0,13.0,-14.0,15.0,-16.0,17.0];
  f64[17] y = [2.0,-2.0,2.0,-5.0,5.0,6.0,8.0,-8.0,7.0,-9.0,11.0,-11.0,14.0,-14.0,13.0,-15.0,17.0];
  bool[17] d = [false,false,false,false,false,false,false,false,false,false,false,false,false,false,false,false,false];
  i32 j = 0;
  while j < 17 { d[j] = x[j] >= y[j]; j = j + 1; }
  i32 m = 0;
  while m < 17 {
    if d[m] { print_i32(1); } else { print_i32(0); }
    print_nl();
    m = m + 1;
  }
  return 0;
}
"""

VECTOR_TRAP = """\
fn main() -> i32 {
  print_i32(7); print_nl();
  i64[17] a = [1,2,3,4294967296,5,6,7,8,9,10,11,12,13,14,15,16,17];
  i64[17] b = [3,3,3,2147483648,3,3,3,3,3,3,3,3,3,3,3,3,3];
  i32 i = 0;
  while i < 17 {
    a[i] = a[i] * b[i];
    i = i + 1;
  }
  print_i64(a[0]); print_nl();
  return 0;
}
"""

VECTOR_REDUCE = """\
fn main() -> i32 {
  i32[17] a = [3,1,4,-1,5,9,2,6,5,3,5,8,9,7,9,3,-7];
  i32 mn = 100;
  i32 i = 0;
  while i < 17 {
    if a[i] < mn { mn = a[i]; }
    i = i + 1;
  }
  print_i32(mn); print_nl();
  u64[17] q = [3u64,1u64,18446744073709551600u64,1u64,5u64,9u64,2u64,6u64,5u64,3u64,5u64,8u64,9u64,7u64,9u64,3u64,4000000000000000000u64];
  u64 qx = 0u64;
  i32 j = 0;
  while j < 17 {
    if qx < q[j] { qx = q[j]; }
    j = j + 1;
  }
  print_u64(qx); print_nl();
  f64[17] f = [1.0,-2.0,3.0,-4.0,5.0,-6.0,7.0,-8.0,9.0,-10.0,11.0,-12.0,13.0,-14.0,15.0,-16.0,-17.0];
  f64 fm = 100.0;
  i32 k = 0;
  while k < 17 {
    if f[k] < fm { fm = f[k]; }
    k = k + 1;
  }
  print_i32(fm as i32); print_nl();
  return 0;
}
"""

PEELED_TRAP = """\
fn ovf(n: i32) -> i32 {
  i32 i = 0;
  i32 s = 0;
  while i < n {
    s = s + i * 100000;
    i = i + 1;
  }
  return s;
}
fn main() -> i32 {
  print_i32(1); print_nl();
  print_i32(ovf(30000)); print_nl();
  return 0;
}
"""


RUNTIME_PROFILE_SOURCE = """\
fn g(n: i32) -> i32 {
  i32 i = 0;
  i32 s = 0;
  while i < n {
    if i % 2 == 0 { s = s + i; } else { s = s - i; }
    i = i + 1;
  }
  return s;
}
fn main() -> i32 {
  defer { print_str("end\\n"); }
  i32 n = 5;
  if os_args_count() > 1 { n = 7; }
  print_i32(g(n)); print_nl();
  return 3;
}
"""

BRANCH_PROFILE_SOURCE = """\
fn branchy(n: i32, hot: bool) -> i32 {
  defer { print_i32(9); print_nl(); }
  i32 s = 0;
  if hot {
    print_i32(111); print_nl();
    s = n + 1;
  } else {
    print_i32(222); print_nl();
    s = n + 2;
  }
  return s;
}
fn main() -> i32 {
  print_i32(branchy(5, true)); print_nl();
  print_i32(branchy(7, true)); print_nl();
  return 0;
}
"""

TRAP_PROFILE_SOURCE = """\
fn early(n: i32) -> i32 {
  defer { print_str("cleanup\\n"); }
  if n == 0 { return 7 / 0; }
  return early(n - 1);
}
fn main() -> i32 {
  print_i32(1); print_nl();
  print_i32(early(3)); print_nl();
  return 0;
}
"""

FUNCTION_ORDER_SOURCE = """\
fn cold(n: i32) -> i32 {
  i32 i = 0;
  i32 s = 0;
  while i < n {
    s = s + i * 3 + (i ^ 5) * 7 + (i % 3);
    i = i + 1;
  }
  return s + 1;
}
fn hot(n: i32) -> i32 {
  i32 i = 0;
  i32 s = 0;
  while i < n {
    s = s + i * 5 + (i ^ 9) * 11 + (i % 5);
    i = i + 1;
  }
  return s + 2;
}
fn main() -> i32 {
  i32 k = 0;
  i32 total = 0;
  while k < 6 {
    total = total + hot(k + 2);
    k = k + 1;
  }
  total = total + cold(4);
  print_i32(total); print_nl();
  return 0;
}
"""


def parse_profile_text(text: str) -> dict:
    lines = text.splitlines()
    assert lines and lines[0] == "lore-ir-profile v1", text
    funcs: dict = {}
    cur = None
    for line in lines[1:]:
        if not line:
            continue
        parts = line.split()
        if parts[0] == "function":
            assert len(parts) == 2 and parts[1] not in funcs, line
            cur = {"entry": None, "blocks": {}, "edges": {}, "calls": {}}
            funcs[parts[1]] = cur
        elif parts[0] == "entry":
            assert cur is not None and cur["entry"] is None, line
            cur["entry"] = int(parts[1])
        elif parts[0] == "block":
            assert cur is not None and len(parts) == 3, line
            label = int(parts[1])
            assert label not in cur["blocks"], line
            cur["blocks"][label] = int(parts[2])
        elif parts[0] == "edge":
            assert cur is not None and len(parts) == 4, line
            key = (int(parts[1]), int(parts[2]))
            assert key not in cur["edges"], line
            cur["edges"][key] = int(parts[3])
        elif parts[0] == "call":
            assert cur is not None and len(parts) == 3, line
            assert parts[1] not in cur["calls"], line
            cur["calls"][parts[1]] = int(parts[2])
        elif parts[0] == "end":
            assert cur is not None, line
            cur = None
        else:
            raise AssertionError(line)
    assert cur is None, text
    return funcs

def fail(msg: str) -> None:
    raise AssertionError(msg)


def run(cmd, timeout=60):
    return subprocess.run([str(c) for c in cmd], text=True, timeout=timeout,
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE)


def normalized(result):
    traps = tuple(TRAP_RE.findall(result.stderr or ""))
    return (result.returncode, result.stdout, traps)


def main() -> int:
    if not LANG.exists():
        fail(f"missing compiler binary {LANG}")
    qemu = shutil.which("qemu-aarch64-static") or shutil.which("qemu-aarch64")
    tracks = ["direct", "fast", "llvm"]
    if qemu:
        tracks.append("arm64")
    cases = [
        ("positive", POSITIVE, 0),
        ("tail_local_addr", NATIVE_TAIL_LOCAL_ADDR, 0),
        ("tail_trap", TAIL_TRAP, 101),
        ("mutual_tail_trap", MUTUAL_TAIL_TRAP, 101),
        ("affine_trap", AFFINE_TRAP, 101),
        ("symbolic_trap", SYMBOLIC_TRAP, 101),
        ("peeled_trap", PEELED_TRAP, 101),
        ("vector", VECTOR, 0),
        ("vector_trap", VECTOR_TRAP, 101),
        ("vector_compare", VECTOR_COMPARE, 0),
        ("vector_reduce", VECTOR_REDUCE, 0),
    ]
    with tempfile.TemporaryDirectory(prefix="lang-opt-parity-") as tmp:
        tdir = Path(tmp)
        for name, src, want_rc in cases:
            path = tdir / f"{name}.lore"
            path.write_text(src, encoding="utf-8")
            vm = run([LANG, "run", path])
            if vm.returncode != want_rc:
                fail(f"{name}: VM rc {vm.returncode}, expected {want_rc}")
            ref = normalized(vm)
            for backend in tracks:
                for opt in (0, 2):
                    out = tdir / f"{name}_{backend}_O{opt}"
                    res = run([LANG, "build", f"--backend={backend}",
                               f"-O{opt}", path, "-o", out])
                    if res.returncode != 0:
                        fail(f"{name} {backend} -O{opt} build failed: "
                             f"{res.stderr}")
                    if backend == "arm64":
                        assert qemu is not None
                        got = run([qemu, out])
                    else:
                        got = run([out])
                    if normalized(got) != ref:
                        fail(f"{name} {backend} -O{opt} mismatch: "
                             f"vm={ref!r} got={normalized(got)!r}")
            # The tail and affine trap cases must keep the exact trap code.
            if want_rc == 101:
                want_trap = ("R0003"
                             if name in ("tail_trap", "mutual_tail_trap")
                             else "R0002")
                if ref[2] != (want_trap,):
                    fail(f"{name}: VM trap {ref[2]!r}, expected {want_trap}")
            if name == "peeled_trap" and ref[1] != "1\n":
                fail(f"{name}: VM stdout {ref[1]!r}, expected '1\\n'")
            if name == "tail_local_addr" and ref[1] != "5\n":
                fail(f"{name}: VM stdout {ref[1]!r}, expected '5\\n'")
        # Direct -O2 build must preserve deterministic optimized bytes.
        src_path = tdir / "det.lore"
        src_path.write_text(POSITIVE, encoding="utf-8")
        a = tdir / "det_a"
        b = tdir / "det_b"
        for out in (a, b):
            res = run([LANG, "build", "-O2", src_path, "-o", out])
            if res.returncode != 0:
                fail(f"determinism build failed: {res.stderr}")
        if a.read_bytes() != b.read_bytes():
            fail("optimized direct binary is not deterministic")
        # Stats-bearing IR dump at -O2 must also be byte-identical.
        ia = run([LANG, "build", "-O2", "--emit=ir", src_path])
        ib = run([LANG, "build", "-O2", "--emit=ir", src_path])
        if ia.returncode != 0 or ib.returncode != 0 or ia.stdout != ib.stdout:
            fail("optimized IR dump is not deterministic")
        if "$cse" not in ia.stdout or "$aff" not in ia.stdout:
            fail("expected CSE and affine temporaries in -O2 IR")
        if "$tail_s" not in ia.stdout or "$tail$" not in ia.stdout:
            fail("expected mutual tail-call trampoline IR in -O2 dump")

        # Profile-guided IR layout: deterministic profile, hot/cold reorder,
        # branch inversion/fallthrough, semantics/trap/defer parity and
        # byte-identical repeated builds.
        prof_src = tdir / "profile.lore"
        prof_src.write_text(PROFILE_SOURCE, encoding="utf-8")
        base_ir = run([LANG, "build", "-O2", "--emit=ir", prof_src])
        if base_ir.returncode != 0:
            fail(f"profile baseline IR build failed: {base_ir.stderr}")
        func_lines = base_ir.stdout.splitlines()
        in_branchy = False
        labels = []
        branch_target = None
        for line in func_lines:
            if " fn %" in line and " branchy(" in line:
                in_branchy = True
                continue
            if in_branchy and line.startswith("  fn "):
                break
            if in_branchy:
                lm = re.search(r"\blabel\s+-\s+L(\d+)", line)
                if lm:
                    labels.append(int(lm.group(1)))
                bm = re.search(r"\b(jz|jnz)\s+\S+\s+L(\d+)", line)
                if bm:
                    branch_target = int(bm.group(2))
        if branch_target is None or not labels:
            fail(f"profile fixture has no branch/labels: {base_ir.stdout}")
        hot_label = branch_target
        lines = ["lore-ir-profile v1", "function branchy", "entry 1000"]
        for lab in sorted(set(labels)):
            lines.append(f"block {lab} {990 if lab == hot_label else 10}")
        lines.append("end")
        profile_path = tdir / "branchy.prof"
        profile_path.write_text("\n".join(lines) + "\n", encoding="utf-8")
        vm_prof = run([LANG, "run", prof_src])
        prof_ref = normalized(vm_prof)
        if prof_ref[0] != 101 or prof_ref[1] != "9\n6\n111\n":
            fail(f"profile fixture VM mismatch: {prof_ref!r}")
        prof_ir_a = run([LANG, "build", "-O2", "--emit=ir",
                         f"--ir-profile={profile_path}", prof_src])
        prof_ir_b = run([LANG, "build", "-O2", "--emit=ir",
                         f"--ir-profile={profile_path}", prof_src])
        if prof_ir_a.returncode != 0 or prof_ir_b.returncode != 0:
            fail(f"profile IR build failed: {prof_ir_a.stderr}")
        if prof_ir_a.stdout == base_ir.stdout:
            fail("profile-guided layout did not change optimized IR")
        if prof_ir_a.stdout != prof_ir_b.stdout:
            fail("profile-guided IR layout is not deterministic")
        if "$aff" in prof_ir_a.stdout:
            fail("unexpected affine temporary in profile fixture")
        prof_bin_hashes = {}
        for backend in tracks:
            outs = []
            for idx in range(2):
                out = tdir / f"profile_{backend}_{idx}"
                extra = [f"--ir-profile={profile_path}"]
                res = run([LANG, "build", f"--backend={backend}",
                           "-O2", *extra, prof_src, "-o", out])
                if res.returncode != 0:
                    fail(f"profile {backend} build failed: {res.stderr}")
                outs.append(out.read_bytes())
                if backend == "arm64":
                    assert qemu is not None
                    got = run([qemu, out])
                else:
                    got = run([out])
                if normalized(got) != prof_ref:
                    fail(f"profile {backend} mismatch: vm={prof_ref!r} "
                         f"got={normalized(got)!r}")
            if outs[0] != outs[1]:
                fail(f"profile {backend} binary is not deterministic")
            prof_bin_hashes[backend] = outs[0]
        if prof_bin_hashes["direct"] == prof_bin_hashes["fast"]:
            fail("distinct backends unexpectedly emitted identical bytes")
        # Negative malformed/unsupported profile diagnostics (E0372).
        bad_profiles = {
            "bad_version": "lore-ir-profile v2\nfunction branchy\nentry 1\nend\n",
            "bad_count": "lore-ir-profile v1\nfunction branchy\nentry 12x\nend\n",
            "bad_syntax": "lore-ir-profile v1\nfunction branchy\nentry x\nend\n",
            "dup_entry": "lore-ir-profile v1\nfunction branchy\nentry 1\nentry 2\nend\n",
            "unterminated": "lore-ir-profile v1\nfunction branchy\nentry 1\n",
            "unknown_func": "lore-ir-profile v1\nfunction nope\nentry 1\nend\n",
            "unknown_label": "lore-ir-profile v1\nfunction branchy\nblock 999999 1\nend\n",
            "no_funcs": "lore-ir-profile v1\n",
            "dup_edge": "lore-ir-profile v1\nfunction branchy\n"
                        "edge 1 2 1\nedge 1 2 2\nend\n",
            "bad_edge_count": "lore-ir-profile v1\nfunction branchy\n"
                              "edge 1 2 x\nend\n",
            "bad_edge_arity": "lore-ir-profile v1\nfunction branchy\n"
                              "edge 1 2\nend\n",
            "non_cfg_edge": "lore-ir-profile v1\nfunction branchy\n"
                            "entry 1\nedge 999999 999998 1\nend\n",
            "dup_call": "lore-ir-profile v1\nfunction branchy\n"
                        "call helper 1\ncall helper 2\nend\n",
            "unknown_call": "lore-ir-profile v1\nfunction branchy\n"
                            "call nope 1\nend\n",
            "unknown_directive": "lore-ir-profile v1\nfunction branchy\n"
                                 "bogus 1\nend\n",
        }
        for name, text in bad_profiles.items():
            bp = tdir / f"{name}.prof"
            bp.write_text(text, encoding="utf-8")
            res = run([LANG, "build", "-O2", "--emit=ir",
                       f"--ir-profile={bp}", prof_src])
            if res.returncode == 0:
                fail(f"malformed profile {name} was accepted")
            if "E0372" not in res.stderr:
                fail(f"malformed profile {name} lacks E0372: {res.stderr}")
        missing = tdir / "missing.prof"
        res = run([LANG, "build", "-O2", "--emit=ir",
                   f"--ir-profile={missing}", prof_src])
        if res.returncode == 0 or "E0372" not in res.stderr:
            fail(f"missing profile did not fail with E0372: {res.stderr}")
        res = run([LANG, "build", "-O0", "--emit=ir",
                   f"--ir-profile={profile_path}", prof_src])
        if res.returncode == 0 or "E0372" not in res.stderr:
            fail(f"-O0 profile did not fail with E0372: {res.stderr}")

        # Runtime profile collection, deterministic merging and feedback.
        rp_src = tdir / "runtime_profile.lore"
        rp_src.write_text(RUNTIME_PROFILE_SOURCE, encoding="utf-8")
        rp_vm = run([LANG, "run", rp_src])
        rp_ref = normalized(rp_vm)
        if rp_ref != (3, "2\nend\n", ()):
            fail(f"runtime profile fixture VM mismatch: {rp_ref!r}")
        rp_out = tdir / "runtime_profile.prof"
        rp_bin_a = tdir / "rp_a"
        rp_bin_b = tdir / "rp_b"
        for out in (rp_bin_a, rp_bin_b):
            res = run([LANG, "build", "--no-cache", "-O2",
                       f"--profile-out={rp_out}", rp_src, "-o", out])
            if res.returncode != 0:
                fail(f"profile-out build failed: {res.stderr}")
        if rp_bin_a.read_bytes() != rp_bin_b.read_bytes():
            fail("profile-out executable is not deterministic")
        res = run([rp_bin_a])
        if normalized(res) != rp_ref:
            fail(f"profile-out run changed semantics: {normalized(res)!r} "
                 f"vs {rp_ref!r}")
        prof1 = rp_out.read_text(encoding="utf-8")
        prof1_b = rp_out.read_text(encoding="utf-8")
        if prof1 != prof1_b:
            fail("profile output changed between reads")
        pf = parse_profile_text(prof1)
        if pf.get("g", {}).get("entry") != 1:
            fail(f"missing g entry count in profile: {prof1}")
        if sorted(pf["g"]["blocks"].values()) != [1, 2, 5, 6]:
            fail(f"unexpected loop/branch counters: {pf['g']}")
        if pf.get("main", {}).get("entry") != 1:
            fail(f"missing main entry count: {prof1}")
        if not pf["g"]["edges"]:
            fail(f"missing g edge counters in profile: {prof1}")
        if sorted(sum(v for (src, _), v in pf["g"]["edges"].items()
                     if src == s) for s in set(src for src, _ in pf["g"]["edges"])) != [5, 6]:
            fail(f"unexpected g edge totals: {pf['g']['edges']}")
        if pf.get("main", {}).get("calls") != {"g": 1}:
            fail(f"missing main call count to g: {prof1}")
        if "edge " not in prof1 or "call g " not in prof1:
            fail(f"runtime profile lacks edge/call directives: {prof1}")
        # Second run with an argument takes a different trip count.
        prof_run1 = tdir / "run1.prof"
        prof_run1.write_text(prof1, encoding="utf-8")
        res = run([rp_bin_a, "arg"])
        if normalized(res) != (3, "3\nend\n", ()):
            fail(f"profile-out argument run mismatch: {normalized(res)!r}")
        prof2 = rp_out.read_text(encoding="utf-8")
        pf2 = parse_profile_text(prof2)
        if sorted(pf2["g"]["blocks"].values()) != [1, 3, 7, 8]:
            fail(f"unexpected argument-run counters: {pf2['g']}")
        prof_run2 = tdir / "run2.prof"
        prof_run2.write_text(prof2, encoding="utf-8")
        merged_a = tdir / "merged_a.prof"
        merged_b = tdir / "merged_b.prof"
        res = run([LANG, "profile", "merge", "-o", merged_a,
                   prof_run1, prof_run2])
        if res.returncode != 0:
            fail(f"profile merge failed: {res.stderr}")
        res = run([LANG, "profile", "merge", "--out", merged_b,
                   prof_run2, prof_run1])
        if res.returncode != 0 or merged_a.read_bytes() != merged_b.read_bytes():
            fail("profile merge is not deterministic/order-independent")
        merged = parse_profile_text(merged_a.read_text(encoding="utf-8"))
        if merged["g"]["entry"] != 2:
            fail(f"merged entry count mismatch: {merged['g']}")
        if sorted(merged["g"]["blocks"].values()) != [2, 5, 12, 14]:
            fail(f"merged block counters mismatch: {merged['g']}")
        if merged.get("main", {}).get("calls") != {"g": 2}:
            fail(f"merged call counters mismatch: {merged.get('main')}")
        expected_edges = {}
        for prof in (pf, pf2):
            for key, count in prof["g"]["edges"].items():
                expected_edges[key] = expected_edges.get(key, 0) + count
        if merged["g"]["edges"] != expected_edges:
            fail(f"merged edge counters mismatch: {merged['g']['edges']} "
                 f"vs {expected_edges}")
        # Single-input merge normalizes and is directly usable by --ir-profile.
        single = tdir / "single.prof"
        res = run([LANG, "profile", "merge", "-o", single, merged_a])
        if res.returncode != 0 or single.read_bytes() != merged_a.read_bytes():
            fail("single-input profile merge is not idempotent")
        # Runtime profile feedback changes hot/cold layout deterministically.
        bp_src = tdir / "branch_profile.lore"
        bp_src.write_text(BRANCH_PROFILE_SOURCE, encoding="utf-8")
        bp_prof = tdir / "branch.prof"
        bp_bin = tdir / "bp_bin"
        res = run([LANG, "build", "--no-cache", "-O2",
                   f"--profile-out={bp_prof}", bp_src, "-o", bp_bin])
        if res.returncode != 0:
            fail(f"branch profile build failed: {res.stderr}")
        bp_run = run([bp_bin])
        if bp_run.returncode != 0:
            fail(f"branch profile run failed: {normalized(bp_run)!r}")
        bp_merged = tdir / "branch_merged.prof"
        res = run([LANG, "profile", "merge", "-o", bp_merged, bp_prof])
        if res.returncode != 0:
            fail(f"branch profile merge failed: {res.stderr}")
        base_ir = run([LANG, "build", "--no-cache", "-O2", "--emit=ir",
                       bp_src])
        guided_ir_a = run([LANG, "build", "--no-cache", "-O2", "--emit=ir",
                           f"--ir-profile={bp_merged}", bp_src])
        guided_ir_b = run([LANG, "build", "--no-cache", "-O2", "--emit=ir",
                           f"--ir-profile={bp_merged}", bp_src])
        if base_ir.returncode != 0 or guided_ir_a.returncode != 0:
            fail("runtime profile IR build failed")
        if guided_ir_a.stdout == base_ir.stdout:
            fail("runtime profile did not change guided layout")
        if guided_ir_a.stdout != guided_ir_b.stdout:
            fail("runtime profile guided layout is not deterministic")
        for backend in tracks:
            outs = []
            for idx in range(2):
                out = tdir / f"bp_guided_{backend}_{idx}"
                res = run([LANG, "build", "--no-cache",
                           f"--backend={backend}", "-O2",
                           f"--ir-profile={bp_merged}", bp_src, "-o", out])
                if res.returncode != 0:
                    fail(f"guided runtime profile {backend} build failed: "
                         f"{res.stderr}")
                outs.append(out.read_bytes())
                got = (run([qemu, out]) if backend == "arm64"
                       else run([out]))
                if normalized(got) != normalized(bp_run):
                    fail(f"guided runtime profile {backend} mismatch: "
                         f"{normalized(got)!r} vs {normalized(bp_run)!r}")
            if outs[0] != outs[1]:
                fail(f"guided runtime profile {backend} binary not "
                     "deterministic")
        # Malformed/duplicate/overflow/missing merge diagnostics (E0372).
        bad_merge = {
            "dup_block": "lore-ir-profile v1\nfunction g\n"
                         "block 1 2\nblock 1 3\nend\n",
            "dup_func": "lore-ir-profile v1\nfunction g\nentry 1\nend\n"
                        "function g\nentry 1\nend\n",
            "dup_edge": "lore-ir-profile v1\nfunction g\n"
                        "edge 1 2 1\nedge 1 2 2\nend\n",
            "dup_call": "lore-ir-profile v1\nfunction g\n"
                        "call h 1\ncall h 2\nend\n",
            "bad_edge": "lore-ir-profile v1\nfunction g\n"
                        "edge 1 2 -1\nend\n",
            "bad_call": "lore-ir-profile v1\nfunction g\n"
                        "call h nope\nend\n",
            "bad_header": "lore-ir-profile v2\nfunction g\nentry 1\nend\n",
            "unterminated": "lore-ir-profile v1\nfunction g\nentry 1\n",
        }
        for name, text in bad_merge.items():
            bp = tdir / f"bad_merge_{name}.prof"
            bp.write_text(text, encoding="utf-8")
            res = run([LANG, "profile", "merge", bp])
            if res.returncode == 0 or "E0372" not in res.stderr:
                fail(f"bad merge input {name} did not fail E0372: "
                     f"{res.stderr}")
        res = run([LANG, "profile", "merge", tdir / "missing.prof"])
        if res.returncode == 0 or "E0372" not in res.stderr:
            fail(f"missing merge input did not fail E0372: {res.stderr}")
        mx = tdir / "max.prof"
        mx.write_text("lore-ir-profile v1\nfunction g\nentry "
                      "18446744073709551615\nend\n", encoding="utf-8")
        one = tdir / "one.prof"
        one.write_text("lore-ir-profile v1\nfunction g\nentry 1\nend\n",
                       encoding="utf-8")
        res = run([LANG, "profile", "merge", mx, one])
        if res.returncode == 0 or "E0372" not in res.stderr or \
                "overflow" not in res.stderr:
            fail(f"merge counter overflow did not fail loudly: {res.stderr}")
        res = run([LANG, "build", "--no-cache", "-O2",
                   f"--ir-profile={mx}", bp_src])
        if res.returncode == 0 or "E0372" not in res.stderr:
            fail(f"overflow profile input was not rejected: {res.stderr}")
        for label, extra in (
                ("edge", "edge 1 2 18446744073709551615\n"),
                ("call", "call g 18446744073709551615\n")):
            mx2 = tdir / f"max_{label}.prof"
            mx2.write_text(f"lore-ir-profile v1\nfunction f\n{extra}end\n",
                           encoding="utf-8")
            one2 = tdir / f"one_{label}.prof"
            one2.write_text(
                f"lore-ir-profile v1\nfunction f\n{extra.replace('51615', '51614')}end\n",
                encoding="utf-8")
            res = run([LANG, "profile", "merge", mx2, one2])
            if res.returncode == 0 or "E0372" not in res.stderr or \
                    "overflow" not in res.stderr or label not in res.stderr:
                fail(f"{label} merge counter overflow did not fail loudly: "
                     f"{res.stderr}")
        # Legacy v1 profiles without edge/call records remain accepted and
        # normalize to the same canonical v1 text.
        legacy = tdir / "legacy.prof"
        legacy.write_text(
            "lore-ir-profile v1\nfunction branchy\nentry 2\n"
            "block 0 0\nblock 1 2\nend\n", encoding="utf-8")
        legacy_norm = tdir / "legacy_norm.prof"
        res = run([LANG, "profile", "merge", "-o", legacy_norm, legacy])
        if res.returncode != 0:
            fail(f"legacy profile merge failed: {res.stderr}")
        legacy_ir = run([LANG, "build", "--no-cache", "-O2", "--emit=ir",
                         f"--ir-profile={legacy_norm}", bp_src])
        if legacy_ir.returncode != 0:
            fail(f"legacy profile was not accepted by --ir-profile: "
                 f"{legacy_ir.stderr}")
        # Runtime function entry/call counts reorder functions deterministically
        # and preserve parity across every supported backend.
        fn_src = tdir / "function_order.lore"
        fn_src.write_text(FUNCTION_ORDER_SOURCE, encoding="utf-8")
        fn_vm = normalized(run([LANG, "run", fn_src]))
        base_fn_ir = run([LANG, "build", "--no-cache", "-O2", "--emit=ir",
                          fn_src])
        if base_fn_ir.returncode != 0:
            fail(f"function-order baseline IR failed: {base_fn_ir.stderr}")
        base_order = re.findall(r"^  fn %\d+ (\w+)\(", base_fn_ir.stdout,
                                re.M)
        if base_order[:3] != ["cold", "hot", "main"]:
            fail(f"unexpected baseline function order: {base_order}")
        fn_prof = tdir / "function_order.prof"
        fn_bin = tdir / "fn_prof_bin"
        res = run([LANG, "build", "--no-cache", "-O2",
                   f"--profile-out={fn_prof}", fn_src, "-o", fn_bin])
        if res.returncode != 0:
            fail(f"function-order profile build failed: {res.stderr}")
        if normalized(run([fn_bin])) != fn_vm:
            fail("function-order profiled run changed semantics")
        fn_prof_text = fn_prof.read_text(encoding="utf-8")
        pfn = parse_profile_text(fn_prof_text)
        if pfn.get("hot", {}).get("entry") != 6 or \
                pfn.get("main", {}).get("calls") != {"hot": 6, "cold": 1}:
            fail(f"unexpected function-order call/entry counts: {pfn}")
        fn_guided = tdir / "fn_guided.prof"
        res = run([LANG, "profile", "merge", "-o", fn_guided, fn_prof])
        if res.returncode != 0:
            fail(f"function-order profile merge failed: {res.stderr}")
        guided_ir_a = run([LANG, "build", "--no-cache", "-O2", "--emit=ir",
                           f"--ir-profile={fn_guided}", fn_src])
        guided_ir_b = run([LANG, "build", "--no-cache", "-O2", "--emit=ir",
                           f"--ir-profile={fn_guided}", fn_src])
        if guided_ir_a.returncode != 0 or guided_ir_b.returncode != 0:
            fail(f"function-order guided IR failed: {guided_ir_a.stderr}")
        if guided_ir_a.stdout != guided_ir_b.stdout:
            fail("function-order guided IR is not deterministic")
        guided_order = re.findall(r"^  fn %\d+ (\w+)\(",
                                  guided_ir_a.stdout, re.M)
        if guided_order[:3] != ["hot", "cold", "main"]:
            fail(f"profile did not reorder hot function first: "
                 f"{guided_order}")
        for backend in tracks:
            outs = []
            for idx in range(2):
                out = tdir / f"fn_guided_{backend}_{idx}"
                res = run([LANG, "build", "--no-cache", f"--backend={backend}",
                           "-O2", f"--ir-profile={fn_guided}", fn_src, "-o",
                           out])
                if res.returncode != 0:
                    fail(f"function-order {backend} build failed: "
                         f"{res.stderr}")
                outs.append(out.read_bytes())
                got = (run([qemu, out]) if backend == "arm64" else run([out]))
                if normalized(got) != fn_vm:
                    fail(f"function-order {backend} mismatch: "
                         f"{normalized(got)!r} vs {fn_vm!r}")
            if outs[0] != outs[1]:
                fail(f"function-order {backend} binary is not deterministic")
        # Legacy profile without edge/call from branchy fixture still works.
        if parse_profile_text(prof1)["g"]["entry"] != 1:
            fail("runtime profile entry count mismatch")
        # Trapping/deferred programs preserve behavior and do not leave a
        # stale profile file.
        trap_src = tdir / "trap_profile.lore"
        trap_src.write_text(TRAP_PROFILE_SOURCE, encoding="utf-8")
        trap_vm = run([LANG, "run", trap_src])
        trap_prof = tdir / "trap.prof"
        trap_prof.write_text("stale\n", encoding="utf-8")
        trap_bin = tdir / "trap_bin"
        res = run([LANG, "build", "--no-cache", "-O2",
                   f"--profile-out={trap_prof}", trap_src, "-o", trap_bin])
        if res.returncode != 0:
            fail(f"trap profile build failed: {res.stderr}")
        trap_got = run([trap_bin])
        if normalized(trap_got) != normalized(trap_vm):
            fail(f"trap profile run changed semantics: "
                 f"{normalized(trap_got)!r} vs {normalized(trap_vm)!r}")
        if trap_prof.exists():
            fail("trapping profiled program left a stale profile file")
        # Unsupported/conflicting profile-out modes fail loud.
        res = run([LANG, "build", "--no-cache", "--backend=riscv64",
                   f"--profile-out={rp_out}", rp_src, "-o",
                   tdir / "rp_riscv"])
        if res.returncode != 2 or "not supported" not in res.stderr:
            fail(f"riscv64 profile-out did not fail loud: {res.stderr}")
        res = run([LANG, "build", "--no-cache", "-O2", "--emit=ir",
                   f"--profile-out={rp_out}", rp_src])
        if res.returncode != 2 or "only supported for executable" not in res.stderr:
            fail(f"emit profile-out did not fail loud: {res.stderr}")
        res = run([LANG, "build", "--no-cache", "-O2",
                   f"--profile-out={rp_out}", f"--ir-profile={single}",
                   rp_src, "-o", tdir / "rp_both"])
        if res.returncode != 2 or "cannot be combined" not in res.stderr:
            fail(f"profile-out+ir-profile did not fail loud: {res.stderr}")
        # Native tail-call lowering: at -O0/-O1 the IR optimizer leaves
        # direct tail calls alone, so the backend must emit a frame-teardown
        # tail jump (or LLVM musttail) for self/direct calls; unsupported
        # aggregate/extern-aggregate/multi-arg/defer sites stay normal calls.
        nt_src = tdir / "native_tail.lore"
        nt_src.write_text(NATIVE_TAIL, encoding="utf-8")
        nt_vm = normalized(run([LANG, "run", nt_src]))
        if nt_vm != (0, "100\n28\n", ()):
            fail(f"native tail VM mismatch: {nt_vm!r}")
        nt_deep = tdir / "native_tail_deep.lore"
        nt_deep.write_text(NATIVE_TAIL_DEEP, encoding="utf-8")
        nt_deep_ref = (0, "200000\n28\n", ())
        for backend in tracks:
            for opt in (0, 1):
                out = tdir / f"native_tail_{backend}_O{opt}"
                res = run([LANG, "build", "--no-cache", f"--backend={backend}",
                           f"-O{opt}", nt_deep, "-o", out])
                if res.returncode != 0:
                    fail(f"native tail {backend} -O{opt} build failed: "
                         f"{res.stderr}")
                got = run([qemu, out]) if backend == "arm64" else run([out])
                if normalized(got) != nt_deep_ref:
                    fail(f"native tail {backend} -O{opt} mismatch: "
                         f"{normalized(got)!r} vs {nt_deep_ref!r}")
        # Structural receipts: direct x64 jmp, arm64 b, LLVM musttail.
        res = run([LANG, "build", "--no-cache", "--backend=direct", "-O1",
                   "--emit=asm", nt_src, "-o", tdir / "native_tail_direct.s"])
        if res.returncode != 0:
            fail(f"native tail direct asm failed: {res.stderr}")
        dasm = (tdir / "native_tail_direct.s").read_text(encoding="utf-8")
        if not re.search(r"\bjmp lang_fn_\d+_tail_count\b", dasm) or \
                not re.search(r"\bjmp lang_fn_\d+_leaf\b", dasm):
            fail("direct x64 -O1 did not emit native self/direct tail jmps")
        if "arm64" in tracks:
            res = run([LANG, "build", "--no-cache", "--backend=arm64", "-O1",
                       "--emit=asm", nt_src, "-o", tdir / "native_tail_arm.s"])
            if res.returncode != 0:
                fail(f"native tail arm64 asm failed: {res.stderr}")
            aasm = (tdir / "native_tail_arm.s").read_text(encoding="utf-8")
            if not re.search(r"\bb lang_fn_\d+_tail_count\b", aasm) or \
                    not re.search(r"\bb lang_fn_\d+_leaf\b", aasm):
                fail("arm64 -O1 did not emit native self/direct tail branches")
        res = run([LANG, "build", "--no-cache", "--backend=llvm", "-O1",
                   "--emit=ir", nt_src])
        if res.returncode != 0:
            fail(f"native tail LLVM IR failed: {res.stderr}")
        if not re.search(r"musttail call i32 @\S*tail_count\(", res.stdout) \
                or not re.search(r"musttail call i32 @\S*leaf\(", res.stdout):
            fail("LLVM -O1 did not emit musttail self/direct calls")
        # RISC-V scalar subset: native tail has no shadow frame; jal x0 jumps
        # and an independent RV64I emulator validates deep tail recursion.
        rv_tail = tdir / "native_tail_riscv.lore"
        rv_tail.write_text(RISCV_NATIVE_TAIL, encoding="utf-8")
        for opt in (0, 1, 2):
            rv_out = tdir / f"native_tail_rv_O{opt}"
            res = run([LANG, "build", "--no-cache", "--backend=riscv64",
                       f"-O{opt}", rv_tail, "-o", rv_out])
            if res.returncode != 0:
                fail(f"native tail riscv64 -O{opt} build failed: "
                     f"{res.stderr}")
            rc, out_bytes, _err, _steps = rv64.emulator_run(rv_out.read_bytes())
            if rc != 0 or out_bytes != b"30000\n28\n1080\n":
                fail(f"native tail riscv64 -O{opt} mismatch: rc={rc} "
                     f"out={out_bytes!r}")
        res = run([LANG, "build", "--no-cache", "--backend=riscv64", "-O1",
                   "--emit=asm", rv_tail, "-o", tdir / "native_tail_rv.s"])
        if res.returncode != 0:
            fail(f"native tail riscv64 asm failed: {res.stderr}")
        rasm = (tdir / "native_tail_rv.s").read_text(encoding="utf-8")
        if not re.search(r"\bjal x0, lang_fn_\d+_tail_count\b", rasm) or \
                not re.search(r"\bjal x0, lang_fn_\d+_leaf\b", rasm):
            fail("riscv64 -O1 did not emit native self/direct tail jumps")

        # Affine multiply-derived chains and nested address scaling keep
        # identical observable behavior across every shared-IR backend.
        for corpus_name in ("optimizer_derived_chain.lore",
                            "optimizer_address_scaling.lore"):
            cpath = ROOT / "tests" / "differential" / "corpus" / corpus_name
            cvm = normalized(run([LANG, "run", cpath]))
            for backend in tracks:
                out = tdir / f"{corpus_name[:-5]}_{backend}"
                res = run([LANG, "build", "--no-cache", f"--backend={backend}",
                           "-O2", cpath, "-o", out])
                if res.returncode != 0:
                    fail(f"{corpus_name} {backend} build failed: {res.stderr}")
                got = run([qemu, out]) if backend == "arm64" else run([out])
                if normalized(got) != cvm:
                    fail(f"{corpus_name} {backend} mismatch: "
                         f"{normalized(got)!r} vs {cvm!r}")

        # Trap parity through native tail frames at -O0 and -O1.
        nt_trap = tdir / "native_tail_trap.lore"
        nt_trap.write_text(NATIVE_TAIL_TRAP, encoding="utf-8")
        trap_vm_ref = normalized(run([LANG, "run", nt_trap]))
        if trap_vm_ref != (101, "7\n", ("R0003",)):
            fail(f"native tail trap VM mismatch: {trap_vm_ref!r}")
        for backend in tracks:
            for opt in (0, 1):
                out = tdir / f"native_tail_trap_{backend}_O{opt}"
                res = run([LANG, "build", "--no-cache", f"--backend={backend}",
                           f"-O{opt}", nt_trap, "-o", out])
                if res.returncode != 0:
                    fail(f"native tail trap {backend} -O{opt} build failed: "
                         f"{res.stderr}")
                got = run([qemu, out]) if backend == "arm64" else run([out])
                if normalized(got) != trap_vm_ref:
                    fail(f"native tail trap {backend} -O{opt} mismatch: "
                         f"{normalized(got)!r} vs {trap_vm_ref!r}")
        for opt in (0, 1):
            rv_out = tdir / f"native_tail_trap_rv_O{opt}"
            res = run([LANG, "build", "--no-cache", "--backend=riscv64",
                       f"-O{opt}", nt_trap, "-o", rv_out])
            if res.returncode != 0:
                fail(f"native tail trap riscv64 -O{opt} build failed: "
                     f"{res.stderr}")
            rc, out_bytes, err_bytes, _steps = rv64.emulator_run(
                rv_out.read_bytes())
            err_text = err_bytes.decode("utf-8", "replace")
            if rc != 101 or out_bytes != b"7\n" or "R0003" not in err_text:
                fail(f"native tail trap riscv64 -O{opt} mismatch: rc={rc} "
                     f"out={out_bytes!r} err={err_text!r}")

        # Negative tail eligibility: aggregate signatures, extern aggregate,
        # non-tail calls, defer cleanup and >register argument lists remain
        # ordinary calls; a simple extern scalar tail call still tail-jumps.
        neg_src = tdir / "tail_negative.lore"
        neg_src.write_text(TAIL_NEGATIVE, encoding="utf-8")
        res = run([LANG, "build", "--no-cache", "--backend=direct", "-O1",
                   "--emit=asm", neg_src, "-o", tdir / "tail_neg_direct.s"])
        if res.returncode != 0:
            fail(f"tail negative direct asm failed: {res.stderr}")
        ndasm = (tdir / "tail_neg_direct.s").read_text(encoding="utf-8")
        if re.search(r"\bjmp lang_fn_\d+_agg_take\b", ndasm) or \
                re.search(r"\bjmp c_agg\b", ndasm) or \
                re.search(r"\bjmp lang_fn_\d+_leaf2\b", ndasm) or \
                re.search(r"\bjmp lang_fn_\d+_defer_tail\b", ndasm) or \
                re.search(r"\bjmp lang_fn_\d+_many9\b", ndasm):
            fail("direct x64 tail-lowered an unsupported tail site")
        if not re.search(r"\bjmp c_id\b", ndasm):
            fail("direct x64 did not native tail-jump a scalar extern call")
        res = run([LANG, "build", "--no-cache", "--backend=arm64", "-O1",
                   "--emit=asm", neg_src, "-o", tdir / "tail_neg_arm.s"])
        if res.returncode != 0:
            fail(f"tail negative arm64 asm failed: {res.stderr}")
        naasm = (tdir / "tail_neg_arm.s").read_text(encoding="utf-8")
        if re.search(r"\bb lang_fn_\d+_agg_take\b", naasm) or \
                re.search(r"\bb c_agg\b", naasm) or \
                re.search(r"\bb lang_fn_\d+_many9\b", naasm) or \
                re.search(r"\bb lang_fn_\d+_defer_tail\b", naasm):
            fail("arm64 tail-lowered an unsupported tail site")
        if not re.search(r"\bb c_id\b", naasm):
            fail("arm64 did not native tail-jump a scalar extern call")
        res = run([LANG, "build", "--no-cache", "--backend=llvm", "-O1",
                   "--emit=ir", neg_src])
        if res.returncode != 0:
            fail(f"tail negative LLVM IR failed: {res.stderr}")
        if "musttail" in res.stdout:
            fail("LLVM musttail-lowered an unsupported/defer tail site")
        # RISC-V rejects aggregate signatures and >8 argument calls fail closed.
        res = run([LANG, "build", "--no-cache", "--backend=riscv64", "-O1",
                   neg_src, "-o", tdir / "tail_neg_rv"])
        if res.returncode == 0 or "E0000" not in res.stderr:
            fail(f"riscv64 aggregate fixture did not fail closed: {res.stderr}")
    print(f"optimizer backend parity: OK ({', '.join(tracks)})")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
