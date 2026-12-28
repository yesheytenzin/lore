#!/usr/bin/env python3
"""Tests for the freestanding ELF64 x86-64 emitter (src/backend/elf_x64.c).

Builds a small C harness with strict warnings-as-errors flags, emits tiny
executables, checks size/ELF structure/determinism, runs them, and verifies
stdout and exit status.  Standard library only; ELF parsing uses struct so
it works without readelf.
"""
import os
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SRC = ROOT / "src"
BACKEND = SRC / "backend" / "elf_x64.c"
HARNESS = ROOT / "tests" / "backend" / "elf_harness.c"

CFLAGS = [
    "-std=c11",
    f"-I{SRC}",
    "-D_POSIX_C_SOURCE=200809L",
    "-D_DEFAULT_SOURCE=1",
    "-Wall", "-Wextra", "-Wpedantic", "-Wshadow", "-Wconversion",
    "-Wcast-qual", "-Wstrict-prototypes", "-Wmissing-prototypes",
    "-Wvla", "-Wformat=2", "-fno-common",
    "-Werror=implicit-function-declaration", "-Werror",
]

PT_LOAD = 1
PT_INTERP = 3
ET_EXEC = 2
EM_X86_64 = 62
PF_X = 1
PF_W = 2
PF_R = 4
BUDGET = 4096


def fail(msg):
    raise AssertionError(msg)


def compile_harness(tmp: Path) -> Path:
    cc = os.environ.get("CC", "cc")
    out = tmp / "elf_harness"
    cmd = [cc, *CFLAGS, str(BACKEND), str(HARNESS), "-o", str(out)]
    print("compile:", " ".join(cmd))
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        print(res.stdout)
        print(res.stderr)
        fail("harness compilation failed (warnings are errors)")
    if res.stderr.strip():
        fail(f"compiler emitted warnings:\n{res.stderr}")
    return out


def emit(harness: Path, args):
    res = subprocess.run([str(harness), *args], capture_output=True, text=True)
    if res.returncode != 0:
        fail(f"harness {' '.join(args)} failed: {res.stderr}")


def parse_elf(data: bytes):
    if len(data) < 64:
        fail("binary shorter than ELF header")
    if data[:4] != b"\x7fELF":
        fail("bad ELF magic")
    ei_class, ei_data, ei_version = data[4], data[5], data[6]
    if ei_class != 2 or ei_data != 1 or ei_version != 1:
        fail(f"expected ELF64 little-endian v1, got {ei_class}/{ei_data}/{ei_version}")
    (e_type, e_machine, e_version, e_entry, e_phoff, e_shoff, e_flags,
     e_ehsize, e_phentsize, e_phnum, e_shentsize, e_shnum,
     e_shstrndx) = struct.unpack_from("<HHIQQQIHHHHHH", data, 16)
    if e_type != ET_EXEC:
        fail(f"e_type={e_type}, expected ET_EXEC")
    if e_machine != EM_X86_64:
        fail(f"e_machine={e_machine}, expected EM_X86_64")
    if e_ehsize != 64 or e_phentsize != 56:
        fail("bad header sizes")
    phdrs = []
    for i in range(e_phnum):
        off = e_phoff + i * e_phentsize
        (p_type, p_flags, p_offset, p_vaddr, p_paddr, p_filesz, p_memsz,
         p_align) = struct.unpack_from("<IIQQQQQQ", data, off)
        phdrs.append({
            "type": p_type, "flags": p_flags, "offset": p_offset,
            "vaddr": p_vaddr, "paddr": p_paddr, "filesz": p_filesz,
            "memsz": p_memsz, "align": p_align,
        })
    return {
        "entry": e_entry, "phoff": e_phoff, "phnum": e_phnum,
        "shoff": e_shoff, "shnum": e_shnum, "phdrs": phdrs,
    }


def check_elf(data: bytes, writable: bool = False):
    info = parse_elf(data)
    phdrs = info["phdrs"]
    if not phdrs:
        fail("no program headers")
    for ph in phdrs:
        if ph["type"] != PT_LOAD:
            fail(f"unexpected program header type {ph['type']}")
        if ph["filesz"] == 0:
            fail("empty PT_LOAD segment")
        if ph["offset"] % 0x1000 != ph["vaddr"] % 0x1000:
            fail("p_offset and p_vaddr not congruent mod p_align")
        if ph["align"] != 0x1000:
            fail("expected p_align 0x1000")
    if any(ph["type"] == PT_INTERP for ph in phdrs):
        fail("PT_INTERP present; binary must be static/freestanding")
    if len(phdrs) != (2 if writable else 1):
        fail(f"expected {2 if writable else 1} PT_LOAD headers, got {len(phdrs)}")
    rx = phdrs[0]
    if rx["flags"] != (PF_R | PF_X):
        fail(f"first segment flags {rx['flags']}, expected R|X")
    if not (rx["vaddr"] <= info["entry"] < rx["vaddr"] + rx["filesz"]):
        fail("entry point not within R+X segment")
    if writable:
        rw = phdrs[1]
        if rw["flags"] != (PF_R | PF_W):
            fail(f"second segment flags {rw['flags']}, expected R|W")
        if rw["offset"] % 0x1000 != 0 or rw["vaddr"] % 0x1000 != 0:
            fail("writable segment is not page aligned")
    # Entrypoint is at a fixed virtual address, independent of message.
    if not (0x400000 <= info["entry"] < 0x410000):
        fail(f"unexpected entry {info['entry']:#x}")
    return info


def run_binary(path: Path, expected_stdout: bytes, expected_rc: int):
    res = subprocess.run([str(path)], capture_output=True)
    if res.returncode != expected_rc:
        fail(f"{path.name}: exit {res.returncode}, expected {expected_rc}")
    if res.stdout != expected_stdout:
        fail(f"{path.name}: stdout {res.stdout!r}, expected {expected_stdout!r}")


def main():
    tmp = Path(tempfile.mkdtemp(prefix="lang-elf-test-"))
    try:
        harness = compile_harness(tmp)

        # 1. Hello world (default message).
        msg = b"hello, world\n"
        hello = tmp / "hello.bin"
        emit(harness, ["hello", msg.decode(), str(hello)])
        data = hello.read_bytes()
        print(f"hello ELF size: {len(data)} bytes")
        if len(data) > BUDGET:
            fail(f"hello binary {len(data)} bytes exceeds budget {BUDGET}")
        check_elf(data)
        os.chmod(hello, 0o755)
        run_binary(hello, msg, 0)

        # 2. Determinism: rebuild into a second file, expect byte identity.
        hello2 = tmp / "hello2.bin"
        emit(harness, ["hello", msg.decode(), str(hello2)])
        if data != hello2.read_bytes():
            fail("non-deterministic output across identical builds")

        # 3. Empty message; still must exit 0 and write nothing.
        empty = tmp / "empty.bin"
        emit(harness, ["hello", "", str(empty)])
        edata = empty.read_bytes()
        print(f"empty-message ELF size: {len(edata)} bytes")
        if len(edata) > BUDGET:
            fail(f"empty binary {len(edata)} bytes exceeds budget {BUDGET}")
        check_elf(edata)
        os.chmod(empty, 0o755)
        run_binary(empty, b"", 0)

        # 4. Longer multi-line message.
        long_msg = (b"the quick brown fox jumps over the lazy dog\n" * 10)
        longer = tmp / "longer.bin"
        emit(harness, ["hello", long_msg.decode(), str(longer)])
        ldata = longer.read_bytes()
        print(f"longer-message ELF size: {len(ldata)} bytes")
        if len(ldata) > BUDGET:
            fail(f"longer binary {len(ldata)} bytes exceeds budget {BUDGET}")
        check_elf(ldata)
        os.chmod(longer, 0o755)
        run_binary(longer, long_msg, 0)

        # 5. Multiple write syscalls + explicit exit code 7.
        multi = tmp / "multi.bin"
        emit(harness, ["multi", str(multi)])
        mdata = multi.read_bytes()
        print(f"multi-write ELF size: {len(mdata)} bytes")
        check_elf(mdata)
        os.chmod(multi, 0o755)
        run_binary(multi, b"one\ntwo\nthree\n", 7)

        # 6. Writable data segment (two PT_LOAD, second R+W page aligned).
        writable = tmp / "writable.bin"
        emit(harness, ["writable", str(writable)])
        wdata = writable.read_bytes()
        print(f"writable-data ELF size: {len(wdata)} bytes")
        check_elf(wdata, writable=True)
        os.chmod(writable, 0o755)
        run_binary(writable, b"wdata\n", 0)

        # 7. Optional external readelf cross-check when available.
        if shutil.which("readelf"):
            res = subprocess.run(["readelf", "-l", str(hello)],
                                 capture_output=True, text=True)
            if res.returncode != 0:
                fail(f"readelf -l failed: {res.stderr}")
            if "INTERP" in res.stdout:
                fail("readelf reports PT_INTERP in freestanding binary")
            print("readelf -l: OK (static, no INTERP)")

        print("ALL ELF BACKEND TESTS PASSED")
        return 0
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    try:
        sys.exit(main())
    except AssertionError as exc:
        print(f"FAIL: {exc}", file=sys.stderr)
        sys.exit(1)
