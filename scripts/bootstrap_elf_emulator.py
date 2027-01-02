#!/usr/bin/env python3
"""Independent structural validator and x86-64 emulator for bootstrap ELFs.

This module does not use the host compiler, the stage0 IR interpreter, or the
system loader.  It parses the emitted static ELF64 directly, enforces static
layout invariants (W^X, page congruence, non-overlapping PT_LOADs, entry in
an executable segment), and executes the emitted machine code instruction by
instruction, servicing only Linux `write` and `exit_group` syscalls.

It implements the deterministic instruction/syscall subset emitted by
`bootstrap/src/backend_x64.lore` (including bitwise/shift opcodes and sparse
demand-zero pages for large bss heaps); any unseen opcode, non-writable
memory write, read from unmapped memory, or invalid syscall raises loudly.

A run may supply a deterministic virtual argument vector and a virtual
read-only file table (path -> bytes).  The emulator never opens host files:
`os_args_count`/`os_arg` read the supplied argv and `os_file_exists`/
`os_file_size`/`os_file_read` service open/access/lseek/read/close against the
supplied table only, so stage1 driver runs stay offline and reproducible.
"""
from __future__ import annotations

import re
import struct
from pathlib import Path


class ElfError(Exception):
    pass


class ElfRunError(Exception):
    pass


def _u16(data: bytes, off: int) -> int:
    return struct.unpack_from("<H", data, off)[0]


def _u32(data: bytes, off: int) -> int:
    return struct.unpack_from("<I", data, off)[0]


def _u64(data: bytes, off: int) -> int:
    return struct.unpack_from("<Q", data, off)[0]


def parse_elf(data: bytes) -> dict:
    if len(data) < 64 or data[:4] != b"\x7fELF":
        raise ElfError("not an ELF file")
    if data[4] != 2 or data[5] != 1 or data[6] != 1:
        raise ElfError("expected ELF64 little-endian v1")
    if data[7] != 0:
        raise ElfError("unexpected ELF OSABI")
    (
        e_type, e_machine, e_version, e_entry, e_phoff, e_shoff, e_flags,
        e_ehsize, e_phentsize, e_phnum, e_shentsize, e_shnum, e_shstrndx,
    ) = struct.unpack_from("<HHIQQQIHHHHHH", data, 16)
    if e_type != 2 or e_machine != 62 or e_version != 1:
        raise ElfError("expected ET_EXEC/EM_X86_64/v1")
    if e_ehsize != 64 or e_phentsize != 56:
        raise ElfError("bad ELF header sizes")
    if e_phnum == 0:
        raise ElfError("no program headers")
    if e_shoff != 0 or e_shnum != 0 or e_shentsize != 0 or e_shstrndx != 0:
        raise ElfError("unexpected section header table in minimal ELF")
    phdrs = []
    for i in range(e_phnum):
        off = e_phoff + i * e_phentsize
        if off + 56 > len(data):
            raise ElfError("truncated program header")
        p_type, p_flags, p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_align = \
            struct.unpack_from("<IIQQQQQQ", data, off)
        if p_type != 1:
            raise ElfError(f"unexpected program header type {p_type}")
        if p_flags & ~7:
            raise ElfError("unknown segment flags")
        if (p_flags & 2) and (p_flags & 1):
            raise ElfError("W+X segment violates W^X")
        if p_offset % 4096 != p_vaddr % 4096:
            raise ElfError("p_offset/p_vaddr not page-congruent")
        if p_align != 4096:
            raise ElfError("unexpected p_align")
        if p_filesz > p_memsz:
            raise ElfError("filesz > memsz")
        if p_offset + p_filesz > len(data):
            raise ElfError("segment file range outside file")
        if p_vaddr < 0x1000 or p_vaddr >= (1 << 47):
            raise ElfError("implausible segment vaddr")
        if p_paddr != p_vaddr:
            raise ElfError("p_paddr differs from p_vaddr")
        phdrs.append(dict(
            type=p_type, flags=p_flags, offset=p_offset, vaddr=p_vaddr,
            paddr=p_paddr, filesz=p_filesz, memsz=p_memsz, align=p_align,
        ))
    # Non-overlapping memory and file ranges.
    by_mem = sorted(phdrs, key=lambda p: p["vaddr"])
    for a, b in zip(by_mem, by_mem[1:]):
        if a["vaddr"] + a["memsz"] > b["vaddr"]:
            raise ElfError("overlapping PT_LOAD memory ranges")
    by_file = sorted(phdrs, key=lambda p: p["offset"])
    for a, b in zip(by_file, by_file[1:]):
        if a["offset"] + a["filesz"] > b["offset"]:
            raise ElfError("overlapping PT_LOAD file ranges")
    # Entry must be inside an executable file-backed segment.
    entry_ok = False
    for p in phdrs:
        if (p["flags"] & 1) and p["vaddr"] <= e_entry < p["vaddr"] + p["filesz"]:
            entry_ok = True
            break
    if not entry_ok:
        raise ElfError("entry point is not inside an executable segment")
    if not any((p["flags"] & 2) and p["memsz"] > p["filesz"] for p in phdrs):
        raise ElfError("expected a RW bss segment for the bootstrap heap")
    return dict(
        type=e_type, machine=e_machine, entry=e_entry, phdrs=phdrs,
        filesz=len(data),
    )


def _reg_name(idx: int) -> str:
    names = (
        "rax", "rcx", "rdx", "rbx", "rsp", "rbp", "rsi", "rdi",
        "r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15",
    )
    return names[idx]


def _sx(value: int, bits: int) -> int:
    mask = (1 << bits) - 1
    value &= mask
    sign = 1 << (bits - 1)
    return value - (1 << bits) if value & sign else value


class Emulator:
    def __init__(self, data: bytes, info: dict, *, max_steps: int = 2000000,
                 argv: list[str] | None = None,
                 files: dict[str, bytes] | None = None):
        self.data = data
        self.info = info
        self.max_steps = max_steps
        self.vfs: dict[bytes, bytes] = {
            k.encode("utf-8"): v for k, v in (files or {}).items()
        }
        self.fds: dict[int, dict] = {}
        self.next_fd = 3
        self.regions: list[dict] = []
        for p in info["phdrs"]:
            filesz = p["filesz"]
            memsz = p["memsz"]
            prefix = data[p["offset"]:p["offset"] + filesz]
            if memsz <= 8 * 1024 * 1024:
                body = bytearray(memsz)
                body[:filesz] = prefix
                pages = None
            else:
                body = None
                pages: dict[int, bytearray] = {}
                for page_off in range(0, filesz, 4096):
                    chunk = prefix[page_off:page_off + 4096]
                    if any(chunk):
                        page = bytearray(4096)
                        page[:len(chunk)] = chunk
                        pages[page_off // 4096] = page
            self.regions.append(dict(
                start=p["vaddr"], end=p["vaddr"] + memsz, mem=body,
                pages=pages,
                writable=bool(p["flags"] & 2), executable=bool(p["flags"] & 1),
            ))
        stack_size = 0x200000
        stack_top = 0x7FFFFFF00000
        self.regions.append(dict(
            start=stack_top - stack_size, end=stack_top,
            mem=bytearray(stack_size), writable=True, executable=False,
        ))
        self.regs = {_reg_name(i): 0 for i in range(16)}
        args = [a.encode("utf-8") for a in (argv or ["program"])]
        # Lay out argv strings at the top of the stack with the pointer vector
        # and argc below the string region so both stay disjoint for any argc.
        str_base = stack_top - 0x1000
        cursor = str_base
        argv_ptrs: list[int] = []
        for arg in args:
            raw = arg + b"\x00"
            self.write_mem(cursor, raw)
            argv_ptrs.append(cursor)
            cursor += len(raw)
        if cursor - str_base > 0x800:
            raise ElfRunError("argv strings exceed emulator stack string region")
        sp = (str_base - 8 * (len(argv_ptrs) + 1) - 16) & ~0xF
        self.write_mem(sp, len(argv_ptrs).to_bytes(8, "little"))
        off = sp + 8
        for ptr in argv_ptrs:
            self.write_mem(off, ptr.to_bytes(8, "little"))
            off += 8
        self.write_mem(off, (0).to_bytes(8, "little"))
        self.regs["rsp"] = sp
        self.regs["rip"] = info["entry"]
        self.zf = 0
        self.sf = 0
        self.of = 0
        self.cf = 0
        self.stdout = bytearray()
        self.stderr = bytearray()
        self.steps = 0
        self.exit_code: int | None = None

    # -- memory ---------------------------------------------------------
    def _region(self, addr: int, size: int) -> dict:
        for r in self.regions:
            if r["start"] <= addr and addr + size <= r["end"]:
                return r
        raise ElfRunError(f"unmapped memory access at {addr:#x} size {size}")

    @staticmethod
    def _read_region(r: dict, off: int, size: int) -> bytes:
        if r["mem"] is not None:
            return bytes(r["mem"][off:off + size])
        out = bytearray(size)
        done = 0
        pos = off
        while done < size:
            page_no = pos >> 12
            in_page = pos & 4095
            take = min(size - done, 4096 - in_page)
            page = r["pages"].get(page_no)
            if page is not None:
                out[done:done + take] = page[in_page:in_page + take]
            done += take
            pos += take
        return bytes(out)

    @staticmethod
    def _write_region(r: dict, off: int, data: bytes) -> None:
        if r["mem"] is not None:
            r["mem"][off:off + len(data)] = data
            return
        done = 0
        pos = off
        size = len(data)
        while done < size:
            page_no = pos >> 12
            in_page = pos & 4095
            take = min(size - done, 4096 - in_page)
            page = r["pages"].get(page_no)
            if page is None:
                page = bytearray(4096)
                r["pages"][page_no] = page
            page[in_page:in_page + take] = data[done:done + take]
            done += take
            pos += take

    def read_mem(self, addr: int, size: int) -> bytes:
        r = self._region(addr, size)
        return self._read_region(r, addr - r["start"], size)

    def write_mem(self, addr: int, data: bytes) -> None:
        r = self._region(addr, len(data))
        if not r["writable"]:
            raise ElfRunError(f"write to non-writable memory at {addr:#x}")
        self._write_region(r, addr - r["start"], data)

    def fetch8(self) -> int:
        rip = self.regs["rip"]
        r = self._region(rip, 1)
        if not r["executable"]:
            raise ElfRunError(f"instruction fetch from non-executable memory at {rip:#x}")
        value = self._read_region(r, rip - r["start"], 1)[0]
        self.regs["rip"] = rip + 1
        return value

    def fetch(self, n: int) -> bytes:
        rip = self.regs["rip"]
        r = self._region(rip, n)
        if not r["executable"]:
            raise ElfRunError(f"instruction fetch from non-executable memory at {rip:#x}")
        off = rip - r["start"]
        self.regs["rip"] = rip + n
        return self._read_region(r, off, n)

    def fetch_u8(self) -> int:
        return self.fetch(1)[0]

    def fetch_u32(self) -> int:
        return struct.unpack("<I", self.fetch(4))[0]

    def fetch_i32(self) -> int:
        return struct.unpack("<i", self.fetch(4))[0]

    def fetch_i8(self) -> int:
        return struct.unpack("<b", self.fetch(1))[0]

    def fetch_u64(self) -> int:
        return struct.unpack("<Q", self.fetch(8))[0]

    # -- registers ------------------------------------------------------
    def get_reg(self, idx: int, size: int = 8) -> int:
        v = self.regs[_reg_name(idx)]
        if size == 8:
            return v
        return v & ((1 << (size * 8)) - 1)

    def set_reg(self, idx: int, value: int, size: int = 8) -> None:
        mask = (1 << (size * 8)) - 1
        v = value & mask
        if size == 4:
            self.regs[_reg_name(idx)] = v
        elif size == 8:
            self.regs[_reg_name(idx)] = v
        else:
            old = self.regs[_reg_name(idx)]
            shift = 0
            self.regs[_reg_name(idx)] = (old & ~(mask << shift)) | v

    # -- flags ----------------------------------------------------------
    def _set_logic_flags(self, result: int, width: int) -> None:
        mask = (1 << width) - 1
        self.zf = 1 if (result & mask) == 0 else 0
        self.sf = 1 if ((result >> (width - 1)) & 1) else 0
        self.cf = 0
        self.of = 0

    def _set_sub_flags(self, a: int, b: int, width: int) -> None:
        mask = (1 << width) - 1
        a &= mask
        b &= mask
        diff = (a - b) & mask
        self.zf = 1 if diff == 0 else 0
        self.sf = 1 if ((diff >> (width - 1)) & 1) else 0
        self.cf = 1 if a < b else 0
        sa = _sx(a, width)
        sb = _sx(b, width)
        sd = sa - sb
        limit = 1 << (width - 1)
        self.of = 1 if sd < -limit or sd >= limit else 0

    def _set_add_flags(self, a: int, b: int, width: int) -> None:
        mask = (1 << width) - 1
        a &= mask
        b &= mask
        s = a + b
        r = s & mask
        self.zf = 1 if r == 0 else 0
        self.sf = 1 if ((r >> (width - 1)) & 1) else 0
        self.cf = 1 if s > mask else 0
        sa = _sx(a, width)
        sb = _sx(b, width)
        sr = _sx(r, width)
        self.of = 1 if (sa >= 0) == (sb >= 0) and (sr >= 0) != (sa >= 0) else 0

    def cond(self, cc: int) -> bool:
        base = cc & 0xF
        if base == 0:
            return bool(self.of)
        if base == 1:
            return not self.of
        if base == 2:
            return bool(self.cf)
        if base == 3:
            return not self.cf
        if base == 4:
            return bool(self.zf)
        if base == 5:
            return not self.zf
        if base == 6:
            return bool(self.cf or self.zf)
        if base == 7:
            return not (self.cf or self.zf)
        if base == 8:
            return bool(self.sf)
        if base == 9:
            return not self.sf
        if base == 12:
            return self.sf != self.of
        if base == 13:
            return self.sf == self.of
        if base == 14:
            return bool(self.zf or self.sf != self.of)
        if base == 15:
            return (not self.zf) and self.sf == self.of
        raise ElfRunError(f"unsupported condition code {cc:#x}")

    # -- modrm ----------------------------------------------------------
    def decode_modrm(self, rex_r: int, rex_x: int, rex_b: int):
        modrm = self.fetch_u8()
        mod = (modrm >> 6) & 3
        reg_f = (modrm >> 3) & 7
        rm_f = modrm & 7
        reg = reg_f + (rex_r << 3)
        if mod == 3:
            rm_reg = rm_f + (rex_b << 3)
            return ("reg", reg, rm_reg)
        addr = self._effective_addr(mod, rm_f, rex_x, rex_b)
        return ("mem", reg, addr)

    def _effective_addr(self, mod: int, rm_f: int, rex_x: int, rex_b: int) -> int:
        if rm_f == 4:
            sib = self.fetch_u8()
            scale = (sib >> 6) & 3
            index_f = (sib >> 3) & 7
            base_f = sib & 7
            index = index_f + (rex_x << 3)
            base = base_f + (rex_b << 3)
            if index == 4:
                idx_val = 0
            else:
                idx_val = self.get_reg(index)
            if base == 5 and mod == 0:
                base_val = 0
                disp = self.fetch_i32()
            else:
                base_val = self.get_reg(base)
                disp = 0
                if mod == 1:
                    disp = self.fetch_i8()
                elif mod == 2:
                    disp = self.fetch_i32()
            return (base_val + (idx_val << scale) + disp) & 0xFFFFFFFFFFFFFFFF
        if mod == 0 and rm_f == 5:
            # RIP-relative.
            disp = self.fetch_i32()
            return (self.regs["rip"] + disp) & 0xFFFFFFFFFFFFFFFF
        base = rm_f + (rex_b << 3)
        disp = 0
        if mod == 1:
            disp = self.fetch_i8()
        elif mod == 2:
            disp = self.fetch_i32()
        return (self.get_reg(base) + disp) & 0xFFFFFFFFFFFFFFFF

    def read_rm(self, kind: str, rm: int, addr: int | None, size: int) -> int:
        if kind == "reg":
            return self.get_reg(rm, size)
        raw = self.read_mem(addr, size)
        return int.from_bytes(raw, "little", signed=False)

    def write_rm(self, kind: str, rm: int, addr: int | None, value: int,
                 size: int) -> None:
        if kind == "reg":
            self.set_reg(rm, value, size)
        else:
            self.write_mem(addr, (value & ((1 << (size * 8)) - 1)).to_bytes(size, "little"))

    # -- execution ------------------------------------------------------
    def run(self) -> dict:
        while self.exit_code is None:
            if self.steps >= self.max_steps:
                raise ElfRunError("step limit exceeded")
            self.step()
            self.steps += 1
        m = re.search(r"\[(R\d{4})\]", self.stderr.decode("latin1"))
        return dict(
            stdout=bytes(self.stdout),
            stderr=bytes(self.stderr),
            exit=self.exit_code,
            trap=m.group(1) if m else None,
            steps=self.steps,
        )

    def step(self) -> None:
        rex = 0
        rep = False
        op = self.fetch_u8()
        while True:
            if 0x40 <= op <= 0x4F:
                rex = op
                op = self.fetch_u8()
                continue
            if op == 0xF3:
                rep = True
                op = self.fetch_u8()
                continue
            if op == 0x66:
                # Ignored operand-size prefix; not emitted today.
                op = self.fetch_u8()
                continue
            break
        rex_w = (rex >> 3) & 1
        rex_r = (rex >> 2) & 1
        rex_x = (rex >> 1) & 1
        rex_b = rex & 1
        size = 8 if rex_w else 4

        if 0x50 <= op <= 0x57:
            reg = (op - 0x50) + (rex_b << 3)
            self.regs["rsp"] = (self.regs["rsp"] - 8) & 0xFFFFFFFFFFFFFFFF
            self.write_mem(self.regs["rsp"], self.get_reg(reg).to_bytes(8, "little"))
            return
        if 0x58 <= op <= 0x5F:
            reg = (op - 0x58) + (rex_b << 3)
            raw = self.read_mem(self.regs["rsp"], 8)
            self.regs["rsp"] = (self.regs["rsp"] + 8) & 0xFFFFFFFFFFFFFFFF
            self.set_reg(reg, int.from_bytes(raw, "little"), 8)
            return
        if op == 0x55:
            self.regs["rsp"] = (self.regs["rsp"] - 8) & 0xFFFFFFFFFFFFFFFF
            self.write_mem(self.regs["rsp"], self.get_reg(5).to_bytes(8, "little"))
            return
        if op == 0x5D:
            raw = self.read_mem(self.regs["rsp"], 8)
            self.regs["rsp"] = (self.regs["rsp"] + 8) & 0xFFFFFFFFFFFFFFFF
            self.set_reg(5, int.from_bytes(raw, "little"), 8)
            return
        if 0xB8 <= op <= 0xBF:
            reg = (op - 0xB8) + (rex_b << 3)
            if rex_w:
                value = self.fetch_u64()
            else:
                value = self.fetch_u32()
            self.set_reg(reg, value, size)
            return
        if op == 0xE8:
            rel = self.fetch_i32()
            ret = self.regs["rip"]
            self.regs["rsp"] = (self.regs["rsp"] - 8) & 0xFFFFFFFFFFFFFFFF
            self.write_mem(self.regs["rsp"], ret.to_bytes(8, "little"))
            self.regs["rip"] = (ret + rel) & 0xFFFFFFFFFFFFFFFF
            return
        if op == 0xE9:
            rel = self.fetch_i32()
            self.regs["rip"] = (self.regs["rip"] + rel) & 0xFFFFFFFFFFFFFFFF
            return
        if op == 0xC3:
            raw = self.read_mem(self.regs["rsp"], 8)
            self.regs["rsp"] = (self.regs["rsp"] + 8) & 0xFFFFFFFFFFFFFFFF
            self.regs["rip"] = int.from_bytes(raw, "little")
            return
        if op == 0xC9:
            self.regs["rsp"] = self.regs["rbp"]
            raw = self.read_mem(self.regs["rsp"], 8)
            self.regs["rsp"] = (self.regs["rsp"] + 8) & 0xFFFFFFFFFFFFFFFF
            self.regs["rbp"] = int.from_bytes(raw, "little")
            return
        if 0x70 <= op <= 0x7F:
            rel = self.fetch_i8()
            if self.cond(op & 0xF):
                self.regs["rip"] = (self.regs["rip"] + rel) & 0xFFFFFFFFFFFFFFFF
            return
        if op in (0x89, 0x8B, 0x01, 0x29, 0x31, 0x39, 0x3B, 0x85, 0x8D, 0x21, 0x09):
            kind, reg, rm = self.decode_modrm(rex_r, rex_x, rex_b)
            addr = rm if kind == "mem" else None
            if op == 0x89:
                val = self.get_reg(reg, size)
                self.write_rm(kind, rm, addr, val, size)
            elif op == 0x8B:
                val = self.read_rm(kind, rm, addr, size)
                self.set_reg(reg, val, size)
            elif op == 0x8D:
                if kind != "mem":
                    raise ElfRunError("lea with register operand")
                self.set_reg(reg, addr, size)
            elif op == 0x01:
                a = self.read_rm(kind, rm, addr, size)
                b = self.get_reg(reg, size)
                res = a + b
                self._set_add_flags(a, b, size * 8)
                self.write_rm(kind, rm, addr, res, size)
            elif op == 0x29:
                a = self.read_rm(kind, rm, addr, size)
                b = self.get_reg(reg, size)
                res = a - b
                self._set_sub_flags(a, b, size * 8)
                self.write_rm(kind, rm, addr, res, size)
            elif op == 0x31:
                a = self.read_rm(kind, rm, addr, size)
                b = self.get_reg(reg, size)
                res = a ^ b
                self._set_logic_flags(res, size * 8)
                self.write_rm(kind, rm, addr, res, size)
            elif op == 0x21:
                a = self.read_rm(kind, rm, addr, size)
                b = self.get_reg(reg, size)
                res = a & b
                self._set_logic_flags(res, size * 8)
                self.write_rm(kind, rm, addr, res, size)
            elif op == 0x09:
                a = self.read_rm(kind, rm, addr, size)
                b = self.get_reg(reg, size)
                res = a | b
                self._set_logic_flags(res, size * 8)
                self.write_rm(kind, rm, addr, res, size)
            elif op == 0x39:
                a = self.read_rm(kind, rm, addr, size)
                b = self.get_reg(reg, size)
                self._set_sub_flags(a, b, size * 8)
            elif op == 0x3B:
                a = self.get_reg(reg, size)
                b = self.read_rm(kind, rm, addr, size)
                self._set_sub_flags(a, b, size * 8)
            elif op == 0x85:
                a = self.read_rm(kind, rm, addr, size)
                b = self.get_reg(reg, size)
                self._set_logic_flags(a & b, size * 8)
            return
        if op in (0x81, 0x83, 0xC7):
            kind, reg, rm = self.decode_modrm(rex_r, rex_x, rex_b)
            addr = rm if kind == "mem" else None
            if op == 0xC7:
                imm = self.fetch_u32()
                if rex_w and (imm & 0x80000000):
                    imm |= 0xFFFFFFFF00000000
                self.write_rm(kind, rm, addr, imm, size)
                return
            imm_sz = 1 if op == 0x83 else 4
            if imm_sz == 1:
                imm = self.fetch_i8()
            else:
                imm = self.fetch_i32()
            a = self.read_rm(kind, rm, addr, size)
            b = imm & ((1 << (size * 8)) - 1)
            if reg == 0:
                res = a + b
                self._set_add_flags(a, b, size * 8)
                self.write_rm(kind, rm, addr, res, size)
            elif reg == 4:
                res = a & b
                self._set_logic_flags(res, size * 8)
                self.write_rm(kind, rm, addr, res, size)
            elif reg == 5:
                res = a - b
                self._set_sub_flags(a, b, size * 8)
                self.write_rm(kind, rm, addr, res, size)
            elif reg == 6:
                res = a ^ b
                self._set_logic_flags(res, size * 8)
                self.write_rm(kind, rm, addr, res, size)
            elif reg == 7:
                self._set_sub_flags(a, b, size * 8)
            else:
                raise ElfRunError(f"unsupported group1 extension {reg}")
            return
        if op == 0x0F:
            op2 = self.fetch_u8()
            if op2 == 0x05:
                self._syscall()
                return
            if op2 in (0x84, 0x85):
                rel = self.fetch_i32()
                if self.cond(0x4 if op2 == 0x84 else 0x5):
                    self.regs["rip"] = (self.regs["rip"] + rel) & 0xFFFFFFFFFFFFFFFF
                return
            if 0x80 <= op2 <= 0x8F:
                rel = self.fetch_i32()
                if self.cond(op2 & 0xF):
                    self.regs["rip"] = (self.regs["rip"] + rel) & 0xFFFFFFFFFFFFFFFF
                return
            if 0x90 <= op2 <= 0x9F:
                kind, reg, rm = self.decode_modrm(rex_r, rex_x, rex_b)
                if kind != "reg":
                    raise ElfRunError("setcc memory operand unsupported")
                value = 1 if self.cond(op2 & 0xF) else 0
                self.write_rm("reg", rm, None, value, 1)
                return
            if op2 == 0xB6:
                kind, reg, rm = self.decode_modrm(rex_r, rex_x, rex_b)
                addr = rm if kind == "mem" else None
                value = self.read_rm(kind, rm, addr, 1)
                self.set_reg(reg, value, size)
                return
            if op2 == 0xAF:
                kind, reg, rm = self.decode_modrm(rex_r, rex_x, rex_b)
                addr = rm if kind == "mem" else None
                a = self.get_reg(reg, size)
                b = self.read_rm(kind, rm, addr, size)
                self.set_reg(reg, a * b, size)
                return
            if op2 == 0x0B:
                raise ElfRunError("executed ud2 trap")
            raise ElfRunError(f"unsupported opcode 0F {op2:02x}")
        if op in (0x8A, 0x3A):
            kind, reg, rm = self.decode_modrm(rex_r, rex_x, rex_b)
            addr = rm if kind == "mem" else None
            if op == 0x8A:
                val = self.read_rm(kind, rm, addr, 1)
                self.set_reg(reg, val, 1)
            else:
                a = self.get_reg(reg, 1)
                b = self.read_rm(kind, rm, addr, 1)
                self._set_sub_flags(a, b, 8)
            return
        if op == 0x99:
            if not rex_w:
                raise ElfRunError("only 64-bit cqo supported")
            self.set_reg(2, 0xFFFFFFFFFFFFFFFF if (self.get_reg(0) >> 63) else 0, 8)
            return
        if op == 0xD3:
            kind, reg, rm = self.decode_modrm(rex_r, rex_x, rex_b)
            addr = rm if kind == "mem" else None
            a = self.read_rm(kind, rm, addr, size)
            count = self.regs["rcx"] & (63 if size == 8 else 31)
            mask = (1 << (size * 8)) - 1
            if reg == 4:
                res = (a << count) & mask
                self._set_logic_flags(res, size * 8)
            elif reg == 5:
                res = (a & mask) >> count
                self._set_logic_flags(res, size * 8)
            elif reg == 7:
                sa = _sx(a, size * 8)
                res = (sa >> count) & mask
                self._set_logic_flags(res, size * 8)
            else:
                raise ElfRunError(f"unsupported D3 shift extension {reg}")
            self.write_rm(kind, rm, addr, res, size)
            return
        if op == 0xF7:
            modrm = self.fetch_u8()
            mod = (modrm >> 6) & 3
            regf = (modrm >> 3) & 7
            rm_f = modrm & 7
            if mod == 3:
                rm_reg = rm_f + (rex_b << 3)
                operand = self.get_reg(rm_reg, size)
            else:
                raise ElfRunError("memory operand for F7 unsupported")
            if regf == 2:
                res = (~operand) & ((1 << (size * 8)) - 1)
                self._set_logic_flags(res, size * 8)
                self.set_reg(rm_reg, res, size)
            elif regf == 3:
                res = -operand
                self._set_sub_flags(0, operand, size * 8)
                self.set_reg(rm_reg, res, size)
            elif regf == 6:
                if operand == 0:
                    raise ElfRunError("hardware divide by zero")
                dividend = self.get_reg(0, 8)
                quotient = dividend // operand
                remainder = dividend % operand
                self.set_reg(0, quotient, 8)
                self.set_reg(2, remainder, 8)
            elif regf == 7:
                if operand == 0:
                    raise ElfRunError("hardware divide by zero")
                dividend = _sx(self.get_reg(0, 8), 64)
                divisor = _sx(operand, 64)
                q = abs(dividend) // abs(divisor)
                if (dividend < 0) != (divisor < 0):
                    q = -q
                r = dividend - q * divisor
                if q < -(1 << 63) or q >= (1 << 63):
                    raise ElfRunError("hardware idiv overflow")
                self.set_reg(0, q & 0xFFFFFFFFFFFFFFFF, 8)
                self.set_reg(2, r & 0xFFFFFFFFFFFFFFFF, 8)
            else:
                raise ElfRunError(f"unsupported F7 extension {regf}")
            return
        if op == 0xFF:
            kind, reg, rm = self.decode_modrm(rex_r, rex_x, rex_b)
            addr = rm if kind == "mem" else None
            a = self.read_rm(kind, rm, addr, size)
            if reg == 0:
                res = a + 1
                self._set_add_flags(a, 1, size * 8)
            elif reg == 1:
                res = a - 1
                self._set_sub_flags(a, 1, size * 8)
            else:
                raise ElfRunError(f"unsupported FF extension {reg}")
            self.write_rm(kind, rm, addr, res, size)
            return
        if op == 0xA4:
            self._movsb(rep)
            return
        if op == 0xCC:
            raise ElfRunError("executed int3 trap")
        if op == 0x90:
            return
        raise ElfRunError(f"unsupported opcode {op:02x}")

    def _movsb(self, rep: bool) -> None:
        count = self.regs["rcx"] if rep else 1
        while count > 0:
            src = self.regs["rsi"]
            dst = self.regs["rdi"]
            self.write_mem(dst, self.read_mem(src, 1))
            self.regs["rsi"] = (src + 1) & 0xFFFFFFFFFFFFFFFF
            self.regs["rdi"] = (dst + 1) & 0xFFFFFFFFFFFFFFFF
            if rep:
                self.regs["rcx"] = (self.regs["rcx"] - 1) & 0xFFFFFFFFFFFFFFFF
            count -= 1

    def _read_cstr(self, addr: int) -> bytes:
        out = bytearray()
        while True:
            b = self.read_mem(addr, 1)[0]
            if b == 0:
                return bytes(out)
            out.append(b)
            addr = (addr + 1) & 0xFFFFFFFFFFFFFFFF
            if len(out) > 65536:
                raise ElfRunError("unterminated path string in syscall")

    def _syscall(self) -> None:
        nr = self.get_reg(0, 8)
        if nr == 0:
            fd = self.get_reg(7, 8)
            buf = self.get_reg(6, 8)
            count = self.get_reg(2, 8)
            f = self.fds.get(fd)
            if f is None:
                self.set_reg(0, (-9) & 0xFFFFFFFFFFFFFFFF, 8)
                return
            body = f["data"]
            pos = f["pos"]
            chunk = body[pos:pos + count]
            self.write_mem(buf, chunk)
            f["pos"] = pos + len(chunk)
            self.set_reg(0, len(chunk), 8)
            return
        if nr == 2:
            path = self._read_cstr(self.get_reg(7, 8))
            flags = self.get_reg(6, 8)
            if path not in self.vfs or (flags & 0xFFFFFFFF) not in (0,):
                self.set_reg(0, (-2) & 0xFFFFFFFFFFFFFFFF, 8)
                return
            fd = self.next_fd
            self.next_fd += 1
            self.fds[fd] = {"data": self.vfs[path], "pos": 0}
            self.set_reg(0, fd, 8)
            return
        if nr == 3:
            fd = self.get_reg(7, 8)
            self.fds.pop(fd, None)
            self.set_reg(0, 0, 8)
            return
        if nr == 8:
            fd = self.get_reg(7, 8)
            off = _sx(self.get_reg(6, 8), 64)
            whence = self.get_reg(2, 8)
            f = self.fds.get(fd)
            if f is None:
                self.set_reg(0, (-9) & 0xFFFFFFFFFFFFFFFF, 8)
                return
            if whence == 0:
                pos = off
            elif whence == 1:
                pos = f["pos"] + off
            elif whence == 2:
                pos = len(f["data"]) + off
            else:
                self.set_reg(0, (-22) & 0xFFFFFFFFFFFFFFFF, 8)
                return
            if pos < 0:
                self.set_reg(0, (-22) & 0xFFFFFFFFFFFFFFFF, 8)
                return
            f["pos"] = pos
            self.set_reg(0, pos, 8)
            return
        if nr == 21:
            path = self._read_cstr(self.get_reg(7, 8))
            if path in self.vfs:
                self.set_reg(0, 0, 8)
            else:
                self.set_reg(0, (-2) & 0xFFFFFFFFFFFFFFFF, 8)
            return
        if nr == 1:
            fd = self.get_reg(7, 8)
            buf = self.get_reg(6, 8)
            count = self.get_reg(2, 8)
            raw = self.read_mem(buf, count)
            if fd == 1:
                self.stdout.extend(raw)
            elif fd == 2:
                self.stderr.extend(raw)
            else:
                raise ElfRunError(f"unsupported write fd {fd}")
            self.set_reg(0, count, 8)
            return
        if nr == 231:
            status = self.get_reg(7, 8) & 0xFF
            self.exit_code = status
            return
        if nr == 60:
            self.exit_code = self.get_reg(7, 8) & 0xFF
            return
        raise ElfRunError(f"unsupported syscall {nr}")


def run_elf(data: bytes, *, max_steps: int = 2000000,
            argv: list[str] | None = None,
            files: dict[str, bytes] | None = None) -> dict:
    info = parse_elf(data)
    emu = Emulator(data, info, max_steps=max_steps, argv=argv, files=files)
    return emu.run()


def run_elf_file(path: Path, *, max_steps: int = 2000000,
                 argv: list[str] | None = None,
                 files: dict[str, bytes] | None = None) -> dict:
    return run_elf(Path(path).read_bytes(), max_steps=max_steps,
                   argv=argv, files=files)


if __name__ == "__main__":
    import sys
    if len(sys.argv) != 2:
        raise SystemExit("usage: elf_emulator.py <elf>")
    res = run_elf_file(Path(sys.argv[1]))
    sys.stdout.buffer.write(res["stdout"])
    sys.stderr.buffer.write(res["stderr"])
    raise SystemExit(res["exit"])
