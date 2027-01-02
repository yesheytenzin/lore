#!/usr/bin/env python3
"""Tests for RISC-V 64 (EM_RISCV) support in the built-in ELF linker.

Covers:
  * linking handcrafted RISC-V ET_REL objects into static ET_EXEC and static
    PIE ET_DYN images (EM_RISCV, W^X PT_LOAD, PT_DYNAMIC for PIE);
  * RISC-V RELA relocations: R_RISCV_64/32, HI20/LO12_I/LO12_S,
    PCREL_HI20/PCREL_LO12_I/PCREL_LO12_S, BRANCH, JAL, CALL/CALL_PLT,
    GOT_HI20, ADD32/SUB32, RELAX/ALIGN no-ops;
  * deterministic byte-identical rebuilds, relocatable round-trips, and
    execution on the independent RV64I ELF emulator in
    tests/backend/test_riscv64_direct.py;
  * shared ET_DYN output (GOT RELATIVE and PLT JUMP_SLOT dynamic relocs,
    --lazy rejection) and machine-mismatch / unsupported-reloc failures;
  * `lang link --target=riscv64`/`riscv64-linux-gnu` and `lang build
    --target=riscv64...`/`--backend=riscv64` object linking, plus LLVM
    pipeline RISC-V object/assembly target selection and fail-closed
    executable rejection.
"""
from __future__ import annotations

import importlib.util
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
HARNESS = ROOT / "tests" / "build" / "link_pipeline_harness.c"
LANG = ROOT / "build" / "lang"

CFLAGS = [
    "-std=c11", f"-I{SRC}", "-D_POSIX_C_SOURCE=200809L",
    "-D_DEFAULT_SOURCE=1", "-Wall", "-Wextra", "-Wpedantic", "-Wshadow",
    "-Wconversion", "-Wcast-qual", "-Wstrict-prototypes",
    "-Wmissing-prototypes", "-Wvla", "-Wformat=2", "-fno-common",
    "-Werror=implicit-function-declaration", "-Werror",
]

EM_RISCV = 243
EM_X86_64 = 62
ET_REL = 1
ET_EXEC = 2
ET_DYN = 3
PT_LOAD = 1
PT_DYNAMIC = 2
PF_X = 1
PF_W = 2
PF_R = 4
SHT_PROGBITS = 1
SHT_SYMTAB = 2
SHT_STRTAB = 3
SHT_RELA = 4
SHT_HASH = 5
SHT_DYNAMIC = 6
SHT_NOBITS = 8
SHT_DYNSYM = 11
SHF_WRITE = 1
SHF_ALLOC = 2
SHF_EXECINSTR = 4
DT_NULL = 0
DT_NEEDED = 1
DT_HASH = 4
DT_STRTAB = 5
DT_SYMTAB = 6
DT_RELA = 7
DT_RELASZ = 8
DT_RELAENT = 9
DT_STRSZ = 10
DT_SYMENT = 11
DT_PLTREL = 20
DT_JMPREL = 23
DT_RELACOUNT = 0x6ffffff9

R_RISCV_NONE = 0
R_RISCV_32 = 1
R_RISCV_64 = 2
R_RISCV_RELATIVE = 3
R_RISCV_JUMP_SLOT = 5
R_RISCV_BRANCH = 16
R_RISCV_JAL = 17
R_RISCV_CALL = 18
R_RISCV_CALL_PLT = 19
R_RISCV_GOT_HI20 = 20
R_RISCV_TLS_GOT_HI20 = 21
R_RISCV_TLS_GD_HI20 = 22
R_RISCV_PCREL_HI20 = 23
R_RISCV_PCREL_LO12_I = 24
R_RISCV_PCREL_LO12_S = 25
R_RISCV_HI20 = 26
R_RISCV_LO12_I = 27
R_RISCV_LO12_S = 28
R_RISCV_TPREL_HI20 = 29
R_RISCV_TPREL_LO12_I = 30
R_RISCV_TPREL_LO12_S = 31
R_RISCV_TPREL_ADD = 32
R_RISCV_ADD32 = 35
R_RISCV_SUB32 = 39
R_RISCV_ALIGN = 43
R_RISCV_RVC_JUMP = 45
R_RISCV_RELAX = 51
R_RISCV_TLSDESC_HI20 = 62
R_RISCV_TLSDESC_LOAD_LO12 = 63
R_RISCV_TLSDESC_ADD_LO12 = 64
R_RISCV_TLSDESC_CALL = 65
R_RISCV_TLS_DTPMOD64 = 7
R_RISCV_TLS_DTPREL64 = 9
R_RISCV_TLS_TPREL64 = 11
R_RISCV_TLSDESC = 12
SHF_TLS = 0x400


def fail(msg):
    raise AssertionError(msg)


def run(cmd, timeout=30, input_text=None):
    return subprocess.run([str(c) for c in cmd], capture_output=True,
                          text=True, timeout=timeout, input=input_text)


def load_emulator():
    spec = importlib.util.spec_from_file_location(
        "lang_test_riscv64_direct",
        ROOT / "tests" / "backend" / "test_riscv64_direct.py")
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


RV = load_emulator()


def compile_harness(tmp: Path) -> Path:
    cc = os.environ.get("CC", "cc")
    out = tmp / "link_pipeline_harness"
    cmd = [cc, *CFLAGS, str(SRC / "build" / "link_pipeline.c"),
           str(SRC / "backend" / "elf_exec.c"),
           str(SRC / "backend" / "size_pass.c"), str(HARNESS),
           "-o", str(out)]
    res = run(cmd, timeout=120)
    if res.returncode != 0:
        print(res.stdout)
        print(res.stderr)
        fail("harness compilation failed (warnings are errors)")
    if res.stderr.strip():
        fail(f"compiler emitted warnings:\n{res.stderr}")
    print("strict-warning RISC-V linker harness build: OK")
    return out


class RiscvObj:
    def __init__(self, machine=EM_RISCV):
        self.machine = machine
        self.text = b""
        self.rodata = b""
        self.data = b""
        self.bss = 0
        self.tdata = b""
        self.tbss = 0
        self.has_tls = False
        self.symbols = []
        self.relocs = []

    def sym(self, name, sec, value=0, size=0, bind="global", typ="notype"):
        self.symbols.append(dict(name=name, sec=sec, value=value, size=size,
                                 bind=bind, type=typ))

    def reloc(self, target, offset, symbol, rtype, addend=0):
        self.relocs.append((target, offset, symbol, rtype, addend))

    def build(self) -> bytes:
        sec_defs = [
            (".text", SHT_PROGBITS, SHF_ALLOC | SHF_EXECINSTR, self.text, 4),
            (".rodata", SHT_PROGBITS, SHF_ALLOC, self.rodata, 8),
            (".data", SHT_PROGBITS, SHF_ALLOC | SHF_WRITE, self.data, 8),
            (".bss", SHT_NOBITS, SHF_ALLOC | SHF_WRITE, b"", 16),
        ]
        if self.has_tls or self.tdata or self.tbss:
            sec_defs.append(
                (".tdata", SHT_PROGBITS,
                 SHF_ALLOC | SHF_WRITE | SHF_TLS, self.tdata, 8))
            sec_defs.append(
                (".tbss", SHT_NOBITS,
                 SHF_ALLOC | SHF_WRITE | SHF_TLS, b"", 8))
        sec_index = {name: i + 1 for i, (name, *_) in enumerate(sec_defs)}
        blob = bytearray(b"\0" * 64)
        sec_off = {}
        for name, _typ, _flags, body, align in sec_defs:
            pad = (-len(blob)) % align
            blob.extend(b"\0" * pad)
            sec_off[name] = len(blob)
            if _typ != SHT_NOBITS:
                blob.extend(body)
        strtab = bytearray(b"\0")

        def addstr(s):
            off = len(strtab)
            strtab.extend(s.encode() + b"\0")
            return off

        order = sorted(self.symbols,
                       key=lambda s: 0 if s["bind"] == "local" else 1)
        sym_index = {}
        bindv = {"local": 0, "global": 1, "weak": 2}
        typev = {"notype": 0, "object": 1, "func": 2, "section": 3,
                 "tls": 6}
        symtab = bytearray(b"\0" * 24)
        for idx, s in enumerate(order, 1):
            name_off = addstr(s["name"]) if s["name"] else 0
            info = (bindv[s["bind"]] << 4) | typev[s["type"]]
            if s["sec"] == "undef":
                shndx, value = 0, 0
            elif s["sec"] == "abs":
                shndx, value = 0xFFF1, s["value"]
            else:
                shndx = sec_index["." + s["sec"]]
                value = s["value"]
            symtab.extend(struct.pack("<IBBHQQ", name_off, info, 0, shndx,
                                      value, s["size"]))
            sym_index[s["name"]] = idx
        first_global = 1 + sum(1 for s in self.symbols
                               if s["bind"] == "local")
        symtab_off = len(blob)
        blob.extend(symtab)
        strtab_off = len(blob)
        blob.extend(strtab)

        shstr = bytearray(b"\0")

        def addsh(s):
            off = len(shstr)
            shstr.extend(s.encode() + b"\0")
            return off

        names = {name: addsh(name) for name, *_ in sec_defs}
        names[".symtab"] = addsh(".symtab")
        names[".strtab"] = addsh(".strtab")
        names[".shstrtab"] = addsh(".shstrtab")
        grouped = {}
        for target, off, sym, rtype, addend in self.relocs:
            grouped.setdefault(target, []).append((off, sym, rtype, addend))
        rela_defs = []
        for target in ("text", "rodata", "data", "bss"):
            entries = grouped.get(target)
            if not entries:
                continue
            rname = f".rela.{target}"
            names[rname] = addsh(rname)
            payload = bytearray()
            for off, sym, rtype, addend in entries:
                if sym not in sym_index:
                    fail(f"unknown relocation symbol {sym}")
                info = (sym_index[sym] << 32) | rtype
                payload.extend(struct.pack("<QQq", off, info, addend))
            rela_defs.append((rname, target, bytes(payload)))
        shstr_off = len(blob)
        blob.extend(shstr)
        rela_off = []
        for rname, target, payload in rela_defs:
            blob.extend(b"\0" * ((-len(blob)) % 8))
            rela_off.append((rname, target, len(blob), len(payload)))
            blob.extend(payload)
        blob.extend(b"\0" * ((-len(blob)) % 8))
        shoff = len(blob)
        shdrs = [struct.pack("<IIQQQQIIQQ", 0, 0, 0, 0, 0, 0, 0, 0, 0, 0)]
        for name, typ, flags, body, align in sec_defs:
            if name == ".bss":
                size = self.bss
            elif name == ".tbss":
                size = self.tbss
            else:
                size = len(body)
            shdrs.append(struct.pack(
                "<IIQQQQIIQQ", names[name], typ, flags, 0, sec_off[name],
                size, 0, 0, align, 0))
        nsec = len(sec_defs)
        symtab_idx = nsec + 1
        strtab_idx = nsec + 2
        shstr_idx = nsec + 3
        shdrs.append(struct.pack(
            "<IIQQQQIIQQ", names[".symtab"], SHT_SYMTAB, 0, 0, symtab_off,
            len(symtab), strtab_idx, first_global, 8, 24))
        shdrs.append(struct.pack(
            "<IIQQQQIIQQ", names[".strtab"], SHT_STRTAB, 0, 0, strtab_off,
            len(strtab), 0, 0, 1, 0))
        shdrs.append(struct.pack(
            "<IIQQQQIIQQ", names[".shstrtab"], SHT_STRTAB, 0, 0, shstr_off,
            len(shstr), 0, 0, 1, 0))
        for rname, target, off, size in rela_off:
            shdrs.append(struct.pack(
                "<IIQQQQIIQQ", names[rname], SHT_RELA, 0x40, 0, off, size,
                symtab_idx, sec_index["." + target], 8, 24))
        blob.extend(b"".join(shdrs))
        ident = b"\x7fELF\x02\x01\x01" + b"\0" * 9
        hdr = ident + struct.pack(
            "<HHIQQQIHHHHHH", ET_REL, self.machine, 1, 0, 0, shoff, 0, 64,
            0, 0, 64, len(shdrs), shstr_idx)
        blob[:64] = hdr
        return bytes(blob)


def parse_elf(data: bytes):
    if len(data) < 64 or data[:4] != b"\x7fELF":
        fail("not an ELF file")
    (e_type, e_machine, _ver, e_entry, e_phoff, e_shoff, _flags, _ehsize,
     phentsize, phnum, shentsize, shnum, shstrndx) = struct.unpack_from(
        "<HHIQQQIHHHHHH", data, 16)
    phdrs = []
    for i in range(phnum):
        vals = struct.unpack_from("<IIQQQQQQ", data,
                                  e_phoff + i * phentsize)
        phdrs.append(dict(type=vals[0], flags=vals[1], offset=vals[2],
                          vaddr=vals[3], filesz=vals[5], memsz=vals[6],
                          align=vals[7]))
    raw_sh = []
    for i in range(shnum):
        vals = struct.unpack_from("<IIQQQQIIQQ", data,
                                  e_shoff + i * shentsize)
        raw_sh.append(dict(name_off=vals[0], type=vals[1], flags=vals[2],
                           addr=vals[3], offset=vals[4], size=vals[5],
                           link=vals[6], info=vals[7], align=vals[8],
                           entsize=vals[9]))
    shstr = raw_sh[shstrndx] if shstrndx < len(raw_sh) else None
    shstr_data = (data[shstr["offset"]:shstr["offset"] + shstr["size"]]
                  if shstr else b"")
    sections = []
    for sh in raw_sh:
        end = shstr_data.find(b"\0", sh["name_off"])
        nm = shstr_data[sh["name_off"]:end].decode("latin1") if end >= 0 \
            else ""
        sh = dict(sh)
        sh["name"] = nm
        sections.append(sh)
    return dict(type=e_type, machine=e_machine, entry=e_entry, phdrs=phdrs,
                sections=sections, data=data)


def parse_riscv_dynamic(data: bytes):
    info = parse_elf(data)
    secs = info["sections"]
    by_name = {sh["name"]: sh for sh in secs}

    def vaddr_to_off(va):
        for ph in info["phdrs"]:
            if ph["type"] == PT_LOAD and \
                    ph["vaddr"] <= va < ph["vaddr"] + ph["filesz"]:
                return ph["offset"] + (va - ph["vaddr"])
        fail(f"vaddr {va:#x} is not backed by a PT_LOAD segment")

    tags = {}
    dynsh = by_name.get(".dynamic")
    dyn_off = None
    dyn_size = 0
    if dynsh is not None:
        dyn_off, dyn_size = dynsh["offset"], dynsh["size"]
    else:
        for ph in info["phdrs"]:
            if ph["type"] == PT_DYNAMIC:
                dyn_off = vaddr_to_off(ph["vaddr"])
                dyn_size = ph["filesz"]
                break
    if dyn_off is not None:
        for i in range(dyn_size // 16):
            tag, val = struct.unpack_from("<QQ", data, dyn_off + i * 16)
            if tag not in tags:
                tags[tag] = val
            if tag == DT_NULL:
                break
    relas = {}
    for nm, vtag, stag in ((".rela.dyn", DT_RELA, DT_RELASZ),
                           (".rela.plt", DT_JMPREL, None)):
        entries = []
        sh = by_name.get(nm)
        if sh is not None:
            off = sh["offset"]
            count = sh["size"] // 24
        elif vtag in tags:
            size = (tags[stag] if stag is not None else
                    tags.get(0x2, 0))
            off = vaddr_to_off(tags[vtag])
            count = size // 24
        else:
            count = 0
            off = 0
        for i in range(count):
            roff, rinfo, addend = struct.unpack_from(
                "<QQq", data, off + i * 24)
            entries.append(dict(offset=roff, type=rinfo & 0xffffffff,
                                sym=rinfo >> 32, addend=addend))
        relas[nm] = entries
    return dict(info=info, by_name=by_name, relas=relas, tags=tags)


def check_wx(info):
    for ph in info["phdrs"]:
        if ph["type"] != PT_LOAD:
            continue
        flags = ph["flags"] & (PF_R | PF_W | PF_X)
        if flags == (PF_R | PF_W | PF_X):
            fail("W+X PT_LOAD segment present")
        if ph["align"] != 0x1000:
            fail(f"PT_LOAD align {ph['align']:#x} != 0x1000")
        if ph["offset"] % 0x1000 != ph["vaddr"] % 0x1000:
            fail("PT_LOAD offset/vaddr congruence broken")


def check_exec(exe: Path, expected_rc: int, expected_stdout: bytes = b""):
    data = exe.read_bytes()
    info = parse_elf(data)
    if info["machine"] != EM_RISCV or info["type"] != ET_EXEC:
        fail(f"bad RISC-V executable header: {info['type']}/{info['machine']}")
    check_wx(info)
    rc, out, err, _steps = RV.emulator_run(data)
    if rc != expected_rc or out != expected_stdout or err != b"":
        fail(f"{exe.name}: emulator rc={rc} out={out!r} err={err!r}, "
             f"expected rc={expected_rc} out={expected_stdout!r}")


def link_cli(out: Path, objs, extra=(), expect=0):
    res = run([LANG, "link", *extra, "-o", str(out), *map(str, objs)])
    if expect is not None and res.returncode != expect:
        fail(f"lang link {' '.join(extra)} failed ({res.returncode}): "
             f"{res.stdout}{res.stderr}")
    return res


def write_obj(tmp: Path, name: str, obj: RiscvObj) -> Path:
    p = tmp / name
    p.write_bytes(obj.build())
    return p


def rv_u(opcode, rd, imm20):
    return opcode | (rd << 7) | ((imm20 & 0xfffff) << 12)


def rv_auipc(rd, imm20=0):
    return rv_u(0x17, rd, imm20)


def rv_lui(rd, imm20):
    return rv_u(0x37, rd, imm20)


def rv_i(opcode, funct3, rd, rs1, imm):
    return (opcode | (rd << 7) | (funct3 << 12) | (rs1 << 15) |
            ((imm & 0xfff) << 20))


def rv_addi(rd, rs1, imm):
    return rv_i(0x13, 0, rd, rs1, imm)


def rv_lw(rd, rs1, imm):
    return rv_i(0x03, 2, rd, rs1, imm)


def rv_ld(rd, rs1, imm):
    return rv_i(0x03, 3, rd, rs1, imm)


def rv_jalr(rd, rs1, imm):
    return rv_i(0x67, 0, rd, rs1, imm)


def rv_r(funct3, funct7, rd, rs1, rs2):
    return (0x33 | (rd << 7) | (funct3 << 12) | (rs1 << 15) |
            (rs2 << 20) | (funct7 << 25))


def rv_add(rd, rs1, rs2):
    return rv_r(0, 0, rd, rs1, rs2)


def rv_or(rd, rs1, rs2):
    return rv_r(6, 0, rd, rs1, rs2)


def rv_xor(rd, rs1, rs2):
    return rv_r(4, 0, rd, rs1, rs2)


def rv_sltu(rd, rs1, rs2):
    return rv_r(3, 0, rd, rs1, rs2)


def rv_s(opcode, funct3, rs2, rs1, imm):
    return (opcode | ((imm & 0x1f) << 7) | (funct3 << 12) |
            (rs1 << 15) | (rs2 << 20) | (((imm >> 5) & 0x7f) << 25))


def rv_sw(rs2, rs1, imm):
    return rv_s(0x23, 2, rs2, rs1, imm)


def rv_ecall():
    return 0x00000073


def rv_li32(rd, value):
    value &= 0xffffffff
    hi = ((value + 0x800) >> 12) & 0xfffff
    lo = value & 0xfff
    return [rv_lui(rd, hi), rv_addi(rd, rd, lo)]


def insn_bytes(*insns):
    return struct.pack("<%dI" % len(insns), *insns)


def ret42_obj() -> RiscvObj:
    o = RiscvObj()
    o.text = struct.pack("<II", 0x02a00513, 0x00008067)  # li a0,42; ret
    o.sym("main", "text", 0, 8, "global", "func")
    return o


def main() -> int:
    with tempfile.TemporaryDirectory(prefix="lang-riscv64-link-") as td:
        tmp = Path(td)
        harness = compile_harness(tmp)

        # 1. Static ET_EXEC, determinism, machine check, emulator execution.
        p42 = write_obj(tmp, "ret42.o", ret42_obj())
        exe42 = tmp / "ret42.exe"
        link_cli(exe42, [p42], ["--target=riscv64"])
        check_exec(exe42, 42)
        exe42b = tmp / "ret42b.exe"
        link_cli(exe42b, [p42], ["--target=riscv64-linux-gnu"])
        if exe42.read_bytes() != exe42b.read_bytes():
            fail("RISC-V static executable is not byte-deterministic")
        print("RISC-V static ET_EXEC + determinism + --target: OK")

        # 2. HI20/LO12_I absolute, LO12_S store, R_RISCV_32/64 data.
        oabs = RiscvObj()
        # lui t0,hi(var); addi t0,t0,lo(var); lw a0,0(t0); ret
        oabs.text = struct.pack("<IIII", 0x000002b7, 0x00028293,
                                0x0002a503, 0x00008067)
        oabs.data = struct.pack("<I", 42)
        oabs.sym("main", "text", 0, 16, "global", "func")
        oabs.sym("var", "data", 0, 4, "global", "object")
        oabs.reloc("text", 0, "var", R_RISCV_HI20, 0)
        oabs.reloc("text", 4, "var", R_RISCV_LO12_I, 0)
        pabs = write_obj(tmp, "abs.o", oabs)
        exe = tmp / "abs.exe"
        link_cli(exe, [pabs], ["--target=riscv64"])
        check_exec(exe, 42)

        # LO12_S: auipc t0,hi(var); addi t1,zero,11; sw t1,lo(t0); lw a0,0(t0); ret
        ost = RiscvObj()
        ost.text = struct.pack("<IIIII", 0x00000297, 0x00b00313,
                               0x0062a023, 0x0002a503, 0x00008067)
        ost.data = struct.pack("<I", 0)
        ost.sym("main", "text", 0, 20, "global", "func")
        ost.sym("var", "data", 0, 4, "global", "object")
        ost.sym("hi0", "text", 0, 0, "local", "notype")
        ost.reloc("text", 0, "var", R_RISCV_PCREL_HI20, 0)
        ost.reloc("text", 8, "hi0", R_RISCV_PCREL_LO12_S, 0)
        ost.reloc("text", 12, "hi0", R_RISCV_PCREL_LO12_I, 0)
        pst = write_obj(tmp, "store.o", ost)
        exe = tmp / "store.exe"
        link_cli(exe, [pst], ["--target=riscv64"])
        check_exec(exe, 11)

        # R_RISCV_32 absolute and R_RISCV_64 pointer dereference.
        o64 = RiscvObj()
        # auipc t0,hi(slot); ld t0,lo(t0); lw a0,0(t0); ret
        o64.text = struct.pack("<IIII", 0x00000297, 0x0002b283,
                               0x0002a503, 0x00008067)
        o64.data = struct.pack("<QI", 0, 77)
        o64.sym("main", "text", 0, 16, "global", "func")
        o64.sym("slot", "data", 0, 8, "local", "object")
        o64.sym("target", "data", 8, 4, "local", "object")
        o64.sym("hi0", "text", 0, 0, "local", "notype")
        o64.reloc("text", 0, "slot", R_RISCV_PCREL_HI20, 0)
        o64.reloc("text", 4, "hi0", R_RISCV_PCREL_LO12_I, 0)
        o64.reloc("data", 0, "target", R_RISCV_64, 0)
        p64 = write_obj(tmp, "ptr.o", o64)
        exe = tmp / "ptr.exe"
        link_cli(exe, [p64], ["--target=riscv64"])
        check_exec(exe, 77)

        o32 = RiscvObj()
        o32.text = struct.pack("<IIII", 0x00000297, 0x0002a283,
                               0x0002a503, 0x00008067)
        o32.data = struct.pack("<II", 0, 55)
        o32.sym("main", "text", 0, 16, "global", "func")
        o32.sym("slot", "data", 0, 4, "local", "object")
        o32.sym("target", "data", 4, 4, "local", "object")
        o32.sym("hi0", "text", 0, 0, "local", "notype")
        o32.reloc("text", 0, "slot", R_RISCV_PCREL_HI20, 0)
        o32.reloc("text", 4, "hi0", R_RISCV_PCREL_LO12_I, 0)
        o32.reloc("data", 0, "target", R_RISCV_32, 0)
        p32 = write_obj(tmp, "ptr32.o", o32)
        exe = tmp / "ptr32.exe"
        link_cli(exe, [p32], ["--target=riscv64"])
        check_exec(exe, 55)
        print("RISC-V HI20/LO12/PCREL/32/64 relocations: OK")

        # 3. BRANCH, JAL, CALL/CALL_PLT, ADD32/SUB32, RELAX/ALIGN no-ops.
        obr = RiscvObj()
        # li a0,5; beq a0,a0,skip(addi 99); addi a0,a0,10; ret
        obr.text = struct.pack("<IIII", 0x00500513, 0x00a50063,
                               0x06300513, 0x00a50513)
        obr.text += struct.pack("<I", 0x00008067)
        obr.sym("main", "text", 0, 20, "global", "func")
        obr.sym("target", "text", 12, 0, "local", "notype")
        obr.reloc("text", 4, "target", R_RISCV_BRANCH, 0)
        pbr = write_obj(tmp, "branch.o", obr)
        exe = tmp / "branch.exe"
        link_cli(exe, [pbr], ["--target=riscv64"])
        check_exec(exe, 15)

        ojal = RiscvObj()
        # li a0,3; jal x0,target; li a0,88; addi a0,a0,4; ret
        ojal.text = struct.pack("<IIIII", 0x00300513, 0x0000006f,
                                0x05800513, 0x00450513, 0x00008067)
        ojal.sym("main", "text", 0, 20, "global", "func")
        ojal.sym("target", "text", 12, 0, "local", "notype")
        ojal.reloc("text", 4, "target", R_RISCV_JAL, 0)
        pjal = write_obj(tmp, "jal.o", ojal)
        exe = tmp / "jal.exe"
        link_cli(exe, [pjal], ["--target=riscv64"])
        check_exec(exe, 7)

        for ctype in (R_RISCV_CALL, R_RISCV_CALL_PLT):
            ocall = RiscvObj()
            # tail-call helper (keeps startup ra): auipc t0; jalr x0,t0;
            # helper: li a0,42; ret
            ocall.text = struct.pack(
                "<IIII",
                0x00000297, 0x00028067, 0x02a00513, 0x00008067)
            ocall.sym("main", "text", 0, 8, "global", "func")
            ocall.sym("helper", "text", 8, 8, "global", "func")
            ocall.reloc("text", 0, "helper", ctype, 0)
            pcall = write_obj(tmp, f"call{ctype}.o", ocall)
            for extra in (["--target=riscv64"], ["--target=riscv64",
                                                  "--force-plt"]):
                name = "callplt" if "--force-plt" in extra else "call"
                exe = tmp / f"{name}{ctype}.exe"
                link_cli(exe, [pcall], extra)
                check_exec(exe, 42)

        oadd = RiscvObj()
        # nop; ret with ADD32/SUB32 on data words against absolute symbols.
        oadd.text = struct.pack("<II", 0x00000013, 0x00008067)
        oadd.data = struct.pack("<II", 5, 7)
        oadd.sym("main", "text", 0, 8, "global", "func")
        oadd.sym("plus", "abs", 100, 0, "local", "object")
        oadd.sym("minus", "abs", 100, 0, "local", "object")
        oadd.reloc("data", 0, "plus", R_RISCV_ADD32, 0)
        oadd.reloc("data", 4, "minus", R_RISCV_SUB32, 0)
        oadd.reloc("text", 0, "plus", R_RISCV_RELAX, 0)
        oadd.reloc("text", 0, "plus", R_RISCV_ALIGN, 0)
        poadd = write_obj(tmp, "addsub.o", oadd)
        exe = tmp / "addsub.exe"
        link_cli(exe, [poadd], ["--target=riscv64"])
        check_exec(exe, 0)
        d = exe.read_bytes()
        info = parse_elf(d)
        rw = next(p for p in info["phdrs"]
                  if p["type"] == PT_LOAD and (p["flags"] & PF_W))
        w0, w1 = struct.unpack_from("<II", d, rw["offset"])
        if w0 != 105 or w1 != (7 - 100) & 0xFFFFFFFF:
            fail(f"ADD32/SUB32 result wrong: {w0}, {w1}")
        print("RISC-V BRANCH/JAL/CALL/PLT/ADD-SUB/RELAX: OK")

        # 4. Static PIE: R_RISCV_64 -> R_RISCV_RELATIVE, emulator run.
        pie = tmp / "ptr.pie"
        link_cli(pie, [p64], ["--target=riscv64", "--pie"])
        pdata = pie.read_bytes()
        pinfo = parse_elf(pdata)
        if pinfo["type"] != ET_DYN or pinfo["machine"] != EM_RISCV:
            fail("RISC-V PIE is not ET_DYN EM_RISCV")
        check_wx(pinfo)
        if not any(p["type"] == PT_DYNAMIC for p in pinfo["phdrs"]):
            fail("RISC-V static PIE lacks PT_DYNAMIC")
        pdy = parse_riscv_dynamic(pdata)
        rels = pdy["relas"][".rela.dyn"]
        if not any(r["type"] == R_RISCV_RELATIVE for r in rels):
            fail(f"RISC-V PIE missing R_RISCV_RELATIVE: {rels}")
        rc, out, err, _ = RV.emulator_run(pdata, allow_dynamic=True)
        if rc != 77 or out != b"" or err != b"":
            fail(f"RISC-V PIE execution mismatch: rc={rc} out={out!r}")
        # Absolute section relocation is rejected in PIE.
        res = link_cli(tmp / "badpie", [pabs], ["--target=riscv64", "--pie"],
                       expect=None)
        if res.returncode == 0 or "PIE-compatible" not in res.stderr:
            fail(f"PIE absolute relocation not rejected: {res.stderr}")
        print("RISC-V static PIE + PIE rejection: OK")

        # 5. Shared ET_DYN: GOT RELATIVE, PLT JUMP_SLOT, lazy rejection.
        oshare = RiscvObj()
        # get: auipc t0,GOT_HI20(val); ld t0,PCREL_LO12_I(hi0)(t0); lw a0,0(t0); ret
        oshare.text = struct.pack("<IIII", 0x00000297, 0x0002b283,
                                  0x0002a503, 0x00008067)
        oshare.data = struct.pack("<I4xQ", 42, 0)
        oshare.sym("get", "text", 0, 16, "global", "func")
        oshare.sym("val", "data", 0, 4, "global", "object")
        oshare.sym("extdata", "undef", 0, 0, "global", "object")
        oshare.sym("hi0", "text", 0, 0, "local", "notype")
        oshare.reloc("text", 0, "val", R_RISCV_GOT_HI20, 0)
        oshare.reloc("text", 4, "hi0", R_RISCV_PCREL_LO12_I, 0)
        oshare.reloc("data", 8, "extdata", R_RISCV_64, 0)
        pshare = write_obj(tmp, "share.o", oshare)
        so = tmp / "libshare.so"
        link_cli(so, [pshare], ["--target=riscv64-linux-gnu", "--shared"])
        sdata = so.read_bytes()
        sinfo = parse_riscv_dynamic(sdata)
        if sinfo["info"]["type"] != ET_DYN or \
                sinfo["info"]["machine"] != EM_RISCV:
            fail("RISC-V shared output header wrong")
        check_wx(sinfo["info"])
        for sec in (".text", ".plt", ".rodata", ".dynsym", ".dynstr",
                    ".hash", ".rela.dyn", ".rela.plt", ".data", ".got",
                    ".got.plt", ".dynamic", ".bss"):
            if sec not in sinfo["by_name"]:
                fail(f"RISC-V shared output missing {sec}")
        dr = sinfo["relas"][".rela.dyn"]
        if not any(r["type"] == R_RISCV_RELATIVE for r in dr):
            fail(f"RISC-V shared .rela.dyn missing RELATIVE: {dr}")
        if not any(r["type"] == R_RISCV_64 for r in dr):
            fail(f"RISC-V shared .rela.dyn missing R_RISCV_64 GOT entry: {dr}")
        so2 = tmp / "libshare2.so"
        link_cli(so2, [pshare], ["--target=riscv64-linux-gnu", "--shared"])
        if so2.read_bytes() != sdata:
            fail("RISC-V shared output is not deterministic")

        ocallso = RiscvObj()
        ocallso.text = struct.pack("<III", 0x00000097, 0x000080e7,
                                   0x00008067)
        ocallso.sym("main", "text", 0, 12, "global", "func")
        ocallso.sym("extfunc", "undef", 0, 0, "global", "func")
        ocallso.reloc("text", 0, "extfunc", R_RISCV_CALL_PLT, 0)
        pcallso = write_obj(tmp, "callso.o", ocallso)
        so3 = tmp / "libcall.so"
        link_cli(so3, [pcallso], ["--target=riscv64-linux-gnu", "--shared"])
        cdata = parse_riscv_dynamic(so3.read_bytes())
        pr = cdata["relas"][".rela.plt"]
        if not any(r["type"] == R_RISCV_JUMP_SLOT for r in pr):
            fail(f"RISC-V shared .rela.plt missing JUMP_SLOT: {pr}")
        res = link_cli(tmp / "lazy.so", [pcallso],
                       ["--target=riscv64", "--shared", "--lazy"],
                       expect=None)
        if res.returncode == 0 or "lazy" not in res.stderr:
            fail(f"RISC-V --lazy not rejected: {res.stderr}")
        print("RISC-V shared ET_DYN + lazy rejection: OK")

        # 6. Relocatable merge round-trip and deterministic output.
        rel1 = tmp / "merged.o"
        link_cli(rel1, [p64], ["--target=riscv64-linux-gnu", "--relocatable"])
        rdata = rel1.read_bytes()
        rinfo = parse_elf(rdata)
        if rinfo["type"] != ET_REL or rinfo["machine"] != EM_RISCV:
            fail("RISC-V relocatable output header wrong")
        if not any(s["name"].startswith(".rela.") for s in rinfo["sections"]):
            fail("RISC-V relocatable output lost relocation sections")
        rel2 = tmp / "merged2.o"
        link_cli(rel2, [p64], ["--target=riscv64-linux-gnu", "--relocatable"])
        if rel2.read_bytes() != rdata:
            fail("RISC-V relocatable output is not deterministic")
        rex = tmp / "relink.exe"
        link_cli(rex, [rel1], ["--target=riscv64"])
        check_exec(rex, 77)
        print("RISC-V relocatable round-trip: OK")

        # RISC-V archive input extraction.
        if shutil.which("ar"):
            amain = RiscvObj()
            amain.text = struct.pack("<IIII", 0x00000297, 0x00028067,
                                     0x02a00513, 0x00008067)
            amain.sym("main", "text", 0, 8, "global", "func")
            amain.sym("helper", "undef", 0, 0, "global", "func")
            amain.reloc("text", 0, "helper", R_RISCV_CALL_PLT, 0)
            ahelper = RiscvObj()
            ahelper.text = struct.pack("<II", 0x02a00513, 0x00008067)
            ahelper.sym("helper", "text", 0, 8, "global", "func")
            pam = write_obj(tmp, "amain.o", amain)
            pah = write_obj(tmp, "ahelper.o", ahelper)
            ar = tmp / "libhelper.a"
            res = run(["ar", "rcs", ar, pah])
            if res.returncode != 0:
                fail(f"ar failed: {res.stderr}")
            aexe = tmp / "archive.exe"
            link_cli(aexe, [pam, ar], ["--target=riscv64"])
            check_exec(aexe, 42)
            print("RISC-V archive member extraction: OK")

        # 7. Machine mismatch and fail-loud unsupported/overflow relocs.
        xobj = tmp / "x86.o"
        xobj.write_bytes(RiscvObj(machine=EM_X86_64).build())
        res = link_cli(tmp / "mismatch", [xobj],
                       ["--target=riscv64-linux-gnu"], expect=None)
        if res.returncode == 0 or "--target requires RISC-V 64" not in \
                res.stderr:
            fail(f"RISC-V target mismatch diagnostic wrong: {res.stderr}")
        res = link_cli(tmp / "mismatch2", [p42],
                       ["--target=x86_64-linux-gnu"], expect=None)
        if res.returncode == 0 or "requires x86-64" not in res.stderr:
            fail(f"RISC-V input accepted under x86 target: {res.stderr}")
        res = link_cli(tmp / "mismatch3", [p42, xobj], expect=None)
        if res.returncode == 0 or "cannot mix" not in res.stderr:
            fail(f"mixed RISC-V/x86 link not rejected: {res.stderr}")

        obad = RiscvObj()
        obad.text = struct.pack("<I", 0x00008067)
        obad.sym("main", "text", 0, 4, "global", "func")
        obad.reloc("text", 0, "main", R_RISCV_RVC_JUMP, 0)
        pbad = write_obj(tmp, "badrel.o", obad)
        res = link_cli(tmp / "badrel.exe", [pbad], ["--target=riscv64"],
                       expect=None)
        if res.returncode == 0 or "R_RISCV_RVC_JUMP" not in res.stderr or \
                "unsupported relocation" not in res.stderr:
            fail(f"unsupported RISC-V relocation not loud: {res.stderr}")

        olonely = RiscvObj()
        olonely.text = struct.pack("<I", 0x00028293)
        olonely.sym("main", "text", 0, 4, "global", "func")
        olonely.sym("hi0", "text", 0, 0, "local", "notype")
        olonely.reloc("text", 0, "hi0", R_RISCV_PCREL_LO12_I, 0)
        plonely = write_obj(tmp, "lonely.o", olonely)
        res = link_cli(tmp / "lonely.exe", [plonely], ["--target=riscv64"],
                       expect=None)
        if res.returncode == 0 or "matching HI20" not in res.stderr:
            fail(f"unpaired PCREL_LO12 not rejected: {res.stderr}")

        oover = RiscvObj()
        oover.text = struct.pack("<I", 0x00008067)
        oover.sym("main", "text", 0, 4, "global", "func")
        oover.reloc("text", 0, "main", R_RISCV_32, 0x100000000)
        poover = write_obj(tmp, "overflow.o", oover)
        res = link_cli(tmp / "overflow.exe", [poover], ["--target=riscv64"],
                       expect=None)
        if res.returncode == 0 or "overflow" not in res.stderr:
            fail(f"R_RISCV_32 overflow not reported: {res.stderr}")

        obranch = RiscvObj()
        obranch.text = struct.pack("<II", 0x00a50063, 0x00000013)
        obranch.sym("main", "text", 0, 4, "global", "func")
        obranch.sym("far", "text", 0, 0, "local", "notype")
        obranch.reloc("text", 0, "far", R_RISCV_BRANCH, 8190)
        pbranch = write_obj(tmp, "farbr.o", obranch)
        res = link_cli(tmp / "farbr.exe", [pbranch], ["--target=riscv64"],
                       expect=None)
        if res.returncode == 0 or "branch" not in res.stderr:
            fail(f"R_RISCV_BRANCH overflow not reported: {res.stderr}")
        print("RISC-V machine mismatch + fail-loud reloc failures: OK")

        # 8. Direct riscv64 backend objects link through CLI and harness.
        src = tmp / "hello.lore"
        src.write_text(
            'global g: i32 = 30;\n'
            'fn add(a: i32, b: i32) -> i32 { return a + b; }\n'
            'fn main() -> i32 {\n'
            '  print_i32(add(g, 12)); print_nl();\n'
            '  return 0;\n'
            '}\n', encoding="utf-8")
        dobj = tmp / "hello_rv.o"
        res = run([LANG, "build", "--backend=riscv64", "--emit=obj", src,
                   "-o", dobj])
        if res.returncode != 0:
            fail(f"riscv64 backend object emit failed: {res.stderr}")
        dex = tmp / "hello_rv.exe"
        link_cli(dex, [dobj], ["--target=riscv64-linux-gnu"])
        check_exec(dex, 0, b"42\n")
        # --build --target selects direct backend and links extra inputs.
        dex2 = tmp / "hello_target.exe"
        res = run([LANG, "build", "--target=riscv64-linux-gnu", src, "-o",
                   dex2])
        if res.returncode != 0:
            fail(f"lang build --target=riscv64-linux-gnu failed: "
                 f"{res.stderr}")
        check_exec(dex2, 0, b"42\n")
        # Linked output carries merged DWARF/CFI and synthesized .eh_frame_hdr.
        dinfo = parse_elf(dex.read_bytes())
        dsecs = {sh["name"]: sh for sh in dinfo["sections"]}
        for need in (".debug_line", ".debug_info", ".debug_abbrev",
                     ".debug_str", ".eh_frame", ".eh_frame_hdr"):
            if need not in dsecs or dsecs[need]["size"] == 0:
                fail(f"linked RISC-V executable missing {need}")
            if dsecs[need]["flags"] != 0:
                fail(f"linked RISC-V {need} unexpectedly allocated")
        tsh = dsecs[".text"]
        tlo, thi = tsh["addr"], tsh["addr"] + tsh["size"]
        if dsecs[".eh_frame_hdr"]["addr"] == 0:
            fail("linked RISC-V .eh_frame_hdr lacks virtual address")
        # Relocatable round-trip preserves debug sections and relocations.
        drel = tmp / "hello_rv_rel.o"
        link_cli(drel, [dobj], ["--target=riscv64-linux-gnu",
                                "--relocatable"])
        rinfo = parse_elf(drel.read_bytes())
        rsecs = {sh["name"]: sh for sh in rinfo["sections"]}
        for need in (".debug_line", ".debug_info", ".debug_abbrev",
                     ".debug_str", ".eh_frame", ".rela.debug_line",
                     ".rela.debug_info", ".rela.eh_frame"):
            if need not in rsecs:
                fail(f"relocatable RISC-V output missing {need}")
        if ".eh_frame_hdr" in rsecs:
            fail("relocatable RISC-V output must omit .eh_frame_hdr")
        dr_r = rsecs[".rela.debug_line"]
        if dr_r["type"] != 4 or dr_r["size"] % 24 != 0:
            fail("relocatable .rela.debug_line metadata wrong")
        rex2 = tmp / "hello_rv_rel.exe"
        link_cli(rex2, [drel], ["--target=riscv64-linux-gnu"])
        check_exec(rex2, 0, b"42\n")
        # Unsupported RISC-V relocation in a debug section fails closed.
        bad = bytearray(dobj.read_bytes())
        bsecs = {sh["name"]: sh for sh in parse_elf(bytes(bad))["sections"]}
        rl = bsecs[".rela.debug_line"]
        rinfo_word = struct.unpack_from("<Q", bad, rl["offset"] + 8)[0]
        rinfo_word = (rinfo_word & ~0xffffffff) | R_RISCV_HI20
        struct.pack_into("<Q", bad, rl["offset"] + 8, rinfo_word)
        pbad_dbg = tmp / "bad_debug_reloc.o"
        pbad_dbg.write_bytes(bytes(bad))
        bres = link_cli(tmp / "bad_debug_reloc.exe", [pbad_dbg],
                        ["--target=riscv64"], expect=None)
        if bres.returncode == 0 or \
                "debug/unwind" not in bres.stderr or \
                "R_RISCV_HI20" not in bres.stderr:
            fail(f"unsupported RISC-V debug reloc not rejected: "
                 f"{bres.stderr}")
        if shutil.which("readelf"):
            res = run(["readelf", "--debug-dump=decodedline", dex])
            if res.returncode != 0 or "hello.lore" not in res.stdout:
                fail(f"linked RISC-V decodedline failed: {res.stderr}")
            if "/home/" in res.stdout or "/tmp/" in res.stdout:
                fail("linked RISC-V decodedline leaked host path")
            rows = re.findall(
                r"hello\.lore\s+\d+\s+0x([0-9a-f]+)", res.stdout)
            if len(rows) < 3:
                fail(f"linked RISC-V decodedline too few rows: {rows}")
            for a in rows:
                av = int(a, 16)
                if av < tlo or av > thi:
                    fail(f"linked RISC-V line address {av:#x} outside .text")
            res = run(["readelf", "--debug-dump=frames", dex])
            if res.returncode != 0 or \
                    "DW_CFA_def_cfa_register: r8 (s0)" not in res.stdout or \
                    "Return address column: 1" not in res.stdout:
                fail(f"linked RISC-V frames wrong: {res.stderr}")
            res = run(["readelf", "-r", str(drel)])
            if res.returncode != 0 or "R_RISCV_64" not in res.stdout or \
                    ".rela.debug_line" not in res.stdout:
                fail(f"relocatable debug relocs missing: {res.stderr}")
        print("RISC-V direct backend object linking + build target: OK")
        # Linked direct object exercising aggregates, f64, views and Box cells.
        ext_src = ROOT / "tests" / "backend" / "fast_arm64_ext.lore"
        ext_obj = tmp / "ext_rv.o"
        res = run([LANG, "build", "--backend=riscv64", "--emit=obj",
                   ext_src, "-o", ext_obj])
        if res.returncode != 0:
            fail(f"riscv64 extended object emit failed: {res.stderr}")
        ext_exe = tmp / "ext_rv.exe"
        link_cli(ext_exe, [ext_obj], ["--target=riscv64"])
        want_ext = (b"6\n3\ntrue\n20\n11\n21\n13\n60\ntrue\n")
        rcx, outx, errx, _ = RV.emulator_run(ext_exe.read_bytes())
        if rcx != 0 or outx != want_ext or errx != b"":
            fail(f"linked RISC-V extended execution mismatch: rc={rcx} "
                 f"out={outx!r} err={errx!r}")
        qemu_ext = shutil.which("qemu-riscv64-static") or \
            shutil.which("qemu-riscv64")
        if qemu_ext is not None:
            qres = run([qemu_ext, ext_exe])
            if qres.returncode != 0 or qres.stdout.encode() != want_ext or \
                    qres.stderr:
                fail(f"linked RISC-V extended qemu mismatch: "
                     f"rc={qres.returncode} out={qres.stdout!r} "
                     f"err={qres.stderr!r}")
        print("linked RISC-V aggregate/f64/Box/view execution (emulator/qemu): "
              "OK")

        # Extern "C" ABI: >8 args, str by value, f64 args/returns, str return.
        clang = shutil.which("clang")
        if clang is not None:
            ex_src = tmp / "extern_abi.lore"
            ex_src.write_text(
                'extern "C" fn c_sum(a: i64, b: i64, c: i64, d: i64, e: i64, '
                'f: i64, g: i64, h: i64, i: i64, j: i64) -> i64;\n'
                'extern "C" fn c_strlen(s: str) -> i64;\n'
                'extern "C" fn c_fadd(a: f64, b: f64) -> f64;\n'
                'extern "C" fn c_retstr() -> str;\n'
                'fn main() -> i32 {\n'
                '  i64 r = 0; i64 l = 0; f64 f = 0.0; str s = "";\n'
                '  unchecked "ext" {\n'
                '    r = c_sum(1,2,3,4,5,6,7,8,9,10);\n'
                '    l = c_strlen("hello");\n'
                '    f = c_fadd(2.5, 3.5);\n'
                '    s = c_retstr();\n'
                '  }\n'
                '  print_i64(r); print_nl();\n'
                '  print_i64(l); print_nl();\n'
                '  print_i64(f as i64); print_nl();\n'
                '  print_str(s); print_nl();\n'
                '  return 0;\n'
                '}\n', encoding="utf-8")
            callee_c = tmp / "extern_callee.c"
            callee_c.write_text(
                '#include <stdint.h>\n'
                'typedef struct { const uint8_t *data; uint64_t len; } '
                'LangStr;\n'
                'int64_t c_sum(int64_t a,int64_t b,int64_t c,int64_t d,'
                'int64_t e,int64_t f,int64_t g,int64_t h,int64_t i,'
                'int64_t j){return a+b+c+d+e+f+g+h+i+j;}\n'
                'int64_t c_strlen(LangStr s){return (int64_t)s.len;}\n'
                'double c_fadd(double a,double b){return a+b;}\n'
                'LangStr c_retstr(void){static const uint8_t d[]="back"; '
                'LangStr s={d,4}; return s;}\n', encoding="utf-8")
            ex_obj = tmp / "extern_abi.o"
            callee_obj = tmp / "extern_callee.o"
            res = run([LANG, "build", "--backend=riscv64", "--emit=obj",
                       ex_src, "-o", ex_obj])
            if res.returncode != 0:
                fail(f"extern ABI object emit failed: {res.stderr}")
            res = run([clang, "--target=riscv64-linux-gnu",
                       "-march=rv64imafd", "-mabi=lp64d", "-ffreestanding",
                       "-fno-builtin", "-fno-stack-protector", "-mno-relax",
                       "-O1", "-c", callee_c, "-o", callee_obj])
            if res.returncode != 0:
                fail(f"extern C callee compile failed: {res.stderr}")
            ex_exe = tmp / "extern_abi.exe"
            link_cli(ex_exe, [ex_obj, callee_obj], ["--target=riscv64"])
            want_ex = b"55\n5\n6\nback\n"
            rcx, outx, errx, _ = RV.emulator_run(ex_exe.read_bytes())
            if rcx != 0 or outx != want_ex or errx != b"":
                fail(f"extern ABI emulator mismatch: rc={rcx} "
                     f"out={outx!r} err={errx!r}")
            qemu_ex = shutil.which("qemu-riscv64-static") or \
                shutil.which("qemu-riscv64")
            if qemu_ex is not None:
                qres = run([qemu_ex, ex_exe])
                if qres.returncode != 0 or \
                        qres.stdout.encode() != want_ex or qres.stderr:
                    fail(f"extern ABI qemu mismatch: rc={qres.returncode} "
                         f"out={qres.stdout!r} err={qres.stderr!r}")
            print("RISC-V extern C ABI (>8 args/str/f64) execution: OK")

        # 8b. RISC-V TLS Variant I: local-exec/initial-exec/general-dynamic
        #     static + PIE execution, shared dynamic tables, relocatable
        #     round-trip, and fail-closed unsupported TLS forms.
        qemu = shutil.which("qemu-riscv64-static") or \
            shutil.which("qemu-riscv64")

        # Multi-object .tdata/.tbss layout: tls_a @0 (tdata), tls_b @8,
        # tls_c @12, tls_bb @16 (tbss); memsz 24, align 8.
        tls_a_obj = RiscvObj()
        tls_a_obj.tdata = struct.pack("<I", 0x11111111)
        tls_a_obj.sym("tls_a", "tdata", 0, 4, "global", "tls")
        tls_b_obj = RiscvObj()
        tls_b_obj.tdata = struct.pack("<II", 0x22222222, 0x33333333)
        tls_b_obj.tbss = 4
        tls_b_obj.sym("tls_b", "tdata", 0, 4, "global", "tls")
        tls_b_obj.sym("tls_c", "tdata", 4, 4, "global", "tls")
        tls_b_obj.sym("tls_bb", "tbss", 0, 4, "global", "tls")

        le_code = [
            rv_auipc(4, 0),          # 0: pc-rel fake_tls -> tp
            rv_addi(4, 4, 0),        # 4
            rv_lui(10, 0),           # 8: tprel_hi tls_b
            rv_add(10, 10, 4),       # 12: tprel_add tls_b
            rv_lw(11, 10, 0),        # 16: tprel_lo tls_b
        ]
        le_code += rv_li32(12, 0x22222222)  # 20,24
        le_code += [
            rv_xor(6, 11, 12),       # 28
            rv_sltu(5, 0, 6),        # 32: t0 = mismatch
            rv_lui(10, 0),           # 36: tprel_hi tls_bb
            rv_add(10, 10, 4),       # 40: tprel_add tls_bb
            rv_addi(13, 0, 7),       # 44
            rv_sw(13, 10, 0),        # 48: tprel_lo_s tls_bb
            rv_lw(29, 10, 0),        # 52: tprel_lo_i tls_bb
            rv_xor(29, 29, 13),      # 56
            rv_sltu(28, 0, 29),      # 60
            rv_or(5, 5, 28),         # 64
            rv_addi(10, 5, 0),       # 68
            rv_addi(17, 0, 94),      # 72: exit_group
            rv_ecall(),              # 76
        ]
        le_obj = RiscvObj()
        le_obj.text = insn_bytes(*le_code)
        le_obj.data = (struct.pack("<I", 0x11111111) + b"\0" * 4 +
                       struct.pack("<II", 0x22222222, 0x33333333) +
                       b"\0" * 8)
        le_obj.sym("_start", "text", 0, len(le_obj.text), "global", "func")
        le_obj.sym("hi0", "text", 0, 0, "local", "notype")
        le_obj.sym("tls_b", "undef", 0, 0, "global", "tls")
        le_obj.sym("tls_bb", "undef", 0, 0, "global", "tls")
        le_obj.sym("fake_tls", "data", 0, 24, "global", "object")
        le_obj.reloc("text", 0, "fake_tls", R_RISCV_PCREL_HI20, 0)
        le_obj.reloc("text", 4, "hi0", R_RISCV_PCREL_LO12_I, 0)
        le_obj.reloc("text", 8, "tls_b", R_RISCV_TPREL_HI20, 0)
        le_obj.reloc("text", 12, "tls_b", R_RISCV_TPREL_ADD, 0)
        le_obj.reloc("text", 16, "tls_b", R_RISCV_TPREL_LO12_I, 0)
        le_obj.reloc("text", 36, "tls_bb", R_RISCV_TPREL_HI20, 0)
        le_obj.reloc("text", 40, "tls_bb", R_RISCV_TPREL_ADD, 0)
        le_obj.reloc("text", 48, "tls_bb", R_RISCV_TPREL_LO12_S, 0)
        le_obj.reloc("text", 52, "tls_bb", R_RISCV_TPREL_LO12_I, 0)
        p_tls_a = write_obj(tmp, "tls_a.o", tls_a_obj)
        p_tls_b = write_obj(tmp, "tls_b.o", tls_b_obj)
        p_le = write_obj(tmp, "tls_le.o", le_obj)

        def check_tls_exe(path: Path, is_pie: bool):
            data = path.read_bytes()
            info = parse_elf(data)
            if info["machine"] != EM_RISCV:
                fail(f"{path.name}: wrong TLS machine")
            if info["type"] != (ET_DYN if is_pie else ET_EXEC):
                fail(f"{path.name}: wrong TLS ELF type")
            check_wx(info)
            ptls = [p for p in info["phdrs"] if p["type"] == 7]
            if len(ptls) != 1:
                fail(f"{path.name}: expected one PT_TLS, got {ptls}")
            pt = ptls[0]
            if (pt["filesz"], pt["memsz"], pt["align"]) != (16, 24, 8):
                fail(f"{path.name}: PT_TLS geometry wrong: {pt}")
            tpl = data[pt["offset"]:pt["offset"] + pt["filesz"]]
            want = (struct.pack("<I", 0x11111111) + b"\0" * 4 +
                    struct.pack("<II", 0x22222222, 0x33333333))
            if tpl != want:
                fail(f"{path.name}: PT_TLS template wrong: {tpl.hex()}")
            if is_pie:
                rc, out, err, _ = RV.emulator_run(data, allow_dynamic=True)
            else:
                rc, out, err, _ = RV.emulator_run(data)
            if rc != 0 or out != b"" or err != b"":
                fail(f"{path.name}: TLSLE emulator mismatch "
                     f"rc={rc} out={out!r} err={err!r}")
            if qemu is not None:
                res = run([qemu, path])
                if res.returncode != 0 or res.stdout or res.stderr:
                    fail(f"{path.name}: qemu TLSLE execution failed: "
                         f"rc={res.returncode} out={res.stdout!r} "
                         f"err={res.stderr!r}")

        le_exe = tmp / "tls_le.exe"
        link_cli(le_exe, [p_tls_a, p_tls_b, p_le], ["--target=riscv64"])
        check_tls_exe(le_exe, False)
        le_pie = tmp / "tls_le.pie"
        link_cli(le_pie, [p_tls_a, p_tls_b, p_le],
                 ["--target=riscv64", "--pie"])
        check_tls_exe(le_pie, True)

        # Relocatable round-trip preserves TLS sections and TLS relocations.
        le_rel = tmp / "tls_le_merged.o"
        link_cli(le_rel, [p_tls_a, p_tls_b, p_le],
                 ["--target=riscv64", "--relocatable"])
        rel_info = parse_elf(le_rel.read_bytes())
        rel_secs = {sh["name"]: sh for sh in rel_info["sections"]}
        for nm in (".tdata", ".tbss"):
            if nm not in rel_secs or \
                    (rel_secs[nm]["flags"] & SHF_TLS) == 0:
                fail(f"relocatable TLS output missing TLS section {nm}")
        if rel_secs[".tdata"]["size"] != 16 or \
                rel_secs[".tbss"]["size"] != 4:
            fail(f"relocatable TLS section sizes wrong: "
                 f"{rel_secs['.tdata']['size']}/{rel_secs['.tbss']['size']}")
        rsh = rel_secs[".rela.text"]
        rtypes = []
        for i in range(rsh["size"] // 24):
            _, rinfo, _ = struct.unpack_from(
                "<QQq", le_rel.read_bytes(), rsh["offset"] + i * 24)
            rtypes.append(rinfo & 0xffffffff)
        for want_t in (R_RISCV_TPREL_HI20, R_RISCV_TPREL_ADD,
                       R_RISCV_TPREL_LO12_I, R_RISCV_TPREL_LO12_S,
                       R_RISCV_PCREL_HI20, R_RISCV_PCREL_LO12_I):
            if want_t not in rtypes:
                fail(f"relocatable TLS output lost reloc {want_t}: {rtypes}")
        le_re = tmp / "tls_le_roundtrip.exe"
        link_cli(le_re, [le_rel], ["--target=riscv64"])
        rc, out, err, _ = RV.emulator_run(le_re.read_bytes())
        if rc != 0 or out != b"" or err != b"":
            fail(f"relocatable TLS relink failed: rc={rc} err={err!r}")

        # Initial-exec (TLS_GOT_HI20 + paired PCREL_LO12_I) static/PIE.
        ie_code = [
            rv_auipc(4, 0),
            rv_addi(4, 4, 0),
            rv_auipc(10, 0),
            rv_ld(10, 10, 0),
            rv_add(10, 10, 4),
            rv_lw(11, 10, 0),
        ]
        ie_code += rv_li32(12, 0x12345678)
        ie_code += [
            rv_xor(6, 11, 12),
            rv_sltu(5, 0, 6),
            rv_addi(10, 5, 0),
            rv_addi(17, 0, 94),
            rv_ecall(),
        ]
        ie_obj = RiscvObj()
        ie_obj.text = insn_bytes(*ie_code)
        ie_obj.tdata = b"\0" * 8 + struct.pack("<I", 0x12345678)
        ie_obj.tbss = 4
        ie_obj.data = (b"\0" * 8 + struct.pack("<I", 0x12345678) +
                       b"\0" * 12)
        ie_obj.sym("_start", "text", 0, len(ie_obj.text), "global", "func")
        ie_obj.sym("hi0", "text", 0, 0, "local", "notype")
        ie_obj.sym("hi1", "text", 8, 0, "local", "notype")
        ie_obj.sym("tls_a", "tdata", 8, 4, "global", "tls")
        ie_obj.sym("fake_tls", "data", 0, 24, "global", "object")
        ie_obj.reloc("text", 0, "fake_tls", R_RISCV_PCREL_HI20, 0)
        ie_obj.reloc("text", 4, "hi0", R_RISCV_PCREL_LO12_I, 0)
        ie_obj.reloc("text", 8, "tls_a", R_RISCV_TLS_GOT_HI20, 0)
        ie_obj.reloc("text", 12, "hi1", R_RISCV_PCREL_LO12_I, 0)
        p_ie = write_obj(tmp, "tls_ie.o", ie_obj)
        for label, args, is_pie in (("exe", [], False),
                                    ("pie", ["--pie"], True)):
            out = tmp / f"tls_ie.{label}"
            link_cli(out, [p_ie], ["--target=riscv64", *args])
            data = out.read_bytes()
            info = parse_elf(data)
            ptls = [p for p in info["phdrs"] if p["type"] == 7]
            if len(ptls) != 1:
                fail(f"tls_ie.{label}: missing PT_TLS")
            pt = ptls[0]
            if (pt["filesz"], pt["memsz"], pt["align"]) != (12, 24, 8):
                fail(f"tls_ie.{label}: PT_TLS geometry wrong: {pt}")
            if is_pie:
                rc, outb, err, _ = RV.emulator_run(data, allow_dynamic=True)
            else:
                rc, outb, err, _ = RV.emulator_run(data)
            if rc != 0 or outb != b"" or err != b"":
                fail(f"tls_ie.{label}: emulator mismatch rc={rc} "
                     f"out={outb!r} err={err!r}")
            if qemu is not None:
                res = run([qemu, out])
                if res.returncode != 0 or res.stdout or res.stderr:
                    fail(f"tls_ie.{label}: qemu failed rc={res.returncode} "
                         f"out={res.stdout!r} err={res.stderr!r}")

        # General-dynamic (TLS_GD_HI20) static/PIE with a local
        # __tls_get_addr reading the GOT pair's DTPOFF and adding tp.
        gd_code = [
            rv_auipc(4, 0),
            rv_addi(4, 4, 0),
            rv_auipc(10, 0),
            rv_addi(10, 10, 0),
            rv_auipc(1, 0),
            rv_jalr(1, 1, 0),
            rv_lw(11, 10, 0),
        ]
        gd_code += rv_li32(12, 0x12345678)
        gd_code += [
            rv_xor(6, 11, 12),
            rv_sltu(5, 0, 6),
            rv_addi(10, 5, 0),
            rv_addi(17, 0, 94),
            rv_ecall(),
            rv_ld(10, 10, 8),
            rv_add(10, 10, 4),
            rv_jalr(0, 1, 0),
        ]
        gd_obj = RiscvObj()
        gd_obj.text = insn_bytes(*gd_code)
        gd_obj.tdata = b"\0" * 8 + struct.pack("<I", 0x12345678)
        gd_obj.data = (b"\0" * 8 + struct.pack("<I", 0x12345678) +
                       b"\0" * 12)
        gd_obj.sym("_start", "text", 0, 56, "global", "func")
        gd_obj.sym("__tls_get_addr", "text", 56, 12, "global", "func")
        gd_obj.sym("hi0", "text", 0, 0, "local", "notype")
        gd_obj.sym("hi1", "text", 8, 0, "local", "notype")
        gd_obj.sym("tls_a", "tdata", 8, 4, "global", "tls")
        gd_obj.sym("fake_tls", "data", 0, 24, "global", "object")
        gd_obj.reloc("text", 0, "fake_tls", R_RISCV_PCREL_HI20, 0)
        gd_obj.reloc("text", 4, "hi0", R_RISCV_PCREL_LO12_I, 0)
        gd_obj.reloc("text", 8, "tls_a", R_RISCV_TLS_GD_HI20, 0)
        gd_obj.reloc("text", 12, "hi1", R_RISCV_PCREL_LO12_I, 0)
        gd_obj.reloc("text", 16, "__tls_get_addr", R_RISCV_CALL_PLT, 0)
        p_gd = write_obj(tmp, "tls_gd.o", gd_obj)
        for label, args, is_pie in (("exe", [], False),
                                    ("pie", ["--pie"], True)):
            out = tmp / f"tls_gd.{label}"
            link_cli(out, [p_gd], ["--target=riscv64", *args])
            data = out.read_bytes()
            if is_pie:
                rc, outb, err, _ = RV.emulator_run(data, allow_dynamic=True)
            else:
                rc, outb, err, _ = RV.emulator_run(data)
            if rc != 0 or outb != b"" or err != b"":
                fail(f"tls_gd.{label}: emulator mismatch rc={rc} "
                     f"out={outb!r} err={err!r}")
            if qemu is not None:
                res = run([qemu, out])
                if res.returncode != 0 or res.stdout or res.stderr:
                    fail(f"tls_gd.{label}: qemu failed rc={res.returncode} "
                         f"out={res.stdout!r} err={res.stderr!r}")

        # Shared RISC-V output: PT_TLS + dynamic TLS relocations + STATIC_TLS.
        sh_code = [
            rv_auipc(10, 0),         # 0 TLS_GOT_HI20 tls_d
            rv_ld(10, 10, 0),        # 4 PCREL_LO12_I hi0
            rv_add(10, 10, 4),       # 8
            rv_lw(10, 10, 0),        # 12
            rv_auipc(10, 0),         # 16 TLS_GD_HI20 tls_d
            rv_addi(10, 10, 0),      # 20 PCREL_LO12_I hi1
            rv_auipc(1, 0),          # 24 CALL_PLT __tls_get_addr
            rv_jalr(1, 1, 0),        # 28
            rv_jalr(0, 1, 0),        # 32 ret
        ]
        sh_obj = RiscvObj()
        sh_obj.text = insn_bytes(*sh_code)
        sh_obj.tdata = struct.pack("<II", 1, 2)
        sh_obj.tbss = 8
        sh_obj.sym("tls_fn", "text", 0, len(sh_obj.text), "global", "func")
        sh_obj.sym("hi0", "text", 0, 0, "local", "notype")
        sh_obj.sym("hi1", "text", 16, 0, "local", "notype")
        sh_obj.sym("tls_d", "tdata", 0, 4, "global", "tls")
        sh_obj.sym("tls_b", "tbss", 0, 8, "global", "tls")
        sh_obj.sym("__tls_get_addr", "undef", 0, 0, "global", "func")
        sh_obj.reloc("text", 0, "tls_d", R_RISCV_TLS_GOT_HI20, 0)
        sh_obj.reloc("text", 4, "hi0", R_RISCV_PCREL_LO12_I, 0)
        sh_obj.reloc("text", 16, "tls_d", R_RISCV_TLS_GD_HI20, 0)
        sh_obj.reloc("text", 20, "hi1", R_RISCV_PCREL_LO12_I, 0)
        sh_obj.reloc("text", 24, "__tls_get_addr", R_RISCV_CALL_PLT, 0)
        p_sh = write_obj(tmp, "tls_shared.o", sh_obj)
        tls_so = tmp / "libtls_rv.so"
        tls_so2 = tmp / "libtls_rv2.so"
        link_cli(tls_so, [p_sh], ["--target=riscv64-linux-gnu", "--shared"])
        link_cli(tls_so2, [p_sh], ["--target=riscv64-linux-gnu", "--shared"])
        if tls_so.read_bytes() != tls_so2.read_bytes():
            fail("RISC-V shared TLS output is not deterministic")
        sinfo = parse_riscv_dynamic(tls_so.read_bytes())
        if sinfo["info"]["type"] != ET_DYN or \
                sinfo["info"]["machine"] != EM_RISCV:
            fail("RISC-V shared TLS output header wrong")
        check_wx(sinfo["info"])
        tls_ph = [p for p in sinfo["info"]["phdrs"] if p["type"] == 7]
        if len(tls_ph) != 1:
            fail(f"RISC-V shared TLS missing PT_TLS: {tls_ph}")
        pt = tls_ph[0]
        if (pt["filesz"], pt["memsz"], pt["align"]) != (8, 16, 8):
            fail(f"RISC-V shared TLS PT_TLS geometry wrong: {pt}")
        rela = {r["type"] for r in sinfo["relas"][".rela.dyn"]}
        for want_t in (R_RISCV_TLS_DTPMOD64, R_RISCV_TLS_DTPREL64,
                       R_RISCV_TLS_TPREL64):
            if want_t not in rela:
                fail(f"RISC-V shared TLS missing dynamic reloc "
                     f"{want_t}: {sorted(rela)}")
        if shutil.which("readelf"):
            dtxt = run(["readelf", "-dW", tls_so]).stdout
            rtxt = run(["readelf", "-rW", tls_so]).stdout
            ltxt = run(["readelf", "-lW", tls_so]).stdout
            if "STATIC_TLS" not in dtxt:
                fail(f"RISC-V shared TLS missing STATIC_TLS:\n{dtxt}")
            if "TLS" not in ltxt:
                fail(f"RISC-V shared TLS readelf missing PT_TLS:\n{ltxt}")
            for nm in ("R_RISCV_TLS_DTPMOD64", "R_RISCV_TLS_DTPREL64",
                       "R_RISCV_TLS_TPREL64"):
                if nm not in rtxt:
                    fail(f"RISC-V shared TLS readelf missing {nm}:\n{rtxt}")
        if shutil.which("llvm-readelf"):
            rtxt = run(["llvm-readelf", "-rW", tls_so]).stdout
            for nm in ("R_RISCV_TLS_DTPMOD64", "R_RISCV_TLS_DTPREL64",
                       "R_RISCV_TLS_TPREL64"):
                if nm not in rtxt:
                    fail(f"RISC-V shared TLS llvm-readelf missing {nm}:\n"
                         f"{rtxt}")

        # Negative TLS diagnostics, all fail-closed with structured errors.
        le_bad = RiscvObj()
        le_bad.text = insn_bytes(rv_lui(10, 0))
        le_bad.tdata = struct.pack("<I", 5)
        le_bad.sym("tls_a", "tdata", 0, 4, "global", "tls")
        le_bad.reloc("text", 0, "tls_a", R_RISCV_TPREL_HI20, 0)
        p_le_bad = write_obj(tmp, "tls_le_bad.o", le_bad)
        res = link_cli(tmp / "bad_tls_le.so", [p_le_bad],
                       ["--target=riscv64", "--shared"], expect=None)
        if res.returncode == 0 or "local-exec TLS" not in res.stderr:
            fail(f"RISC-V shared TLSLE not rejected: {res.stderr}")

        desc_obj = RiscvObj()
        desc_obj.text = insn_bytes(rv_auipc(10, 0))
        desc_obj.tdata = struct.pack("<I", 5)
        desc_obj.sym("_start", "text", 0, 4, "global", "func")
        desc_obj.sym("tls_a", "tdata", 0, 4, "global", "tls")
        desc_obj.reloc("text", 0, "tls_a", R_RISCV_TLSDESC_HI20, 0)
        p_desc = write_obj(tmp, "tls_desc.o", desc_obj)
        for args in ([], ["--shared"]):
            res = link_cli(tmp / "bad_tls_desc", [p_desc],
                           ["--target=riscv64", *args], expect=None)
            if res.returncode == 0 or "RISC-V TLSDESC" not in res.stderr:
                fail(f"RISC-V TLSDESC not rejected ({args}): {res.stderr}")

        non_tls = RiscvObj()
        non_tls.text = insn_bytes(rv_lui(10, 0))
        non_tls.data = struct.pack("<I", 1)
        non_tls.sym("_start", "text", 0, 4, "global", "func")
        non_tls.sym("var", "data", 0, 4, "global", "object")
        non_tls.reloc("text", 0, "var", R_RISCV_TPREL_HI20, 0)
        p_non_tls = write_obj(tmp, "tls_nontls.o", non_tls)
        res = link_cli(tmp / "bad_tls_nontls", [p_non_tls],
                       ["--target=riscv64"], expect=None)
        if res.returncode == 0 or \
                "thread-local symbol" not in res.stderr:
            fail(f"TPREL against non-TLS symbol not rejected: "
                 f"{res.stderr}")

        bad_add = RiscvObj()
        bad_add.text = insn_bytes(rv_lui(10, 0), rv_addi(10, 10, 1))
        bad_add.tdata = struct.pack("<I", 5)
        bad_add.sym("_start", "text", 0, 8, "global", "func")
        bad_add.sym("tls_a", "tdata", 0, 4, "global", "tls")
        bad_add.reloc("text", 0, "tls_a", R_RISCV_TPREL_HI20, 0)
        bad_add.reloc("text", 4, "tls_a", R_RISCV_TPREL_ADD, 0)
        p_bad_add = write_obj(tmp, "tls_bad_add.o", bad_add)
        res = link_cli(tmp / "bad_tls_add", [p_bad_add],
                       ["--target=riscv64"], expect=None)
        if res.returncode == 0 or \
                "R_RISCV_TPREL_ADD" not in res.stderr:
            fail(f"malformed TPREL_ADD not rejected: {res.stderr}")
        print("RISC-V TLS Variant I (LE/IE/GD static+PIE, shared tables, "
              "relocatable, negative): OK")

        # 9. LLVM pipeline RISC-V target selection (object/asm + fail-closed).
        clang = shutil.which("clang")
        if clang is None:
            fail("clang not available for LLVM RISC-V target test")
        lsrc = tmp / "llvm_hello.lore"
        lsrc.write_text('fn main() -> i32 { return 42; }\n', encoding="utf-8")
        lobj = tmp / "llvm_hello.o"
        res = run([LANG, "build", "--backend=llvm",
                   "--target=riscv64-linux-gnu", "--emit=obj", lsrc, "-o",
                   lobj])
        if res.returncode != 0:
            fail(f"LLVM RISC-V object emit failed: {res.stderr}")
        linfo = parse_elf(lobj.read_bytes())
        if linfo["machine"] != EM_RISCV or linfo["type"] != ET_REL:
            fail("LLVM RISC-V object header wrong")
        lasm = tmp / "llvm_hello.s"
        res = run([LANG, "build", "--backend=llvm", "--target=riscv64",
                   "--emit=asm", lsrc, "-o", lasm])
        if res.returncode != 0:
            fail(f"LLVM RISC-V asm emit failed: {res.stderr}")
        atext = lasm.read_text(encoding="utf-8", errors="replace")
        if "rv64i" not in atext or "addi" not in atext:
            fail("LLVM RISC-V assembly output missing RV64I target text")
        res = run([LANG, "build", "--backend=llvm",
                   "--target=riscv64-linux-gnu", lsrc, "-o",
                   tmp / "llvm_rv.exe"])
        if res.returncode != 2 or "not supported" not in res.stderr or \
                (tmp / "llvm_rv.exe").exists():
            fail(f"LLVM RISC-V executable not fail-closed: {res.stderr}")
        print("LLVM pipeline RISC-V target selection: OK")

        # 10. Harness API direct check (link_pipeline path) + readelf.
        if shutil.which("readelf"):
            res = run(["readelf", "-h", dex])
            if res.returncode != 0 or "RISC-V" not in res.stdout:
                fail(f"readelf did not report RISC-V: {res.stdout}")
            res = run(["readelf", "-r", str(link_cli(
                tmp / "share2.so", [pshare],
                ["--target=riscv64", "--shared"]) if False else so)])
            if res.returncode != 0 or "R_RISCV_RELATIVE" not in res.stdout:
                fail(f"readelf relocation output wrong: {res.stdout}")
        print("RISC-V 64 linker tests: OK")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except AssertionError as exc:
        print(f"FAIL: {exc}")
        raise SystemExit(1)
