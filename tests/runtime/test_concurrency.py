#!/usr/bin/env python3
"""Concurrency source-syntax tests (VM + native shared-runtime parity).

Covers the implemented core subset of spec/concurrency.md:
chan[T] channels (blocking/try/timed send+recv, close), scope + spawn +
Task handles (join/join_timeout/cancel checks), mutex/rwlock/atomic
wrappers, sleep/monotonic timing, and Send/scalar diagnostics.

Native execution is exercised with `lang build --runtime=shared` on x86-64
Linux; other hosts still run the VM/check assertions and skip native.
"""
from __future__ import annotations
import platform
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
LANG = ROOT / "build" / "lang"

PROGRAM = r'''
fn ping(ch: chan[i32]) -> i32 {
  chan_send(ch, 7);
  return 0;
}
fn noop() -> i32 { return 0; }

fn main() -> i32 {
  chan[i32] ch = chan_new[i32](1);
  i32 v = 0;
  print_bool(chan_try_recv(ch, v)); print_nl();
  scope { spawn ping(ch); }
  print_bool(chan_try_recv(ch, v)); print_nl();
  print_i32(v); print_nl();
  print_bool(chan_try_recv(ch, v)); print_nl();
  print_bool(chan_send(ch, 9)); print_nl();
  print_bool(chan_try_send(ch, 10)); print_nl();
  print_i32(chan_recv(ch)); print_nl();
  print_bool(chan_recv_timeout(ch, 0, v)); print_nl();
  print_bool(chan_send_timeout(ch, 11, 1000)); print_nl();
  print_bool(chan_recv_timeout(ch, 1000, v)); print_nl();
  print_i32(v); print_nl();
  print_bool(chan_close(ch)); print_nl();
  print_bool(chan_send(ch, 1)); print_nl();

  chan[i32] c2 = chan_new[i32](1);
  Task[i32] t = spawn ping(c2);
  print_bool(join(t)); print_nl();
  print_bool(join(t)); print_nl();
  print_i32(chan_recv(c2)); print_nl();
  Task[i32] t2 = spawn noop();
  print_bool(join_timeout(t2, 1000)); print_nl();

  mutex[i32] m = mutex_new[i32]();
  print_bool(mutex_lock(m)); print_nl();
  print_bool(mutex_trylock(m)); print_nl();
  print_bool(mutex_unlock(m)); print_nl();
  print_bool(mutex_trylock(m)); print_nl();
  print_bool(mutex_unlock(m)); print_nl();
  print_bool(mutex_lock_timeout(m, 1000)); print_nl();
  print_bool(mutex_unlock(m)); print_nl();
  print_bool(mutex_destroy(m)); print_nl();

  rwlock[i32] rw = rwlock_new[i32]();
  print_bool(rwlock_read_trylock(rw)); print_nl();
  print_bool(rwlock_write_trylock(rw)); print_nl();
  print_bool(rwlock_read_unlock(rw)); print_nl();
  print_bool(rwlock_write_trylock(rw)); print_nl();
  print_bool(rwlock_write_unlock(rw)); print_nl();
  print_bool(rwlock_read_lock_timeout(rw, 1000)); print_nl();
  print_bool(rwlock_read_unlock(rw)); print_nl();

  atomic[i32] a = atomic_new[i32](10);
  print_i32(atomic_load(a, 1)); print_nl();
  print_bool(atomic_store(a, 20, 2)); print_nl();
  print_i32(atomic_fetch_add(a, 5, 4)); print_nl();
  print_i32(atomic_load(a, 4)); print_nl();
  print_i32(atomic_fetch_sub(a, 3, 4)); print_nl();
  print_i32(atomic_load(a, 4)); print_nl();
  print_i32(atomic_swap(a, 100, 4)); print_nl();
  print_i32(atomic_cas(a, 100, 200, 4)); print_nl();
  print_i32(atomic_load(a, 4)); print_nl();
  print_i32(atomic_cas(a, 5, 9, 4)); print_nl();

  print_bool(task_yield()); print_nl();
  print_bool(task_cancelled()); print_nl();
  print_bool(sleep_ns(1)); print_nl();
  print_bool(monotonic_ns() >= 0); print_nl();
  return 0;
}
'''

EXPECTED = """false
true
7
false
true
false
9
false
true
true
11
true
false
true
false
7
true
true
false
true
true
true
true
true
true
true
false
true
true
true
true
true
10
true
20
25
25
22
22
100
200
200
true
false
true
true
"""

AGG_PROGRAM = r'''
struct Pair { a: i32, b: i32 }
fn push_str(ch: chan[str]) -> i32 {
  chan_send(ch, "hello");
  return 0;
}
fn push_pair(ch: chan[Pair]) -> i32 {
  chan_send(ch, Pair(3, 4));
  return 0;
}
fn echo_str(s: str) -> str { return s; }
fn add_pair(p: Pair) -> i32 { return p.a + p.b; }

fn main() -> i32 {
  chan[str] cs = chan_new[str](1);
  scope { spawn push_str(cs); }
  str s = chan_recv(cs);
  print_str(s); print_nl();

  chan[Pair] cp = chan_new[Pair](1);
  scope { spawn push_pair(cp); }
  Pair q = chan_recv(cp);
  print_i32(q.a); print_nl();
  print_i32(q.b); print_nl();

  Task[str] t = spawn echo_str("task");
  str out = "";
  print_bool(join_value(t, out)); print_nl();
  print_str(out); print_nl();

  Task[i32] t2 = spawn add_pair(Pair(5, 6));
  i32 sum = 0;
  print_bool(join_value(t2, sum)); print_nl();
  print_i32(sum); print_nl();
  return 0;
}
'''

AGG_EXPECTED = """hello
3
4
true
task
true
11
"""

ERROR_CASES = [
    ("""fn main() -> i32 { chan[fn()] c = chan_new[fn()](1); return 0; }""",
     "E0200"),
    ("""fn main() -> i32 { chan[void] c = chan_new[void](1); return 0; }""",
     "E0200"),
    ("""fn f(x: view i32) -> i32 { return *x; }
fn main() -> i32 { i32 a = 1; Task[i32] t = spawn f(&a); return 0; }""",
     "E0200"),
    ("""fn main() -> i32 { chan_new[i32](); return 0; }""",
     "E0201"),
]


def run(cmd, timeout=30):
    return subprocess.run([str(c) for c in cmd], capture_output=True,
                          text=True, timeout=timeout)


def must_ok(cmd):
    res = run(cmd)
    if res.returncode != 0:
        raise AssertionError(
            f"command failed ({res.returncode}): {cmd}\n"
            f"stdout:\n{res.stdout}\nstderr:\n{res.stderr}")
    return res


def main() -> int:
    if not LANG.is_file():
        print(f"missing {LANG}", file=sys.stderr)
        return 1
    with tempfile.TemporaryDirectory(prefix="lang-conc-") as td:
        tdp = Path(td)
        src = tdp / "conc.lore"
        src.write_text(PROGRAM, encoding="utf-8")
        must_ok([LANG, "check", str(src)])
        vm = must_ok([LANG, "run", str(src)])
        if vm.stdout != EXPECTED:
            raise AssertionError(
                f"VM output mismatch:\n--- expected ---\n{EXPECTED}"
                f"--- got ---\n{vm.stdout}")
        if platform.system() == "Linux" and platform.machine() in (
                "x86_64", "AMD64"):
            out = tdp / "conc.bin"
            must_ok([LANG, "build", "--runtime=shared", str(src), "-o",
                     str(out)])
            nat = must_ok([out])
            if nat.stdout != EXPECTED:
                raise AssertionError(
                    f"native output mismatch:\n--- expected ---\n{EXPECTED}"
                    f"--- got ---\n{nat.stdout}")
        agg = tdp / "conc_agg.lore"
        agg.write_text(AGG_PROGRAM, encoding="utf-8")
        must_ok([LANG, "check", str(agg)])
        vm = must_ok([LANG, "run", str(agg)])
        if vm.stdout != AGG_EXPECTED:
            raise AssertionError(
                f"VM aggregate output mismatch:\n--- expected ---\n"
                f"{AGG_EXPECTED}--- got ---\n{vm.stdout}")
        if platform.system() == "Linux" and platform.machine() in (
                "x86_64", "AMD64"):
            out = tdp / "conc_agg.bin"
            must_ok([LANG, "build", "--runtime=shared", str(agg), "-o",
                     str(out)])
            nat = must_ok([out])
            if nat.stdout != AGG_EXPECTED:
                raise AssertionError(
                    f"native aggregate output mismatch:\n--- expected ---\n"
                    f"{AGG_EXPECTED}--- got ---\n{nat.stdout}")
            if shutil.which("clang"):
                out = tdp / "conc_agg_llvm.bin"
                must_ok([LANG, "build", "--backend=llvm", str(agg), "-o",
                         str(out)])
                llvm = must_ok([out])
                if llvm.stdout != AGG_EXPECTED:
                    raise AssertionError(
                        f"LLVM aggregate output mismatch:\n--- expected ---\n"
                        f"{AGG_EXPECTED}--- got ---\n{llvm.stdout}")
        for i, (code, want) in enumerate(ERROR_CASES):
            bad = tdp / f"bad{i}.lore"
            bad.write_text(code, encoding="utf-8")
            res = run([LANG, "check", str(bad), "--json"])
            if res.returncode != 1 or want not in res.stdout:
                raise AssertionError(
                    f"expected {want} for case {i}, rc={res.returncode}, "
                    f"stdout={res.stdout!r}, stderr={res.stderr!r}")
    print("concurrency tests: OK")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
