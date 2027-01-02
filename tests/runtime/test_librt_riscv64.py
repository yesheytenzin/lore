#!/usr/bin/env python3
"""Self-test for the RISC-V 64 shared runtime (src/runtime/librt_riscv64.S).

Assembles the freestanding ABI v6 runtime with clang's RISC-V integrated
assembler, checks the exact exported symbol surface against librt.h, builds
freestanding C selftests with clang, links them with the built-in RISC-V ELF
linker, and executes them under qemu-riscv64-static (or qemu-riscv64).

Covers ABI identity, printing, checked arithmetic, traps, allocator/string
reclamation, heap stats, frames/backtrace, atomics and ordering validation,
futexes, monotonic time/sleep, threads, mutex/rwlock payloads, condvars, once,
typed channels, tasks/scheduler, timers, and basic OS file/time helpers.

Usage:
    python3 tests/runtime/test_librt_riscv64.py
"""
from __future__ import annotations

import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
RUNTIME = ROOT / "src" / "runtime"
HEADER = RUNTIME / "librt.h"
ASM_SRC = RUNTIME / "librt_riscv64.S"
LANG = ROOT / "build" / "lang"

EM_RISCV = 243
ET_REL = 1
ET_EXEC = 2

RUNTIME_C = r'''
#include "librt.h"
#include <stdint.h>
#include <stddef.h>

__attribute__((noreturn)) static void sys_exit(int code) {
  register long a0 __asm__("a0") = code;
  register long a7 __asm__("a7") = 94;
  __asm__ volatile("ecall" : "+r"(a0) : "r"(a7) : "memory");
  for (;;) {}
}

static long sys_getpid(void) {
  register long a0 __asm__("a0") = 0;
  register long a7 __asm__("a7") = 172;
  __asm__ volatile("ecall" : "+r"(a0) : "r"(a7) : "memory");
  return a0;
}

static void fail(int id) {
  lang_rt_print_str((LangStr){(const uint8_t *)"FAIL ", 5});
  lang_rt_print_i64(id);
  lang_rt_print_nl();
  sys_exit(1);
}

#define CHECK(cond, id) do { if (!(cond)) fail(id); } while (0)

static volatile int64_t g_once_count;
static void once_init(void *arg) {
  (void)arg;
  g_once_count++;
}

static volatile int64_t g_thread_count;
static void thread_worker(void *arg) {
  (void)arg;
  for (int i = 0; i < 1000; i++) {
    lang_rt_atomic_fetch_add_i64(&g_thread_count, 1,
                                 LANG_RT_ORDERING_SEQCST);
  }
}

static volatile int64_t g_task_seen;
static void task_entry(void *arg) {
  (void)arg;
  lang_rt_atomic_fetch_add_i64(&g_task_seen, 1, LANG_RT_ORDERING_SEQCST);
}

static volatile int64_t g_timer_fired;
static void timer_cb(void *arg) {
  (void)arg;
  lang_rt_atomic_fetch_add_i64(&g_timer_fired, 1, LANG_RT_ORDERING_SEQCST);
}

static int32_t g_mutex_payload_init = 123456;

__attribute__((noreturn)) void _start(void) {
  CHECK(lang_rt_abi_version() == 6, 1);

  /* Printing and checked arithmetic. */
  lang_rt_print_i32(-123);
  lang_rt_print_nl();
  lang_rt_print_u64(18446744073709551615ull);
  lang_rt_print_nl();
  CHECK(lang_rt_add_i64(40, 2) == 42, 2);
  CHECK(lang_rt_sub_i32(10, 3) == 7, 3);
  CHECK(lang_rt_mul_i64(6, 7) == 42, 4);
  CHECK(lang_rt_div_i64(-9, 2) == -4, 5);
  CHECK(lang_rt_mod_i64(-9, 2) == -1, 6);
  CHECK(lang_rt_div_u64(100, 7) == 14, 7);
  CHECK(lang_rt_mod_u64(100, 7) == 2, 7);
  CHECK(lang_rt_neg_i32(-5) == 5, 8);
  lang_rt_bounds(2, 3);

  /* Memory helpers and allocator/string surface. */
  uint8_t buf[32];
  for (int i = 0; i < 32; i++) buf[i] = (uint8_t)i;
  uint8_t copy[32];
  lang_rt_memset(copy, 0xa5, sizeof(copy));
  for (int i = 0; i < 32; i++) CHECK(copy[i] == 0xa5, 10);
  lang_rt_memcpy(copy, buf, sizeof(copy));
  for (int i = 0; i < 32; i++) CHECK(copy[i] == (uint8_t)i, 11);

  void *z1 = lang_rt_alloc(0);
  void *z2 = lang_rt_alloc(0);
  CHECK(z1 != 0 && z2 != 0 && z1 != z2, 12);
  uint8_t *p = (uint8_t *)lang_rt_alloc(64);
  CHECK(p != 0, 13);
  for (int i = 0; i < 64; i++) p[i] = (uint8_t)(i * 3);
  p = (uint8_t *)lang_rt_realloc(p, 128);
  CHECK(p != 0, 14);
  for (int i = 0; i < 64; i++) CHECK(p[i] == (uint8_t)(i * 3), 15);
  lang_rt_free(p);
  lang_rt_free(0);
  CHECK(lang_rt_heap_alloc_bytes() > 0, 16);
  LangRtHeapStats hs;
  CHECK(lang_rt_heap_stats(&hs, sizeof(hs)) == 0, 17);
  CHECK(hs.alloc_count >= 3 && hs.chunk_count >= 1, 18);
  CHECK(hs.reserved == 0, 18);

  LangStr a = {(const uint8_t *)"hello", 5};
  LangStr b = {(const uint8_t *)" world", 6};
  CHECK(lang_rt_str_len(a) == 5, 20);
  LangStr c = lang_rt_str_concat(a, b);
  CHECK(c.len == 11 && c.data != 0, 21);
  CHECK(lang_rt_str_eq(c, (LangStr){(const uint8_t *)"hello world", 11}) == 1, 22);
  CHECK(lang_rt_str_cmp(a, b) > 0 && lang_rt_str_cmp(b, a) < 0, 23);
  CHECK(lang_rt_str_cmp(a, a) == 0, 24);
  CHECK(lang_rt_str_free(c) == 0, 25);
  CHECK(lang_rt_str_free(c) == -LANG_RT_EINVAL, 26);
  CHECK(lang_rt_str_free(a) == -LANG_RT_EINVAL, 27);

  /* Frames and backtrace formatting (no active frames => raw walk). */
  LangRtFrame frame = {"f", "file.lore", "m", 12, 34};
  lang_rt_frame_push(&frame);
  lang_rt_frame_push(0);
  lang_rt_frame_pop();
  lang_rt_frame_reset();

  /* Atomics. */
  int64_t av = 10;
  CHECK(lang_rt_atomic_load_i64(&av, LANG_RT_ORDERING_ACQUIRE) == 10, 30);
  CHECK(lang_rt_atomic_store_i64(&av, 20, LANG_RT_ORDERING_RELEASE) == 0, 31);
  CHECK(lang_rt_atomic_cas_i64(&av, 20, 25, LANG_RT_ORDERING_SEQCST) == 20, 32);
  CHECK(lang_rt_atomic_fetch_add_i64(&av, 5, LANG_RT_ORDERING_SEQCST) == 25, 33);
  CHECK(lang_rt_atomic_fetch_sub_i64(&av, 3, LANG_RT_ORDERING_SEQCST) == 30, 34);
  CHECK(lang_rt_atomic_swap_i64(&av, 7, LANG_RT_ORDERING_SEQCST) == 27, 35);
  CHECK(lang_rt_atomic_fetch_and_i64(&av, 3, LANG_RT_ORDERING_SEQCST) == 7, 36);
  CHECK(lang_rt_atomic_fetch_or_i64(&av, 8, LANG_RT_ORDERING_SEQCST) == 3, 37);
  CHECK(lang_rt_atomic_fetch_xor_i64(&av, 1, LANG_RT_ORDERING_SEQCST) == 11, 38);
  uint8_t a8 = 0xfe;
  CHECK(lang_rt_atomic_fetch_add_i8(&a8, 3, LANG_RT_ORDERING_SEQCST) == 0xfe, 39);
  CHECK(a8 == 1, 39);
  CHECK(lang_rt_atomic_load_i8(&a8, LANG_RT_ORDERING_SEQCST) == 1, 39);
  CHECK(lang_rt_atomic_load_i64(&av, 9) == -LANG_RT_EINVAL, 40);
  CHECK(lang_rt_atomic_store_i64(&av, 1, LANG_RT_ORDERING_ACQREL) == -LANG_RT_EINVAL, 41);
  CHECK(lang_rt_atomic_load_i64(&av, LANG_RT_ORDERING_ACQREL) == -LANG_RT_EINVAL, 42);

  /* Futex, monotonic time, sleep. */
  int32_t fw = 1;
  CHECK(lang_rt_futex_wait(&fw, 2, 0) == -LANG_RT_EAGAIN, 45);
  CHECK(lang_rt_futex_wake(&fw, 1) >= 0, 46);
  int64_t t0 = lang_rt_monotonic_ns();
  CHECK(t0 >= 0, 47);
  CHECK(lang_rt_sleep_ns(1000000) == 0, 48);
  int64_t t1 = lang_rt_monotonic_ns();
  CHECK(t1 >= t0, 49);
  CHECK(lang_rt_thread_yield() == 0, 50);

  /* Threads. */
  g_thread_count = 0;
  int64_t th = lang_rt_thread_spawn(thread_worker, 0);
  CHECK(th >= 0, 55);
  CHECK(lang_rt_thread_join(th) == 0, 56);
  CHECK(g_thread_count == 1000, 57);
  CHECK(lang_rt_thread_cancelled() == 0, 58);
  CHECK(lang_rt_thread_join(th) == -LANG_RT_EINVAL, 59);

  /* Mutex with embedded payload. */
  int64_t m = lang_rt_mutex_create();
  CHECK(m >= 0, 60);
  CHECK(lang_rt_mutex_lock(m) == 0, 61);
  CHECK(lang_rt_mutex_unlock(m) == 0, 62);
  CHECK(lang_rt_mutex_destroy(m) == 0, 63);
  int64_t mt = lang_rt_mutex_create_typed(4, &g_mutex_payload_init);
  CHECK(mt >= 0, 64);
  int32_t out = 0;
  CHECK(lang_rt_mutex_get(mt, &out, sizeof(out)) == 0 && out == 123456, 65);
  int32_t nv = 654321;
  CHECK(lang_rt_mutex_set(mt, &nv, sizeof(nv)) == 0, 66);
  CHECK(lang_rt_mutex_get(mt, &out, sizeof(out)) == 0 && out == 654321, 67);
  CHECK(lang_rt_mutex_get(mt, &out, 8) == -LANG_RT_EINVAL, 68);
  CHECK(lang_rt_mutex_destroy(mt) == 0, 69);

  /* RwLock with payload. */
  int64_t rw = lang_rt_rwlock_create();
  CHECK(rw >= 0, 70);
  CHECK(lang_rt_rwlock_read_trylock(rw) == 0, 71);
  CHECK(lang_rt_rwlock_read_unlock(rw) == 0, 72);
  CHECK(lang_rt_rwlock_write_trylock(rw) == 0, 73);
  CHECK(lang_rt_rwlock_write_unlock(rw) == 0, 74);
  CHECK(lang_rt_rwlock_destroy(rw) == 0, 75);

  /* Condvar + once. */
  int64_t cv = lang_rt_cond_create();
  CHECK(cv >= 0, 80);
  int64_t cm = lang_rt_mutex_create();
  CHECK(cm >= 0, 81);
  CHECK(lang_rt_mutex_lock(cm) == 0, 82);
  CHECK(lang_rt_cond_wait_timeout(cv, cm, 1000000) == -LANG_RT_ETIMEDOUT, 83);
  CHECK(lang_rt_mutex_unlock(cm) == 0, 84);
  CHECK(lang_rt_cond_signal(cv) == 0, 85);
  CHECK(lang_rt_cond_broadcast(cv) == 0, 86);
  CHECK(lang_rt_cond_destroy(cv) == 0, 87);
  CHECK(lang_rt_mutex_destroy(cm) == 0, 88);
  int64_t once = lang_rt_once_create();
  CHECK(once >= 0, 89);
  g_once_count = 0;
  CHECK(lang_rt_once_call(once, once_init, 0) == 0, 90);
  CHECK(lang_rt_once_call(once, once_init, 0) == 0, 91);
  CHECK(g_once_count == 1, 92);
  CHECK(lang_rt_once_destroy(once) == 0, 93);

  /* Typed channel: FIFO, try, timeout, close/destroy. */
  int64_t ch = lang_rt_chan_create_typed(2, 8);
  CHECK(ch >= 0, 100);
  CHECK(lang_rt_chan_elem_size(ch) == 8, 101);
  int64_t v1 = 11, v2 = 22, got = 0;
  CHECK(lang_rt_chan_send(ch, &v1, 8) == 0, 102);
  CHECK(lang_rt_chan_try_send(ch, &v2, 8) == 0, 103);
  int64_t v3 = 33;
  CHECK(lang_rt_chan_send_timeout(ch, &v3, 8, 1000000) == -LANG_RT_ETIMEDOUT, 104);
  CHECK(lang_rt_chan_recv(ch, &got, 8) == 0 && got == 11, 105);
  CHECK(lang_rt_chan_try_recv(ch, &got, 8) == 0 && got == 22, 106);
  CHECK(lang_rt_chan_try_recv(ch, &got, 8) == -LANG_RT_EAGAIN, 107);
  CHECK(lang_rt_chan_recv_timeout(ch, &got, 8, 1000000) == -LANG_RT_ETIMEDOUT, 108);
  CHECK(lang_rt_chan_send(ch, &v1, 4) == -LANG_RT_EINVAL, 109);
  CHECK(lang_rt_chan_close(ch) == 0, 110);
  CHECK(lang_rt_chan_send(ch, &v1, 8) == -LANG_RT_EPIPE, 111);
  CHECK(lang_rt_chan_recv(ch, &got, 8) == -LANG_RT_ENODATA, 112);
  CHECK(lang_rt_chan_destroy(ch) == 0, 113);
  int64_t uch = lang_rt_chan_create(1);
  CHECK(uch >= 0, 114);
  CHECK(lang_rt_chan_elem_size(uch) == 0, 115);
  int64_t uval = 77;
  CHECK(lang_rt_chan_send(uch, &uval, 8) == 0, 116);
  CHECK(lang_rt_chan_recv(uch, &got, 8) == 0 && got == 77, 117);
  CHECK(lang_rt_chan_close(uch) == 0 && lang_rt_chan_destroy(uch) == 0, 118);

  /* Tasks and scheduler. */
  CHECK(lang_rt_task_scheduler_workers() == 4, 120);
  CHECK(lang_rt_task_scheduler_init(2) == 0, 121);
  CHECK(lang_rt_task_scheduler_workers() == 2, 122);
  g_task_seen = 0;
  int64_t tk = lang_rt_task_spawn(task_entry, 0);
  CHECK(tk >= 0, 123);
  CHECK(lang_rt_task_join(tk) == 0, 124);
  CHECK(g_task_seen == 1, 125);
  int64_t td = lang_rt_task_spawn_delayed(task_entry, 0, 1000000);
  CHECK(td >= 0, 126);
  CHECK(lang_rt_task_join(td) == 0, 127);
  CHECK(g_task_seen == 2, 128);
  LangRtTaskStats ts;
  CHECK(lang_rt_task_scheduler_stats(&ts, sizeof(ts)) == 0, 129);
  CHECK(ts.workers_configured == 2, 130);
  CHECK(ts.reserved == 0, 130);
  CHECK(lang_rt_task_scheduler_shutdown(1000000000) == 0, 131);

  /* Timer. */
  g_timer_fired = 0;
  int64_t tm = lang_rt_timer_create(timer_cb, 0);
  CHECK(tm >= 0, 135);
  CHECK(lang_rt_timer_arm(tm, 1000000) == 0, 136);
  CHECK(lang_rt_timer_join(tm) == 0, 137);
  CHECK(g_timer_fired == 1, 138);
  CHECK(lang_rt_timer_destroy(tm) == 0, 139);

  /* OS helpers: cwd, time, temporary file lifecycle. */
  void *cwd_desc = lang_rt_os_cwd();
  CHECK(cwd_desc != 0, 140);
  const LangStr *cwd = (const LangStr *)cwd_desc;
  CHECK(cwd->len > 0 && cwd->data != 0, 141);
  CHECK(lang_rt_os_wall_time_secs() > 0, 142);
  CHECK(lang_rt_os_wall_time_ns() > 0, 143);
  char path[64];
  const char *prefix = "/tmp/librt_rv64_selftest_";
  size_t plen = 0;
  while (prefix[plen] != 0) { path[plen] = prefix[plen]; plen++; }
  int64_t pid = sys_getpid();
  char digits[24];
  int nd = 0;
  if (pid == 0) digits[nd++] = '0';
  while (pid > 0) {
    digits[nd++] = (char)('0' + (pid % 10));
    pid /= 10;
  }
  while (nd > 0) path[plen++] = digits[--nd];
  path[plen] = 0;
  LangStr pstr = {(const uint8_t *)path, plen};
  LangStr payload = {(const uint8_t *)"file-data", 9};
  CHECK(lang_rt_os_file_write(&pstr, &payload) >= 0, 144);
  CHECK(lang_rt_os_file_exists(&pstr) == 1, 145);
  CHECK(lang_rt_os_file_size(&pstr) == 9, 146);
  const LangStr *read_back = (const LangStr *)lang_rt_os_file_read(&pstr);
  int same = read_back != 0 && read_back->len == 9;
  if (same) {
    for (int i = 0; i < 9; i++) {
      if (read_back->data[i] != payload.data[i]) same = 0;
    }
  }
  CHECK(same, 147);
  CHECK(lang_rt_os_file_remove(&pstr) == 0, 148);
  CHECK(lang_rt_os_file_exists(&pstr) == 0, 149);

  lang_rt_print_str((LangStr){(const uint8_t *)"selftest-ok\n", 12});
  lang_rt_exit(0);
}
'''

TRAP_C = r'''
#include "librt.h"
#include <stdint.h>
static void sys_exit(int code) {
  register long a0 __asm__("a0") = code;
  register long a7 __asm__("a7") = 94;
  __asm__ volatile("ecall" : "+r"(a0) : "r"(a7) : "memory");
  for (;;) {}
}
__attribute__((noreturn)) void _start(void) {
#if MODE == 1
  lang_rt_bounds(5, 3);
#elif MODE == 2
  (void)lang_rt_add_i32(0x7fffffff, 1);
#elif MODE == 3
  (void)lang_rt_div_i32(1, 0);
#elif MODE == 4
  lang_rt_assert(0);
#elif MODE == 5
  lang_rt_trap("R0009", "custom trap");
#endif
  sys_exit(99);
}
'''


def fail(msg):
    raise AssertionError(msg)


def run(cmd, timeout=60):
    return subprocess.run([str(c) for c in cmd], capture_output=True,
                          text=True, timeout=timeout)


def must_run(cmd, timeout=120):
    res = run(cmd, timeout)
    if res.returncode != 0:
        fail(f"command failed ({res.returncode}): {' '.join(map(str, cmd))}"
             f"\n{res.stdout}{res.stderr}")
    return res


def header_symbols():
    text = HEADER.read_text()
    no_comments = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    return set(re.findall(r"\b(lang_rt_[a-z0-9_]+)\s*\(", no_comments))


def parse_elf(path: Path):
    data = path.read_bytes()
    if len(data) < 64 or data[:4] != b"\x7fELF" or data[4] != 2 or data[5] != 1:
        fail(f"{path.name}: not ELF64 little-endian")
    e_type, e_machine = struct.unpack_from("<HH", data, 16)
    e_shoff = struct.unpack_from("<Q", data, 40)[0]
    e_shentsize, e_shnum = struct.unpack_from("<HH", data, 58)
    sections = []
    for i in range(e_shnum):
        off = e_shoff + i * e_shentsize
        sections.append(struct.unpack_from("<IIQQQQIIQQ", data, off))
    syms = {}
    for sh in sections:
        sh_type, sh_offset, sh_size, sh_link, sh_entsize = (
            sh[1], sh[4], sh[5], sh[6], sh[9])
        if sh_type != 2:
            continue
        strtab = data[sections[sh_link][4]:sections[sh_link][4] +
                      sections[sh_link][5]]
        for j in range(sh_size // 24):
            so = sh_offset + j * 24
            st_name, st_info, st_shndx = struct.unpack_from("<IBH", data, so)
            end = strtab.find(b"\0", st_name)
            if end < 0:
                continue
            name = strtab[st_name:end].decode("utf-8", "replace")
            if name:
                syms[name] = (st_shndx, st_info)
    return e_type, e_machine, syms


def find_tool(cands, what):
    for cand in cands:
        p = shutil.which(cand)
        if p:
            return p
    fail(f"required tool not found: {what}")


def main() -> int:
    if not ASM_SRC.is_file():
        fail(f"missing {ASM_SRC}")
    if not LANG.is_file():
        fail(f"missing {LANG} (run make all)")
    clang = find_tool(("clang",), "clang")
    readelf = find_tool(("llvm-readelf", "readelf"), "readelf")
    nm = find_tool(("llvm-nm", "nm"), "nm")
    qemu = find_tool(("qemu-riscv64-static", "qemu-riscv64"), "qemu-riscv64")

    header_syms = header_symbols()
    if len(header_syms) != 220:
        fail(f"header symbol count {len(header_syms)} != 220")
    asm_text = ASM_SRC.read_text(errors="replace")
    if not re.search(r"\.equ\s+LANG_RT_ABI_VERSION,\s*6\b", asm_text):
        fail("librt_riscv64.S missing LANG_RT_ABI_VERSION .equ 6")

    with tempfile.TemporaryDirectory(prefix="lang_librt_rv64_") as td:
        tmp = Path(td)
        rt_obj = tmp / "librt_riscv64.o"
        res = run([clang, "--target=riscv64-linux-gnu", "-c", ASM_SRC,
                   "-o", rt_obj])
        if res.returncode != 0:
            fail(f"assembling librt_riscv64.S failed:\n{res.stderr}")
        e_type, e_machine, syms = parse_elf(rt_obj)
        if e_type != ET_REL or e_machine != EM_RISCV:
            fail(f"runtime object ELF header wrong: {e_type}/{e_machine}")
        defined = set()
        for line in must_run([nm, "-g", "--defined-only", rt_obj]).stdout.splitlines():
            parts = line.split()
            if len(parts) >= 3 and parts[1] in ("T", "t"):
                defined.add(parts[2])
        if defined != header_syms:
            fail("runtime symbol parity mismatch: missing="
                 f"{sorted(header_syms - defined)} extra="
                 f"{sorted(defined - header_syms)}")
        undef = []
        for line in must_run([nm, "-u", rt_obj]).stdout.splitlines():
            parts = line.split()
            if parts and parts[-1] != "__lang_bt_meta":
                undef.append(parts[-1])
        if undef:
            fail(f"runtime object has undefined symbols: {undef}")
        rtxt = must_run([readelf, "-h", rt_obj]).stdout
        if "RISC-V" not in rtxt or "REL" not in rtxt:
            fail(f"readelf header check failed:\n{rtxt}")

        cflags = [clang, "--target=riscv64-linux-gnu", "-march=rv64ima",
                  "-mabi=lp64", "-ffreestanding", "-fno-builtin",
                  "-fno-stack-protector", "-mno-relax", "-O1",
                  f"-I{RUNTIME}", "-c"]
        selftest_c = tmp / "selftest.c"
        selftest_c.write_text(RUNTIME_C)
        selftest_o = tmp / "selftest.o"
        must_run(cflags + [selftest_c, "-o", selftest_o])
        selftest = tmp / "selftest"
        must_run([LANG, "link", "--target=riscv64-linux-gnu", selftest_o,
                  rt_obj, "-o", selftest])
        e_type, e_machine, _ = parse_elf(selftest)
        if e_type != ET_EXEC or e_machine != EM_RISCV:
            fail(f"linked selftest header wrong: {e_type}/{e_machine}")
        rtxt = must_run([readelf, "-h", selftest]).stdout
        if "RISC-V" not in rtxt or "EXEC" not in rtxt:
            fail(f"readelf linked executable check failed:\n{rtxt}")
        res = run([qemu, selftest], timeout=120)
        if res.returncode != 0:
            fail(f"selftest exited {res.returncode}\n"
                 f"stdout={res.stdout!r}\nstderr={res.stderr!r}")
        if res.stdout != "-123\n18446744073709551615\nselftest-ok\n" or \
                res.stderr:
            fail(f"selftest output mismatch: stdout={res.stdout!r} "
                 f"stderr={res.stderr!r}")

        trap_expect = {
            1: (101, b"lang: runtime error [R0001]: index out of bounds\n"),
            2: (101, b"lang: runtime error [R0002]: integer overflow\n"),
            3: (101, b"lang: runtime error [R0003]: divide by zero\n"),
            4: (1, b"lang: runtime error: assertion failed\n"),
            5: (101, b"lang: runtime error [R0009]: custom trap\n"),
        }
        trap_src = tmp / "trap.c"
        trap_src.write_text(TRAP_C)
        for mode, (want_rc, want_err) in trap_expect.items():
            obj = tmp / f"trap{mode}.o"
            exe = tmp / f"trap{mode}"
            must_run(cflags + [f"-DMODE={mode}", trap_src, "-o", obj])
            must_run([LANG, "link", "--target=riscv64-linux-gnu", obj,
                      rt_obj, "-o", exe])
            res = run([qemu, exe], timeout=60)
            if res.returncode != want_rc or \
                    res.stdout.encode() != b"" or \
                    res.stderr.encode() != want_err:
                fail(f"trap mode {mode}: rc={res.returncode} "
                     f"stdout={res.stdout!r} stderr={res.stderr!r}, "
                     f"want rc={want_rc} err={want_err!r}")
        print(f"test_librt_riscv64: OK — ABI v6, {len(defined)} symbols, "
              f"selftest + {len(trap_expect)} trap modes under "
              f"{Path(qemu).name}")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except AssertionError as exc:
        print(f"test_librt_riscv64: FAIL: {exc}", file=sys.stderr)
        sys.exit(1)
    except subprocess.TimeoutExpired as exc:
        print(f"test_librt_riscv64: FAIL: timeout: {exc}", file=sys.stderr)
        sys.exit(1)
