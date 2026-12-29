#!/usr/bin/env python3
"""Self-test for the shared ABI-versioned librt (task #13, ABI v2).

Assembles src/runtime/librt_x64.S and tests/runtime/selftest_x64.S with GNU
`as` and links them directly with GNU `ld` (no libc, no CRT, no C compiler),
then runs the test program in many modes and checks stdout/stderr/exit status,
traps, ABI version, the exported symbol table, atomics/futex, and concurrent
thread/mutex/channel/task smoke tests.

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

    header_syms = set(re.findall(r"\b(lang_rt_[A-Za-z0-9_]+)\s*\(", header_text))

    with tempfile.TemporaryDirectory(prefix="lang-librt-") as tmp:
        tmp = Path(tmp)
        rt_obj = tmp / "librt.o"
        test_obj = tmp / "selftest.o"
        exe = tmp / "selftest"

        for src, obj in ((ASM_SRC, rt_obj), (SELFTEST, test_obj)):
            res = subprocess.run(
                [as_bin, "--64", "--fatal-warnings", "-o", str(obj), str(src)],
                capture_output=True, text=True)
            if res.returncode != 0 or res.stderr.strip():
                fail(f"assembling {src.name} failed:\n{res.stdout}{res.stderr}")

        res = subprocess.run(
            [ld_bin, "--build-id=none", "-z", "noexecstack",
             "-o", str(exe), str(test_obj), str(rt_obj)],
            capture_output=True, text=True)
        if res.returncode != 0 or res.stderr.strip():
            fail(f"linking selftest failed:\n{res.stdout}{res.stderr}")

        check_static_elf(exe)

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
        if nm_undef.stdout.strip():
            fail(f"librt.o has undefined symbols (must be freestanding):\n"
                 f"{nm_undef.stdout}")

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
            res = subprocess.run([str(exe), mode], capture_output=True,
                                 timeout=30)
            if res.returncode != want_rc:
                fail(f"mode {mode!r}: exit {res.returncode}, want {want_rc}\n"
                     f"stdout={res.stdout!r}\nstderr={res.stderr!r}")
            if res.stdout != want_out:
                fail(f"mode {mode!r}: stdout={res.stdout!r}, "
                     f"want {want_out!r}")
            if res.stderr != want_err:
                fail(f"mode {mode!r}: stderr={res.stderr!r}, "
                     f"want {want_err!r}")

        print(f"test_librt: OK — {len(cases)} cases, ABI v{hdr_version}, "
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
