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
  print_bool(join_timeout(t2, 1000000000)); print_nl();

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

GENERIC_PROGRAM = r'''
struct Payload[T] { value: T, flag: bool }
struct Envelope[T] { inner: Payload[T] }
trait Worker: Send {
  fn work() -> i32;
}
struct WorkerImpl { n: i32 }
impl Worker for WorkerImpl {
  fn work() -> i32 { return self.n; }
}
impl[T: Send] Send for Payload[T] {}
impl[T: Send + Share] Share for Payload[T] {}
impl[U: Send] Send for U {}
fn require_send[T: Send](x: T) -> T { return x; }
fn require_share[T: Share](x: T) -> T { return x; }
fn make_chan[T: Send](v: T) -> chan[T] {
  chan[T] c = chan_new[T](1);
  chan_send(c, v);
  return c;
}
fn take_env[T: Send](ch: chan[Envelope[T]]) -> Envelope[T] {
  return chan_recv(ch);
}
fn via_worker[T: Worker](x: T) -> i32 { return x.work(); }
fn produce[T: Send](ch: chan[T], v: T) -> i32 {
  chan_send(ch, v);
  return 0;
}
fn main() -> i32 {
  Payload[i32] p = require_send(Payload[i32](7, true));
  i32 i = require_share(1);
  chan[Envelope[i32]] c = make_chan[Envelope[i32]](Envelope[i32](p));
  Envelope[i32] e = take_env[i32](c);
  WorkerImpl w = WorkerImpl(3);
  i32 total = e.inner.value + i + via_worker(w);
  if e.inner.flag { total = total + 1; }
  chan[i32] q = chan_new[i32](1);
  scope { spawn produce[i32](q, total); }
  i32 got = chan_recv(q);
  print_i32(got); print_nl();
  return 0;
}
'''

GENERIC_EXPECTED = """12
"""

LOCK_PROGRAM = r'''
fn main() -> i32 {
  mutex[i64] m = mutex_new[i64](42);
  i64 v = 0;
  print_bool(mutex_get(m, v)); print_nl();
  print_i64(v); print_nl();
  print_bool(mutex_set(m, 99)); print_nl();
  print_bool(mutex_get(m, v)); print_nl();
  print_i64(v); print_nl();

  mutex[i32] m0 = mutex_new[i32]();
  i32 x = -1;
  print_bool(mutex_get(m0, x)); print_nl();
  print_i32(x); print_nl();

  mutex[bool] mb = mutex_new[bool](true);
  bool b = false;
  print_bool(mutex_get(mb, b)); print_nl();
  print_bool(b); print_nl();
  print_bool(mutex_set(mb, false)); print_nl();
  print_bool(mutex_get(mb, b)); print_nl();
  print_bool(b); print_nl();

  rwlock[i32] rw = rwlock_new[i32](7);
  print_bool(rwlock_get(rw, x)); print_nl();
  print_i32(x); print_nl();
  print_bool(rwlock_set(rw, 12)); print_nl();
  print_bool(rwlock_get(rw, x)); print_nl();
  print_i32(x); print_nl();

  mutex[i32] m2 = mutex_new[i32](3);
  print_bool(mutex_lock(m2)); print_nl();
  print_bool(mutex_trylock(m2)); print_nl();
  print_bool(mutex_unlock(m2)); print_nl();
  print_bool(mutex_get(m2, x)); print_nl();
  print_i32(x); print_nl();
  print_bool(mutex_destroy(m2)); print_nl();
  x = 123;
  print_bool(mutex_get(m2, x)); print_nl();
  print_i32(x); print_nl();

  rwlock[i32] rw2 = rwlock_new[i32](8);
  print_bool(rwlock_get(rw2, x)); print_nl();
  print_i32(x); print_nl();
  print_bool(rwlock_destroy(rw2)); print_nl();
  print_bool(rwlock_set(rw2, 5)); print_nl();
  return 0;
}
'''

LOCK_EXPECTED = """true
42
true
true
99
true
0
true
true
true
true
false
true
7
true
true
12
true
false
true
true
3
true
false
123
true
8
true
false
"""


GUARD_DROP_PROGRAM = r'''fn ret_guard(m: mutex[i32]) -> i32 {
  MutexGuard[i32] g = mutex_guard_lock(m);
  i32 v = 0;
  bool ok = mutex_guard_get(g, v);
  ok = mutex_guard_set(g, v + 1);
  return v + 1;
}
fn loop_guard(m: mutex[i32]) -> i32 {
  i32 i = 0;
  i32 total = 0;
  while i < 4 {
    MutexGuard[i32] g = mutex_guard_lock(m);
    i = i + 1;
    if i == 2 {
      i32 v = 0;
      bool ok = mutex_guard_get(g, v);
      total = total + v;
      continue;
    }
    if i == 3 {
      break;
    }
    i32 v = 0;
    bool ok = mutex_guard_get(g, v);
    total = total + v;
  }
  return total + i;
}
fn cond_unlock(m: mutex[i32], c: bool) -> void {
  MutexGuard[i32] g = mutex_guard_lock(m);
  if c {
    bool ok = mutex_guard_unlock(g);
  }
}
fn defer_guard(m: mutex[i32]) -> void {
  MutexGuard[i32] g = mutex_guard_lock(m);
  defer {
    bool held = mutex_trylock(m);
    print_bool(held); print_nl();
  }
  return;
}
fn defer_after_unlock(m: mutex[i32]) -> void {
  MutexGuard[i32] g = mutex_guard_lock(m);
  bool ok = mutex_guard_unlock(g);
  defer {
    bool got = mutex_trylock(m);
    print_bool(got); print_nl();
    if got {
      bool done = mutex_unlock(m);
    }
  }
}
fn bool_guard(m: mutex[bool]) -> bool {
  MutexGuard[bool] g = mutex_guard_lock(m);
  bool v = false;
  bool ok = mutex_guard_get(g, v);
  ok = mutex_guard_set(g, !v);
  return v;
}
fn i64_guard(m: mutex[i64]) -> i64 {
  MutexGuard[i64] g = mutex_guard_lock(m);
  i64 v = 0;
  bool ok = mutex_guard_get(g, v);
  ok = mutex_guard_set(g, v + 100);
  return v;
}
fn rw_read_guard(rw: rwlock[i32]) -> i32 {
  RwLockGuard[i32] rg = rwlock_read_guard(rw);
  i32 v = 0;
  bool ok = rwlock_guard_get(rg, v);
  return v;
}
fn rw_write_guard(rw: rwlock[i32]) -> i32 {
  RwLockGuard[i32] wg = rwlock_write_guard(rw);
  i32 v = 0;
  bool ok = rwlock_guard_get(wg, v);
  ok = rwlock_guard_set(wg, v + 1);
  return v;
}
fn main() -> i32 {
  mutex[i32] m = mutex_new[i32](7);
  print_i32(ret_guard(m)); print_nl();
  print_bool(mutex_trylock(m)); print_nl();
  print_bool(mutex_unlock(m)); print_nl();
  print_i32(loop_guard(m)); print_nl();
  print_bool(mutex_trylock(m)); print_nl();
  print_bool(mutex_unlock(m)); print_nl();
  cond_unlock(m, true);
  print_bool(mutex_trylock(m)); print_nl();
  print_bool(mutex_unlock(m)); print_nl();
  cond_unlock(m, false);
  print_bool(mutex_trylock(m)); print_nl();
  print_bool(mutex_unlock(m)); print_nl();
  defer_guard(m);
  print_bool(mutex_trylock(m)); print_nl();
  print_bool(mutex_unlock(m)); print_nl();
  defer_after_unlock(m);
  print_bool(mutex_trylock(m)); print_nl();
  print_bool(mutex_unlock(m)); print_nl();
  mutex[bool] mb = mutex_new[bool](false);
  print_bool(bool_guard(mb)); print_nl();
  print_bool(mutex_trylock(mb)); print_nl();
  print_bool(mutex_unlock(mb)); print_nl();
  bool bv = false;
  print_bool(mutex_get(mb, bv)); print_nl();
  print_bool(bv); print_nl();
  mutex[i64] mi = mutex_new[i64](5);
  print_i64(i64_guard(mi)); print_nl();
  print_bool(mutex_trylock(mi)); print_nl();
  print_bool(mutex_unlock(mi)); print_nl();
  i64 iv = 0;
  print_bool(mutex_get(mi, iv)); print_nl();
  print_i64(iv); print_nl();
  rwlock[i32] rw = rwlock_new[i32](9);
  print_i32(rw_read_guard(rw)); print_nl();
  print_bool(rwlock_write_trylock(rw)); print_nl();
  print_bool(rwlock_write_unlock(rw)); print_nl();
  print_i32(rw_write_guard(rw)); print_nl();
  print_bool(rwlock_read_trylock(rw)); print_nl();
  print_bool(rwlock_read_unlock(rw)); print_nl();
  return 0;
}
'''

GUARD_DROP_EXPECTED = """8
true
true
19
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
false
true
true
true
true
5
true
true
true
105
9
true
true
9
true
true
"""

ATOMIC_EDGE_PROGRAM = r'''fn main() -> i32 {
  atomic[i32] a = atomic_new[i32](12);
  print_i32(atomic_fetch_or(a, 3, 3)); print_nl();
  print_i32(atomic_load(a, 1)); print_nl();
  print_i32(atomic_fetch_and(a, 10, 3)); print_nl();
  print_i32(atomic_load(a, 4)); print_nl();
  print_i32(atomic_fetch_xor(a, 15, 3)); print_nl();
  print_i32(atomic_load(a, 4)); print_nl();
  print_i32(atomic_cas(a, 5, 21, 4)); print_nl();
  print_i32(atomic_cas(a, 5, 99, 4)); print_nl();
  print_i32(atomic_load(a, 1)); print_nl();
  atomic[bool] ab = atomic_new[bool](false);
  print_bool(atomic_load(ab, 1)); print_nl();
  print_bool(atomic_store(ab, true, 2)); print_nl();
  print_bool(atomic_swap(ab, false, 4)); print_nl();
  print_bool(atomic_load(ab, 4)); print_nl();
  return 0;
}
'''

ATOMIC_EDGE_EXPECTED = """12
15
15
10
10
5
5
21
21
false
true
true
false
"""

CHAN_EDGE_PROGRAM = r'''fn main() -> i32 {
  chan[i32] ch = chan_new[i32](2);
  print_bool(chan_try_send(ch, 1)); print_nl();
  print_bool(chan_send_timeout(ch, 2, 0)); print_nl();
  print_bool(chan_send_timeout(ch, 3, 0)); print_nl();
  print_bool(chan_try_send(ch, 3)); print_nl();
  i32 v = 0;
  print_bool(chan_try_recv(ch, v)); print_nl();
  print_i32(v); print_nl();
  print_bool(chan_recv_timeout(ch, 0, v)); print_nl();
  print_i32(v); print_nl();
  v = 77;
  print_bool(chan_recv_timeout(ch, 0, v)); print_nl();
  print_i32(v); print_nl();
  print_bool(chan_close(ch)); print_nl();
  print_bool(chan_try_send(ch, 9)); print_nl();
  print_bool(chan_try_recv(ch, v)); print_nl();
  print_bool(chan_recv_timeout(ch, 0, v)); print_nl();
  print_bool(chan_close(ch)); print_nl();
  print_bool(chan_destroy(ch)); print_nl();
  return 0;
}
'''

CHAN_EDGE_EXPECTED = """true
true
false
false
true
1
true
2
false
77
true
false
false
false
true
true
"""

RW_GUARD_LOCK_TRAP_PROGRAM = r'''fn main() -> i32 {
  rwlock[i32] rw = rwlock_new[i32](1);
  bool ok = rwlock_write_lock(rw);
  RwLockGuard[i32] g = rwlock_write_guard(rw);
  return 0;
}
'''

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
    ("""fn main() -> i32 { mutex[str] m = mutex_new[str](); return 0; }""",
     "E0200"),
    ("""struct P { x: i32 }
fn main() -> i32 { rwlock[P] r = rwlock_new[P](); return 0; }""",
     "E0200"),
    ("""fn main() -> i32 { mutex[i32] m = mutex_new[i32](true); return 0; }""",
     "E0200"),
    ("""fn main() -> i32 { mutex[i32] m = mutex_new[i32](1, 2); return 0; }""",
     "E0201"),
    ("""fn main() -> i32 { mutex[i32] m = mutex_new[i32]();
  i32 v = 0; mutex_get(m, 1); return 0; }""",
     "E0200"),
    ("""fn w() -> void { }
fn main() -> i32 { Task[void] t = spawn w() after true; return 0; }""",
     "E0200"),
    ("""fn w() -> i32 { return 1; }
fn main() -> i32 { Timer t = timer w(); return 0; }""",
     "E0200"),
    ("""fn w(x: view i32) -> void { }
fn main() -> i32 { i32 v = 1; Timer t = timer w(&v); return 0; }""",
     "E0200"),
    ("""fn w() -> void { }
fn main() -> i32 { Timer t = timer w(); bool ok = timer_arm(t); return 0; }""",
     "E0201"),
    ("""fn main() -> i32 { i64 v = 1; Timer t = timer_arm(v, 1); return 0; }""",
     "E0200"),
    ("""fn bad[T](x: T) -> chan[T] {
  chan[T] c = chan_new[T](1);
  chan_send(c, x);
  return c;
}
fn main() -> i32 { return 0; }""", "E0200"),
    ("""struct Wrap[T] { v: T }
fn main() -> i32 {
  chan[Wrap[view i32]] c = chan_new[Wrap[view i32]](1);
  return 0;
}""", "E0200"),
    ("""struct Holder { p: ptr[i32] }
fn main() -> i32 {
  chan[Holder] c = chan_new[Holder](1);
  return 0;
}""", "E0200"),
    ("""struct Holder { p: ptr[i32] }
impl Send for Holder {}
fn main() -> i32 { return 0; }""", "E0200"),
    ("""fn need[T: Share](x: T) -> i32 { return 0; }
fn noop() -> i32 { return 1; }
fn main() -> i32 {
  Task[i32] t = spawn noop();
  return need[Task[i32]](t);
}""", "E0200"),
    ("""struct Bad { g: MutexGuard[i32] }""", "E0200"),
    ("""type Bad = RwLockGuard[str];""", "E0200"),
    ("""fn take(g: MutexGuard[i32]) -> void { }""", "E0200"),
    ("""fn main() -> i32 {
  mutex[i32] m = mutex_new[i32](1);
  MutexGuard[i32] g = mutex_guard_lock(m);
  bool ok = mutex_guard_unlock(g);
  ok = mutex_guard_unlock(g);
  return 0;
}""", "E0304"),
    ("""fn sink(x: i32) -> void { }
fn main() -> i32 {
  mutex[i32] m = mutex_new[i32](1);
  MutexGuard[i32] g = mutex_guard_lock(m);
  sink(g);
  return 0;
}""", "E0200"),
    ("""fn main() -> i32 {
  chan[MutexGuard[i32]] c = chan_new[MutexGuard[i32]](1);
  return 0;
}""", "E0200"),
    ("""fn main() -> i32 {
  chan[RwLockGuard[i32]] c = chan_new[RwLockGuard[i32]](1);
  return 0;
}""", "E0200"),
    ("""fn need[T: Send](x: T) -> i32 { return 0; }
fn main() -> i32 {
  mutex[i32] m = mutex_new[i32](1);
  MutexGuard[i32] g = mutex_guard_lock(m);
  return need[MutexGuard[i32]](g);
}""", "E0200"),
    ("""fn need[T: Share](x: T) -> i32 { return 0; }
fn main() -> i32 {
  rwlock[i32] r = rwlock_new[i32](1);
  RwLockGuard[i32] g = rwlock_read_guard(r);
  return need[RwLockGuard[i32]](g);
}""", "E0200"),
]




DELAYED_TIMER_PROGRAM = r'''
struct Packet { id: i32, val: i32 }
fn delayed_i32(ch: chan[i32], v: i32) -> i32 {
  chan_send(ch, v + 1);
  return v * 2;
}
fn delayed_str(ch: chan[str], s: str) -> void {
  chan_send(ch, s);
}
fn timer_mark(ch: chan[i32], v: i32) -> void {
  chan_send(ch, v);
}
fn timer_pair(ch: chan[Packet], id: i32, val: i32) -> void {
  chan_send(ch, Packet(id, val));
}
fn timer_str(ch: chan[str], s: str) -> void {
  chan_send(ch, s);
}

fn main() -> i32 {
  chan[i32] c1 = chan_new[i32](1);
  Task[i32] t1 = spawn delayed_i32(c1, 20) after 1000000;
  i32 out = 0;
  print_bool(join_value(t1, out)); print_nl();
  print_i32(out); print_nl();
  print_i32(chan_recv(c1)); print_nl();
  print_bool(join_value(t1, out)); print_nl();

  chan[i32] c2 = chan_new[i32](1);
  Task[i32] t2 = spawn delayed_i32(c2, 5) after 20000000;
  print_bool(join_timeout_value(t2, 0, out)); print_nl();
  print_bool(join_value(t2, out)); print_nl();
  print_i32(out); print_nl();
  print_i32(chan_recv(c2)); print_nl();

  chan[i32] c3 = chan_new[i32](1);
  scope {
    spawn delayed_i32(c3, 7) after 1000000;
  }
  print_i32(chan_recv(c3)); print_nl();

  chan[str] cs = chan_new[str](1);
  Task[void] ts = spawn delayed_str(cs, "late") after 1000000;
  print_bool(join(ts)); print_nl();
  print_str(chan_recv(cs)); print_nl();

  chan[Packet] tp = chan_new[Packet](1);
  Timer tm = timer timer_pair(tp, 3, 4);
  print_bool(timer_arm(tm, 1000000)); print_nl();
  sleep_ns(20000000);
  Packet p = chan_recv(tp);
  print_i32(p.id); print_nl();
  print_i32(p.val); print_nl();
  print_bool(timer_arm(tm, 1000000)); print_nl();
  sleep_ns(20000000);
  Packet p2 = chan_recv(tp);
  print_i32(p2.id); print_nl();
  print_i32(p2.val); print_nl();
  print_bool(timer_cancel(tm)); print_nl();
  print_bool(timer_destroy(tm)); print_nl();
  print_bool(timer_cancel(tm)); print_nl();
  print_bool(timer_arm(tm, 1000)); print_nl();

  chan[i32] tc = chan_new[i32](1);
  Timer tct = timer timer_mark(tc, 42);
  print_bool(timer_arm(tct, 100000000)); print_nl();
  print_bool(timer_destroy(tct)); print_nl();
  print_bool(timer_cancel(tct)); print_nl();
  print_bool(timer_destroy(tct)); print_nl();
  sleep_ns(5000000);
  i32 tv = 0;
  print_bool(chan_try_recv(tc, tv)); print_nl();

  chan[str] tsc = chan_new[str](1);
  Timer tstr = timer timer_str(tsc, "tick");
  print_bool(timer_arm(tstr, 1000000)); print_nl();
  sleep_ns(20000000);
  print_str(chan_recv(tsc)); print_nl();
  print_bool(timer_destroy(tstr)); print_nl();

  chan[i32] trc = chan_new[i32](1);
  Timer tr = timer timer_mark(trc, 9);
  print_bool(timer_arm(tr, 100000000)); print_nl();
  print_bool(timer_arm(tr, 1000000)); print_nl();
  sleep_ns(20000000);
  print_i32(chan_recv(trc)); print_nl();
  print_bool(timer_destroy(tr)); print_nl();
  return 0;
}
'''

DELAYED_TIMER_EXPECTED = """true
40
21
false
false
true
10
6
8
true
late
true
3
4
true
3
4
true
true
false
false
true
false
true
true
false
true
tick
true
true
true
9
true
"""

GUARD_PROGRAM = r'''
fn auto_mutex(m: mutex[i32]) -> void {
  MutexGuard[i32] g = mutex_guard_lock(m);
  i32 v = 0;
  bool ok = mutex_guard_get(g, v);
  print_i32(v); print_nl();
  ok = mutex_guard_set(g, 41);
  ok = mutex_guard_get(g, v);
  print_i32(v); print_nl();
}
fn explicit_mutex(m: mutex[i32]) -> void {
  MutexGuard[i32] g = mutex_guard_lock(m);
  bool ok = mutex_guard_unlock(g);
  print_bool(ok); print_nl();
}
fn auto_rw_read(rw: rwlock[i32]) -> void {
  RwLockGuard[i32] g = rwlock_read_guard(rw);
  i32 v = 0;
  bool ok = rwlock_guard_get(g, v);
  print_i32(v); print_nl();
}
fn auto_rw_write(rw: rwlock[i32]) -> void {
  RwLockGuard[i32] g = rwlock_write_guard(rw);
  bool ok = rwlock_guard_set(g, 88);
}
fn main() -> i32 {
  mutex[i32] m = mutex_new[i32](5);
  auto_mutex(m);
  bool ok = mutex_lock(m);
  print_bool(ok); print_nl();
  ok = mutex_unlock(m);
  print_bool(ok); print_nl();
  i32 v = 0;
  ok = mutex_get(m, v);
  print_i32(v); print_nl();
  explicit_mutex(m);
  ok = mutex_trylock(m);
  print_bool(ok); print_nl();
  ok = mutex_unlock(m);
  print_bool(ok); print_nl();
  rwlock[i32] rw = rwlock_new[i32](7);
  auto_rw_read(rw);
  auto_rw_write(rw);
  ok = rwlock_write_lock(rw);
  print_bool(ok); print_nl();
  ok = rwlock_write_unlock(rw);
  print_bool(ok); print_nl();
  ok = rwlock_get(rw, v);
  print_i32(v); print_nl();
  return 0;
}
'''

GUARD_EXPECTED = """5
41
true
true
41
true
true
true
7
true
true
88
"""

GUARD_READWRITE_TRAP_PROGRAM = r'''
fn main() -> i32 {
  rwlock[i32] rw = rwlock_new[i32](1);
  RwLockGuard[i32] g = rwlock_read_guard(rw);
  bool ok = rwlock_guard_set(g, 2);
  return 0;
}
'''

GUARD_LOCK_TRAP_PROGRAM = r'''
fn main() -> i32 {
  mutex[i32] m = mutex_new[i32](1);
  bool ok = mutex_destroy(m);
  MutexGuard[i32] g = mutex_guard_lock(m);
  return 0;
}
'''

BAD_DELAY_PROGRAM = r'''
fn noop() -> void {
}
fn main() -> i32 {
  Task[void] t = spawn noop() after -1;
  return 0;
}
'''


TIMER_SCOPE_PROGRAM = r'''
fn mark(ch: chan[i32], v: i32) -> void {
  chan_send(ch, v);
}
fn main() -> i32 {
  chan[i32] c = chan_new[i32](8);
  scope {
    Timer t = timer mark(c, 7);
    print_bool(timer_arm(t, 1000000)); print_nl();
    print_bool(timer_join_timeout(t, 0)); print_nl();
    print_bool(timer_join(t)); print_nl();
    print_bool(timer_join(t)); print_nl();
  }
  print_i32(chan_recv(c)); print_nl();
  scope {
    Timer t = timer mark(c, 9);
    print_bool(timer_arm(t, 1000000)); print_nl();
    print_bool(timer_cancel(t)); print_nl();
  }
  i32 v = 0;
  print_bool(chan_try_recv(c, v)); print_nl();
  scope {
    Timer t = timer mark(c, 11);
    print_bool(timer_arm(t, 1000000)); print_nl();
    print_bool(timer_destroy(t)); print_nl();
  }
  print_i32(chan_recv(c)); print_nl();
  scope {
    Timer t = timer mark(c, 13);
    print_bool(timer_arm(t, 1000000)); print_nl();
    print_bool(timer_cancel(t)); print_nl();
    print_bool(timer_destroy(t)); print_nl();
  }
  print_bool(chan_try_recv(c, v)); print_nl();
  scope {
    i32 i = 0;
    while i < 3 {
      Timer t = timer mark(c, i + 20);
      print_bool(timer_arm(t, 1000000)); print_nl();
      i = i + 1;
    }
  }
  print_i32(chan_recv(c)); print_nl();
  print_i32(chan_recv(c)); print_nl();
  print_i32(chan_recv(c)); print_nl();
  Timer outer = timer mark(c, 30);
  print_bool(timer_arm(outer, 1000000)); print_nl();
  print_bool(timer_join_timeout(outer, 5000000)); print_nl();
  print_i32(chan_recv(c)); print_nl();
  print_bool(timer_destroy(outer)); print_nl();
  return 0;
}
'''

TIMER_SCOPE_EXPECTED = """true
false
true
true
7
true
true
false
true
false
11
true
true
true
false
true
true
true
20
21
22
true
true
30
true
"""

BAD_TIMER_JOIN_TIMEOUT_PROGRAM = r'''
fn noop() -> void {
}
fn main() -> i32 {
  Timer t = timer noop();
  bool ok = timer_join_timeout(t, -1);
  return 0;
}
'''

BAD_TIMER_DELAY_PROGRAM = r'''
fn noop() -> void {
}
fn main() -> i32 {
  Timer t = timer noop();
  bool ok = timer_arm(t, -5);
  return 0;
}
'''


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


def native_engines() -> list[tuple[str, list[str], list[str]]]:
    """(label, build args, execution prefix) for available native targets."""
    engines: list[tuple[str, list[str], list[str]]] = []
    if platform.system() != "Linux" or platform.machine() not in (
            "x86_64", "AMD64"):
        return engines
    engines.append(("direct", ["--runtime=shared"], []))
    engines.append(("fast", ["--backend=fast", "--runtime=shared"], []))
    if shutil.which("clang"):
        engines.append(("llvm", ["--backend=llvm"], []))
    qemu = shutil.which("qemu-aarch64-static") or shutil.which("qemu-aarch64")
    arm_asm = shutil.which("clang") or shutil.which("aarch64-linux-gnu-as")
    if qemu and arm_asm:
        engines.append(("arm64", ["--backend=arm64", "--runtime=shared"],
                        [qemu]))
    return engines


def verify_program(tdp: Path, stem: str, source: str,
                   expected: str) -> None:
    src = tdp / f"{stem}.lore"
    src.write_text(source, encoding="utf-8")
    must_ok([LANG, "check", str(src)])
    vm = must_ok([LANG, "run", str(src)])
    if vm.stdout != expected:
        raise AssertionError(
            f"VM {stem} output mismatch:\n--- expected ---\n{expected}"
            f"--- got ---\n{vm.stdout}")
    for label, build_args, prefix in native_engines():
        out = tdp / f"{stem}_{label}.bin"
        must_ok([LANG, "build"] + build_args + [str(src), "-o", str(out)])
        got = must_ok(prefix + [str(out)])
        if got.stdout != expected:
            raise AssertionError(
                f"{label} {stem} output mismatch:\n--- expected ---\n"
                f"{expected}--- got ---\n{got.stdout}")


def verify_trap(tdp: Path, stem: str, source: str, code: str) -> None:
    src = tdp / f"{stem}.lore"
    src.write_text(source, encoding="utf-8")
    must_ok([LANG, "check", str(src)])
    vm = run([LANG, "run", str(src)])
    trap_seen = (f"trap: {code}" in vm.stderr or
                 f"[{code}]" in vm.stderr)
    if vm.returncode != 101 or not trap_seen:
        raise AssertionError(
            f"default engine {stem} expected trap {code}: rc={vm.returncode} "
            f"stdout={vm.stdout!r} stderr={vm.stderr!r}")
    for label, build_args, prefix in native_engines():
        out = tdp / f"{stem}_{label}.bin"
        must_ok([LANG, "build"] + build_args + [str(src), "-o", str(out)])
        got = run(prefix + [str(out)])
        if got.returncode != 101 or code not in got.stderr:
            raise AssertionError(
                f"{label} {stem} expected trap {code}: rc={got.returncode} "
                f"stdout={got.stdout!r} stderr={got.stderr!r}")


def main() -> int:
    if not LANG.is_file():
        print(f"missing {LANG}", file=sys.stderr)
        return 1
    with tempfile.TemporaryDirectory(prefix="lang-conc-") as td:
        tdp = Path(td)
        verify_program(tdp, "conc", PROGRAM, EXPECTED)
        verify_program(tdp, "conc_agg", AGG_PROGRAM, AGG_EXPECTED)
        verify_program(tdp, "conc_generic", GENERIC_PROGRAM, GENERIC_EXPECTED)
        verify_program(tdp, "conc_lock_payload", LOCK_PROGRAM, LOCK_EXPECTED)
        verify_program(tdp, "conc_delayed", DELAYED_TIMER_PROGRAM,
                       DELAYED_TIMER_EXPECTED)
        verify_program(tdp, "conc_guards", GUARD_PROGRAM, GUARD_EXPECTED)
        verify_program(tdp, "conc_guard_drop", GUARD_DROP_PROGRAM,
                       GUARD_DROP_EXPECTED)
        verify_program(tdp, "conc_atomic_edge", ATOMIC_EDGE_PROGRAM,
                       ATOMIC_EDGE_EXPECTED)
        verify_program(tdp, "conc_chan_edge", CHAN_EDGE_PROGRAM,
                       CHAN_EDGE_EXPECTED)
        verify_program(tdp, "conc_timer_scope", TIMER_SCOPE_PROGRAM,
                       TIMER_SCOPE_EXPECTED)
        verify_trap(tdp, "guard_readwrite", GUARD_READWRITE_TRAP_PROGRAM,
                    "R0006")
        verify_trap(tdp, "guard_lock", GUARD_LOCK_TRAP_PROGRAM, "R0006")
        verify_trap(tdp, "rw_guard_lock", RW_GUARD_LOCK_TRAP_PROGRAM,
                    "R0006")
        verify_trap(tdp, "bad_spawn_delay", BAD_DELAY_PROGRAM, "R0006")
        verify_trap(tdp, "bad_timer_delay", BAD_TIMER_DELAY_PROGRAM, "R0006")
        verify_trap(tdp, "bad_timer_join_timeout",
                    BAD_TIMER_JOIN_TIMEOUT_PROGRAM, "R0006")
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
