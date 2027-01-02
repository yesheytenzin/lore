#!/usr/bin/env python3
"""Self-test for the AArch64 Linux shared runtime (src/runtime/librt_arm64.S).

Assembles src/runtime/librt_arm64.S and tests/runtime/selftest_arm64.S with
aarch64-linux-gnu-as or clang (AArch64 target), verifies the ABI v6 header /
assembly constants, checks that the runtime exports exactly the 223-symbol
librt ABI surface with no undefined symbols, links a freestanding static
AArch64 executable, and runs the assembly selftest under qemu-aarch64-static
(or qemu-aarch64) when available.  If no AArch64 assembler or linker is
installed the test skips cleanly; if no qemu user-mode emulator is installed
the object/symbol/ELF checks still run and execution is skipped with a note.

Usage:
    python3 tests/runtime/test_librt_arm64.py
"""
import os
import platform
import re
import shlex
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
RUNTIME = ROOT / "src" / "runtime"
HEADER = RUNTIME / "librt.h"
ASM_SRC = RUNTIME / "librt_arm64.S"
SELFTEST = ROOT / "tests" / "runtime" / "selftest_arm64.S"
STRESS = ROOT / "tests" / "runtime" / "stress_arm64.S"
WFGTEST = ROOT / "tests" / "runtime" / "wfg_arm64.S"

ET_REL = 1
ET_EXEC = 2
EM_AARCH64 = 183
PT_DYNAMIC = 2
PT_LOAD = 1
PT_INTERP = 3

EXPECTED_EXPORTS = {
    "lang_rt_abi_version",
    "lang_rt_add_i32",
    "lang_rt_add_i64",
    "lang_rt_alloc",
    "lang_rt_assert",
    "lang_rt_atomic_cas_i16",
    "lang_rt_atomic_cas_i32",
    "lang_rt_atomic_cas_i64",
    "lang_rt_atomic_cas_i8",
    "lang_rt_atomic_fetch_add_i16",
    "lang_rt_atomic_fetch_add_i32",
    "lang_rt_atomic_fetch_add_i64",
    "lang_rt_atomic_fetch_add_i8",
    "lang_rt_atomic_fetch_and_i16",
    "lang_rt_atomic_fetch_and_i32",
    "lang_rt_atomic_fetch_and_i64",
    "lang_rt_atomic_fetch_and_i8",
    "lang_rt_atomic_fetch_or_i16",
    "lang_rt_atomic_fetch_or_i32",
    "lang_rt_atomic_fetch_or_i64",
    "lang_rt_atomic_fetch_or_i8",
    "lang_rt_atomic_fetch_sub_i16",
    "lang_rt_atomic_fetch_sub_i32",
    "lang_rt_atomic_fetch_sub_i64",
    "lang_rt_atomic_fetch_sub_i8",
    "lang_rt_atomic_fetch_xor_i16",
    "lang_rt_atomic_fetch_xor_i32",
    "lang_rt_atomic_fetch_xor_i64",
    "lang_rt_atomic_fetch_xor_i8",
    "lang_rt_atomic_load_i16",
    "lang_rt_atomic_load_i32",
    "lang_rt_atomic_load_i64",
    "lang_rt_atomic_load_i8",
    "lang_rt_atomic_store_i16",
    "lang_rt_atomic_store_i32",
    "lang_rt_atomic_store_i64",
    "lang_rt_atomic_store_i8",
    "lang_rt_atomic_swap_i16",
    "lang_rt_atomic_swap_i32",
    "lang_rt_atomic_swap_i64",
    "lang_rt_atomic_swap_i8",
    "lang_rt_backtrace_print",
    "lang_rt_bounds",
    "lang_rt_chan_close",
    "lang_rt_chan_create",
    "lang_rt_chan_create_typed",
    "lang_rt_chan_destroy",
    "lang_rt_chan_elem_size",
    "lang_rt_chan_recv",
    "lang_rt_chan_recv_timeout",
    "lang_rt_chan_send",
    "lang_rt_chan_send_timeout",
    "lang_rt_chan_try_recv",
    "lang_rt_chan_try_send",
    "lang_rt_cond_broadcast",
    "lang_rt_cond_create",
    "lang_rt_cond_destroy",
    "lang_rt_cond_signal",
    "lang_rt_cond_wait",
    "lang_rt_cond_wait_timeout",
    "lang_rt_div_i32",
    "lang_rt_div_i64",
    "lang_rt_div_u32",
    "lang_rt_div_u64",
    "lang_rt_eprint_nl",
    "lang_rt_eprint_str",
    "lang_rt_exit",
    "lang_rt_fatal",
    "lang_rt_frame_pop",
    "lang_rt_frame_push",
    "lang_rt_frame_reset",
    "lang_rt_free",
    "lang_rt_futex_wait",
    "lang_rt_futex_wake",
    "lang_rt_heap_alloc_bytes",
    "lang_rt_heap_stats",
    "lang_rt_memcpy",
    "lang_rt_memset",
    "lang_rt_mod_i32",
    "lang_rt_mod_i64",
    "lang_rt_mod_u32",
    "lang_rt_mod_u64",
    "lang_rt_monotonic_ns",
    "lang_rt_os_arg",
    "lang_rt_os_args_count",
    "lang_rt_os_chdir",
    "lang_rt_os_chmod",
    "lang_rt_os_cwd",
    "lang_rt_os_env",
    "lang_rt_os_env_exists",
    "lang_rt_os_env_raw",
    "lang_rt_os_exit",
    "lang_rt_os_dir_exists",
    "lang_rt_os_fchmod",
    "lang_rt_os_fd_close",
    "lang_rt_os_fd_open",
    "lang_rt_os_fd_read",
    "lang_rt_os_fd_seek_cur",
    "lang_rt_os_fd_seek_end",
    "lang_rt_os_fd_seek_set",
    "lang_rt_os_fd_stat",
    "lang_rt_os_fd_truncate",
    "lang_rt_os_fd_write",
    "lang_rt_os_file_append",
    "lang_rt_os_file_copy",
    "lang_rt_os_file_exists",
    "lang_rt_os_file_read",
    "lang_rt_os_file_remove",
    "lang_rt_os_file_size",
    "lang_rt_os_file_write",
    "lang_rt_os_list_dir",
    "lang_rt_os_lstat",
    "lang_rt_os_mkdir",
    "lang_rt_os_net_accept",
    "lang_rt_os_net_bind",
    "lang_rt_os_net_bind6",
    "lang_rt_os_net_close",
    "lang_rt_os_net_connect",
    "lang_rt_os_net_connect6",
    "lang_rt_os_net_listen",
    "lang_rt_os_net_local_port",
    "lang_rt_os_net_recv",
    "lang_rt_os_net_recvfrom",
    "lang_rt_os_net_recvfrom6",
    "lang_rt_os_net_send",
    "lang_rt_os_net_sendto",
    "lang_rt_os_net_sendto6",
    "lang_rt_os_net_socket",
    "lang_rt_os_net_socket6",
    "lang_rt_os_net_unix_bind",
    "lang_rt_os_net_unix_connect",
    "lang_rt_os_net_unix_socket",
    "lang_rt_os_pipe",
    "lang_rt_os_readlink",
    "lang_rt_os_rename",
    "lang_rt_os_rmdir",
    "lang_rt_os_spawn",
    "lang_rt_os_spawn_ex",
    "lang_rt_os_stat",
    "lang_rt_os_symlink",
    "lang_rt_os_truncate",
    "lang_rt_os_wait",
    "lang_rt_os_wall_time_ns",
    "lang_rt_os_wall_time_secs",
    "lang_rt_mul_i32",
    "lang_rt_mul_i64",
    "lang_rt_mutex_create",
    "lang_rt_mutex_create_typed",
    "lang_rt_mutex_destroy",
    "lang_rt_mutex_get",
    "lang_rt_mutex_guard_get",
    "lang_rt_mutex_guard_set",
    "lang_rt_mutex_lock",
    "lang_rt_mutex_lock_timeout",
    "lang_rt_mutex_set",
    "lang_rt_mutex_trylock",
    "lang_rt_mutex_unlock",
    "lang_rt_neg_i32",
    "lang_rt_neg_i64",
    "lang_rt_once_call",
    "lang_rt_once_create",
    "lang_rt_once_destroy",
    "lang_rt_print_bool",
    "lang_rt_print_i32",
    "lang_rt_print_i64",
    "lang_rt_print_nl",
    "lang_rt_print_str",
    "lang_rt_print_u32",
    "lang_rt_print_u64",
    "lang_rt_realloc",
    "lang_rt_rwlock_create",
    "lang_rt_rwlock_create_typed",
    "lang_rt_rwlock_destroy",
    "lang_rt_rwlock_get",
    "lang_rt_rwlock_guard_get",
    "lang_rt_rwlock_guard_set",
    "lang_rt_rwlock_set",
    "lang_rt_rwlock_read_lock",
    "lang_rt_rwlock_read_lock_timeout",
    "lang_rt_rwlock_read_trylock",
    "lang_rt_rwlock_read_unlock",
    "lang_rt_rwlock_write_lock",
    "lang_rt_rwlock_write_lock_timeout",
    "lang_rt_rwlock_write_trylock",
    "lang_rt_rwlock_write_unlock",
    "lang_rt_sleep_ns",
    "lang_rt_str_concat",
    "lang_rt_str_cmp",
    "lang_rt_str_eq",
    "lang_rt_str_free",
    "lang_rt_str_len",
    "lang_rt_sub_i32",
    "lang_rt_sub_i64",
    "lang_rt_task_cancel",
    "lang_rt_task_cancelled",
    "lang_rt_task_join",
    "lang_rt_task_join_timeout",
    "lang_rt_task_scheduler_init",
    "lang_rt_task_scheduler_shutdown",
    "lang_rt_task_scheduler_stats",
    "lang_rt_task_scheduler_workers",
    "lang_rt_task_spawn",
    "lang_rt_task_spawn_delayed",
    "lang_rt_task_yield",
    "lang_rt_thread_cancel",
    "lang_rt_thread_cancelled",
    "lang_rt_thread_join",
    "lang_rt_thread_join_timeout",
    "lang_rt_thread_spawn",
    "lang_rt_thread_yield",
    "lang_rt_timer_arm",
    "lang_rt_timer_cancel",
    "lang_rt_timer_close",
    "lang_rt_timer_create",
    "lang_rt_timer_create_owned",
    "lang_rt_timer_destroy",
    "lang_rt_timer_join",
    "lang_rt_timer_join_timeout",
    "lang_rt_trap",
    "lang_rt_trap_bounds",
    "lang_rt_trap_divzero",
    "lang_rt_trap_overflow",
    "lang_rt_write",
}

BASIC_STDOUT = (b"-123\n456\n-7\n8\ntruefalse\nhi\nW\n"
                b"  at m::f (test.lang:12:34)\nbasic-ok\n")
BASIC_STDERR = b"E\n"


def fail(msg):
    raise AssertionError(msg)


def run_cmd(cmd, **kwargs):
    return subprocess.run(cmd, capture_output=True, **kwargs)


def require(cmd, **kwargs):
    res = subprocess.run(cmd, capture_output=True, text=True, **kwargs)
    if res.returncode != 0:
        fail(f"command failed ({res.returncode}): {' '.join(map(str, cmd))}\n"
             f"{res.stdout}{res.stderr}")
    return res


def which_tool(candidates):
    for cand in candidates:
        path = shutil.which(cand)
        if path:
            return path
    return None


def check_elf(path: Path, want_type: int, want_machine: int):
    data = path.read_bytes()
    if len(data) < 64 or data[:4] != b"\x7fELF":
        fail(f"{path.name} is not an ELF file")
    if data[4] != 2 or data[5] != 1:
        fail(f"{path.name} is not ELF64 little-endian")
    e_type, e_machine = struct.unpack_from("<HH", data, 16)
    if e_type != want_type:
        fail(f"{path.name}: expected e_type={want_type}, got {e_type}")
    if e_machine != want_machine:
        fail(f"{path.name}: expected e_machine={want_machine} "
             f"(EM_AARCH64), got {e_machine}")
    if want_type == ET_EXEC:
        e_phoff = struct.unpack_from("<Q", data, 32)[0]
        e_phentsize, e_phnum = struct.unpack_from("<HH", data, 54)
        if e_phentsize != 56 or e_phnum == 0:
            fail(f"{path.name}: bad program header table")
        types = []
        for i in range(e_phnum):
            off = e_phoff + i * e_phentsize
            types.append(struct.unpack_from("<I", data, off)[0])
        if PT_INTERP in types:
            fail(f"{path.name}: has PT_INTERP (must be freestanding)")
        if PT_DYNAMIC in types:
            fail(f"{path.name}: has PT_DYNAMIC (must be static)")
        if PT_LOAD not in types:
            fail(f"{path.name}: no PT_LOAD segment")


def detect_assembler(tmp: Path):
    env_as = os.environ.get("AARCH64_AS")
    candidates = []
    if env_as:
        candidates.append(shlex.split(env_as))
    for name in ("aarch64-linux-gnu-as",):
        path = shutil.which(name)
        if path:
            candidates.append([path])
    clang = shutil.which("clang")
    if clang:
        candidates.append([clang, "--target=aarch64-linux-gnu", "-c"])
    return candidates


def detect_linkers():
    # Each entry is (label, argv_before_objects); objects and output are
    # appended by the caller.
    out = []
    env_ld = os.environ.get("AARCH64_LD")
    if env_ld:
        out.append(("env", shlex.split(env_ld)))
    for name in ("aarch64-linux-gnu-ld", "ld.lld"):
        path = shutil.which(name)
        if path:
            out.append((name, [path, "--build-id=none", "-o"]))
    gcc = shutil.which("aarch64-linux-gnu-gcc")
    if gcc:
        out.append((gcc, [gcc, "-nostdlib", "-static", "-Wl,-e,_start",
                          "-Wl,--build-id=none", "-o"]))
    zig = shutil.which("zig")
    if zig:
        out.append((zig, [zig, "cc", "-target", "aarch64-linux-musl",
                          "-nostdlib", "-static", "-Wl,-e,_start",
                          "-Wl,--build-id=none"]))
    clang = shutil.which("clang")
    if clang and (shutil.which("ld.lld") or shutil.which("lld")):
        out.append((clang, [clang, "--target=aarch64-linux-gnu",
                            "-fuse-ld=lld", "-nostdlib", "-static",
                            "-Wl,-e,_start", "-o"]))
    return out


def main():
    if not ASM_SRC.is_file() or not SELFTEST.is_file():
        fail("missing librt_arm64.S or selftest_arm64.S")

    header_text = HEADER.read_text()
    asm_text = ASM_SRC.read_text()
    m_hdr = re.search(r"#define\s+LANG_RT_ABI_VERSION\s+(\d+)u?\b", header_text)
    if not m_hdr:
        fail("LANG_RT_ABI_VERSION not found in librt.h")
    hdr_version = int(m_hdr.group(1))
    m_asm = re.search(r"\.equ\s+LANG_RT_ABI_VERSION,\s*(\d+)\b", asm_text)
    if not m_asm:
        fail("LANG_RT_ABI_VERSION not found in librt_arm64.S")
    asm_version = int(m_asm.group(1))
    if hdr_version != asm_version or hdr_version != 6:
        fail(f"ABI version mismatch: header={hdr_version} "
             f"asm={asm_version} expected 6")

    header_no_comments = re.sub(r"/\*.*?\*/", "", header_text, flags=re.S)
    header_syms = set(re.findall(r"\b(lang_rt_[a-z0-9_]+)\s*\(",
                                 header_no_comments))
    if header_syms != EXPECTED_EXPORTS:
        missing = sorted(EXPECTED_EXPORTS - header_syms)
        extra = sorted(header_syms - EXPECTED_EXPORTS)
        fail(f"header/ABI symbol set mismatch: missing={missing} extra={extra}")

    as_candidates = detect_assembler(Path(tempfile.gettempdir()))
    if not as_candidates:
        print("test_librt_arm64: skipped (no AArch64 assembler; install "
              "binutils-aarch64-linux-gnu or clang)")
        return 0

    with tempfile.TemporaryDirectory(prefix="lang_librt_arm64_") as tmpdir:
        tmp = Path(tmpdir)
        rt_obj = tmp / "librt_arm64.o"
        test_obj = tmp / "selftest_arm64.o"
        exe = tmp / "selftest_arm64"
        stress_obj = tmp / "stress_arm64.o"
        stress_exe = tmp / "stress_arm64"
        wfg_obj = tmp / "wfg_arm64.o"
        wfg_exe = tmp / "wfg_arm64"

        # Assemble runtime + selftest.
        as_cmd = None
        as_out = []
        for cand in as_candidates:
            cmd = list(cand)
            # GNU as: cand already names the assembler; clang: prefix + -c.
            if os.path.basename(cmd[0]).startswith("clang"):
                cmd = cmd + [str(ASM_SRC), "-o", str(rt_obj)]
            else:
                cmd = cmd + ["-o", str(rt_obj), str(ASM_SRC)]
            res = run_cmd(cmd, text=True)
            if res.returncode == 0:
                as_cmd = cmd
                break
            as_out.append(f"{' '.join(cmd)}:\n{res.stdout}{res.stderr}")
        if as_cmd is None:
            fail("AArch64 assembler rejected librt_arm64.S:\n" + "\n".join(as_out))

        # Assemble selftest with the same assembler.
        if os.path.basename(as_cmd[0]).startswith("clang"):
            test_cmd = as_cmd[:as_cmd.index("-c") + 1] + [
                str(SELFTEST), "-o", str(test_obj)]
        else:
            test_cmd = [as_cmd[0], "-o", str(test_obj), str(SELFTEST)]
        res = run_cmd(test_cmd, text=True)
        if res.returncode != 0:
            fail("AArch64 assembler rejected selftest_arm64.S:\n"
                 f"{res.stdout}{res.stderr}")
        if os.path.basename(as_cmd[0]).startswith("clang"):
            stress_cmd = as_cmd[:as_cmd.index("-c") + 1] + [
                str(STRESS), "-o", str(stress_obj)]
        else:
            stress_cmd = [as_cmd[0], "-o", str(stress_obj), str(STRESS)]
        res = run_cmd(stress_cmd, text=True)
        if res.returncode != 0:
            fail("AArch64 assembler rejected stress_arm64.S:\n"
                 f"{res.stdout}{res.stderr}")
        if os.path.basename(as_cmd[0]).startswith("clang"):
            wfg_cmd = as_cmd[:as_cmd.index("-c") + 1] + [
                str(WFGTEST), "-o", str(wfg_obj)]
        else:
            wfg_cmd = [as_cmd[0], "-o", str(wfg_obj), str(WFGTEST)]
        res = run_cmd(wfg_cmd, text=True)
        if res.returncode != 0:
            fail("AArch64 assembler rejected wfg_arm64.S:\n"
                 f"{res.stdout}{res.stderr}")

        # Find nm/readelf for symbol and ELF header checks.
        nm_bin = which_tool(("llvm-nm", "aarch64-linux-gnu-nm", "nm"))
        readelf_bin = which_tool(("llvm-readelf", "aarch64-linux-gnu-readelf",
                                  "readelf"))
        if not nm_bin or not readelf_bin:
            print("test_librt_arm64: skipped (nm/readelf unavailable; "
                  "assembled " + str(rt_obj) + " ok)")
            return 0

        # Runtime object ELF checks.
        check_elf(rt_obj, ET_REL, EM_AARCH64)
        re_head = require([readelf_bin, "-h", str(rt_obj)]).stdout
        if not re.search(r"Machine:\s+AArch64", re_head) or \
                not re.search(r"Type:\s+REL", re_head):
            fail("readelf -h on runtime object did not report AArch64 REL")

        # Exported symbol parity: exactly the 223-symbol ABI v6 surface.
        nm_out = require([nm_bin, "-g", "--defined-only", str(rt_obj)]).stdout
        exported = set()
        for line in nm_out.splitlines():
            parts = line.split()
            if len(parts) >= 3 and parts[1] in ("T", "t"):
                exported.add(parts[2])
        if exported != EXPECTED_EXPORTS:
            missing = sorted(EXPECTED_EXPORTS - exported)
            extra = sorted(exported - EXPECTED_EXPORTS)
            fail(f"runtime export mismatch: missing={missing} extra={extra} "
                 f"({len(exported)} exported)")

        undef_lines = require([nm_bin, "-u", str(rt_obj)]).stdout.splitlines()
        bad_undef = [ln for ln in undef_lines
                     if ln.strip() and ln.split()[-1] != "__lang_bt_meta"]
        if bad_undef:
            fail("runtime object has undefined symbols:\n" +
                 "\n".join(bad_undef))

        # Link a freestanding static executable.
        linkers = detect_linkers()
        if not linkers:
            print("test_librt_arm64: skipped execution (no AArch64 linker; "
                  f"symbol/ELF checks passed, {len(exported)} symbols)")
            return 0
        linked = False
        link_errors = []
        used_linker = None
        for label, prefix in linkers:
            if label in ("aarch64-linux-gnu-ld", "ld.lld", "env") or \
                    (label.endswith("gcc")) or (label.endswith("clang")):
                cmd = prefix + [str(exe), str(rt_obj), str(test_obj)]
            else:
                cmd = prefix + [str(rt_obj), str(test_obj), "-o", str(exe)]
            res = run_cmd(cmd, text=True)
            if res.returncode == 0 and exe.is_file():
                linked = True
                used_linker = label
                break
            link_errors.append(f"{' '.join(cmd)}:\n{res.stdout}{res.stderr}")
        if not linked:
            fail("all AArch64 linker candidates failed:\n" + "\n".join(link_errors))

        check_elf(exe, ET_EXEC, EM_AARCH64)
        re_exe = require([readelf_bin, "-h", str(exe)]).stdout
        if not re.search(r"Machine:\s+AArch64", re_exe) or \
                not re.search(r"Type:\s+EXEC", re_exe):
            fail("readelf -h on linked executable did not report AArch64 EXEC")

        stress_linked = False
        stress_errors = []
        for label, prefix in linkers:
            if label in ("aarch64-linux-gnu-ld", "ld.lld", "env") or \
                    (label.endswith("gcc")) or (label.endswith("clang")):
                cmd = prefix + [str(stress_exe), str(rt_obj),
                                str(stress_obj)]
            else:
                cmd = prefix + [str(rt_obj), str(stress_obj),
                                "-o", str(stress_exe)]
            res = run_cmd(cmd, text=True)
            if res.returncode == 0 and stress_exe.is_file():
                stress_linked = True
                break
            stress_errors.append(
                f"{' '.join(cmd)}:\n{res.stdout}{res.stderr}")
        if not stress_linked:
            fail("all AArch64 linker candidates failed for stress:\n" +
                 "\n".join(stress_errors))
        check_elf(stress_exe, ET_EXEC, EM_AARCH64)

        wfg_linked = False
        wfg_errors = []
        for label, prefix in linkers:
            if label in ("aarch64-linux-gnu-ld", "ld.lld", "env") or \
                    (label.endswith("gcc")) or (label.endswith("clang")):
                cmd = prefix + [str(wfg_exe), str(rt_obj), str(wfg_obj)]
            else:
                cmd = prefix + [str(rt_obj), str(wfg_obj), "-o", str(wfg_exe)]
            res = run_cmd(cmd, text=True)
            if res.returncode == 0 and wfg_exe.is_file():
                wfg_linked = True
                break
            wfg_errors.append(f"{' '.join(cmd)}:\n{res.stdout}{res.stderr}")
        if not wfg_linked:
            fail("all AArch64 linker candidates failed for wfg:\n" +
                 "\n".join(wfg_errors))
        check_elf(wfg_exe, ET_EXEC, EM_AARCH64)

        # Optional execution under qemu user-mode.
        qemu = os.environ.get("QEMU_AARCH64") or which_tool(
            ("qemu-aarch64-static", "qemu-aarch64"))
        if not qemu:
            print(f"test_librt_arm64: OK — assembler/ELF/symbol checks, "
                  f"ABI v{hdr_version}, {len(exported)} symbols "
                  f"(assembler={os.path.basename(as_cmd[0])}, "
                  f"linker={used_linker}; qemu-aarch64 not found, "
                  "execution skipped)")
            return 0
        qemu_cmd = shlex.split(qemu)

        def run_mode(mode, timeout=60):
            res = subprocess.run(qemu_cmd + [str(exe), mode],
                                 capture_output=True, timeout=timeout)
            return res

        # Basic helpers mode.
        res = run_mode("b")
        if res.returncode != 0:
            fail(f"mode 'b': exit {res.returncode}\n"
                 f"stdout={res.stdout!r}\nstderr={res.stderr!r}")
        if res.stdout != BASIC_STDOUT:
            fail(f"mode 'b': stdout={res.stdout!r}, want {BASIC_STDOUT!r}")
        if res.stderr != BASIC_STDERR:
            fail(f"mode 'b': stderr={res.stderr!r}, want {BASIC_STDERR!r}")

        # Raw frame-pointer walk fallback mode 'w' with no shadow frames.
        res = run_mode("w")
        if res.returncode != 0 or res.stderr:
            fail(f"mode 'w': exit {res.returncode} stderr={res.stderr!r}\n"
                 f"stdout={res.stdout!r}")
        wlines = res.stdout.splitlines()
        if len(wlines) != 3:
            fail(f"mode 'w': expected 3 frame lines, got {wlines!r}")
        waddrs = []
        for line in wlines:
            if re.fullmatch(rb"  at 0x[0-9a-f]{16}", line) is None:
                fail(f"mode 'w': bad frame line {line!r}")
            addr = int(line[-16:], 16)
            if addr == 0:
                fail("mode 'w': zero return address")
            waddrs.append(addr)
        if len(set(waddrs)) != 3:
            fail(f"mode 'w': return addresses not distinct: {waddrs!r}")

        # Traps and fatal errors.
        trap_cases = [
            ("t", 101, b"",
             b"lang: runtime error [R0001]: index out of bounds\n"
             b"  at m::f (test.lang:12:34)\n"),
            ("o", 101, b"",
             b"lang: runtime error [R0002]: integer overflow\n"),
            ("z", 101, b"",
             b"lang: runtime error [R0003]: divide by zero\n"),
            ("f", 1, b"",
             b"lang: runtime error: assertion failed\n"),
            ("r", 101, b"",
             b"lang: runtime error [R0009]: custom trap\n"),
        ]
        for mode, rc, want_out, want_err in trap_cases:
            res = run_mode(mode)
            if res.returncode != rc:
                fail(f"mode {mode!r}: exit {res.returncode}, want {rc}\n"
                     f"stdout={res.stdout!r}\nstderr={res.stderr!r}")
            if res.stdout != want_out:
                fail(f"mode {mode!r}: stdout={res.stdout!r}, want {want_out!r}")
            if res.stderr != want_err:
                fail(f"mode {mode!r}: stderr={res.stderr!r}, want {want_err!r}")

        # Concurrency/tasks/timers mode.
        res = run_mode("c", timeout=90)
        if res.returncode != 0:
            fail(f"mode 'c': exit {res.returncode}\n"
                 f"stdout={res.stdout!r}\nstderr={res.stderr!r}")
        if res.stdout != b"concurrency-ok\n":
            fail(f"mode 'c': stdout={res.stdout!r}")
        if res.stderr:
            fail(f"mode 'c': unexpected stderr={res.stderr!r}")

        # Embedded mutex/rwlock payload guards (creation, get/set, errors).
        res = run_mode("y", timeout=90)
        if res.returncode != 0:
            fail(f"mode 'y': exit {res.returncode}\n"
                 f"stdout={res.stdout!r}\nstderr={res.stderr!r}")
        if res.stdout != b"lockpayload-ok\n":
            fail(f"mode 'y': stdout={res.stdout!r}")
        if res.stderr:
            fail(f"mode 'y': unexpected stderr={res.stderr!r}")

        # Bounded-pool blocked worker / dedicated timer / cancel mode.
        res = run_mode("q", timeout=90)
        if res.returncode != 0:
            fail(f"mode 'q': exit {res.returncode}\n"
                 f"stdout={res.stdout!r}\nstderr={res.stderr!r}")
        if res.stdout != b"bounded-ok\n":
            fail(f"mode 'q': stdout={res.stdout!r}")
        if res.stderr:
            fail(f"mode 'q': unexpected stderr={res.stderr!r}")

        # Runtime hardening: wait graph (rwlock/mutex/once/join+cancel),
        # rwlock poison/turnstile/owner tracking, large-free trimming.
        res = run_mode("h", timeout=90)
        if res.returncode != 0:
            fail(f"mode 'h': exit {res.returncode}\n"
                 f"stdout={res.stdout!r}\nstderr={res.stderr!r}")
        if res.stdout != b"harden-ok\n":
            fail(f"mode 'h': stdout={res.stdout!r}")
        if res.stderr:
            fail(f"mode 'h': unexpected stderr={res.stderr!r}")

        # Allocator magazines: cap/overflow, double-free, str_free rejection,
        # deterministic stats, and thread-exit flush.
        res = run_mode("m", timeout=90)
        if res.returncode != 0:
            fail(f"mode 'm': exit {res.returncode}\n"
                 f"stdout={res.stdout!r}\nstderr={res.stderr!r}")
        if res.stdout != b"magazines-ok\n":
            fail(f"mode 'm': stdout={res.stdout!r}")
        if res.stderr:
            fail(f"mode 'm': unexpected stderr={res.stderr!r}")


        # ABI v6 heap reclamation / multithread / scheduler stress modes.
        stress_cases = [
            ("a", b"gc-ok\n"),
            ("t", b"heapmt-ok\n"),
            ("c", b"cancel-ok\n"),
        ]
        for mode, want_out in stress_cases:
            res = subprocess.run(qemu_cmd + [str(stress_exe), mode],
                                 capture_output=True, timeout=90)
            if res.returncode != 0:
                fail(f"stress mode {mode!r}: exit {res.returncode}\n"
                     f"stdout={res.stdout!r}\nstderr={res.stderr!r}")
            if res.stdout != want_out:
                fail(f"stress mode {mode!r}: stdout={res.stdout!r}, "
                     f"want {want_out!r}")
            if res.stderr:
                fail(f"stress mode {mode!r}: unexpected stderr={res.stderr!r}")

        # Wait-for graph condvar/channel/mutex cycles and timed non-join.
        wfg_cases = [
            ("c", b"wfg-cond-ok\n"),
            ("h", b"wfg-send-ok\n"),
            ("r", b"wfg-recv-ok\n"),
            ("t", b"wfg-timed-ok\n"),
        ]
        for mode, want_out in wfg_cases:
            res = subprocess.run(qemu_cmd + [str(wfg_exe), mode],
                                 capture_output=True, timeout=90)
            if res.returncode != 0:
                fail(f"wfg mode {mode!r}: exit {res.returncode}\n"
                     f"stdout={res.stdout!r}\nstderr={res.stderr!r}")
            if res.stdout != want_out:
                fail(f"wfg mode {mode!r}: stdout={res.stdout!r}, "
                     f"want {want_out!r}")
            if res.stderr:
                fail(f"wfg mode {mode!r}: unexpected stderr={res.stderr!r}")

        total_modes = (2 + len(trap_cases) + 5 + len(stress_cases) +
                       len(wfg_cases))
        print(f"test_librt_arm64: OK — {total_modes} modes, ABI "
              f"v{hdr_version}, {len(exported)} exported symbols "
              f"(assembler={os.path.basename(as_cmd[0])}, "
              f"linker={used_linker}, qemu={os.path.basename(qemu_cmd[0])})")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except AssertionError as exc:
        print(f"test_librt_arm64: FAIL: {exc}", file=sys.stderr)
        sys.exit(1)
    except subprocess.TimeoutExpired as exc:
        print(f"test_librt_arm64: FAIL: timeout: {exc}", file=sys.stderr)
        sys.exit(1)
