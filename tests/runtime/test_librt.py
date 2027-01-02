#!/usr/bin/env python3
"""Self-test for the shared ABI-versioned librt (task #13, ABI v6).

Assembles src/runtime/librt_x64.S plus tests/runtime/selftest_x64.S,
tests/runtime/stress_x64.S, and tests/runtime/v4_x64.S with GNU `as` and
links them directly with GNU `ld` (no libc, no CRT, no C compiler), then runs
the test programs in many modes and checks stdout/stderr/exit status, traps,
ABI version, the exported symbol table, 8/16/32/64-bit atomics and ordering
validation, futex wait/wake, concurrent thread/mutex/channel/task behavior,
nonblocking and typed channels, RwLock/condvar/once primitives, handle-table
race stress, thread stack guard-page layout/unmapping, ABI v4 compatibility monotonic
timing/sleep, timed *_timeout waits, cancellation waking blocked waits,
extended 65536-slot handle-table capacity, ABI v5 bounded M:N task
scheduling with per-worker FIFO local queues and work stealing, pooled task
stacks/TCBs, delayed tasks, timer handles, scheduler stats/ABI layout,
graceful shutdown, restart, repeated stress cycles, allocator reclamation,
and x86-64 wait-for-graph condvar/channel cycle diagnostics.

Usage:
    python3 tests/runtime/test_librt.py
"""
import os
import platform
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
ASM_SRC = RUNTIME / "librt_x64.S"
LLVM_SRC = RUNTIME / "librt_llvm.ll"
SELFTEST = ROOT / "tests" / "runtime" / "selftest_x64.S"
STRESS = ROOT / "tests" / "runtime" / "stress_x64.S"
V4TEST = ROOT / "tests" / "runtime" / "v4_x64.S"
V5TEST = ROOT / "tests" / "runtime" / "v5_x64.S"
GCTEST = ROOT / "tests" / "runtime" / "gc_x64.S"
WFGTEST = ROOT / "tests" / "runtime" / "wfg_x64.S"

ET_EXEC = 2
EM_X86_64 = 62
PT_DYNAMIC = 2
PT_LOAD = 1
PT_INTERP = 3


def fail(msg):
    raise AssertionError(msg)


def run_cmd(cmd, **kwargs):
    res = subprocess.run(cmd, capture_output=True, text=True, **kwargs)
    if res.returncode != 0:
        fail(f"command failed ({res.returncode}): {' '.join(map(str, cmd))}\n"
             f"{res.stdout}{res.stderr}")
    return res


def check_static_elf(path: Path):
    data = path.read_bytes()
    if len(data) < 64:
        fail("linked binary shorter than ELF header")
    if data[:4] != b"\x7fELF":
        fail("linked binary is not ELF")
    if data[4] != 2 or data[5] != 1:
        fail("linked binary is not ELF64 little-endian")
    e_type, e_machine = struct.unpack_from("<HH", data, 16)
    if e_type != ET_EXEC:
        fail(f"expected ET_EXEC, got e_type={e_type}")
    if e_machine != EM_X86_64:
        fail(f"expected EM_X86_64, got e_machine={e_machine}")
    e_phoff = struct.unpack_from("<Q", data, 32)[0]
    e_phentsize, e_phnum = struct.unpack_from("<HH", data, 54)
    if e_phentsize != 56 or e_phnum == 0:
        fail("bad program header table")
    types = []
    for i in range(e_phnum):
        off = e_phoff + i * e_phentsize
        p_type = struct.unpack_from("<I", data, off)[0]
        types.append(p_type)
    if PT_INTERP in types:
        fail("linked binary has PT_INTERP (dynamic loader); must be freestanding")
    if PT_DYNAMIC in types:
        fail("linked binary has PT_DYNAMIC; must be static/freestanding")
    if PT_LOAD not in types:
        fail("linked binary has no PT_LOAD segment")


def main():
    if not (sys.platform.startswith("linux") and
            platform.machine().lower() in ("x86_64", "amd64")):
        print("test_librt: skipped (requires Linux x86-64)")
        return 0

    as_bin = os.environ.get("AS", "as")
    ld_bin = os.environ.get("LD", "ld")
    nm_bin = os.environ.get("NM", "nm")
    for tool in (as_bin, ld_bin, nm_bin):
        if shutil.which(tool) is None:
            fail(f"required tool not found: {tool}")

    header_text = HEADER.read_text()
    asm_text = ASM_SRC.read_text()

    m_hdr = re.search(r"#define\s+LANG_RT_ABI_VERSION\s+(\d+)u?\b",
                      header_text)
    if not m_hdr:
        fail("LANG_RT_ABI_VERSION not found in librt.h")
    hdr_version = int(m_hdr.group(1))
    m_asm = re.search(r"\.equ\s+LANG_RT_ABI_VERSION,\s*(\d+)\b", asm_text)
    if not m_asm:
        fail("LANG_RT_ABI_VERSION .equ not found in librt_x64.S")
    if int(m_asm.group(1)) != hdr_version:
        fail(f"ABI version drift: header={hdr_version}, asm={m_asm.group(1)}")
    if hdr_version != 6:
        fail(f"expected ABI version 6, got {hdr_version}")
    # Deterministic ABI v5 header/assembly constants and new declarations.
    abi_consts = [
        r"#define\s+LANG_RT_ABI_VERSION_MAJOR\s+6u\b",
        r"#define\s+LANG_RT_ABI_VERSION_MINOR\s+0u\b",
        r"#define\s+LANG_RT_HEAP_STATS_BYTES\s+80u\b",
        r"#define\s+LANG_RT_TASK_DEFAULT_WORKERS\s+4u\b",
        r"#define\s+LANG_RT_TASK_MAX_WORKERS\s+64u\b",
        r"#define\s+LANG_RT_TASK_STATS_BYTES\s+96u\b",
        r"#define\s+LANG_RT_TASK_STACK_BYTES\s+524288u\b",
        r"#define\s+LANG_RT_TASK_STACK_GUARD_BYTES\s+4096u\b",
    ]
    for pat in abi_consts:
        if not re.search(pat, header_text):
            fail(f"missing deterministic ABI v5 constant: {pat}")
    asm_consts = [
        r"\.equ\s+TASK_DEFAULT_WORKERS,\s*4\b",
        r"\.equ\s+TASK_MAX_WORKERS,\s*64\b",
        r"\.equ\s+TASK_STATS_BYTES,\s*96\b",
    ]
    for pat in asm_consts:
        if not re.search(pat, asm_text):
            fail(f"missing deterministic ABI v5 asm constant: {pat}")
    v5_decls = [
        "int64_t lang_rt_str_free(LangStr s);",
        "int64_t lang_rt_heap_stats(LangRtHeapStats *out, uint64_t size);",
        "int64_t lang_rt_task_spawn_delayed(void (*entry)(void *), void *arg, int64_t delay_ns);",
        "int64_t lang_rt_task_scheduler_init(int64_t worker_count);",
        "int64_t lang_rt_task_scheduler_shutdown(int64_t timeout_ns);",
        "int64_t lang_rt_task_scheduler_workers(void);",
        "int64_t lang_rt_task_scheduler_stats(LangRtTaskStats *out, uint64_t size);",
        "int64_t lang_rt_timer_create(void (*callback)(void *), void *arg);",
        "int64_t lang_rt_timer_create_owned(void (*callback)(void *), void *arg, void (*destroy_arg)(void *));",
        "int64_t lang_rt_timer_arm(int64_t timer, int64_t delay_ns);",
        "int64_t lang_rt_timer_cancel(int64_t timer);",
        "int64_t lang_rt_timer_destroy(int64_t timer);",
        "int64_t lang_rt_timer_join(int64_t timer);",
        "int64_t lang_rt_timer_join_timeout(int64_t timer, int64_t timeout_ns);",
        "int64_t lang_rt_timer_close(int64_t timer);",
    ]
    net_decls = [
        "int64_t lang_rt_os_net_socket(int32_t kind);",
        "int64_t lang_rt_os_net_bind(int32_t fd, int64_t spec);",
        "int64_t lang_rt_os_net_listen(int32_t fd, int32_t backlog);",
        "int64_t lang_rt_os_net_accept(int32_t fd, int32_t timeout_ms);",
        "int64_t lang_rt_os_net_connect(int32_t fd, int64_t spec);",
        "int64_t lang_rt_os_net_send(int32_t fd, const LangStr *spec);",
        "void *lang_rt_os_net_recv(int32_t fd, const LangStr *spec);",
        "int64_t lang_rt_os_net_sendto(int32_t fd, const LangStr *spec);",
        "void *lang_rt_os_net_recvfrom(int32_t fd, const LangStr *spec);",
        "int64_t lang_rt_os_net_close(int32_t fd);",
        "int64_t lang_rt_os_net_local_port(int32_t fd);",
        "int64_t lang_rt_os_net_socket6(int32_t kind);",
        "int64_t lang_rt_os_net_bind6(int32_t fd, const LangStr *spec);",
        "int64_t lang_rt_os_net_connect6(int32_t fd, const LangStr *spec);",
        "int64_t lang_rt_os_net_sendto6(int32_t fd, const LangStr *spec);",
        "void *lang_rt_os_net_recvfrom6(int32_t fd, const LangStr *spec);",
        "int64_t lang_rt_os_net_unix_socket(int32_t kind);",
        "int64_t lang_rt_os_net_unix_bind(int32_t fd, const LangStr *path);",
        "int64_t lang_rt_os_net_unix_connect(int32_t fd, const LangStr *spec);",
    ]
    compact_header = re.sub(r"\s+", " ", header_text)
    for decl in v5_decls:
        if decl not in compact_header:
            fail(f"missing deterministic ABI v5 declaration: {decl}")
    for decl in net_decls:
        if decl not in compact_header:
            fail(f"missing deterministic network ABI declaration: {decl}")

    header_syms = set(re.findall(r"\b(lang_rt_[A-Za-z0-9_]+)\s*\(", header_text))

    with tempfile.TemporaryDirectory(prefix="lang-librt-") as tmp:
        tmp = Path(tmp)
        rt_obj = tmp / "librt.o"
        test_obj = tmp / "selftest.o"
        stress_obj = tmp / "stress.o"
        v4_obj = tmp / "v4.o"
        v5_obj = tmp / "v5.o"
        gc_obj = tmp / "gc.o"
        wfg_obj = tmp / "wfg.o"
        exe = tmp / "selftest"
        stress_exe = tmp / "stress"
        v4_exe = tmp / "v4"
        v5_exe = tmp / "v5"
        gc_exe = tmp / "gc"
        wfg_exe = tmp / "wfg"

        for src, obj in ((ASM_SRC, rt_obj), (SELFTEST, test_obj),
                         (STRESS, stress_obj), (V4TEST, v4_obj),
                         (V5TEST, v5_obj), (GCTEST, gc_obj), (WFGTEST, wfg_obj)):
            res = subprocess.run(
                [as_bin, "--64", "--fatal-warnings", "-o", str(obj), str(src)],
                capture_output=True, text=True)
            if res.returncode != 0 or res.stderr.strip():
                fail(f"assembling {src.name} failed:\n{res.stdout}{res.stderr}")

        for obj, out_exe, label in ((test_obj, exe, "selftest"),
                                    (stress_obj, stress_exe, "stress"),
                                    (v4_obj, v4_exe, "v4"),
                                    (v5_obj, v5_exe, "v5"),
                                    (gc_obj, gc_exe, "gc"),
                                    (wfg_obj, wfg_exe, "wfg")):
            res = subprocess.run(
                [ld_bin, "--build-id=none", "-z", "noexecstack",
                 "-o", str(out_exe), str(obj), str(rt_obj)],
                capture_output=True, text=True)
            if res.returncode != 0 or res.stderr.strip():
                fail(f"linking {label} failed:\n{res.stdout}{res.stderr}")
            check_static_elf(out_exe)

        nm_def = run_cmd([nm_bin, "-g", "--defined-only", str(rt_obj)])
        exported = set()
        for line in nm_def.stdout.splitlines():
            parts = line.split()
            if len(parts) >= 3:
                exported.add(parts[-1])
        missing = header_syms - exported
        extra = exported - header_syms
        if missing:
            fail(f"header symbols missing from librt_x64.S: {sorted(missing)}")
        if extra:
            fail(f"asm exports symbols missing from librt.h: {sorted(extra)}")
        nm_undef = run_cmd([nm_bin, "-u", str(rt_obj)])
        # The raw-backtrace helper references the standard linker-provided
        # GOT pseudo-symbol and optional weak `__lang_bt_meta` compiler
        # metadata; everything else must be self-contained/freestanding.
        bad_undef = []
        for line in nm_undef.stdout.splitlines():
            parts = line.split()
            if not parts:
                continue
            if parts[-1] in ("_GLOBAL_OFFSET_TABLE_", "__lang_bt_meta"):
                continue
            bad_undef.append(line)
        if bad_undef:
            fail(f"librt.o has undefined symbols (must be freestanding):\n"
                 + "\n".join(bad_undef) + "\n")

        if LLVM_SRC.exists():
            llvm_text = LLVM_SRC.read_text()
            llvm_syms = set(re.findall(r"@(lang_rt_[A-Za-z0-9_]+)\(", llvm_text))
            if llvm_syms != header_syms:
                fail("librt_llvm.ll declarations drift from librt.h: "
                     f"missing={sorted(header_syms - llvm_syms)} "
                     f"extra={sorted(llvm_syms - header_syms)}")
            llvm_as = shutil.which("llvm-as")
            llvm_as_tool = os.environ.get("LLVM_AS", llvm_as or "")
            if llvm_as_tool:
                res = subprocess.run(
                    [llvm_as_tool, "-o", str(tmp / "librt_llvm.bc"),
                     str(LLVM_SRC)],
                    capture_output=True, text=True)
                if res.returncode != 0:
                    fail(f"llvm-as rejected librt_llvm.ll:\n"
                         f"{res.stdout}{res.stderr}")

        bounds_trap = b"lang: runtime error [R0001]: index out of bounds\n"
        overflow_trap = b"lang: runtime error [R0002]: integer overflow\n"
        divzero_trap = b"lang: runtime error [R0003]: divide by zero\n"
        cases = [
            ("a", 0, f"{hdr_version}\n".encode(), b""),
            ("p", 0,
             (b"hi\n-42\n-9223372036854775808\n4294967295\n"
              b"18446744073709551615\ntrue\nfalse\nW"),
             b"err\n"),
            ("h", 0, b"heap-ok\n", b""),
            ("s", 0, b"foobar\n", b""),
            ("c", 0, b"calc-ok\n", b""),
            ("u", 0, b"atomics-ok\n", b""),
            ("T", 0, b"threads-ok\n", b""),
            ("M", 0, b"mutex-ok\n", b""),
            ("C", 0, b"chan-ok\n", b""),
            ("K", 0, b"tasks-ok\n", b""),
            ("A", 0, b"atomics2-ok\n", b""),
            ("N", 0, b"chan2-ok\n", b""),
            ("W", 0, b"rwlock-ok\n", b""),
            ("V", 0, b"sync-ok\n", b""),
            ("E", 0, b"selfdead-ok\n", b""),
            ("Y", 0, b"lockpayload-ok\n", b""),
            ("R", 0, b"race-ok\n", b""),
            ("t", 101, b"", b"lang: runtime error [R0001]: boom\n"),
            ("f", 101, b"",
             b"lang: runtime error [R0001]: index out of bounds\n"
             b"  at demo::boom (tests/demo.lore:7:3)\n"
             b"  at demo::main (tests/demo.lore:10:1)\n"),
            ("g", 0, b"  at demo::main (tests/demo.lore:10:1)\n", b""),
            ("F", 1, b"", b"lang: runtime error: assertion failed\n"),
            ("x", 7, b"", b""),
            ("b", 101, b"", bounds_trap),
            ("B", 101, b"", bounds_trap),
            ("o", 101, b"", overflow_trap),
            ("O", 101, b"", overflow_trap),
            ("d", 101, b"", divzero_trap),
            ("D", 101, b"", divzero_trap),
            ("m", 101, b"", overflow_trap),
            ("n", 101, b"", overflow_trap),
            ("z", 2, b"", b""),
        ]

        for mode, want_rc, want_out, want_err in cases:
            runner = stress_exe if mode == "R" else exe
            res = subprocess.run([str(runner), mode], capture_output=True,
                                 timeout=30)
            if res.returncode != want_rc:
                fail(f"mode {mode!r}: exit {res.returncode}, want {want_rc}\n"
                     f"stdout={res.stdout!r}\nstderr={res.stderr!r}")
            if mode == "g":
                # First call prints the shadow frame; the call after reset
                # falls back to a raw frame-pointer chain line.
                glines = res.stdout.splitlines(keepends=True)
                if (len(glines) != 2 or glines[0] != want_out or
                        re.fullmatch(rb"  at 0x[0-9a-f]{16}\n",
                                     glines[1]) is None):
                    fail(f"mode 'g': stdout={res.stdout!r}")
            elif res.stdout != want_out:
                fail(f"mode {mode!r}: stdout={res.stdout!r}, "
                     f"want {want_out!r}")
            if res.stderr != want_err:
                fail(f"mode {mode!r}: stderr={res.stderr!r}, "
                     f"want {want_err!r}")

        # Frame-pointer walk fallback mode 'j': no shadow frames active,
        # three nested standard rbp frames must yield three distinct raw
        # return-address lines.
        res = subprocess.run([str(exe), "j"], capture_output=True,
                             timeout=30)
        if res.returncode != 0 or res.stderr:
            fail(f"mode 'j': exit {res.returncode} stderr={res.stderr!r}\n"
                 f"stdout={res.stdout!r}")
        jlines = res.stdout.splitlines()
        if len(jlines) != 3:
            fail(f"mode 'j': expected 3 frame lines, got {jlines!r}")
        jaddrs = []
        for line in jlines:
            if re.fullmatch(rb"  at 0x[0-9a-f]{16}", line) is None:
                fail(f"mode 'j': bad frame line {line!r}")
            addr = int(line[-16:], 16)
            if addr == 0:
                fail(f"mode 'j': zero return address")
            jaddrs.append(addr)
        if len(set(jaddrs)) != 3:
            fail(f"mode 'j': return addresses not distinct: {jaddrs!r}")

        # Stack guard-page test mode G: inspect /proc/self/maps snapshots
        # emitted before/after joining a worker thread.  The runtime must
        # map a 4 KiB PROT_NONE guard page immediately below a >=512 KiB
        # writable stack region while the thread lives, and unmap the full
        # region (guard + stack + TCB) when join releases the last reference.
        res = subprocess.run([str(stress_exe), "G"], capture_output=True,
                             timeout=30)
        if res.returncode != 0:
            fail(f"mode 'G': exit {res.returncode}\n"
                 f"stdout={res.stdout!r}\nstderr={res.stderr!r}")
        if res.stderr:
            fail(f"mode 'G': unexpected stderr={res.stderr!r}")
        out = res.stdout
        mb = b"maps-before\n"
        ma = b"maps-after\n"
        ok = b"guard-ok\n"
        if not out.startswith(mb):
            fail("mode 'G': missing maps-before marker")
        i_after = out.find(ma, len(mb))
        if i_after < 0:
            fail("mode 'G': missing maps-after marker")
        if not out.endswith(ok):
            fail("mode 'G': missing guard-ok marker")
        before_maps = out[len(mb):i_after]
        after_maps = out[i_after + len(ma):len(out) - len(ok)]

        def count_stack_guards(maps):
            regions = []
            for line in maps.decode("ascii", "replace").splitlines():
                parts = line.split()
                if len(parts) < 2 or "-" not in parts[0]:
                    continue
                try:
                    lo, hi = (int(x, 16) for x in parts[0].split("-", 1))
                except ValueError:
                    continue
                regions.append((lo, hi, parts[1]))
            count = 0
            for (a1, b1, p1), (a2, b2, p2) in zip(regions, regions[1:]):
                if (p1 == "---p" and b1 - a1 == 4096 and a2 == b1 and
                        p2 == "rw-p" and b2 - a2 >= 524288):
                    count += 1
            return count

        guards_before = count_stack_guards(before_maps)
        guards_after = count_stack_guards(after_maps)
        if guards_before != 1:
            fail(f"mode 'G': expected 1 guarded thread stack before join, "
                 f"found {guards_before}\n{before_maps.decode('ascii', 'replace')}")
        if guards_after != 0:
            fail(f"mode 'G': thread stack/guard still mapped after join, "
                 f"found {guards_after}\n{after_maps.decode('ascii', 'replace')}")
        # ABI v4 timed/cancellation/handle-capacity modes from v4_x64.S.
        v4_cases = [
            ("t", b"timed-ok\n"),
            ("c", b"cancel-ok\n"),
            ("h", b"handles-ok\n"),
        ]
        for mode, want_out in v4_cases:
            res = subprocess.run([str(v4_exe), mode], capture_output=True,
                                 timeout=30)
            if res.returncode != 0:
                fail(f"v4 mode {mode!r}: exit {res.returncode}\n"
                     f"stdout={res.stdout!r}\nstderr={res.stderr!r}")
            if res.stdout != want_out:
                fail(f"v4 mode {mode!r}: stdout={res.stdout!r}, "
                     f"want {want_out!r}")
            if res.stderr:
                fail(f"v4 mode {mode!r}: stderr={res.stderr!r}")

        # ABI v5 bounded M:N scheduler, pooling, timers, shutdown modes.
        v5_cases = [
            ("m", b"many-ok\n"),
            ("o", b"order-ok\n"),
            ("t", b"timers-ok\n"),
            ("s", b"shutdown-ok\n"),
            ("w", b"worksteal-ok\n"),
            ("b", b"bounded-ok\n"),
            ("r", b"rendezvous-ok\n"),
        ]
        for mode, want_out in v5_cases:
            # Repeat the work-stealing/stress mode to catch scheduling races
            # and lost-wakeup/leak regressions across short scheduler cycles.
            repeats = 3 if mode == "w" else 1
            for _ in range(repeats):
                res = subprocess.run([str(v5_exe), mode], capture_output=True,
                                     timeout=30)
                if res.returncode != 0:
                    fail(f"v5 mode {mode!r}: exit {res.returncode}\n"
                         f"stdout={res.stdout!r}\nstderr={res.stderr!r}")
                if res.stdout != want_out:
                    fail(f"v5 mode {mode!r}: stdout={res.stdout!r}, "
                         f"want {want_out!r}")
                if res.stderr:
                    fail(f"v5 mode {mode!r}: unexpected stderr={res.stderr!r}")

        # ABI v6 heap reclamation/coalescing/string-free + scheduler stress.
        gc_cases = [
            ("A", b"gc-ok\n"),
            ("T", b"heapmt-ok\n"),
            ("C", b"cancel-ok\n"),
            ("S", b"sharded-ok\n"),
        ]
        for mode, want_out in gc_cases:
            res = subprocess.run([str(gc_exe), mode], capture_output=True,
                                 timeout=60)
            if res.returncode != 0:
                fail(f"gc mode {mode!r}: exit {res.returncode}\n"
                     f"stdout={res.stdout!r}\nstderr={res.stderr!r}")
            if res.stdout != want_out:
                fail(f"gc mode {mode!r}: stdout={res.stdout!r}, "
                     f"want {want_out!r}")
            if res.stderr:
                fail(f"gc mode {mode!r}: unexpected stderr={res.stderr!r}")

        wfg_cases = [
            ("c", b"wfg-cond-ok\n"),
            ("h", b"wfg-send-ok\n"),
            ("r", b"wfg-recv-ok\n"),
            ("t", b"wfg-timed-ok\n"),
            ("m", b"wfg-tcyc-ok\n"),
            ("p", b"mutex-robust-ok\n"),
        ]
        for mode, want_out in wfg_cases:
            res = subprocess.run([str(wfg_exe), mode], capture_output=True,
                                 timeout=30)
            if res.returncode != 0:
                fail(f"wfg mode {mode!r}: exit {res.returncode}\n"
                     f"stdout={res.stdout!r}\nstderr={res.stderr!r}")
            if res.stdout != want_out:
                fail(f"wfg mode {mode!r}: stdout={res.stdout!r}, "
                     f"want {want_out!r}")
            if res.stderr:
                fail(f"wfg mode {mode!r}: unexpected stderr={res.stderr!r}")

        total_modes = (len(cases) + 2 + len(v4_cases) + len(v5_cases) +
                       len(gc_cases) + len(wfg_cases))

        print(f"test_librt: OK — {total_modes} modes, ABI v{hdr_version}, "
              f"{len(exported)} exported symbols")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except AssertionError as exc:
        print(f"test_librt: FAIL: {exc}", file=sys.stderr)
        sys.exit(1)
    except subprocess.TimeoutExpired as exc:
        print(f"test_librt: FAIL: timeout: {exc}", file=sys.stderr)
        sys.exit(1)
