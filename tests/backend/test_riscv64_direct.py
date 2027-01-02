#!/usr/bin/env python3
"""Tests for the direct RISC-V 64 backend (src/backend/riscv64*.{h,c}).

Covers:
  - strict-warning harness build,
  - deterministic ELF64 EM_RISCV objects (sections, symbols, relocations),
  - freestanding ELF64 EM_RISCV executables (W^X segments, section table),
  - RV64I assembly rendering and determinism,
  - execution of emitted ELF64 binaries on an independent RV64I ELF loader and
    interpreter implemented in this file (no qemu-riscv64 required): registers,
    memory segments, ecall write/exit_group, RV64I integer/control/load/store
    instructions, and stdout/exit comparison against expected output and the
    Lang VM when available,
  - fail-closed E0000 diagnostics for unsupported IR constructs,
  - CLI `lang build --backend=riscv64` (executable/object/asm) and option
    rejection paths.

Standard library only. Run from the repository root after `make -s all`.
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
SRC = ROOT / "src"
HARNESS = ROOT / "tests" / "backend" / "riscv64_direct_harness.c"
BACKEND_C = [
    SRC / "backend" / "riscv64.c",
    SRC / "backend" / "riscv64_direct.c",
    SRC / "backend" / "dwarf_line.c",
    SRC / "backend" / "dwarf_info.c",
]
FRONTEND_C = sorted((SRC / "frontend").glob("*.c"))
IR_C = [
    SRC / "ir" / "ir.c",
    SRC / "ir" / "optimize.c",
    SRC / "ir" / "profile.c",
    SRC / "ir" / "profile_layout.c",
    SRC / "ir" / "ssa.c",
    SRC / "ir" / "verify.c",
]

CFLAGS = [
    "-std=c11",
    f"-I{SRC}",
    "-D_POSIX_C_SOURCE=200809L",
    "-D_DEFAULT_SOURCE=1",
    f'-DLANG_VERSION="{ (ROOT / "VERSION").read_text().strip() }"',
    "-Wall", "-Wextra", "-Wpedantic", "-Wshadow", "-Wconversion",
    "-Wcast-qual", "-Wstrict-prototypes", "-Wmissing-prototypes",
    "-Wvla", "-Wformat=2", "-fno-common",
    "-Werror=implicit-function-declaration", "-Werror",
    "-pthread",
]

EM_RISCV = 243
ET_REL = 1
ET_EXEC = 2
ET_DYN = 3
PT_LOAD = 1
PF_X = 1
PF_W = 2
PF_R = 4


def fail(msg):
    raise AssertionError(msg)


def run(cmd, **kw):
    return subprocess.run([str(c) for c in cmd], text=True,
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                          **kw)


def compile_harness(tmp: Path) -> Path:
    cc = os.environ.get("CC", "cc")
    out = tmp / "riscv64_direct_harness"
    cmd = [cc, *CFLAGS, str(HARNESS), *(str(p) for p in BACKEND_C),
           *(str(p) for p in FRONTEND_C), *(str(p) for p in IR_C),
           "-o", str(out)]
    res = run(cmd)
    if res.returncode != 0:
        print(res.stdout)
        print(res.stderr)
        fail("harness compilation failed (warnings are errors)")
    if res.stderr.strip():
        fail(f"compiler emitted warnings:\n{res.stderr}")
    print("strict-warning harness build: OK")
    return out


def emit(harness: Path, args, expect_ok=True):
    res = run([harness, *args])
    if expect_ok and res.returncode != 0:
        fail(f"harness {' '.join(map(str, args))} failed:\n{res.stderr}")
    if not expect_ok and res.returncode == 0:
        fail(f"harness {' '.join(map(str, args))} unexpectedly succeeded")
    return res


# --------------------------------------------------------------------------
# Independent RV64I ELF64 loader/emulator
# --------------------------------------------------------------------------

MASK64 = (1 << 64) - 1
PAGE = 4096
STACK_TOP = 0x7FFFF000


def s64(x: int) -> int:
    x &= MASK64
    return x - (1 << 64) if x & (1 << 63) else x


def u64(x: int) -> int:
    return x & MASK64


def sext(value: int, bits: int) -> int:
    value &= (1 << bits) - 1
    if value & (1 << (bits - 1)):
        value -= 1 << bits
    return value


def f64_from_bits(bits: int) -> float:
    return struct.unpack("<d", struct.pack("<Q", bits & MASK64))[0]


def f64_bits(value: float) -> int:
    return struct.unpack("<Q", struct.pack("<d", value))[0]


def f32_round(value: float) -> float:
    try:
        return struct.unpack("<f", struct.pack("<f", value))[0]
    except OverflowError:
        return float("inf") if value > 0 else float("-inf")


class Memory:
    def __init__(self):
        self.pages: dict[int, bytearray] = {}

    def _page(self, addr: int, create: bool) -> bytearray | None:
        base = addr & ~(PAGE - 1)
        page = self.pages.get(base)
        if page is None and create:
            page = bytearray(PAGE)
            self.pages[base] = page
        return page

    def read(self, addr: int, size: int) -> bytes:
        out = bytearray()
        cur = addr
        while size > 0:
            page = self._page(cur, False)
            off = cur & (PAGE - 1)
            chunk = min(size, PAGE - off)
            if page is None:
                out.extend(b"\x00" * chunk)
            else:
                out.extend(page[off:off + chunk])
            cur += chunk
            size -= chunk
        return bytes(out)

    def write(self, addr: int, data: bytes) -> None:
        cur = addr
        idx = 0
        left = len(data)
        while left > 0:
            page = self._page(cur, True)
            off = cur & (PAGE - 1)
            chunk = min(left, PAGE - off)
            page[off:off + chunk] = data[idx:idx + chunk]
            cur += chunk
            idx += chunk
            left -= chunk

    def read_u(self, addr: int, size: int, signed: bool) -> int:
        return int.from_bytes(self.read(addr, size), "little", signed=signed)

    def write_u(self, addr: int, value: int, size: int) -> None:
        self.write(addr, (value & ((1 << (size * 8)) - 1)).to_bytes(
            size, "little"))


class ElfInfo:
    def __init__(self, data: bytes):
        self.data = data
        if len(data) < 64 or data[:4] != b"\x7fELF":
            fail("not an ELF file")
        if data[4] != 2 or data[5] != 1 or data[6] != 1:
            fail("expected ELF64 little-endian v1")
        (self.e_type, self.e_machine, self.e_version, self.e_entry,
         self.e_phoff, self.e_shoff, self.e_flags, self.e_ehsize,
         self.e_phentsize, self.e_phnum, self.e_shentsize, self.e_shnum,
         self.e_shstrndx) = struct.unpack_from("<HHIQQQIHHHHHH", data, 16)
        self.phdrs = []
        if self.e_phoff:
            for i in range(self.e_phnum):
                off = self.e_phoff + i * self.e_phentsize
                vals = struct.unpack_from("<IIQQQQQQ", data, off)
                p_type, p_flags, p_offset, p_vaddr, p_paddr, p_filesz, \
                    p_memsz, p_align = vals
                self.phdrs.append({
                    "type": p_type, "flags": p_flags, "offset": p_offset,
                    "vaddr": p_vaddr, "filesz": p_filesz,
                    "memsz": p_memsz, "align": p_align,
                })
        self.sections = []
        if self.e_shoff:
            if self.e_shentsize != 64:
                fail(f"section header size {self.e_shentsize}")
            for i in range(self.e_shnum):
                off = self.e_shoff + i * self.e_shentsize
                (sh_name, sh_type, sh_flags, sh_addr, sh_offset, sh_size,
                 sh_link, sh_info, sh_align, sh_entsize) = \
                    struct.unpack_from("<IIQQQQIIQQ", data, off)
                self.sections.append({
                    "index": i, "name_off": sh_name, "type": sh_type,
                    "flags": sh_flags, "addr": sh_addr,
                    "offset": sh_offset, "size": sh_size, "link": sh_link,
                    "info": sh_info, "align": sh_align,
                    "entsize": sh_entsize,
                })
            sec = self.sections[self.e_shstrndx]
            blob = data[sec["offset"]:sec["offset"] + sec["size"]]
            for s in self.sections:
                end = blob.find(b"\x00", s["name_off"])
                if end < 0:
                    fail("unterminated section name")
                s["name"] = blob[s["name_off"]:end].decode("utf-8",
                                                           "replace")


class RiscvEmulator:
    def __init__(self, elf: bytes, allow_dynamic: bool = False):
        info = ElfInfo(elf)
        if info.e_machine != EM_RISCV:
            fail(f"emulator: e_machine={info.e_machine}, expected EM_RISCV")
        if info.e_type != ET_EXEC and not (allow_dynamic and
                                           info.e_type == ET_DYN):
            fail("emulator: expected ET_EXEC")
        self.info = info
        self.mem = Memory()
        for ph in info.phdrs:
            if ph["type"] == PT_LOAD:
                if ph["filesz"]:
                    chunk = elf[ph["offset"]:ph["offset"] + ph["filesz"]]
                    if len(chunk) != ph["filesz"]:
                        fail("emulator: PT_LOAD extends past end of file")
                    self.mem.write(ph["vaddr"], chunk)
                continue
            if ph["type"] == 7:  # PT_TLS (template checked by callers)
                continue
            if allow_dynamic and ph["type"] in (2, 3, 6, 0x6474e551):
                continue
            fail(f"emulator: unsupported phdr type {ph['type']}")
        self.regs = [0] * 32
        self.regs[2] = STACK_TOP
        self.fregs = [0] * 32
        self.mmap_next = 0x50000000
        self.mmap_ranges = []
        self.pc = info.e_entry
        self.stdout = bytearray()
        self.stderr = bytearray()
        self.steps = 0
        self.halted = False
        self.exit_code = 0

    def reg(self, i: int) -> int:
        return 0 if i == 0 else self.regs[i]

    def setreg(self, i: int, v: int) -> None:
        if i != 0:
            self.regs[i] = v & MASK64

    def fetch(self) -> int:
        return int.from_bytes(self.mem.read(self.pc, 4), "little")

    def run(self, max_steps: int = 8_000_000) -> tuple[int, bytes, bytes, int]:
        while not self.halted:
            if self.steps >= max_steps:
                fail(f"emulator: step limit exceeded at pc={self.pc:#x}")
            w = self.fetch()
            if (w & 3) != 3:
                fail(f"emulator: non-32-bit instruction {w:#010x} "
                     f"at {self.pc:#x}")
            opcode = w & 0x7f
            rd = (w >> 7) & 0x1f
            funct3 = (w >> 12) & 7
            rs1 = (w >> 15) & 0x1f
            rs2 = (w >> 20) & 0x1f
            funct7 = (w >> 25) & 0x7f
            next_pc = (self.pc + 4) & MASK64
            imm_i = sext(w >> 20, 12)
            imm_s = sext(((w >> 25) << 5) | ((w >> 7) & 0x1f), 12)
            imm_b = sext(((w >> 31) & 1) << 12 |
                         ((w >> 7) & 1) << 11 |
                         ((w >> 25) & 0x3f) << 5 |
                         ((w >> 8) & 0xf) << 1, 13)
            imm_u = sext(w & 0xfffff000, 32)
            imm_j = sext(((w >> 31) & 1) << 20 |
                         ((w >> 12) & 0xff) << 12 |
                         ((w >> 20) & 1) << 11 |
                         ((w >> 21) & 0x3ff) << 1, 21)
            val1 = self.reg(rs1)
            val2 = self.reg(rs2)

            if opcode == 0x37:  # LUI
                self.setreg(rd, imm_u)
            elif opcode == 0x17:  # AUIPC
                self.setreg(rd, self.pc + imm_u)
            elif opcode == 0x6f:  # JAL
                self.setreg(rd, next_pc)
                next_pc = (self.pc + imm_j) & MASK64
            elif opcode == 0x67:  # JALR
                if funct3 != 0:
                    fail(f"emulator: bad jalr funct3 at {self.pc:#x}")
                target = (val1 + imm_i) & MASK64 & ~1
                self.setreg(rd, next_pc)
                next_pc = target
            elif opcode == 0x63:  # branches
                a, b = s64(val1), s64(val2)
                taken = {
                    0: val1 == val2,
                    1: val1 != val2,
                    4: a < b,
                    5: a >= b,
                    6: val1 < val2,
                    7: val1 >= val2,
                }.get(funct3)
                if taken is None:
                    fail(f"emulator: bad branch funct3 at {self.pc:#x}")
                if taken:
                    next_pc = (self.pc + imm_b) & MASK64
            elif opcode == 0x03:  # loads
                addr = (val1 + imm_i) & MASK64
                spec = {
                    0: (1, True), 1: (2, True), 2: (4, True),
                    3: (8, True), 4: (1, False), 5: (2, False),
                    6: (4, False),
                }.get(funct3)
                if spec is None:
                    fail(f"emulator: bad load funct3 at {self.pc:#x}")
                size, signed = spec
                self.setreg(rd, self.mem.read_u(addr, size, signed))
            elif opcode == 0x23:  # stores
                addr = (val1 + imm_s) & MASK64
                size = {0: 1, 1: 2, 2: 4, 3: 8}.get(funct3)
                if size is None:
                    fail(f"emulator: bad store funct3 at {self.pc:#x}")
                self.mem.write_u(addr, val2, size)
            elif opcode == 0x07:  # LOAD-FP
                addr = (val1 + imm_i) & MASK64
                if funct3 == 3:  # fld
                    self.fregs[rd] = self.mem.read_u(addr, 8, False)
                else:
                    fail(f"emulator: bad LOAD-FP funct3 at {self.pc:#x}")
            elif opcode == 0x27:  # STORE-FP
                addr = (val1 + imm_s) & MASK64
                if funct3 == 3:  # fsd
                    self.mem.write_u(addr, self.fregs[rs2], 8)
                else:
                    fail(f"emulator: bad STORE-FP funct3 at {self.pc:#x}")
            elif opcode == 0x53:  # OP-FP
                fs1 = rs1
                fs2 = rs2
                if funct7 == 0x01 or funct7 == 0x05 or funct7 == 0x09 \
                        or funct7 == 0x0d:
                    a = f64_from_bits(self.fregs[fs1])
                    b = f64_from_bits(self.fregs[fs2])
                    if funct7 == 0x01:
                        r = a + b
                    elif funct7 == 0x05:
                        r = a - b
                    elif funct7 == 0x09:
                        r = a * b
                    else:
                        if b == 0.0:
                            if a == 0.0 or a != a:
                                r = float("nan")
                            else:
                                sign = (f64_bits(a) ^ f64_bits(b)) >> 63
                                r = float("-inf") if sign else float("inf")
                        else:
                            r = a / b
                    self.fregs[rd] = f64_bits(r)
                elif funct7 == 0x11:  # fsgnj.d family
                    a = self.fregs[fs1]
                    b = self.fregs[fs2]
                    if funct3 == 0:
                        res = (a & ~(1 << 63)) | (b & (1 << 63))
                    elif funct3 == 1:
                        res = (a & ~(1 << 63)) | ((~b) & (1 << 63))
                    elif funct3 == 2:
                        res = a ^ (b & (1 << 63))
                    else:
                        fail(f"emulator: bad fsgnj funct3 at {self.pc:#x}")
                    self.fregs[rd] = res
                elif funct7 == 0x51:  # feq/flt/fle.d
                    a = f64_from_bits(self.fregs[fs1])
                    b = f64_from_bits(self.fregs[fs2])
                    if funct3 == 2:
                        res = 1 if a == b else 0
                    elif funct3 == 1:
                        res = 1 if a < b else 0
                    elif funct3 == 0:
                        res = 1 if a <= b else 0
                    else:
                        fail(f"emulator: bad compare funct3 at {self.pc:#x}")
                    self.setreg(rd, res)
                elif funct7 == 0x69:  # fcvt.d.w/wu/l/lu
                    if rs2 == 0:
                        v = sext(self.reg(rs1), 32)
                    elif rs2 == 1:
                        v = self.reg(rs1) & 0xffffffff
                    elif rs2 == 2:
                        v = s64(self.reg(rs1))
                    elif rs2 == 3:
                        v = self.reg(rs1)
                    else:
                        fail(f"emulator: bad fcvt.d.rs2 {rs2} at {self.pc:#x}")
                    self.fregs[rd] = f64_bits(float(v))
                elif funct7 == 0x61:  # fcvt.int.d
                    if funct3 != 1:
                        fail(f"emulator: unsupported fcvt rm at {self.pc:#x}")
                    a = f64_from_bits(self.fregs[fs1])
                    if a != a:
                        t = 0
                    elif a == float("inf"):
                        t = (1 << 63) - 1
                    elif a == float("-inf"):
                        t = -(1 << 63)
                    else:
                        t = int(a)
                    if rs2 == 0:  # w
                        t = max(-(1 << 31), min((1 << 31) - 1, t))
                        res = t & 0xffffffff
                    elif rs2 == 1:  # wu
                        t = max(0, min((1 << 32) - 1, t))
                        res = t
                    elif rs2 == 2:  # l
                        t = max(-(1 << 63), min((1 << 63) - 1, t))
                        res = t & MASK64
                    elif rs2 == 3:  # lu
                        t = max(0, min((1 << 64) - 1, t))
                        res = t
                    else:
                        fail(f"emulator: bad fcvt.rs2 {rs2} at {self.pc:#x}")
                    self.setreg(rd, res)
                elif funct7 == 0x20:  # fcvt.s.d
                    a = f64_from_bits(self.fregs[fs1])
                    self.fregs[rd] = 0xffffffff00000000 | struct.unpack(
                        "<I", struct.pack("<f", f32_round(a)))[0]
                elif funct7 == 0x21:  # fcvt.d.s
                    bits32 = self.fregs[fs1] & 0xffffffff
                    val = struct.unpack("<f", struct.pack("<I", bits32))[0]
                    self.fregs[rd] = f64_bits(float(val))
                elif funct7 == 0x71:  # fmv.x.d
                    if rs2 != 0 or funct3 != 0:
                        fail(f"emulator: bad fmv.x.d at {self.pc:#x}")
                    self.setreg(rd, self.fregs[fs1])
                elif funct7 == 0x79:  # fmv.d.x
                    if rs2 != 0 or funct3 != 0:
                        fail(f"emulator: bad fmv.d.x at {self.pc:#x}")
                    self.fregs[rd] = self.reg(rs1)
                else:
                    fail(f"emulator: unsupported OP-FP word {w:#010x} "
                         f"at {self.pc:#x}")
            elif opcode == 0x13:  # OP-IMM
                if funct3 == 0:
                    res = val1 + imm_i
                elif funct3 == 1:
                    if (w >> 26) != 0:
                        fail(f"emulator: bad slli at {self.pc:#x}")
                    res = val1 << ((w >> 20) & 0x3f)
                elif funct3 == 2:
                    res = 1 if s64(val1) < imm_i else 0
                elif funct3 == 3:
                    res = 1 if val1 < u64(imm_i) else 0
                elif funct3 == 4:
                    res = val1 ^ u64(imm_i)
                elif funct3 == 5:
                    shamt = (w >> 20) & 0x3f
                    if (w >> 30) & 1:
                        if (w >> 26) != 0x10:
                            fail(f"emulator: bad srai at {self.pc:#x}")
                        res = s64(val1) >> shamt
                    else:
                        if (w >> 26) != 0:
                            fail(f"emulator: bad srli at {self.pc:#x}")
                        res = val1 >> shamt
                elif funct3 == 6:
                    res = val1 | u64(imm_i)
                elif funct3 == 7:
                    res = val1 & u64(imm_i)
                else:
                    fail(f"emulator: bad OP-IMM at {self.pc:#x}")
                self.setreg(rd, res)
            elif opcode == 0x1b:  # OP-IMM-32
                if funct3 == 0:
                    res = sext(val1 + imm_i, 32)
                elif funct3 == 1:
                    if funct7 != 0:
                        fail(f"emulator: bad slliw at {self.pc:#x}")
                    res = sext(val1 << ((w >> 20) & 0x1f), 32)
                elif funct3 == 5:
                    shamt = (w >> 20) & 0x1f
                    if funct7 == 0:
                        res = sext((val1 & 0xffffffff) >> shamt, 32)
                    elif funct7 == 0x20:
                        res = sext(sext(val1, 32) >> shamt, 32)
                    else:
                        fail(f"emulator: bad srliw/sraiw at {self.pc:#x}")
                else:
                    fail(f"emulator: bad OP-IMM-32 at {self.pc:#x}")
                self.setreg(rd, res)
            elif opcode == 0x33:  # OP
                if funct3 == 0 and funct7 == 0:
                    res = val1 + val2
                elif funct3 == 0 and funct7 == 0x20:
                    res = val1 - val2
                elif funct3 == 1 and funct7 == 0:
                    res = val1 << (val2 & 0x3f)
                elif funct3 == 2 and funct7 == 0:
                    res = 1 if s64(val1) < s64(val2) else 0
                elif funct3 == 3 and funct7 == 0:
                    res = 1 if val1 < val2 else 0
                elif funct3 == 4 and funct7 == 0:
                    res = val1 ^ val2
                elif funct3 == 5 and funct7 == 0:
                    res = val1 >> (val2 & 0x3f)
                elif funct3 == 5 and funct7 == 0x20:
                    res = s64(val1) >> (val2 & 0x3f)
                elif funct3 == 6 and funct7 == 0:
                    res = val1 | val2
                elif funct3 == 7 and funct7 == 0:
                    res = val1 & val2
                else:
                    fail(f"emulator: unsupported OP word {w:#010x} "
                         f"at {self.pc:#x}")
                self.setreg(rd, res)
            elif opcode == 0x3b:  # OP-32
                if funct3 == 0 and funct7 == 0:
                    res = sext(val1 + val2, 32)
                elif funct3 == 0 and funct7 == 0x20:
                    res = sext(val1 - val2, 32)
                elif funct3 == 1 and funct7 == 0:
                    res = sext(val1 << (val2 & 0x1f), 32)
                elif funct3 == 5 and funct7 == 0:
                    res = sext((val1 & 0xffffffff) >> (val2 & 0x1f), 32)
                elif funct3 == 5 and funct7 == 0x20:
                    res = sext(sext(val1, 32) >> (val2 & 0x1f), 32)
                else:
                    fail(f"emulator: unsupported OP-32 word {w:#010x} "
                         f"at {self.pc:#x}")
                self.setreg(rd, res)
            elif opcode == 0x73:  # SYSTEM
                if funct3 != 0 or w != 0x00000073:
                    fail(f"emulator: unsupported SYSTEM word {w:#010x} "
                         f"at {self.pc:#x}")
                sysno = self.reg(17)
                if sysno == 64:  # write
                    fd = self.reg(10)
                    buf = self.reg(11)
                    length = self.reg(12)
                    data = self.mem.read(buf, length)
                    if fd == 1:
                        self.stdout.extend(data)
                    elif fd == 2:
                        self.stderr.extend(data)
                    else:
                        fail(f"emulator: write to unsupported fd {fd}")
                    self.setreg(10, length)
                elif sysno in (93, 94):  # exit / exit_group
                    self.exit_code = self.reg(10) & 0xff
                    self.halted = True
                elif sysno == 222:  # mmap
                    length = (self.reg(11) + 4095) & ~4095
                    base = (self.mmap_next + 4095) & ~4095
                    self.mmap_next = base + length
                    self.mmap_ranges.append((base, length))
                    self.setreg(10, base)
                elif sysno == 215:  # munmap
                    self.setreg(10, 0)
                else:
                    fail(f"emulator: unsupported syscall {sysno} "
                         f"at {self.pc:#x}")
            else:
                fail(f"emulator: unsupported opcode {opcode:#x} "
                     f"(word {w:#010x}) at {self.pc:#x}")
            self.pc = next_pc & MASK64
            self.regs[0] = 0
            self.steps += 1
        return (self.exit_code, bytes(self.stdout), bytes(self.stderr),
                self.steps)


def emulator_run(elf: bytes, allow_dynamic: bool = False):
    emu = RiscvEmulator(elf, allow_dynamic=allow_dynamic)
    return emu.run()


# --------------------------------------------------------------------------
# ELF/object structure checks
# --------------------------------------------------------------------------

def check_object(data: bytes):
    info = ElfInfo(data)
    if info.e_type != ET_REL:
        fail(f"object e_type={info.e_type}, expected ET_REL")
    if info.e_machine != EM_RISCV:
        fail(f"object e_machine={info.e_machine}, expected EM_RISCV")
    if info.e_phnum != 0 or info.e_phoff != 0:
        fail("relocatable object has program headers")
    names = [s["name"] for s in info.sections]
    for want in ("", ".text", ".rodata", ".data", ".bss", ".rela.text",
                 ".symtab", ".strtab", ".shstrtab", ".note.GNU-stack",
                 ".debug_line", ".debug_info", ".debug_abbrev",
                 ".debug_str", ".eh_frame", ".rela.debug_line",
                 ".rela.debug_info", ".rela.eh_frame"):
        if want not in names:
            fail(f"object missing section {want!r}: {names}")
    by_name = {s["name"]: s for s in info.sections}
    if by_name[".bss"]["type"] != 8:
        fail(".bss must be NOBITS")
    if by_name[".text"]["flags"] != 0x6 or by_name[".text"]["size"] == 0:
        fail(f"bad .text section: {by_name['.text']}")
    if by_name[".rodata"]["flags"] != 0x2:
        fail(f"bad .rodata section: {by_name['.rodata']}")
    for sec in (".debug_line", ".debug_info", ".debug_abbrev",
                ".debug_str", ".eh_frame"):
        sh = by_name[sec]
        if sh["type"] != 1 or sh["flags"] != 0 or sh["size"] == 0:
            fail(f"bad {sec} section metadata: {sh}")
    if by_name[".eh_frame"]["align"] != 8:
        fail(".eh_frame must be 8-byte aligned")
    rela = by_name[".rela.text"]
    if rela["type"] != 4 or rela["entsize"] != 24 or rela["info"] != 1:
        fail(f"bad .rela.text metadata: {rela}")
    rtypes = set()
    for i in range(rela["size"] // 24):
        off = rela["offset"] + i * 24
        _, r_info, _ = struct.unpack_from("<QQq", data, off)
        rtypes.add(r_info & 0xffffffff)
    for need in (17, 26, 27):  # JAL, HI20, LO12_I
        if need not in rtypes:
            fail(f"object missing relocation type {need}: {sorted(rtypes)}")
    symtab = by_name[".symtab"]
    strtab = info.sections[symtab["link"]]
    strs = data[strtab["offset"]:strtab["offset"] + strtab["size"]]
    syms = {}
    shndxs = {}
    for i in range(symtab["size"] // 24):
        off = symtab["offset"] + i * 24
        st_name, st_info, st_other, st_shndx, st_value, st_size = \
            struct.unpack_from("<IBBHQQ", data, off)
        end = strs.find(b"\x00", st_name)
        name = strs[st_name:end].decode("utf-8", "replace") if st_name else ""
        syms[name] = (st_info, st_shndx, st_value, st_size)
        shndxs[i] = (st_info, st_shndx, st_value)
    for need in ("main", "lang_fn_0_fib", "__lang_rt_write", "__lang_rt_init"):
        if need not in syms:
            fail(f"object missing symbol {need}: {sorted(syms)}")
    # DWARF relocation sections must target their matching debug section and
    # contain only R_RISCV_32/R_RISCV_64 relocations for valid symbols.
    dbg_rela_types = set()
    for rsec, tsec in ((".rela.debug_line", ".debug_line"),
                       (".rela.debug_info", ".debug_info"),
                       (".rela.eh_frame", ".eh_frame")):
        rs = by_name[rsec]
        ts = by_name[tsec]
        if rs["type"] != 4 or rs["entsize"] != 24 or \
                rs["link"] != symtab["index"] or rs["info"] != ts["index"]:
            fail(f"bad {rsec} metadata: {rs} target={ts['index']}")
        if rs["size"] == 0 or rs["size"] % 24 != 0:
            fail(f"bad {rsec} size: {rs['size']}")
        for i in range(rs["size"] // 24):
            off = rs["offset"] + i * 24
            r_off, r_info, addend = struct.unpack_from("<QQq", data, off)
            rtype = r_info & 0xffffffff
            symidx = r_info >> 32
            if rtype not in (1, 2):  # R_RISCV_32 / R_RISCV_64
                fail(f"{rsec} has unsupported RISC-V relocation {rtype}")
            width = 4 if rtype == 1 else 8
            if r_off + width > ts["size"]:
                fail(f"{rsec} reloc offset out of range: {r_off}")
            if symidx not in shndxs:
                fail(f"{rsec} reloc symbol index out of range: {symidx}")
            info_s, _shndx, _val = shndxs[symidx]
            if (info_s & 0xf) != 3:
                fail(f"{rsec} reloc must reference a section symbol")
            if addend < 0:
                fail(f"{rsec} unexpected negative addend {addend}")
            dbg_rela_types.add(rtype)
    if 2 not in dbg_rela_types:
        fail(f"debug sections lack R_RISCV_64 relocations: {dbg_rela_types}")
    return info, rtypes


def check_executable(data: bytes):
    info = ElfInfo(data)
    if info.e_type != ET_EXEC:
        fail(f"exe e_type={info.e_type}, expected ET_EXEC")
    if info.e_machine != EM_RISCV:
        fail(f"exe e_machine={info.e_machine}, expected EM_RISCV")
    if info.e_ehsize != 64 or info.e_shentsize != 64:
        fail("bad ELF header sizes")
    for ph in info.phdrs:
        if ph["type"] != PT_LOAD:
            fail(f"unexpected program header type {ph['type']}")
        if (ph["flags"] & (PF_R | PF_W | PF_X)) == (PF_R | PF_W | PF_X):
            fail("W+X segment present")
        if ph["align"] != 0x1000:
            fail("segment alignment is not 0x1000")
        if ph["offset"] % 0x1000 != ph["vaddr"] % 0x1000:
            fail("segment offset/vaddr congruence broken")
    if not info.phdrs:
        fail("executable has no PT_LOAD segments")
    rx = info.phdrs[0]
    if rx["flags"] != (PF_R | PF_X) or rx["offset"] != 0:
        fail(f"first segment must be R|X at offset 0: {rx}")
    if not (0x400000 <= info.e_entry < rx["vaddr"] + rx["filesz"]):
        fail("entry point outside R+X segment")
    if len(info.phdrs) == 2:
        rw = info.phdrs[1]
        if rw["flags"] != (PF_R | PF_W):
            fail(f"RW segment flags {rw['flags']}")
        if rw["offset"] % 0x1000 != 0 or rw["vaddr"] % 0x1000 != 0:
            fail("RW segment not page aligned")
        if rw["memsz"] == 0:
            fail("RW segment has zero memsz")
    names = [s["name"] for s in info.sections]
    for want in ("", ".text", ".rodata", ".data", ".bss", ".symtab",
                 ".strtab", ".shstrtab", ".note.GNU-stack", ".debug_line",
                 ".debug_info", ".debug_abbrev", ".debug_str", ".eh_frame",
                 ".eh_frame_hdr"):
        if want not in names:
            fail(f"executable missing section {want!r}: {names}")
    by_name = {s["name"]: s for s in info.sections}
    if by_name[".text"]["flags"] != 0x6 or by_name[".text"]["size"] == 0:
        fail(f"bad executable .text: {by_name['.text']}")
    if by_name[".bss"]["type"] != 8 or by_name[".bss"]["flags"] != 0x3:
        fail(f"bad executable .bss: {by_name['.bss']}")
    for sec in (".debug_line", ".debug_info", ".debug_abbrev",
                ".debug_str", ".eh_frame", ".eh_frame_hdr"):
        sh = by_name[sec]
        if sh["type"] != 1 or sh["flags"] != 0 or sh["size"] == 0:
            fail(f"bad executable {sec} section metadata: {sh}")
    if by_name[".eh_frame"]["align"] != 8 or \
            by_name[".eh_frame_hdr"]["align"] != 8:
        fail("executable .eh_frame/.eh_frame_hdr must be 8-byte aligned")
    if by_name[".eh_frame"]["addr"] == 0 or \
            by_name[".eh_frame_hdr"]["addr"] == 0:
        fail("executable .eh_frame/.eh_frame_hdr need virtual addresses")
    return info


def _uleb(data, off):
    val = 0
    shift = 0
    while True:
        if off >= len(data) or shift > 63:
            fail("malformed ULEB128 in .eh_frame")
        b = data[off]
        off += 1
        val |= (b & 0x7f) << shift
        if not (b & 0x80):
            return val, off
        shift += 7


def _sleb(data, off):
    val = 0
    shift = 0
    while True:
        if off >= len(data) or shift > 63:
            fail("malformed SLEB128 in .eh_frame")
        b = data[off]
        off += 1
        val |= (b & 0x7f) << shift
        shift += 7
        if not (b & 0x80):
            if b & 0x40:
                val -= 1 << shift
            return val, off


def parse_eh_frame(data: bytes, text_lo: int, text_hi: int,
                   check_absolute: bool):
    """Parse minimal CIE/FDE .eh_frame records and validate PC ranges."""
    off = 0
    cies = {}
    fdes = []
    while off < len(data):
        if off + 4 > len(data):
            fail(".eh_frame truncated length")
        length = struct.unpack_from("<I", data, off)[0]
        if length == 0:
            break
        end = off + 4 + length
        if end > len(data):
            fail(".eh_frame record extends past section")
        cie_id = struct.unpack_from("<I", data, off + 4)[0]
        if cie_id == 0:
            p = off + 8
            if data[p] != 1 or data[p + 1] != 0:
                fail(".eh_frame CIE must be version 1, empty augmentation")
            p += 2
            code_align, p = _uleb(data, p)
            data_align, p = _sleb(data, p)
            ra_reg = data[p]
            p += 1
            if code_align != 1 or data_align != -8 or ra_reg != 1:
                fail(f"unexpected RISC-V CIE: align={code_align}/"
                     f"{data_align} ra={ra_reg}")
            if data[p:p + 3] != bytes([0x0c, 0x02, 0x00]):
                fail(".eh_frame CIE missing RISC-V def_cfa sp,0")
            cies[off] = (code_align, data_align, ra_reg)
        else:
            cie_ptr = off + 4 - cie_id
            if cie_ptr not in cies:
                fail(f".eh_frame FDE references bad CIE {cie_ptr}")
            pc, rng = struct.unpack_from("<QQ", data, off + 8)
            if rng == 0:
                fail(".eh_frame FDE has zero range")
            if check_absolute:
                if pc < text_lo or pc + rng > text_hi:
                    fail(f".eh_frame FDE pc {pc:#x}+{rng:#x} outside "
                         f".text {text_lo:#x}..{text_hi:#x}")
            else:
                if pc + rng > (text_hi - text_lo):
                    fail(f"object .eh_frame FDE {pc:#x}+{rng:#x} exceeds "
                         f".text size")
            # Validate CFI opcodes structurally: advance loc + cfa rules.
            p = off + 24
            saw_ra = False
            saw_s0 = False
            saw_cfa_reg = False
            while p < end and data[p] == 0:
                p += 1
            while p < end:
                op = data[p]
                p += 1
                if op == 0:
                    continue
                if op & 0xc0 == 0x40:
                    continue
                if op == 0x02:
                    if p >= end:
                        fail("truncated CFI advance_loc1")
                    p += 1
                elif op == 0x03:
                    if p + 2 > end:
                        fail("truncated CFI advance_loc2")
                    p += 2
                elif op == 0x04:
                    if p + 4 > end:
                        fail("truncated CFI advance_loc4")
                    p += 4
                elif op == 0x0c:
                    reg, p = _uleb(data, p)
                    ofs, p = _uleb(data, p)
                    if reg != 2 or ofs != 0:
                        fail("unexpected def_cfa in RISC-V FDE")
                elif op == 0x0e:
                    ofs, p = _uleb(data, p)
                    if ofs != 16:
                        fail(f"unexpected def_cfa_offset {ofs}")
                elif op == 0x0d:
                    reg, p = _uleb(data, p)
                    if reg != 8:
                        fail(f"unexpected def_cfa_register r{reg}")
                    saw_cfa_reg = True
                elif op & 0xc0 == 0x80:
                    reg = op & 0x3f
                    fact, p = _uleb(data, p)
                    if reg == 1 and fact == 1:
                        saw_ra = True
                    elif reg == 8 and fact == 2:
                        saw_s0 = True
                    else:
                        fail(f"unexpected RISC-V CFI offset r{reg} fact={fact}")
                else:
                    fail(f"unexpected RISC-V CFI opcode {op:#x}")
            if not (saw_ra and saw_s0 and saw_cfa_reg):
                fail("RISC-V FDE missing ra/s0/frame-pointer CFI rules")
            fdes.append((pc, rng))
        off = end
    if len(cies) != 1 or not fdes:
        fail(f".eh_frame expected one CIE and FDEs, got "
             f"{len(cies)} CIE/{len(fdes)} FDE")
    return fdes


def check_debug_sections(obj_data: bytes, exe_data: bytes,
                         source: str = "fib.lore"):
    oinfo = ElfInfo(obj_data)
    einfo = ElfInfo(exe_data)
    oby = {s["name"]: s for s in oinfo.sections}
    eby = {s["name"]: s for s in einfo.sections}

    def sec_bytes(info, by, name):
        sh = by[name]
        return info.data[sh["offset"]:sh["offset"] + sh["size"]]

    # .debug_line contains normalized source name and no absolute host paths.
    for info, by, kind in ((oinfo, oby, "object"), (einfo, eby, "exe")):
        line = sec_bytes(info, by, ".debug_line")
        if len(line) < 16:
            fail(f"{kind} .debug_line too short")
        unit_len, ver, hdr_len = struct.unpack_from("<IHI", line, 0)
        if ver != 4 or unit_len + 4 > len(line) or hdr_len == 0:
            fail(f"{kind} bad DWARF v4 line header")
        if source.encode() + b"\x00" not in line:
            fail(f"{kind} .debug_line missing source filename")
        if b"/home/" in line or b"/tmp/" in line:
            fail(f"{kind} .debug_line leaked absolute host path")
        # .debug_info header (DWARF v4, 8-byte addresses).
        inf = sec_bytes(info, by, ".debug_info")
        if len(inf) < 11:
            fail(f"{kind} .debug_info too short")
        iu_len, iver, iabbrev, iaddr = struct.unpack_from("<IHIB", inf, 0)
        if iver != 4 or iaddr != 8 or iabbrev != 0 or \
                iu_len + 4 > len(inf):
            fail(f"{kind} bad DWARF v4 info header")
        names = sec_bytes(info, by, ".debug_info") + \
            sec_bytes(info, by, ".debug_str")
        for needle in (b"fib\x00", b"main\x00", b"n\x00", b"i32\x00",
                       b"str\x00"):
            if needle not in names:
                fail(f"{kind} DWARF info/str missing {needle!r}")

    # Object .eh_frame uses .text-relative FDE ranges without relocations.
    otext = oby[".text"]
    ofdes = parse_eh_frame(sec_bytes(oinfo, oby, ".eh_frame"), 0, otext["size"],
                           False)
    if len(ofdes) != 2:
        fail(f"object .eh_frame FDE count {len(ofdes)} != 2")
    # Executable .eh_frame uses final virtual addresses and a matching hdr.
    etext = eby[".text"]
    efdes = parse_eh_frame(sec_bytes(einfo, eby, ".eh_frame"), etext["addr"],
                           etext["addr"] + etext["size"], True)
    if len(efdes) != 2:
        fail(f"exe .eh_frame FDE count {len(efdes)} != 2")
    hdr = sec_bytes(einfo, eby, ".eh_frame_hdr")
    if len(hdr) < 12 + 8 * len(efdes):
        fail("exe .eh_frame_hdr too short")
    ver, eh_enc, cnt_enc, tab_enc = struct.unpack_from("<BBBB", hdr, 0)
    _eh_ptr, cnt = struct.unpack_from("<ii", hdr, 4)
    if (ver, eh_enc, cnt_enc, tab_enc, cnt) != (1, 0x1b, 0x03, 0x3b,
                                                len(efdes)):
        fail(f"unexpected .eh_frame_hdr header: "
             f"{ver}/{eh_enc:#x}/{cnt_enc:#x}/{tab_enc:#x}/{cnt}")
    prev = None
    for i in range(cnt):
        pc, fde_ptr = struct.unpack_from("<ii", hdr, 12 + 8 * i)
        pc_addr = eby[".eh_frame_hdr"]["addr"] + pc
        if prev is not None and pc_addr <= prev:
            fail(".eh_frame_hdr search table not sorted")
        prev = pc_addr
        if not any(p == pc_addr for p, _r in efdes):
            fail(f".eh_frame_hdr entry {pc_addr:#x} has no matching FDE")
    print("Python DWARF section/CFI structural checks: OK")


def check_readelf(obj: Path, exe: Path):
    readelf = shutil.which("readelf")
    if not readelf:
        print("readelf not installed: structural parser checks only")
    else:
        res = run([readelf, "-h", obj])
        if res.returncode != 0 or "RISC-V" not in res.stdout or \
                "REL (Relocatable file)" not in res.stdout:
            fail(f"readelf object header unexpected:\n{res.stdout}{res.stderr}")
        res = run([readelf, "-S", "-s", "-r", obj])
        if res.returncode != 0:
            fail(f"readelf object sections failed: {res.stderr}")
        for marker in (".text", ".rodata", ".bss", ".symtab",
                       ".rela.text", "R_RISCV_JAL", "R_RISCV_HI20",
                       "R_RISCV_LO12_I", "main", "lang_fn_0_fib"):
            if marker not in res.stdout:
                fail(f"readelf object output missing {marker}")
        res = run([readelf, "-h", "-l", "-S", "-s", exe])
        if res.returncode != 0:
            fail(f"readelf exe failed: {res.stderr}")
        for marker in ("RISC-V", "EXEC", "LOAD", ".text", ".bss", "main",
                       ".debug_line", ".debug_info", ".eh_frame",
                       ".eh_frame_hdr"):
            if marker not in res.stdout:
                fail(f"readelf exe output missing {marker}")
        if "INTERP" in res.stdout:
            fail("executable contains PT_INTERP")
        res = run([readelf, "-r", obj])
        if res.returncode != 0:
            fail(f"readelf object relocations failed: {res.stderr}")
        for marker in (".rela.debug_line", ".rela.debug_info",
                       ".rela.eh_frame", "R_RISCV_64", "R_RISCV_32"):
            if marker not in res.stdout:
                fail(f"readelf object reloc output missing {marker}")
        res = run([readelf, "--debug-dump=decodedline", exe])
        if res.returncode != 0 or ".lore" not in res.stdout:
            fail(f"readelf decodedline failed: {res.stderr}")
        if "/home/" in res.stdout or "/tmp/" in res.stdout:
            fail("decodedline leaked absolute host path")
        rows = re.findall(r"(\S+\.lore)\s+(\d+|-)\s+0x([0-9a-f]+)",
                          res.stdout)
        if len(rows) < 2:
            fail(f"decodedline too few rows: {rows}")
        einfo = ElfInfo(exe.read_bytes())
        eby = {s["name"]: s for s in einfo.sections}
        tlo = eby[".text"]["addr"]
        thi = tlo + eby[".text"]["size"]
        for _fn, _ln, a in rows:
            av = int(a, 16)
            if av < tlo or av > thi:
                fail(f"decodedline address {av:#x} outside .text")
        res = run([readelf, "--debug-dump=info", exe])
        if res.returncode != 0:
            fail(f"readelf info failed: {res.stderr}")
        for marker in ("DW_TAG_compile_unit", "DW_TAG_subprogram",
                       "DW_AT_decl_line"):
            if marker not in res.stdout:
                fail(f"readelf info output missing {marker}")
        if "DW_AT_name        : (indirect string" not in res.stdout:
            fail("debug_info names are not indirect .debug_str references")
        res = run([readelf, "--debug-dump=frames", exe])
        if res.returncode != 0:
            fail(f"readelf frames failed: {res.stderr}")
        for marker in ("Return address column: 1",
                       "DW_CFA_def_cfa: r2 (sp) ofs 0",
                       "DW_CFA_offset: r1 (ra) at cfa-8",
                       "DW_CFA_offset: r8 (s0) at cfa-16",
                       "DW_CFA_def_cfa_register: r8 (s0)",
                       "Version:                 1",
                       "Entries in search table:"):
            if marker not in res.stdout:
                fail(f"readelf frames output missing {marker}")
        print("readelf validation: OK")
    objdump = shutil.which("llvm-objdump")
    if not objdump:
        print("llvm-objdump not installed: disassembly checks omitted")
    else:
        res = run([objdump, "-d", obj])
        if res.returncode != 0:
            fail(f"llvm-objdump object failed: {res.stderr}")
        for marker in ("ecall", "addi", "sd", "ld", "jal", "beq"):
            if marker not in res.stdout:
                fail(f"llvm-objdump output missing {marker}")
        res = run([objdump, "-d", exe])
        if res.returncode != 0 or "ecall" not in res.stdout or \
                "<main>:" not in res.stdout:
            fail(f"llvm-objdump executable failed/unexpected")
        print("llvm-objdump disassembly checks: OK")


# --------------------------------------------------------------------------
# Execution cases
# --------------------------------------------------------------------------

LOOPS_SOURCE = """\
global g: i32 = 7;
fn add(a: i32, b: i32) -> i32 { return a + b; }
fn main() -> i32 {
    i32 acc = 0;
    i32 i = 1;
    while (i <= 5) {
        acc = add(acc, i);
        i = i + 1;
    }
    g = g + acc;
    print_i32(g); print_nl();
    i32 a = 10;
    i32 b = 3;
    i32 n = -7;
    print_i32(a + b); print_nl();
    print_i32(a - b); print_nl();
    print_i32(a * b); print_nl();
    print_i32(a / b); print_nl();
    print_i32(a % b); print_nl();
    print_i32(n / 2); print_nl();
    print_i32(n % 2); print_nl();
    print_i32(-a); print_nl();
    print_bool(a > b); print_nl();
    print_i64(9000000000i64); print_nl();
    str s = "hello";
    print_str(s); print_nl();
    print_u32(str_len(s) as u32); print_nl();
    print_u32(s[1] as u32); print_nl();
    print_bool(s == "hello"); print_nl();
    print_bool(s < "world"); print_nl();
    assert(1 + 1 == 2);
    return 0;
}
"""

LOOPS_EXPECT = (b"22\n13\n7\n30\n3\n1\n-3\n-1\n-10\ntrue\n"
                b"9000000000\nhello\n5\n101\ntrue\ntrue\n")

GLOBALS_SOURCE = """\
global g: i32 = 7;
fn add(a: i32, b: i32) -> i32 { return a + b; }
fn main() -> i32 {
    g = g + 3;
    print_i32(add(g, 2));
    print_nl();
    return 0;
}
"""

CAST_SOURCE = """\
fn main() -> i32 {
    i64 a = 300i64;
    u16 b = a as u16;
    i32 c = 42;
    i64 d = c as i64;
    u32 e = 7u32;
    i64 f = e as i64;
    print_i32((b as i32) + (d as i32) + (f as i32) - 349);
    print_nl();
    return 0;
}
"""

ASSERT_FAIL_SOURCE = """\
fn main() -> i32 {
    assert(1 == 2);
    return 0;
}
"""

SCALAR_SOURCE = """\
fn main() -> i32 {
    i32 a = 2000000000;
    u32 u = 4000000000u32;
    u32 v = 200000000u32;
    u64 q = 18446744073709551615u64;
    u64 r = 12345678901234567890u64;
    i64 m = -9000000000000000000i64;
    i64 n = 1000000000i64;
    print_u32(u + v); print_nl();
    print_u32(u - v); print_nl();
    print_u32(u / 7u32); print_nl();
    print_u32(u % 7u32); print_nl();
    print_u64(q); print_nl();
    print_u64(r / 97u64); print_nl();
    print_u64(r % 97u64); print_nl();
    print_i64(m / n); print_nl();
    print_i64(m % n); print_nl();
    print_bool(u > v); print_nl();
    print_bool(u < v); print_nl();
    print_i32(a - 100); print_nl();
    print_u32(u >> 4u32); print_nl();
    print_i32(a >> 4); print_nl();
    print_i32(1 << 10); print_nl();
    print_u32(255u32 & 15u32); print_nl();
    print_u32(1u32 | 6u32); print_nl();
    print_u32(9u32 ^ 3u32); print_nl();
    print_i32(~5); print_nl();
    print_bool(true == true); print_nl();
    print_bool(!false); print_nl();
    return 0;
}
"""

SCALAR_EXPECT = (
    b"4200000000\n3800000000\n571428571\n3\n18446744073709551615\n"
    b"127275040218913071\n3\n-9000000000\n0\ntrue\nfalse\n"
    b"1999999900\n250000000\n125000000\n1024\n15\n7\n10\n-6\n"
    b"true\ntrue\n")

TRAP_SOURCES = {
    "trap_u32_add": "fn main() -> i32 { u32 u = 4000000000u32; "
                    "u32 v = 1000000000u32; return (u + v) as i32; }\n",
    "trap_u32_sub": "fn main() -> i32 { u32 u = 1u32; u32 v = 2u32; "
                    "return (u - v) as i32; }\n",
    "trap_i64_mul": "fn main() -> i32 { i64 a = 4000000000i64; "
                    "i64 b = 4000000000i64; return (a * b) as i32; }\n",
    "trap_i64_neg": "fn main() -> i32 { i64 a = "
                    "-9223372036854775807i64 - 1i64; return (-a) as i32; }\n",
    "trap_shift": "fn main() -> i32 { return 1 << 32; }\n",
    "trap_shift_neg": "fn main() -> i32 { i32 n = -1; return 1 << n; }\n",
    "trap_cast_narrow": None,
    "trap_cast_signedness": None,
}

TARGET_TRAP_SOURCE = """\
fn check(positive: bool) -> i32 requires positive { return 7; }
fn main() -> i32 {
    return check(false);
}
"""


def write_sources(tmp: Path):
    paths = {}
    probes = {
        "loops": LOOPS_SOURCE,
        "globals": GLOBALS_SOURCE,
        "cast": CAST_SOURCE,
        "scalar": SCALAR_SOURCE,
        "assert_fail": ASSERT_FAIL_SOURCE,
        "contract_trap": TARGET_TRAP_SOURCE,
    }
    probes.update({k: v for k, v in TRAP_SOURCES.items() if v is not None})
    for name, text in probes.items():
        p = tmp / f"{name}.lore"
        p.write_text(text, encoding="utf-8")
        paths[name] = p
    return paths


def vm_result(lang: Path, src: Path):
    res = subprocess.run([str(lang), "run", str(src)], text=False,
                         stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    return res.returncode, res.stdout, res.stderr


def check_execution(harness: Path, tmp: Path, lang: Path):
    sources = write_sources(tmp)
    cases = [
        ("hello", ROOT / "tests/vm/hello.lore", b"hello\n", 0, b""),
        ("fib", ROOT / "tests/vm/fib.lore", b"55\n", 0, b""),
        ("exit7", ROOT / "tests/vm/exit7.lore", b"", 7, b""),
        ("overflow", ROOT / "tests/vm/overflow.lore", b"", 101, b"R0002"),
        ("divzero", ROOT / "tests/vm/divzero.lore", b"", 101, b"R0003"),
        ("loops", sources["loops"], LOOPS_EXPECT, 0, b""),
        ("globals", sources["globals"], b"12\n", 0, b""),
        ("cast", sources["cast"], b"0\n", 0, b""),
        ("scalar", sources["scalar"], SCALAR_EXPECT, 0, b""),
        ("assert_fail", sources["assert_fail"], b"", 1, b"assertion failed"),
        ("contract_trap", sources["contract_trap"], b"", 101, b"R0004"),
        ("contract_ok", ROOT / "tests/conformance/contract_runtime_ok.lore",
         b"", 0, b""),
        ("contract_ensures",
         ROOT / "tests/conformance/trap_contract_ensures.lore",
         b"", 101, b"R0004"),
        ("cast_unchecked", ROOT / "tests/conformance/cast_unchecked_wrap.lore",
         b"", 0, b""),
        ("trap_cast_narrow",
         ROOT / "tests/conformance/trap_cast_narrow.lore",
         b"", 101, b"R0002"),
        ("trap_cast_signedness",
         ROOT / "tests/conformance/trap_cast_signedness.lore",
         b"", 101, b"R0002"),
        ("trap_u32_add", sources["trap_u32_add"], b"", 101, b"R0002"),
        ("trap_u32_sub", sources["trap_u32_sub"], b"", 101, b"R0002"),
        ("trap_i64_mul", sources["trap_i64_mul"], b"", 101, b"R0002"),
        ("trap_i64_neg", sources["trap_i64_neg"], b"", 101, b"R0002"),
        ("trap_shift", sources["trap_shift"], b"", 101, b"R0002"),
        ("trap_shift_neg", sources["trap_shift_neg"], b"", 101, b"R0002"),
        ("ext_features", ROOT / "tests/backend/fast_arm64_ext.lore",
         b"6\n3\ntrue\n20\n11\n21\n13\n60\ntrue\n", 0, b""),
    ]
    total_steps = 0
    for opt in (0, 1):
        for name, src, want_out, want_rc, want_err in cases:
            exe = tmp / f"{name}.o{opt}.rv"
            emit(harness, ["emit-exe", str(src), str(exe), str(opt)])
            data = exe.read_bytes()
            check_executable(data)
            rc, out, err, steps = emulator_run(data)
            total_steps += steps
            if rc != want_rc or out != want_out:
                fail(f"{name} -O{opt}: emulator rc={rc} out={out!r} "
                     f"stderr={err!r}; expected rc={want_rc} out={want_out!r}")
            if want_err and want_err not in err:
                fail(f"{name} -O{opt}: stderr missing {want_err!r}: {err!r}")
        print(f"emulator execution suite -O{opt}: OK ({len(cases)} cases)")
    print(f"emulator executed {total_steps} RV64I instructions total")

    # VM parity for successful programs and trap exit codes.
    # The default native direct engine wraps unsigned arithmetic (documented
    # backend behavior) while the RISC-V backend checks unsigned overflow like
    # the legacy VM; unsigned trap cases are validated by the expected-trap
    # loop above and are intentionally excluded from the default-engine parity
    # oracle. Signed overflow, shifts, casts, division and contract traps
    # remain compared directly.
    parity = ["hello", "fib", "exit7", "overflow", "divzero", "loops",
              "globals", "cast", "scalar", "assert_fail", "contract_trap",
              "contract_ok", "contract_ensures", "cast_unchecked",
              "trap_cast_narrow", "trap_cast_signedness", "trap_i64_mul",
              "trap_i64_neg", "trap_shift", "trap_shift_neg"]
    by_name = {c[0]: c for c in cases}
    for name in parity:
        _n, src, _wo, _wr, _we = by_name[name]
        vrc, vout, verr = vm_result(lang, src)
        exe = tmp / f"{name}.parity.rv"
        emit(harness, ["emit-exe", str(src), str(exe), "1"])
        rc, out, err, _steps = emulator_run(exe.read_bytes())
        if (rc, out) != (vrc, vout):
            fail(f"{name}: emulator/VM mismatch rc={rc}/{vrc} "
                 f"out={out!r}/{vout!r} stderr={err!r}/{verr!r}")
    print("emulator vs Lang VM parity: OK")


def check_unsupported(harness: Path, tmp: Path):
    cases = {
        "os_builtin": ("fn main() -> i32 {\n"
                       "  str s = os_cwd();\n"
                       "  print_str(s);\n"
                       "  return 0;\n}\n", "unsupported builtin 'os_cwd'"),
        "extern_agg": ("struct P { x: i32, y: i32 }\n"
                       "extern \"C\" fn take(p: P) -> i32;\n"
                       "fn main() -> i32 { i32 r = 0; "
                       "unchecked \"abi\" { r = take(P(1, 2)); } "
                       "return r; }\n",
                       "unsupported aggregate ABI shape"),
    }
    for name, (text, needle) in cases.items():
        src = tmp / f"unsup_{name}.lore"
        src.write_text(text, encoding="utf-8")
        out = tmp / f"unsup_{name}.rv"
        res = emit(harness, ["emit-exe", str(src), str(out), "0"],
                   expect_ok=False)
        if res.returncode != 1:
            fail(f"unsupported {name}: expected rc=1, got {res.returncode}")
        if "E0000" not in res.stderr or \
                "direct riscv64 backend" not in res.stderr or \
                needle not in res.stderr:
            fail(f"unsupported {name}: missing diagnostic {needle!r}: "
                 f"{res.stderr!r}")
        if out.exists():
            fail(f"unsupported {name}: wrote output on failure")
    # Synthetic malformed modules must fail closed through analyze/emit.
    malformed = [
        ("underflow", "stack underflow"),
        ("type-mismatch", "type mismatch"),
        ("bad-call", "call target"),
        ("bad-builtin", "invalid builtin call"),
        ("bad-label", "jump target label"),
        ("duplicate-label", "duplicate definition"),
        ("bad-local", "local index"),
        ("bad-global", "global index"),
        ("bad-string", "string index"),
        ("unsupported-array", "array.new requires an array type"),
        ("unsupported-f64", "invalid builtin call"),
    ]
    for case, needle in malformed:
        ar = emit(harness, ["analyze", case], expect_ok=False)
        if ar.returncode != 1 or "E0000" not in ar.stderr or \
                needle not in ar.stderr or "rc=1 issues=" not in ar.stdout:
            fail(f"analyze {case}: unexpected result out={ar.stdout!r} "
                 f"err={ar.stderr!r}")
        mr = emit(harness, ["malformed", case], expect_ok=False)
        if mr.returncode != 1 or "E0000" not in mr.stderr or \
                needle not in mr.stderr:
            fail(f"malformed {case}: unexpected result {mr.stderr!r}")
    print("fail-closed unsupported-feature and malformed-IR diagnostics: OK")


def check_cli(tmp: Path, lang: Path):
    if not lang.is_file() or not os.access(lang, os.X_OK):
        fail(f"build/lang not built at {lang}; run `make -s all` first")
    hello = ROOT / "tests/vm/hello.lore"
    fib = ROOT / "tests/vm/fib.lore"
    exe1 = tmp / "cli_hello.rv"
    exe2 = tmp / "cli_hello2.rv"
    for out in (exe1, exe2):
        res = run([lang, "build", "--backend=riscv64", str(hello), "-o",
                   str(out)])
        if res.returncode != 0:
            fail(f"CLI riscv64 build failed: {res.stderr}")
    if exe1.read_bytes() != exe2.read_bytes():
        fail("CLI riscv64 executable emission is not deterministic")
    check_executable(exe1.read_bytes())
    rc, out, _err, _steps = emulator_run(exe1.read_bytes())
    if rc != 0 or out != b"hello\n":
        fail(f"CLI riscv64 hello execution mismatch: rc={rc} out={out!r}")

    obj = tmp / "cli_fib.o"
    res = run([lang, "build", "--backend=riscv64", "--emit=obj",
               str(fib), "-o", str(obj)])
    if res.returncode != 0:
        fail(f"CLI riscv64 --emit=obj failed: {res.stderr}")
    check_object(obj.read_bytes())
    check_readelf(obj, exe1)

    asm = tmp / "cli_fib.s"
    res = run([lang, "build", "--backend=riscv64", "--emit=asm",
               str(fib), "-o", str(asm)])
    if res.returncode != 0:
        fail(f"CLI riscv64 --emit=asm failed: {res.stderr}")
    text = asm.read_text(encoding="utf-8")
    for marker in (".text", "lang_fn_0_fib:", "main:", "ecall",
                   ".section .note.GNU-stack"):
        if marker not in text:
            fail(f"RISC-V assembly output missing {marker!r}")
    asm2 = tmp / "cli_fib2.s"
    res = run([lang, "build", "--backend=riscv64", "--emit=asm",
               str(fib), "-o", str(asm2)])
    if res.returncode != 0 or asm.read_bytes() != asm2.read_bytes():
        fail("CLI riscv64 assembly emission is not deterministic")

    # Unsupported constructs fail with E0000 and exit 1.
    bad = tmp / "cli_bad.lore"
    bad.write_text("fn main() -> i32 {\n  str s = os_cwd();\n"
                   "  print_str(s);\n  return 0;\n}\n",
                   encoding="utf-8")
    res = run([lang, "build", "--backend=riscv64", str(bad), "-o",
               tmp / "bad.rv"])
    if res.returncode != 1 or "E0000" not in res.stderr or \
            "direct riscv64 backend" not in res.stderr:
        fail(f"CLI unsupported construct not rejected loudly: "
             f"rc={res.returncode} err={res.stderr!r}")
    if (tmp / "bad.rv").exists():
        fail("CLI unsupported construct wrote an executable")

    # CLI option rejection paths.
    rejects = [
        ([lang, "build", "--backend=riscv64", "--emit=pie", str(hello),
          "-o", str(tmp / "p")], "--emit=pie"),
        ([lang, "build", "--backend=riscv64", "--emit=shared", str(hello),
          "-o", str(tmp / "s")], "--emit=shared"),
        ([lang, "build", "--backend=riscv64", "--target=aarch64", str(hello),
          "-o", str(tmp / "t2")], "--target"),
    ]
    for args, needle in rejects:
        res = run(args)
        if res.returncode != 2 or needle not in res.stderr:
            fail(f"CLI option rejection {args} unexpected: rc="
                 f"{res.returncode} err={res.stderr!r}")

    # Matching --target=riscv64 / Linux triples select the same direct
    # backend and produce executable/object output with EM_RISCV.
    for target in ("riscv64", "riscv64-linux-gnu"):
        out = tmp / f"cli_target_{target}.rv"
        res = run([lang, "build", f"--target={target}", str(hello), "-o",
                   str(out)])
        if res.returncode != 0:
            fail(f"CLI --target={target} build failed: {res.stderr}")
        check_executable(out.read_bytes())
        rc, out_bytes, _err, _steps = emulator_run(out.read_bytes())
        if rc != 0 or out_bytes != b"hello\n":
            fail(f"CLI --target={target} execution mismatch: rc={rc} "
                 f"out={out_bytes!r}")
        tobj = tmp / f"cli_target_{target}.o"
        res = run([lang, "build", "--backend=riscv64", f"--target={target}",
                   "--emit=obj", str(fib), "-o", str(tobj)])
        if res.returncode != 0:
            fail(f"CLI --backend=riscv64 --target={target} --emit=obj "
                 f"failed: {res.stderr}")
        check_object(tobj.read_bytes())

    # --emit=elf through the CLI produces the same image as the executable
    # build for the same inputs/optimization level.
    elf = tmp / "cli_hello.elf"
    res = run([lang, "build", "--backend=riscv64", "--emit=elf", str(hello),
               "-o", str(elf)])
    if res.returncode != 0:
        fail(f"CLI riscv64 --emit=elf failed: {res.stderr}")
    rc, out, _err, _steps = emulator_run(elf.read_bytes())
    if rc != 0 or out != b"hello\n":
        fail(f"CLI riscv64 --emit=elf execution mismatch: rc={rc} "
             f"out={out!r}")
    print("CLI --backend=riscv64 emit/build/rejection checks: OK")


def main() -> int:
    with tempfile.TemporaryDirectory(prefix="lang-riscv64-") as td:
        tmp = Path(td)
        harness = compile_harness(tmp)
        lang = ROOT / "build" / "lang"

        # Object/asm/exec structural and determinism checks.
        obj1 = tmp / "fib1.o"
        obj2 = tmp / "fib2.o"
        emit(harness, ["emit-obj", str(ROOT / "tests/vm/fib.lore"),
                       str(obj1)])
        emit(harness, ["emit-obj", str(ROOT / "tests/vm/fib.lore"),
                       str(obj2)])
        if obj1.read_bytes() != obj2.read_bytes():
            fail("object emission is not deterministic")
        check_object(obj1.read_bytes())

        exe1 = tmp / "hello1.rv"
        exe2 = tmp / "hello2.rv"
        emit(harness, ["emit-exe", str(ROOT / "tests/vm/hello.lore"),
                       str(exe1)])
        emit(harness, ["emit-exe", str(ROOT / "tests/vm/hello.lore"),
                       str(exe2)])
        if exe1.read_bytes() != exe2.read_bytes():
            fail("executable emission is not deterministic")
        check_executable(exe1.read_bytes())
        fib_exe = tmp / "fib_debug.rv"
        emit(harness, ["emit-exe", str(ROOT / "tests/vm/fib.lore"),
                       str(fib_exe)])
        check_executable(fib_exe.read_bytes())
        print(f"hello ELF size: {exe1.stat().st_size} bytes")

        asm1 = emit(harness, ["emit-asm", str(ROOT / "tests/vm/fib.lore")])
        asm2 = emit(harness, ["emit-asm", str(ROOT / "tests/vm/fib.lore")])
        if asm1.stdout != asm2.stdout or "main:" not in asm1.stdout or \
                "ecall" not in asm1.stdout:
            fail("assembly emission is not deterministic or incomplete")

        check_unsupported(harness, tmp)
        check_execution(harness, tmp, lang)
        check_cli(tmp, lang)
        check_readelf(obj1, fib_exe)
        check_debug_sections(obj1.read_bytes(), fib_exe.read_bytes())
        print("RISC-V 64 direct backend tests: OK")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
