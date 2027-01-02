#!/usr/bin/env python3
"""Tests for the TPDE-style copy-and-patch fast development x86-64 backend.

Builds `tests/backend/fast_dev_harness.c` with the project's strict
warnings-as-errors flags and compares the fast backend against the direct
x86-64 backend on stdout, stderr and exit status for hello, arithmetic and
loops, recursion/calls, branches, print/exit, arrays/strings, structs, enums,
stack-spilled arguments, f64 operations and traps.

Also checks:
  * pre-encoded template table contents and patched immediate bytes;
  * deterministic byte-identical builds and deterministic statistics;
  * ELF64 ET_EXEC layout with W^X segments and no interpreter;
  * anti-cheating sanity: real x86-64 machine code at `_start`.

Standard library only.  Uses gcc/clang as the host C compiler; the emitted
ELF executables are freestanding (no host libc/CRT).
"""
import os
import re
import resource
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SRC = ROOT / "src"
HARNESS = ROOT / "tests" / "backend" / "fast_dev_harness.c"
LANG = ROOT / "build" / "lang"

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
PF_X = 1
PF_W = 2
PF_R = 4
ET_REL = 1
ET_EXEC = 2
EM_X86_64 = 62
SHF_WRITE = 1
SHF_ALLOC = 2
SHF_EXECINSTR = 4
SHF_INFO_LINK = 0x40
SHT_PROGBITS = 1
SHT_SYMTAB = 2
SHT_STRTAB = 3
SHT_RELA = 4
SHT_NOBITS = 8
STB_LOCAL = 0
STB_GLOBAL = 1
STT_NOTYPE = 0
STT_OBJECT = 1
STT_FUNC = 2
STT_SECTION = 3
R_X86_64_64 = 1
R_X86_64_PC32 = 2
R_X86_64_PLT32 = 4


def fail(msg):
    raise AssertionError(msg)


def run(cmd, env=None, timeout=30, preexec_fn=None):
    return subprocess.run([str(c) for c in cmd], text=True,
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                          env=env, timeout=timeout, preexec_fn=preexec_fn)


def harness_sources():
    srcs = [HARNESS, SRC / "backend" / "fast_dev.c",
            SRC / "backend" / "direct_x64.c",
            SRC / "backend" / "vector_loop.c",
            SRC / "backend" / "dwarf_line.c",
            SRC / "backend" / "dwarf_info.c"]
    srcs += sorted((SRC / "frontend").glob("*.c"))
    srcs += sorted((SRC / "ir").glob("*.c"))
    return [str(p) for p in srcs]


def compile_harness(tmp: Path) -> Path:
    cc = os.environ.get("CC", "cc")
    out = tmp / "fast_dev_harness"
    cmd = [cc, *CFLAGS, "-DFAST_DEV_ENABLE_TEST_HOOKS",
           *harness_sources(), "-o", str(out)]
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        print(res.stdout)
        print(res.stderr)
        fail("harness compilation failed (warnings are errors)")
    if res.stderr.strip():
        fail(f"compiler emitted warnings:\n{res.stderr}")
    return out


def parse_elf_image(data: bytes):
    if len(data) < 64 or data[:4] != b"\x7fELF":
        fail("not an ELF image")
    if data[4] != 2 or data[5] != 1 or data[6] != 1:
        fail("expected ELF64 little-endian version 1")
    (e_type, e_machine, e_version, e_entry, e_phoff, e_shoff, e_flags,
     e_ehsize, e_phentsize, e_phnum, e_shentsize, e_shnum,
     e_shstrndx) = struct.unpack_from("<HHIQQQIHHHHHH", data, 16)
    phdrs = []
    for i in range(e_phnum):
        off = e_phoff + i * e_phentsize
        (p_type, p_flags, p_offset, p_vaddr, p_paddr, p_filesz, p_memsz,
         p_align) = struct.unpack_from("<IIQQQQQQ", data, off)
        phdrs.append(dict(type=p_type, flags=p_flags, offset=p_offset,
                          vaddr=p_vaddr, paddr=p_paddr, filesz=p_filesz,
                          memsz=p_memsz, align=p_align))
    return dict(e_type=e_type, e_machine=e_machine, e_version=e_version,
                e_entry=e_entry, e_phoff=e_phoff, e_shoff=e_shoff,
                e_ehsize=e_ehsize, e_phentsize=e_phentsize,
                e_phnum=e_phnum, e_shentsize=e_shentsize, e_shnum=e_shnum,
                e_shstrndx=e_shstrndx, phdrs=phdrs)


def parse_sections(path: Path):
    data = path.read_bytes()
    elf = parse_elf_image(data)
    if elf["e_shoff"] == 0 or elf["e_shnum"] == 0:
        return {}
    if elf["e_shentsize"] != 64:
        fail(f"{path}: unexpected section header size")
    raw = []
    for i in range(elf["e_shnum"]):
        off = elf["e_shoff"] + i * 64
        if off + 64 > len(data):
            fail(f"{path}: section header {i} outside file")
        (sh_name, sh_type, sh_flags, sh_addr, sh_offset, sh_size,
         sh_link, sh_info, sh_addralign,
         sh_entsize) = struct.unpack_from("<IIQQQQIIQQ", data, off)
        raw.append(dict(name=sh_name, type=sh_type, flags=sh_flags,
                        addr=sh_addr, offset=sh_offset, size=sh_size,
                        link=sh_link, info=sh_info, align=sh_addralign,
                        entsize=sh_entsize))
    if elf["e_shstrndx"] >= len(raw):
        fail(f"{path}: bad e_shstrndx")
    shstr = raw[elf["e_shstrndx"]]
    if shstr["offset"] + shstr["size"] > len(data):
        fail(f"{path}: shstrtab outside file")
    names = data[shstr["offset"]:shstr["offset"] + shstr["size"]]
    out = {}
    for sec in raw:
        n = sec["name"]
        if n >= len(names):
            fail(f"{path}: bad section name offset")
        end = names.find(b"\0", n)
        if end < 0:
            fail(f"{path}: unterminated section name")
        name = names[n:end].decode("utf-8", "replace")
        out[name] = sec
    return out


def parse_object(path: Path):
    """Parse an ELF64 ET_REL object with named sections, symbols, relocs."""
    data = path.read_bytes()
    elf = parse_elf_image(data)
    if elf["e_shoff"] == 0 or elf["e_shnum"] == 0:
        fail(f"{path}: missing section table")
    if elf["e_shentsize"] != 64:
        fail(f"{path}: unexpected section header size")
    raw = []
    for i in range(elf["e_shnum"]):
        off = elf["e_shoff"] + i * 64
        (sh_name, sh_type, sh_flags, sh_addr, sh_offset, sh_size,
         sh_link, sh_info, sh_addralign,
         sh_entsize) = struct.unpack_from("<IIQQQQIIQQ", data, off)
        raw.append(dict(index=i, name=sh_name, type=sh_type,
                        flags=sh_flags, addr=sh_addr, offset=sh_offset,
                        size=sh_size, link=sh_link, info=sh_info,
                        align=sh_addralign, entsize=sh_entsize))
    if elf["e_shstrndx"] >= len(raw):
        fail(f"{path}: bad e_shstrndx")
    shstr = raw[elf["e_shstrndx"]]
    names = data[shstr["offset"]:shstr["offset"] + shstr["size"]]
    by_name = {}
    for sec in raw:
        n = sec["name"]
        end = names.find(b"\0", n)
        if end < 0:
            fail(f"{path}: unterminated section name")
        sec["name"] = names[n:end].decode("utf-8", "replace")
        by_name[sec["name"]] = sec

    def symtab_parse(sym_sec, str_sec):
        strtab = data[str_sec["offset"]:
                       str_sec["offset"] + str_sec["size"]]
        out = []
        for off in range(sym_sec["offset"],
                         sym_sec["offset"] + sym_sec["size"], 24):
            nameoff, info, other, shndx, value, size = struct.unpack_from(
                "<IBBHQQ", data, off)
            end = strtab.find(b"\0", nameoff)
            name = strtab[nameoff:end].decode("utf-8", "replace") \
                if end >= 0 else ""
            out.append(dict(name=name, bind=info >> 4, type=info & 0xf,
                            other=other, shndx=shndx, value=value,
                            size=size))
        return out

    symbols = {}
    if ".symtab" in by_name:
        st = by_name[".symtab"]
        str_sec = raw[st["link"]]
        symbols = symtab_parse(st, str_sec)
    relocs = {}
    for sec in raw:
        if sec["type"] != SHT_RELA:
            continue
        target = raw[sec["info"]]["name"] if sec["info"] < len(raw) \
            else "?"
        entries = []
        for off in range(sec["offset"], sec["offset"] + sec["size"], 24):
            r_offset, r_info, r_addend = struct.unpack_from(
                "<QQq", data, off)
            entries.append(dict(offset=r_offset, sym=r_info >> 32,
                                type=r_info & 0xffffffff, addend=r_addend))
        relocs[target] = entries
    return dict(data=data, elf=elf, sections=raw, by_name=by_name,
                symbols=symbols, relocs=relocs)


def check_object(path: Path):
    obj = parse_object(path)
    elf = obj["elf"]
    if elf["e_type"] != ET_REL:
        fail(f"{path}: expected ET_REL, got {elf['e_type']}")
    if elf["e_machine"] != EM_X86_64 or elf["e_version"] != 1:
        fail(f"{path}: expected EM_X86_64 ELF64 object")
    if elf["e_phnum"] != 0 or elf["e_entry"] != 0:
        fail(f"{path}: ET_REL must not have program headers or entry")
    by = obj["by_name"]
    for name in (".text", ".rodata", ".data", ".bss", ".rela.text",
                 ".rela.rodata", ".rela.data", ".symtab", ".strtab",
                 ".shstrtab", ".note.GNU-stack", ".debug_line",
                 ".debug_info", ".debug_abbrev", ".debug_str",
                 ".eh_frame"):
        if name not in by:
            fail(f"{path}: object missing {name} section")
    if by[".text"]["flags"] != (SHF_ALLOC | SHF_EXECINSTR):
        fail(f"{path}: .text flags {by['.text']['flags']:#x}")
    if by[".rodata"]["flags"] != SHF_ALLOC:
        fail(f"{path}: .rodata flags {by['.rodata']['flags']:#x}")
    for name in (".data", ".bss"):
        if by[name]["flags"] != (SHF_ALLOC | SHF_WRITE):
            fail(f"{path}: {name} flags {by[name]['flags']:#x}")
    if by[".bss"]["type"] != SHT_NOBITS:
        fail(f"{path}: .bss is not NOBITS")
    symtab = by[".symtab"]
    if symtab["type"] != SHT_SYMTAB or symtab["entsize"] != 24:
        fail(f"{path}: malformed .symtab")
    if symtab["link"] != by[".strtab"]["index"]:
        fail(f"{path}: .symtab does not link .strtab")
    if symtab["info"] == 0 or symtab["info"] >= len(obj["symbols"]):
        fail(f"{path}: bad symtab sh_info")
    for name, target in ((".rela.text", ".text"),
                         (".rela.rodata", ".rodata"),
                         (".rela.data", ".data")):
        sec = by[name]
        if sec["type"] != SHT_RELA or sec["entsize"] != 24:
            fail(f"{path}: malformed {name}")
        if sec["flags"] != SHF_INFO_LINK:
            fail(f"{path}: {name} flags {sec['flags']:#x}")
        if sec["link"] != symtab["index"] or sec["info"] != by[target]["index"]:
            fail(f"{path}: {name} link/info mismatch")
    return obj


def make_helper_object(text: bytes, name: str = "helper") -> bytes:
    """Build a minimal ELF64 ET_REL object defining one global text func."""
    strtab = b"\0" + name.encode() + b"\0"
    shstrtab = b"\0.text\0.symtab\0.strtab\0.shstrtab\0"
    text_off = 64
    symtab_off = (text_off + len(text) + 7) & ~7
    symtab = b"\0" * 24 + struct.pack(
        "<IBBHQQ", 1, (STB_GLOBAL << 4) | STT_FUNC, 0, 1, 0, len(text))
    strtab_off = symtab_off + len(symtab)
    shstrtab_off = strtab_off + len(strtab)
    shoff = (shstrtab_off + len(shstrtab) + 7) & ~7
    shnum = 5
    out = bytearray(shoff + shnum * 64)
    out[:4] = b"\x7fELF"
    out[4:7] = bytes([2, 1, 1])
    struct.pack_into("<HHIQQQIHHHHHH", out, 16, ET_REL, EM_X86_64, 1, 0,
                     0, shoff, 0, 64, 0, 0, 64, shnum, 4)
    out[text_off:text_off + len(text)] = text
    out[symtab_off:symtab_off + len(symtab)] = symtab
    out[strtab_off:strtab_off + len(strtab)] = strtab
    out[shstrtab_off:shstrtab_off + len(shstrtab)] = shstrtab

    def shdr(idx, name_off, typ, flags, off, size, link, info, align,
             entsize):
        struct.pack_into("<IIQQQQIIQQ", out, shoff + idx * 64, name_off,
                         typ, flags, 0, off, size, link, info, align,
                         entsize)

    shdr(0, 0, 0, 0, 0, 0, 0, 0, 0, 0)
    shdr(1, 1, SHT_PROGBITS, SHF_ALLOC | SHF_EXECINSTR, text_off, len(text),
         0, 0, 16, 0)
    shdr(2, 7, SHT_SYMTAB, 0, symtab_off, len(symtab), 3, 1, 8, 24)
    shdr(3, 15, SHT_STRTAB, 0, strtab_off, len(strtab), 0, 0, 1, 0)
    shdr(4, 23, SHT_STRTAB, 0, shstrtab_off, len(shstrtab), 0, 0, 1, 0)
    return bytes(out)


def decoded_lines(path: Path):
    res = run(["readelf", "--debug-dump=decodedline", str(path)])
    if res.returncode != 0:
        fail(f"readelf decodedline failed for {path}: {res.stderr}")
    return res.stdout


def raw_lines(path: Path):
    res = run(["readelf", "--debug-dump=rawline", str(path)])
    if res.returncode != 0:
        fail(f"readelf rawline failed for {path}: {res.stderr}")
    return res.stdout


def parse_decoded_rows(text: str):
    rows = []
    for line in text.splitlines():
        m = re.match(r"^\s*\S+\s+(\d+|-)\s+(0x[0-9a-fA-F]+)\b", line)
        if m:
            rows.append((m.group(1), int(m.group(2), 16)))
    return rows


def readelf_dump(path: Path, what: str) -> str:
    res = run(["readelf", f"--debug-dump={what}", str(path)])
    if res.returncode != 0:
        fail(f"readelf --debug-dump={what} failed for {path}: {res.stderr}")
    return res.stdout


def check_executable_debug(path: Path, secs, funcs, source_leaf: str):
    """Validate executable .debug_info/.eh_frame using readelf/dwarfdump."""
    text = secs[".text"]
    text_lo = text["addr"]
    text_hi = text_lo + text["size"]
    if ".debug_loc" not in secs:
        fail(f"{path.name}: missing .debug_loc section")
    for name in (".debug_info", ".debug_abbrev", ".debug_str",
                 ".eh_frame", ".eh_frame_hdr"):
        if name not in secs:
            fail(f"{path.name}: missing {name} section")
        sec = secs[name]
        if sec["type"] != SHT_PROGBITS:
            fail(f"{path.name}: {name} is not PROGBITS")
        if sec["flags"] != 0:
            fail(f"{path.name}: {name} must be non-alloc, flags={sec['flags']:#x}")
        if name in (".eh_frame", ".eh_frame_hdr"):
            if sec["addr"] != 0x400000 + sec["offset"]:
                fail(f"{path.name}: {name} sh_addr {sec['addr']:#x} is not "
                     f"the final virtual address")
        elif sec["addr"] != 0:
            fail(f"{path.name}: {name} non-alloc sh_addr={sec['addr']:#x}")
        if sec["size"] <= 0:
            fail(f"{path.name}: {name} section is empty")
    if secs[".eh_frame"]["align"] != 8:
        fail(f"{path.name}: .eh_frame alignment is not 8")
    if secs[".eh_frame_hdr"]["align"] != 8:
        fail(f"{path.name}: .eh_frame_hdr alignment is not 8")
    hdrb = path.read_bytes()[secs[".eh_frame_hdr"]["offset"]:
                             secs[".eh_frame_hdr"]["offset"] +
                             secs[".eh_frame_hdr"]["size"]]
    if len(hdrb) < 12 or hdrb[0] != 1 or hdrb[1] != 0x1b or \
            hdrb[2] != 0x03 or hdrb[3] != 0x3b:
        fail(f"{path.name}: malformed .eh_frame_hdr header {hdrb[:4].hex()}")
    frames_hdr = run(["readelf", "--debug-dump=frames", str(path)])
    if "Contents of the .eh_frame_hdr section:" not in frames_hdr.stdout:
        fail(f"{path.name}: readelf did not decode .eh_frame_hdr")

    info = readelf_dump(path, "info")
    for marker in ("Version:       4", "DW_TAG_compile_unit",
                   "DW_TAG_subprogram", "DW_AT_name", "DW_AT_low_pc",
                   "DW_AT_high_pc", "DW_AT_decl_file", "DW_AT_decl_line",
                   "DW_AT_frame_base", "DW_OP_call_frame_cfa"):
        if marker not in info:
            fail(f"{path.name}: .debug_info missing {marker!r}:\n{info[:2000]}")
    for fn in funcs:
        if f": {fn}" not in info:
            fail(f"{path.name}: .debug_info missing subprogram {fn!r}:\n{info}")
    if source_leaf not in info:
        fail(f"{path.name}: .debug_info missing source {source_leaf!r}")
    if str(ROOT) in info:
        fail(f"{path.name}: host path leaked into executable .debug_info")
    lows = [int(a, 16) for a in
            re.findall(r"DW_AT_low_pc\s*:\s*(0x[0-9a-fA-F]+)", info)]
    if len(lows) < len(funcs):
        fail(f"{path.name}: missing DW_AT_low_pc entries: {lows}")
    for addr in lows:
        if not (text_lo <= addr < text_hi):
            fail(f"{path.name}: .debug_info low_pc {addr:#x} outside .text "
                 f"[{text_lo:#x}, {text_hi:#x})")

    comb = run(["readelf", "--debug-dump=info,decodedline", str(path)])
    if comb.returncode != 0 or "DW_TAG_subprogram" not in comb.stdout or \
       "Line number" not in comb.stdout:
        fail(f"{path.name}: combined info/decodedline dump invalid")

    frames = readelf_dump(path, "frames")
    for marker in ("CIE", "FDE", "Version:               1",
                   "Return address column: 16", "DW_CFA_def_cfa",
                   "DW_CFA_def_cfa_register", "DW_CFA_offset",
                   "DW_CFA_def_cfa_offset: 16", "r7 (rsp)", "r6 (rbp)"):
        if marker not in frames:
            fail(f"{path.name}: .eh_frame missing {marker!r}:\n{frames[:2000]}")
    if str(ROOT) in frames:
        fail(f"{path.name}: host path leaked into executable .eh_frame")
    pcs = re.findall(r"pc=([0-9a-fA-F]+)\.\.([0-9a-fA-F]+)", frames)
    if len(pcs) < len(funcs):
        fail(f"{path.name}: expected >= {len(funcs)} FDEs, got {pcs}")
    fde_starts = set()
    for lo_s, hi_s in pcs:
        lo, hi = int(lo_s, 16), int(hi_s, 16)
        if hi <= lo:
            fail(f"{path.name}: empty FDE range {lo:#x}..{hi:#x}")
        if not (text_lo <= lo < hi <= text_hi):
            fail(f"{path.name}: FDE range {lo:#x}..{hi:#x} outside .text "
                 f"[{text_lo:#x}, {text_hi:#x})")
        fde_starts.add(lo)
    # Subprogram DW_AT_low_pc values start FDEs (the CU low_pc is the same
    # value as the first function start).
    for addr in lows:
        if addr not in fde_starts:
            fail(f"{path.name}: .debug_info low_pc {addr:#x} has no FDE")

    unw = run(["readelf", "--unwind", str(path)])
    if unw.returncode != 0:
        fail(f"{path.name}: readelf --unwind failed: {unw.stderr}")
    llvm_readelf = shutil.which("llvm-readelf")
    if llvm_readelf:
        lres = run([llvm_readelf, "--unwind", str(path)])
        if lres.returncode != 0:
            fail(f"{path.name}: llvm-readelf --unwind failed: {lres.stderr}")
        for marker in (".eh_frame", "CIE", "FDE", "DW_CFA_def_cfa",
                       "return_address_register: 16"):
            if marker not in lres.stdout:
                fail(f"{path.name}: llvm-readelf --unwind missing {marker!r}:"
                     f"\n{lres.stdout[:2000]}")
    dwarfdump = shutil.which("dwarfdump")
    if dwarfdump:
        dres = run([dwarfdump, "-i", str(path)])
        if dres.returncode != 0:
            fail(f"{path.name}: dwarfdump -i failed: {dres.stderr}")
        for marker in ("DW_TAG_compile_unit", "DW_AT_low_pc",
                       "DW_AT_high_pc"):
            if marker not in dres.stdout:
                fail(f"{path.name}: dwarfdump -i missing {marker!r}")
        for fn in funcs:
            if fn not in dres.stdout:
                fail(f"{path.name}: dwarfdump -i missing {fn!r}")
        fres = run([dwarfdump, "-F", str(path)])
        if fres.returncode != 0 or "cie:" not in fres.stdout or \
           "fde:" not in fres.stdout or "DW_CFA_def_cfa" not in fres.stdout:
            fail(f"{path.name}: dwarfdump -F missing CIE/FDE/CFA: "
                 f"{fres.stderr}")
    llvm_dwarf = shutil.which("llvm-dwarfdump")
    if llvm_dwarf:
        vres = run([llvm_dwarf, "--verify", str(path)])
        if vres.returncode != 0 or "No errors" not in vres.stdout:
            fail(f"{path.name}: llvm-dwarfdump --verify failed: "
                 f"{vres.stdout}{vres.stderr}")


def check_elf(path: Path, expect_entry=None):
    data = path.read_bytes()
    elf = parse_elf_image(data)
    if elf["e_type"] != ET_EXEC:
        fail(f"{path}: expected ET_EXEC")
    if elf["e_machine"] != EM_X86_64:
        fail(f"{path}: expected EM_X86_64")
    if elf["e_version"] != 1:
        fail(f"{path}: expected ELF version 1")
    if elf["e_phnum"] < 1:
        fail(f"{path}: no program headers")
    loads = [p for p in elf["phdrs"] if p["type"] == PT_LOAD]
    if len(loads) != 3:
        fail(f"{path}: expected 3 PT_LOAD segments, got {len(loads)}")
    if elf["e_phnum"] != 3:
        fail(f"{path}: expected 3 program headers")
    for p in elf["phdrs"]:
        if p["type"] == 3:  # PT_INTERP
            fail(f"{path}: unexpected PT_INTERP")
        if p["type"] != PT_LOAD:
            fail(f"{path}: unexpected program header type {p['type']}")
        if p["flags"] & PF_W and p["flags"] & PF_X:
            fail(f"{path}: W+X segment present")
        if p["align"] != 0x1000:
            fail(f"{path}: segment p_align != 0x1000")
        if (p["offset"] % 0x1000) != (p["vaddr"] % 0x1000):
            fail(f"{path}: p_offset != p_vaddr (mod page)")
        if p["filesz"] > p["memsz"]:
            fail(f"{path}: segment filesz exceeds memsz")
    rx, ro, rw = loads
    if rx["flags"] != (PF_R | PF_X):
        fail(f"{path}: first segment flags {rx['flags']:#x}, expected R+X")
    if ro["flags"] != PF_R:
        fail(f"{path}: second segment flags {ro['flags']:#x}, expected R-only")
    if rw["flags"] != (PF_R | PF_W):
        fail(f"{path}: third segment flags {rw['flags']:#x}, expected R+W")
    if not (rx["offset"] == 0 and rx["vaddr"] == 0x400000):
        fail(f"{path}: text segment does not start at offset/vaddr 0")
    if ro["offset"] % 0x1000 != 0 or ro["vaddr"] % 0x1000 != 0:
        fail(f"{path}: read-only segment not page aligned")
    if rw["offset"] % 0x1000 != 0 or rw["vaddr"] % 0x1000 != 0:
        fail(f"{path}: writable segment not page aligned")
    if not (rx["vaddr"] < ro["vaddr"] < rw["vaddr"]):
        fail(f"{path}: segment virtual order is not text/rodata/data")
    if not (ro["filesz"] == ro["memsz"] and ro["filesz"] > 0):
        fail(f"{path}: read-only segment empty or sparse")
    if not (rx["vaddr"] <= elf["e_entry"] < rx["vaddr"] + rx["memsz"]):
        fail(f"{path}: entry not inside R+X segment")
    if expect_entry is not None and elf["e_entry"] != expect_entry:
        fail(f"{path}: entry mismatch")
    return data, elf


def parse_kv(text: str):
    stats = {}
    for line in text.strip().splitlines():
        key, _, val = line.partition("=")
        if not key or not val:
            fail(f"bad stats line: {line!r}")
        stats[key] = int(val)
    return stats


def write_lore(path: Path, text: str):
    path.write_text(text)


def compare_case(harness: Path, src: Path, tmp: Path, name: str,
                 expected_stdout=None, expected_rc=None,
                 expected_stderr_contains=None, env=None):
    fast = tmp / f"{name}.fast"
    direct = tmp / f"{name}.direct"
    res = run([harness, "emit-both", src, fast, direct], env=env)
    if res.returncode != 0:
        fail(f"{name}: emit-both failed: {res.stderr}")
    fast.chmod(0o755)
    direct.chmod(0o755)
    check_elf(fast)
    rf = run([fast], env=env, timeout=10)
    rd = run([direct], env=env, timeout=10)
    if (rf.returncode, rf.stdout, rf.stderr) != \
       (rd.returncode, rd.stdout, rd.stderr):
        fail(f"{name}: fast/direct mismatch\n"
             f"  fast  : rc={rf.returncode} out={rf.stdout!r} "
             f"err={rf.stderr!r}\n"
             f"  direct: rc={rd.returncode} out={rd.stdout!r} "
             f"err={rd.stderr!r}")
    if expected_rc is not None and rf.returncode != expected_rc:
        fail(f"{name}: expected rc={expected_rc}, got {rf.returncode}")
    if expected_stdout is not None and rf.stdout != expected_stdout:
        fail(f"{name}: expected stdout {expected_stdout!r}, got {rf.stdout!r}")
    if expected_stderr_contains is not None and \
       expected_stderr_contains not in rf.stderr:
        fail(f"{name}: expected stderr to contain "
             f"{expected_stderr_contains!r}, got {rf.stderr!r}")
    return rf, rd


def check_templates(harness: Path):
    res = run([harness, "templates"])
    if res.returncode != 0:
        fail(f"templates command failed: {res.stderr}")
    lines = res.stdout.strip().splitlines()
    if len(lines) < 100:
        fail(f"expected a substantial template table, got {len(lines)}")
    names = {}
    for line in lines:
        parts = line.split()
        if len(parts) < 4:
            fail(f"malformed template row: {line!r}")
        idx = int(parts[0])
        names[parts[1]] = (idx, int(parts[2]), bytes(
            int(x, 16) for x in parts[3:]))
    for required in ("MOV_IMM64_RAX", "MOV_RBP_TO_RAX", "LEA_RIP_RSI",
                     "CALL_REL32", "JMP_REL32", "JE_REL32", "JAE_REL32",
                     "ADDSD_XMM0_XMM1", "DIV_RCX", "SYSCALL"):
        if required not in names:
            fail(f"template table missing {required}")
    # Pre-encoded stub with an unpatched 64-bit immediate hole.
    _, n, b = names["MOV_IMM64_RAX"]
    if n != 10 or b[:2] != b"\x48\xb8" or b[2:] != b"\x00" * 8:
        fail(f"unexpected MOV_IMM64_RAX template bytes: {b.hex()}")
    # Relative branch stub ends in a 4-byte rel32 hole.
    _, n, b = names["JMP_REL32"]
    if n != 5 or b[0] != 0xE9 or b[1:] != b"\x00" * 4:
        fail(f"unexpected JMP_REL32 template bytes: {b.hex()}")
    # SSE template is a fixed pre-encoded instruction.
    _, n, b = names["ADDSD_XMM0_XMM1"]
    if n != 4 or b != bytes.fromhex("f20f58c1"):
        fail(f"unexpected ADDSD template bytes: {b.hex()}")
    return len(lines)


def main() -> int:
    with tempfile.TemporaryDirectory(prefix="lang-fast-dev-") as td:
        tmp = Path(td)
        harness = compile_harness(tmp)
        env = dict(os.environ)
        env["LANG_STDLIB"] = str(ROOT / "stdlib")

        ntemplates = check_templates(harness)
        print(f"templates: {ntemplates} pre-encoded stubs")

        # Existing corpus fixtures: compare fast vs direct exactly.
        fixtures = [
            ("hello", ROOT / "tests/vm/hello.lore", "hello\n", 0, None),
            ("fib", ROOT / "tests/vm/fib.lore", "55\n", 0, None),
            ("exit7", ROOT / "tests/vm/exit7.lore", "", 7, None),
            ("compound", ROOT / "tests/conformance/compound_assignment.lore",
             None, None, None),
            ("defer_labeled", ROOT / "tests/conformance/defer_labeled.lore",
             "f21:41\n31:7\nd:0\n415\n", 0, None),
            ("try_coalesce", ROOT / "tests/conformance/try_coalesce_errdefer.lore",
             "-g7:!-g7:12\nd:de:12\n5:s9:3:s6\n", 0, None),
            ("drop_semantics", ROOT / "tests/conformance/drop_semantics.lore",
             "d1::t2d2:m5b5:m6m7d6:d8:t5d5:"
             "d1-d2d310:d1+d420:d1d2d31:d7", 0, None),
            ("drop_nested_aggregate",
             ROOT / "tests/conformance/drop_nested_aggregate.lore",
             "m:d1d3:c15d4d6::::d13d10d11d7d9", 0, None),
            ("drop_match_payload",
             ROOT / "tests/conformance/drop_match_payload.lore",
             "A1d11:d3B22:hd44:hd55:id713::x19d102:w8d81:"
             "d1d2d31:e3:", 0, None),
            ("drop_owner_nested",
             ROOT / "tests/conformance/drop_owner_nested.lore",
             "::Es3O2s1", 0, None),
            ("drop_partial_move",
             ROOT / "tests/conformance/drop_partial_move.lore",
             ":d2:t1d1:d4d37|:t5d5::t6d6d70|d9:d8:d11d100|", 0, None),
            ("drop_match_partial_errdefer",
             ROOT / "tests/conformance/drop_match_partial_errdefer.lore",
             ":t1d1:d23|:t3d3:d44|:t5d5:d66|t10d10!fed20|"
             "t10d10;fd20|t1d1d11d2d12d3d131|:t30d30:d318|"
             "BAd40d411|Ld50d510|rk", 0, None),
            ("drop_array_move",
             ROOT / "tests/conformance/drop_array_move.lore",
             ":t1d1:d2::t3d3:d4|:t11d11:d10:d13d12|"
             ":d23:t20d20:d21d22d24|:t31d31:d30d32d33"
             "t41d41!fed40|t41d41;fd40|"
             "t1d1Ld11Ld2d12Ld3d131|rk|", 0, None),
            ("drop_generic",
             ROOT / "tests/conformance/drop_generic.lore",
             "|t8d8|mmb6d6soki5d1", 0, None),
            ("trap_bounds", ROOT / "tests/conformance/trap_bounds.lore",
             "", 101, "[R0001]"),
            ("trap_div0", ROOT / "tests/conformance/trap_divide_by_zero.lore",
             "", 101, "[R0003]"),
            ("trap_overflow", ROOT / "tests/conformance/trap_overflow.lore",
             "", 101, "[R0002]"),
            ("trap_contract_requires",
             ROOT / "tests/conformance/trap_contract_requires.lore",
             "", 101, "[R0004]"),
            ("trap_contract_ensures",
             ROOT / "tests/conformance/trap_contract_ensures.lore",
             "", 101, "[R0004]"),
            ("contract_ok", ROOT / "tests/conformance/contract_runtime_ok.lore",
             "", 0, None),
            ("loops_rec", ROOT / "tests/stdlib/idioms_loops_recursion.lore",
             "55\n120\n43\n", 0, None),
            ("struct", ROOT / "tests/stdlib/idioms_struct.lore",
             "10\n14\n", 0, None),
            ("arrays_str", ROOT / "tests/stdlib/idioms_arrays_strings.lore",
             "30\n9\n37\n", 0, None),
            ("enum_match", ROOT / "tests/stdlib/idioms_enum_match.lore",
             "10\n200\n", 0, None),
            ("payload_patterns",
             ROOT / "tests/conformance/payload_patterns.lore",
             "41\n100\n12\n3\n70\n", 0, None),
            ("generics",
             ROOT / "tests/conformance/generics.lore",
             "11\n27\n31\n120\n", 0, None),
            ("traits",
             ROOT / "tests/conformance/traits_impls.lore",
             "6:60:6:9:20\n", 0, None),
            ("string_patterns",
             ROOT / "tests/conformance/string_patterns.lore",
             "1\n2\n7\n1\n5\n1\n", 0, None),
            ("prelude", ROOT / "tests/stdlib/driver_prelude.lore",
             "4\ntrue\nfalse\n", 0, None),
            ("math_f64", ROOT / "tests/stdlib/driver_math.lore",
             None, 0, None),
        ]
        for name, path, out, rc, err in fixtures:
            compare_case(harness, path, tmp, name, out, rc, err, env=env)
            print(f"parity: {name}: OK")

        # View runtime safety parity: read-only mutation and dangling views
        # trap deterministically (compile-time ownership is bypassed by the
        # harness IR path to exercise the native runtime defense).
        view_trap_sources = {
            "view_ro": (
                "fn main() -> i32 {\n"
                "  i32 x = 1;\n"
                "  view i32 v = &x;\n"
                "  *v = 2;\n"
                "  return 0;\n"
                "}\n",
                "R0008",
            ),
            "view_dangle_local": (
                "fn bad() -> view i32 {\n"
                "  i32 x = 1;\n"
                "  return &x;\n"
                "}\n"
                "fn main() -> i32 {\n"
                "  view i32 v = bad();\n"
                "  print_i32(*v);\n"
                "  return 0;\n"
                "}\n",
                "R0007",
            ),
            "view_dangle_box": (
                "fn main() -> i32 {\n"
                "  Box[i32] b = box(7);\n"
                "  view i32 v = &*b;\n"
                "  box_free(b);\n"
                "  print_i32(*v);\n"
                "  return 0;\n"
                "}\n",
                "R0007",
            ),
        }
        for name, (text, code) in view_trap_sources.items():
            src = tmp / f"{name}.lore"
            write_lore(src, text)
            compare_case(harness, src, tmp, name, "", 101, code, env=env)
            print(f"parity: {name}: OK")

        # Generated sources cover branchy arithmetic/loops, stack-spilled
        # integer/f64/mixed calls, and f64 comparisons/casts.
        arg_src = tmp / "args.lore"
        write_lore(arg_src, """
fn sum10(a: i32, b: i32, c: i32, d: i32, e: i32,
         f: i32, g: i32, h: i32, i: i32, j: i32) -> i32 {
  return a + b + c + d + e + f + g + h + i + j;
}
fn sumf10(a: f64, b: f64, c: f64, d: f64, e: f64,
          f: f64, g: f64, h: f64, i: f64, j: f64) -> f64 {
  return a + b + c + d + e + f + g + h + i + j;
}
fn mixed(a: f64, b: i32, c: f64, d: i32, e: f64, f: i32,
         g: f64, h: i32, i: f64, j: i32, k: f64, l: i32,
         m: f64, n: i32) -> i32 {
  f64 s = a + c + e + g + i + k + m;
  i32 t = b + d + f + h + j + l + n;
  return (s as i32) + t;
}
fn main() -> i32 {
  print_i32(sum10(1, 2, 3, 4, 5, 6, 7, 8, 9, 10));
  print_nl();
  print_i32(sumf10(1.0, 2.0, 3.0, 4.0, 5.0, 6.0, 7.0, 8.0, 9.0, 10.0) as i32);
  print_nl();
  print_i32(mixed(1.0, 1, 2.0, 2, 3.0, 3, 4.0, 4,
                  5.0, 5, 6.0, 6, 7.0, 7));
  print_nl();
  return 0;
}
""")
        compare_case(harness, arg_src, tmp, "args", "55\n55\n56\n", 0, None,
                     env=env)
        print("parity: stack_spills_f64: OK")

        f64_src = tmp / "f64.lore"
        write_lore(f64_src, """
fn main() -> i32 {
  f64 x = 1.5;
  f64 y = 2.5;
  f64 z = x + y * 2.0;
  print_bool(z == 6.5);
  print_nl();
  print_bool(z != 6.5);
  print_nl();
  print_bool(x < y);
  print_nl();
  print_bool(x > y);
  print_nl();
  print_bool(-x < 0.0);
  print_nl();
  print_i32(z as i32);
  print_nl();
  print_i32(3 << 4);
  print_nl();
  print_i32(-7 / 2);
  print_nl();
  print_i32(-7 % 2);
  print_nl();
  i32 acc = 0;
  i32 i = 0;
  while i < 10 {
    if (i % 2) == 0 {
      acc = acc + i;
    } else {
      acc = acc - 1;
    }
    i = i + 1;
  }
  print_i32(acc);
  print_nl();
  return 0;
}
""")
        compare_case(harness, f64_src, tmp, "f64",
                     "true\nfalse\ntrue\nfalse\ntrue\n6\n48\n-3\n-1\n15\n",
                     0, None, env=env)
        print("parity: f64_branches_arith: OK")

        # Immediate-operand peephole parity across signed/unsigned widths,
        # arithmetic/bitwise/shift ops, comparisons and large constants that
        # must fall back to the register path.
        imm_src = tmp / "imm_ops.lore"
        write_lore(imm_src, """fn main() -> i32 {
  i32 a = -7;
  i32 b = a + 3;
  i32 c = a - 3;
  i32 d = a * 3;
  i32 e = a & 15;
  i32 f = a | 16;
  i32 g = a ^ 7;
  i32 h = a << 2;
  i32 i = a >> 2;
  print_i32(b); print_nl();
  print_i32(c); print_nl();
  print_i32(d); print_nl();
  print_i32(e); print_nl();
  print_i32(f); print_nl();
  print_i32(g); print_nl();
  print_i32(h); print_nl();
  print_i32(i); print_nl();
  print_bool(a < 0); print_nl();
  print_bool(a == -7); print_nl();
  print_bool(a > 100); print_nl();
  i64 x = 1000000000000i64;
  i64 y = x + 12345i64;
  i64 z = y * -2i64;
  print_i64(z); print_nl();
  u32 u = 4294967295u32;
  u32 v = u + 5u32;
  u32 w = u >> 4u32;
  print_u32(v); print_nl();
  print_u32(w); print_nl();
  u32 t = 3u32;
  u32 t2 = t << 31u32;
  print_u64(t2 as u64); print_nl();
  u64 q = 18446744073709551615u64;
  u64 r = q - 1u64;
  print_u64(r); print_nl();
  return 0;
}
""")
        compare_case(harness, imm_src, tmp, "imm_ops",
                     "-4\n-10\n-21\n9\n-7\n-2\n-28\n-2\n"
                     "true\ntrue\nfalse\n-2000000024690\n"
                     "4\n268435455\n2147483648\n18446744073709551614\n",
                     0, None, env=env)
        imstats = run([harness, "stats", imm_src], env=env)
        if imstats.returncode != 0:
            fail(f"imm_ops stats failed: {imstats.stderr}")
        imkv = parse_kv(imstats.stdout)
        if imkv["peephole_immediates"] <= 0:
            fail(f"imm_ops did not trigger immediate peephole: {imkv}")
        print("parity: immediate_peephole: OK")

        # Four-register straight-line operand cache: six-local call argument
        # setup exercises RAX/RDX/R8/R9 caching with direct moves and no
        # spills, preserving fast/direct execution and deterministic stats.
        regcache_src = tmp / "regcache.lore"
        write_lore(regcache_src, """fn sum6(a: i32, b: i32, c: i32, d: i32, e: i32, f: i32) -> i32 {
  return a + b + c + d + e + f;
}
fn main() -> i32 {
  i32 a = 1; i32 b = 2; i32 c = 3; i32 d = 4; i32 e = 5; i32 f = 6;
  i32 r = sum6(a, b, c, d, e, f);
  print_i32(r);
  print_nl();
  return 0;
}
""")
        compare_case(harness, regcache_src, tmp, "regcache", "21\n", 0, None,
                     env=env)
        rgstats = run([harness, "stats", regcache_src], env=env)
        if rgstats.returncode != 0:
            fail(f"regcache stats failed: {rgstats.stderr}")
        rgkv = parse_kv(rgstats.stdout)
        if rgkv["extra_register_writes"] <= 0 or \
           rgkv["extra_register_reads"] <= 0:
            fail(f"regcache did not exercise R8/R9 cache: {rgkv}")
        if rgkv["extra_register_spills"] != 0:
            fail(f"regcache unexpectedly spilled extras: {rgkv}")
        print("parity: register_cache_r8_r9: OK")

        # Cross-block local-variable register allocation: loop-carried locals
        # are pinned into callee-saved/caller-saved homes across branches and
        # joins, caller-saved pins spill/reload around calls, and early returns
        # through the shared epilogue still restore callee-saved registers.
        localreg_src = tmp / "localreg.lore"
        write_lore(localreg_src, """extern "lang" fn print_i32(x: i32);
extern "lang" fn print_nl();
fn twice(x: i32) -> i32 {
  return x * 2 + 1;
}
fn work(n: i32) -> i32 {
  i32 a = 1;
  i32 b = 2;
  i32 c = 3;
  i32 d = 4;
  i32 i = 0;
  while i < n {
    a = a + i;
    b = b + a;
    c = c + b;
    d = d + c;
    a = twice(a);
    b = twice(b);
    i = i + 1;
  }
  return a * 3 + b * 5 + c * 7 + d * 11;
}
fn early(n: i32) -> i32 {
  i32 i = 0;
  i32 acc = 7;
  while i < n {
    acc = acc + i;
    i = i + 1;
    if i == 4 {
      acc = acc + 100;
      return acc;
    }
  }
  return acc;
}
fn main() -> i32 {
  print_i32(work(1));
  print_nl();
  print_i32(work(7));
  print_nl();
  print_i32(early(10));
  print_nl();
  print_i32(early(3));
  print_nl();
  return 0;
}
""")
        compare_case(harness, localreg_src, tmp, "localreg",
                     "196\n79103\n113\n10\n", 0, None, env=env)
        lrstats = run([harness, "stats", localreg_src], env=env)
        if lrstats.returncode != 0:
            fail(f"localreg stats failed: {lrstats.stderr}")
        lrkv = parse_kv(lrstats.stdout)
        for req in ("local_register_pins", "local_register_loads",
                    "local_register_stores", "local_register_spills",
                    "local_register_reloads"):
            if req not in lrkv:
                fail(f"localreg stats missing {req}")
        if lrkv["local_register_pins"] <= 0 or \
           lrkv["local_register_loads"] <= 0 or \
           lrkv["local_register_stores"] <= 0:
            fail(f"cross-block local allocation did not trigger: {lrkv}")
        if lrkv["local_register_spills"] <= 0 or \
           lrkv["local_register_reloads"] <= 0:
            fail(f"caller-saved pin spill/reload did not trigger: {lrkv}")
        print("parity: cross_block_locals: OK")

        # Interference-graph local coloring: disjoint live ranges reuse colors
        # so more than four locals are pinned in one function, copy-related
        # non-interfering locals coalesce, and the colored homes preserve
        # fast/direct parity and deterministic stats.
        graphcol_src = tmp / "graphcol.lore"
        write_lore(graphcol_src, """extern "lang" fn print_i32(x: i32);
extern "lang" fn print_nl();
fn two_loops(n: i32) -> i32 {
  i32 a = 1;
  i32 b = 2;
  i32 c = 3;
  i32 d = 4;
  i32 i = 0;
  while i < n {
    a = a + i;
    b = b + a;
    c = c + b;
    d = d + c;
    i = i + 1;
  }
  i32 s = a + b + c + d;
  i32 e = 5;
  i32 f = 6;
  i32 g = 7;
  i32 k = 8;
  i32 j = 0;
  while j < n {
    e = e + j;
    f = f + e;
    g = g + f;
    k = k + g;
    j = j + 1;
  }
  return s + e + f + g + k;
}
fn copies(n: i32) -> i32 {
  i32 x = 0;
  i32 y = 0;
  i32 m = 0;
  i32 acc = 0;
  while m < n {
    y = m + 1;
    x = y;
    acc = acc + x;
    m = m + 1;
  }
  return acc;
}
fn main() -> i32 {
  print_i32(two_loops(3));
  print_nl();
  print_i32(copies(7));
  print_nl();
  return 0;
}
""")
        compare_case(harness, graphcol_src, tmp, "graphcol",
                     "288\n28\n", 0, None, env=env)
        gcstats = run([harness, "stats", graphcol_src], env=env)
        if gcstats.returncode != 0:
            fail(f"graphcol stats failed: {gcstats.stderr}")
        gckv = parse_kv(gcstats.stdout)
        gcstats2 = run([harness, "stats", graphcol_src], env=env)
        if gcstats2.stdout != gcstats.stdout:
            fail("graphcol stats not deterministic")
        if int(gckv["local_register_pins"]) <= 4:
            fail(f"graph coloring did not reuse colors: {gckv}")
        if int(gckv["local_register_graph_nodes"]) <= 0 or \
           int(gckv["local_register_graph_edges"]) <= 0:
            fail(f"interference graph not built: {gckv}")
        if int(gckv["local_register_coalesces"]) <= 0:
            fail(f"copy coalescing did not trigger: {gckv}")
        if int(gckv["local_register_moves_elided"]) <= 0:
            fail(f"coalesced copy was not elided: {gckv}")
        print("parity: local_graph_coloring: OK")

        # Constant rematerialisation: operand-stack constants live across a
        # call are recomputed from their immediate at every use instead of
        # occupying a callee-saved register or a frame slot, preserving
        # fast/direct execution parity and deterministic stats.
        remat_src = tmp / "remat.lore"
        write_lore(remat_src, """extern "lang" fn print_i32(x: i32);
extern "lang" fn print_nl();
fn bump(x: i32) -> i32 { return x + 1; }
fn main() -> i32 {
  print_i32(40 + bump(2));
  print_nl();
  print_i32(bump(3) + 100);
  print_nl();
  print_i32(7 + bump(3) + bump(4));
  print_nl();
  return 0;
}
""")
        compare_case(harness, remat_src, tmp, "remat", "43\n104\n16\n", 0,
                     None, env=env)
        rmstats = run([harness, "stats", remat_src], env=env)
        if rmstats.returncode != 0:
            fail(f"remat stats failed: {rmstats.stderr}")
        rmstats2 = run([harness, "stats", remat_src], env=env)
        if rmstats2.stdout != rmstats.stdout:
            fail("remat stats not deterministic")
        rmkv = parse_kv(rmstats.stdout)
        if int(rmkv["rematerialized_constants"]) <= 0 or \
           int(rmkv["rematerialized_reads"]) <= 0:
            fail(f"constant rematerialisation did not trigger: {rmkv}")
        if int(rmkv["rematerialized_reads"]) != \
           int(rmkv["rematerialized_constants"]):
            fail(f"remat records/reads unbalanced: {rmkv}")
        if int(rmkv["slot_stores"]) != 0 or int(rmkv["slot_loads"]) != 0:
            fail(f"rematerialised constants still hit the frame: {rmkv}")
        print("parity: constant_rematerialization: OK")

        # Compact (no-section-table) fast executables: the section header
        # table, symbol/string tables and all DWARF/unwind metadata are
        # omitted, .rodata is folded into the R+X text segment and an
        # all-zero writable region becomes NOBITS, so a freestanding hello
        # meets the 4 KiB page budget while staying W^X and deterministic.
        compact_hello = tmp / "compact_hello"
        cres = run([harness, "emit-fast-compact",
                    ROOT / "tests/vm/hello.lore", compact_hello], env=env)
        if cres.returncode != 0:
            fail(f"compact hello emit failed: {cres.stderr}")
        cstat = run([harness, "stats-compact", ROOT / "tests/vm/hello.lore"],
                    env=env)
        if cstat.returncode != 0:
            fail(f"stats-compact failed: {cstat.stderr}")
        ckv = parse_kv(cstat.stdout)
        if ckv["compact_image"] != 1:
            fail(f"compact stats did not flag compact_image=1: {ckv}")
        for key in ("debug_line_bytes", "debug_info_bytes",
                    "debug_abbrev_bytes", "debug_str_bytes",
                    "eh_frame_bytes", "debug_rows"):
            if ckv[key] != 0:
                fail(f"compact image kept {key}={ckv[key]}")
        if ckv["image_bytes"] > 4096:
            fail(f"compact hello exceeds the 4 KiB budget: {ckv}")
        cdata = compact_hello.read_bytes()
        if len(cdata) != ckv["image_bytes"]:
            fail("compact stats image_bytes mismatch")
        celf = parse_elf_image(cdata)
        if celf["e_shoff"] != 0 or celf["e_shnum"] != 0 or \
           celf["e_shstrndx"] != 0:
            fail("compact executable still carries a section header table")
        if celf["e_phnum"] != len(celf["phdrs"]):
            fail("compact e_phnum mismatch")
        cloads = [p for p in celf["phdrs"] if p["type"] == PT_LOAD]
        if len(cloads) != celf["e_phnum"]:
            fail("compact image has a non-PT_LOAD program header")
        for p in celf["phdrs"]:
            if p["flags"] & PF_W and p["flags"] & PF_X:
                fail("compact image has a W+X segment")
            if p["align"] != 0x1000:
                fail("compact segment p_align != 0x1000")
            if (p["offset"] % 0x1000) != (p["vaddr"] % 0x1000):
                fail("compact p_offset != p_vaddr (mod page)")
            if p["filesz"] > p["memsz"]:
                fail("compact segment filesz exceeds memsz")
        if len(cloads) != 2:
            fail(f"compact hello expected 2 PT_LOADs, got {len(cloads)}")
        if cloads[0]["flags"] != (PF_R | PF_X):
            fail("compact text segment is not R+X")
        if cloads[1]["flags"] != (PF_R | PF_W):
            fail("compact writable segment is not R+W")
        if cloads[1]["filesz"] != 0 or cloads[1]["memsz"] <= 0:
            fail("compact hello writable segment should be NOBITS but mapped")
        if not (cloads[0]["vaddr"] <= celf["e_entry"] <
                cloads[0]["vaddr"] + cloads[0]["memsz"]):
            fail("compact entry not inside the R+X segment")
        if b"hello" not in cdata[:cloads[0]["filesz"]]:
            fail("compact .rodata not folded into the text segment")
        if ckv["data_offset"] != cloads[1]["vaddr"] - 0x400000:
            fail("compact stats data_offset mismatch")
        compact_hello2 = tmp / "compact_hello2"
        run([harness, "emit-fast-compact", ROOT / "tests/vm/hello.lore",
             compact_hello2], env=env)
        if compact_hello2.read_bytes() != cdata:
            fail("compact executable is not byte-deterministic")
        compact_hello.chmod(0o755)
        chres = run([compact_hello], env=env, timeout=10)
        if chres.returncode != 0 or chres.stdout != "hello\n":
            fail(f"compact hello run failed: rc={chres.returncode} "
                 f"out={chres.stdout!r} err={chres.stderr!r}")
        # Compact images preserve trap parity: fib, exit status and the
        # bounds/divide-by-zero traps match the direct backend.
        for cname in ("fib", "exit7", "divzero", "trap_bounds"):
            csrc = ROOT / "tests" / "vm" / f"{cname}.lore"
            cfast = tmp / f"{cname}.compact"
            cdst = tmp / f"{cname}.compact.direct"
            c1 = run([harness, "emit-fast-compact", csrc, cfast], env=env)
            c2 = run([harness, "emit-direct", csrc, cdst], env=env)
            if c1.returncode != 0 or c2.returncode != 0:
                fail(f"compact {cname} emit failed: {c1.stderr}{c2.stderr}")
            cfast.chmod(0o755)
            cdst.chmod(0o755)
            r1 = run([cfast], env=env, timeout=10)
            r2 = run([cdst], env=env, timeout=10)
            if (r1.returncode, r1.stdout, r1.stderr) != \
               (r2.returncode, r2.stdout, r2.stderr):
                fail(f"compact {cname} parity mismatch: "
                     f"compact={r1.returncode},{r1.stdout!r},{r1.stderr!r} "
                     f"direct={r2.returncode},{r2.stdout!r},{r2.stderr!r}")
        # Mixed strings/globals/arrays compact program stays inside one page
        # of text+rodata and matches the direct backend.
        compact_src = tmp / "compact_mix.lore"
        write_lore(compact_src, """global counter: i32 = 0;
fn main() -> i32 {
  str s = "compact";
  str t = s + "+strings";
  i32 i = 0;
  while i < 4 {
    counter = counter + i;
    i = i + 1;
  }
  print_str(t);
  print_nl();
  print_i32(counter);
  print_nl();
  i32[4] a = [1,2,3,4];
  print_i32(a[2]);
  print_nl();
  return 0;
}
""")
        mix_direct = tmp / "compact_mix.direct"
        mix_compact = tmp / "compact_mix.compact"
        m1 = run([harness, "emit-fast-compact", compact_src, mix_compact],
                 env=env)
        m2 = run([harness, "emit-direct", compact_src, mix_direct], env=env)
        if m1.returncode != 0 or m2.returncode != 0:
            fail(f"compact_mix emit failed: {m1.stderr}{m2.stderr}")
        mix_compact.chmod(0o755)
        mix_direct.chmod(0o755)
        mf = run([mix_compact], env=env, timeout=10)
        md = run([mix_direct], env=env, timeout=10)
        if (mf.returncode, mf.stdout, mf.stderr) != \
           (md.returncode, md.stdout, md.stderr):
            fail(f"compact/direct mismatch: compact={mf.returncode},"
                 f"{mf.stdout!r} direct={md.returncode},{md.stdout!r}")
        if mf.stdout != "compact+strings\n6\n3\n":
            fail(f"unexpected compact_mix output: {mf.stdout!r}")
        mix_stats = run([harness, "stats-compact", compact_src], env=env)
        if mix_stats.returncode != 0:
            fail(f"stats-compact compact_mix failed: {mix_stats.stderr}")
        mkv = parse_kv(mix_stats.stdout)
        if mkv["compact_image"] != 1 or mkv["image_bytes"] > 4096:
            fail(f"compact_mix exceeds the 4 KiB budget: {mkv}")
        if mkv["bss_bytes"] <= 0:
            fail(f"compact_mix should keep NOBITS globals: {mkv}")
        print("compact no-section-table executables: OK")

        # Writable globals live in .bss (NOBITS) inside the R+W segment and
        # remain readable/writable at runtime; allocator state uses .data.
        globals_src = tmp / "globals.lore"
        write_lore(globals_src, """global counter: i32 = 0;
fn bump(x: i32) -> i32 {
  counter = counter + x;
  return counter;
}
fn main() -> i32 {
  print_i32(bump(3));
  print_nl();
  print_i32(counter);
  print_nl();
  return 0;
}
""")
        compare_case(harness, globals_src, tmp, "globals", "3\n3\n", 0,
                     None, env=env)
        globals_fast = tmp / "globals.fast"
        globals_data, globals_elf = check_elf(globals_fast)
        gsecs = parse_sections(globals_fast)
        for sec in (".text", ".rodata", ".data", ".bss", ".symtab",
                    ".strtab", ".debug_line", ".debug_info",
                    ".debug_abbrev", ".debug_str", ".eh_frame",
                    ".eh_frame_hdr", ".shstrtab"):
            if sec not in gsecs:
                fail(f"globals executable missing {sec} section")
        if gsecs[".bss"]["type"] != SHT_NOBITS:
            fail("globals .bss is not SHT_NOBITS")
        if gsecs[".bss"]["flags"] != (SHF_ALLOC | SHF_WRITE):
            fail(f"globals .bss flags {gsecs['.bss']['flags']:#x}")
        if gsecs[".bss"]["size"] <= 0:
            fail("globals .bss unexpectedly empty")
        if gsecs[".data"]["flags"] != (SHF_ALLOC | SHF_WRITE):
            fail(f"globals .data flags {gsecs['.data']['flags']:#x}")
        if gsecs[".rodata"]["flags"] != SHF_ALLOC:
            fail(f"globals .rodata flags {gsecs['.rodata']['flags']:#x}")
        rw_seg = [p for p in globals_elf["phdrs"] if p["type"] == PT_LOAD][2]
        if rw_seg["filesz"] != gsecs[".data"]["size"]:
            fail("globals .data size does not match RW p_filesz")
        if rw_seg["memsz"] < rw_seg["filesz"] + gsecs[".bss"]["size"]:
            fail("globals RW p_memsz does not cover .data + .bss")
        if rw_seg["memsz"] <= rw_seg["filesz"]:
            fail("globals .bss was not represented as p_memsz - p_filesz")
        # The string literal lives in the read-only segment, not RW data.
        ro_seg = [p for p in globals_elf["phdrs"] if p["type"] == PT_LOAD][1]
        ro_bytes = globals_data[ro_seg["offset"]:
                                 ro_seg["offset"] + ro_seg["filesz"]]
        if b"true" not in ro_bytes or b"false" not in ro_bytes:
            fail("read-only literals missing from R-only .rodata segment")
        check_executable_debug(globals_fast, gsecs, ("bump", "main"),
                               globals_src.name)
        print("parity: globals_bss: OK")

        # Statistics and patched machine code sanity.
        stats = run([harness, "stats", ROOT / "tests/vm/fib.lore"], env=env)
        if stats.returncode != 0:
            fail(f"stats failed: {stats.stderr}")
        kv = parse_kv(stats.stdout)
        for required in ("templates", "template_copies", "patched_sites",
                         "code_bytes", "rodata_bytes", "data_bytes",
                         "bss_bytes", "image_bytes",
                         "functions", "labels", "call_sites", "trap_sites",
                         "debug_line_bytes", "debug_info_bytes",
                         "debug_abbrev_bytes", "debug_str_bytes",
                         "debug_loc_bytes", "eh_frame_bytes", "debug_rows",
                         "accumulator_writes", "accumulator_reads",
                         "peephole_immediates", "fused_compare_branches",
                         "fused_load_op_stores", "fused_local_copies",
                         "callee_register_writes", "callee_register_reads",
                         "callee_register_preserves",
                         "callee_register_spills",
                         "rematerialized_constants",
                         "rematerialized_reads",
                         "slot_stores", "slot_loads", "slot_stores_elided",
                         "entry_vaddr", "code_offset", "rodata_offset",
                         "data_offset"):
            if required not in kv:
                fail(f"stats missing {required}")
        if kv["templates"] != ntemplates:
            fail("stats template count mismatch")
        if kv["template_copies"] <= 0 or kv["patched_sites"] <= 0:
            fail(f"expected template copies/patches, got {kv}")
        if kv["patched_sites"] > kv["template_copies"]:
            fail("patched sites exceed template copies")
        # Accumulator/register reuse must actually elide stack slot traffic
        # and reduce the pre-accumulator fib template-copy count (312).
        if kv["accumulator_writes"] <= 0 or kv["accumulator_reads"] <= 0:
            fail(f"accumulator lowering did not trigger: {kv}")
        if kv["template_copies"] >= 473:
            fail(f"accumulator lowering did not reduce template copies: "
                 f"{kv['template_copies']} >= 473")
        # Immediate-operand peephole must trigger on fib (constant compares
        # and subtracts) and cut copies below the pre-peephole 307 baseline.
        if kv["peephole_immediates"] <= 0:
            fail(f"immediate peephole did not trigger: {kv}")
        if kv["template_copies"] >= 468:
            fail(f"peephole lowering did not reduce template copies: "
                 f"{kv['template_copies']} >= 468")
        # Fused compare/branch + liveness/RDX slot traffic must lower fib
        # further, below the pre-fusion 304 copies.
        if kv["fused_compare_branches"] <= 0:
            fail(f"fused compare-branch did not trigger on fib: {kv}")
        if kv["template_copies"] >= 465:
            fail(f"fused/liveness lowering did not reduce template copies: "
                 f"{kv['template_copies']} >= 465")
        # fib(n-1) is live across the second recursive call: the liveness
        # allocator preserves it in a callee-saved register instead of a
        # frame spill, eliminating fib's remaining slot store/load traffic
        # while restoring it on the early-return path.
        if kv["callee_register_writes"] <= 0 or \
           kv["callee_register_preserves"] <= 0:
            fail(f"callee-saved allocator did not preserve across call: {kv}")
        if kv["slot_stores"] != 0 or kv["slot_loads"] != 0:
            fail(f"fib should have zero slot traffic after callee-saved "
                 f"allocation, got stores={kv['slot_stores']} "
                 f"loads={kv['slot_loads']}")
        if kv["functions"] < 2:
            fail(f"expected at least fib and main, got {kv['functions']}")
        if kv["call_sites"] < 1:
            fail("expected call sites in fib program")
        if kv["trap_sites"] != 7:
            fail(f"expected 7 trap blocks, got {kv['trap_sites']}")
        if kv["image_bytes"] <= kv["code_bytes"] or kv["code_bytes"] <= 0:
            fail("implausible code/image sizes")
        if kv["rodata_bytes"] <= 0 or kv["data_bytes"] <= 0:
            fail(f"expected non-empty .rodata/.data, got {kv}")
        if kv["rodata_offset"] != 0x1000 or kv["data_offset"] != 0x2000:
            fail(f"unexpected segment offsets: {kv}")
        if kv["debug_line_bytes"] <= 0 or kv["debug_rows"] <= 0:
            fail(f"expected non-empty .debug_line metadata, got {kv}")
        if kv["debug_rows"] > kv["code_bytes"]:
            fail("implausible debug row count")
        for key in ("debug_info_bytes", "debug_abbrev_bytes",
                    "debug_str_bytes", "eh_frame_bytes"):
            if kv[key] <= 0:
                fail(f"expected non-empty {key} metadata, got {kv}")

        fib_fast = tmp / "fib.fast"
        res = run([harness, "emit-fast", ROOT / "tests/vm/fib.lore",
                   fib_fast], env=env)
        if res.returncode != 0:
            fail(f"emit-fast fib failed: {res.stderr}")
        data, elf = check_elf(fib_fast, expect_entry=kv["entry_vaddr"])
        if (elf["e_entry"] - 0x400000) != kv["entry_vaddr"] - 0x400000:
            fail("entry address layout mismatch")
        entry_off = kv["entry_vaddr"] - 0x400000
        expected_head = bytes.fromhex("31ed4881e4f0ffffff")
        if data[entry_off:entry_off + len(expected_head)] != expected_head:
            fail("_start entry does not start with the expected template bytes")
        # Section metadata: separated .rodata/.data/.bss plus .debug_line and
        # symbol/string tables, with flags matching their segment permissions.
        fib_secs = parse_sections(fib_fast)
        for sec in (".text", ".rodata", ".data", ".bss", ".symtab",
                    ".strtab", ".debug_line", ".debug_info",
                    ".debug_abbrev", ".debug_str", ".eh_frame",
                    ".eh_frame_hdr", ".shstrtab"):
            if sec not in fib_secs:
                fail(f"fib executable missing {sec} section")
        if fib_secs[".text"]["size"] != kv["code_bytes"]:
            fail("stats .text size mismatch")
        if fib_secs[".rodata"]["size"] != kv["rodata_bytes"]:
            fail("stats .rodata size mismatch")
        if fib_secs[".data"]["size"] != kv["data_bytes"]:
            fail("stats .data size mismatch")
        if fib_secs[".bss"]["size"] != kv["bss_bytes"]:
            fail("stats .bss size mismatch")
        if fib_secs[".debug_line"]["size"] != kv["debug_line_bytes"]:
            fail("stats .debug_line size mismatch")
        for sec, key in ((".debug_info", "debug_info_bytes"),
                         (".debug_abbrev", "debug_abbrev_bytes"),
                         (".debug_str", "debug_str_bytes"),
                         (".eh_frame", "eh_frame_bytes")):
            if fib_secs[sec]["size"] != kv[key]:
                fail(f"stats {sec} size mismatch")
        if fib_secs[".text"]["flags"] != (SHF_ALLOC | SHF_EXECINSTR):
            fail("fib .text flags are not AX")
        if fib_secs[".rodata"]["flags"] != SHF_ALLOC:
            fail("fib .rodata flags are not alloc-only")
        if fib_secs[".rodata"]["type"] != SHT_PROGBITS:
            fail("fib .rodata is not PROGBITS")
        if fib_secs[".data"]["flags"] != (SHF_ALLOC | SHF_WRITE):
            fail("fib .data flags are not WA")
        if fib_secs[".bss"]["flags"] != (SHF_ALLOC | SHF_WRITE):
            fail("fib .bss flags are not WA")
        if fib_secs[".bss"]["type"] != SHT_NOBITS:
            fail("fib .bss is not NOBITS")
        loads = [p for p in elf["phdrs"] if p["type"] == PT_LOAD]
        rx, ro, rw = loads
        if fib_secs[".rodata"]["addr"] != ro["vaddr"] or \
           fib_secs[".rodata"]["offset"] != ro["offset"]:
            fail("fib .rodata not mapped by the R-only segment")
        if fib_secs[".data"]["addr"] != rw["vaddr"] or \
           fib_secs[".data"]["offset"] != rw["offset"]:
            fail("fib .data not mapped by the R+W segment")
        if fib_secs[".bss"]["size"] > 0:
            if not (rw["vaddr"] <= fib_secs[".bss"]["addr"] <
                    rw["vaddr"] + rw["memsz"]):
                fail("fib .bss not mapped by the R+W segment")
        elif not (rw["vaddr"] <= fib_secs[".bss"]["addr"] <=
                  rw["vaddr"] + rw["memsz"]):
            fail("fib empty .bss address outside R+W segment")
        if rw["filesz"] != fib_secs[".data"]["size"]:
            fail("fib RW p_filesz does not match .data size")
        # Read-only strings/messages must be file-backed in the R segment and
        # absent from the writable data bytes.
        ro_bytes = data[ro["offset"]:ro["offset"] + ro["filesz"]]
        rw_data = data[rw["offset"]:rw["offset"] + rw["filesz"]]
        for blob in (b"lang: runtime error [R0001]",
                     b"lang: runtime error [R0002]",
                     b"lang: runtime error [R0003]",
                     b"lang: runtime error [R0004]",
                     b"lang: runtime error", b"true", b"false"):
            if blob not in ro_bytes:
                fail(f"read-only literal missing from .rodata: {blob!r}")
        if b"R0001" in rw_data or b"true" in rw_data or \
           b"false" in rw_data:
            fail("read-only literals leaked into writable .data")
        if any(b != 0 for b in rw_data):
            fail("writable .data unexpectedly contains non-zero bytes")
        symres = run(["readelf", "-s", str(fib_fast)])
        if symres.returncode != 0 or "main" not in symres.stdout or \
           "_start" not in symres.stdout:
            fail(f"symbol table missing main/_start: {symres.stdout}")
        text_addr = fib_secs[".text"]["addr"]
        text_size = fib_secs[".text"]["size"]
        dec = decoded_lines(fib_fast)
        raw = raw_lines(fib_fast)
        if "fib.lore" not in dec:
            fail(f"missing leaf filename in .debug_line:\n{dec}")
        if str(ROOT) in dec or str(ROOT) in raw:
            fail("absolute host path leaked into .debug_line")
        if "tests/vm" in raw:
            fail(f"absolute source path was not reduced to leaf:\n{raw}")
        frows = parse_decoded_rows(dec)
        if not frows:
            fail("no decoded rows in fib .debug_line")
        flines = {tok for tok, _a in frows if tok != "-"}
        for want in ("2", "3", "7", "8", "9"):
            if want not in flines:
                fail(f"fib .debug_line missing line {want}: {sorted(flines)}")
        for tok, a in frows:
            if tok == "-":
                if a > text_addr + text_size:
                    fail(f"fib sequence end {a:#x} exceeds .text end")
            elif not (text_addr <= a < text_addr + text_size):
                fail(f"fib debug row {a:#x} outside .text")
        check_executable_debug(fib_fast, fib_secs, ("fib", "main"),
                               "fib.lore")

        # exit7 pushes immediate 7 via the patched MOV_IMM64_RAX stub.
        exit7_fast = tmp / "exit7.fast"
        res = run([harness, "emit-fast", ROOT / "tests/vm/exit7.lore",
                   exit7_fast], env=env)
        if res.returncode != 0:
            fail(f"emit-fast exit7 failed: {res.stderr}")
        ex_data, _ = check_elf(exit7_fast)
        patched_imm7 = bytes.fromhex("48b80700000000000000")
        if patched_imm7 not in ex_data:
            fail("patched MOV_IMM64_RAX $7 stub not found in exit7 image")

        # Zero-code instructions and unreachable tails must not create
        # debug rows; sequence ends are clamped to .text, and source paths
        # follow the shared relative-normalized / absolute-leaf policy.
        edge_fast = tmp / "debug_edge.fast"
        res = run([harness, "debug-edge", edge_fast], env=env)
        if res.returncode != 0:
            fail(f"debug-edge emit failed: {res.stderr}")
        check_elf(edge_fast)
        edge_secs = parse_sections(edge_fast)
        et_addr = edge_secs[".text"]["addr"]
        et_size = edge_secs[".text"]["size"]
        edec = decoded_lines(edge_fast)
        eraw = raw_lines(edge_fast)
        if "debug_edge.lore" not in edec or "src" not in eraw or \
           "samples" in eraw:
            fail(f"relative path normalization mismatch:\n{eraw}")
        erows = parse_decoded_rows(edec)
        elines = {tok for tok, _a in erows if tok != "-"}
        for present in ("10", "14"):
            if present not in elines:
                fail(f"debug-edge missing line {present}:\n{edec}")
        for absent in ("11", "12", "13", "90", "91", "92"):
            if absent in elines:
                fail(f"debug-edge emitted zero-code line {absent}:\n{edec}")
        prev = None
        eends = []
        eline_addrs = []
        for tok, a in erows:
            if prev is not None and a <= prev:
                fail(f"debug-edge non-increasing row address {a:#x}")
            prev = a
            if tok == "-":
                eends.append(a)
            else:
                eline_addrs.append(a)
                if not (et_addr <= a < et_addr + et_size):
                    fail(f"debug-edge row {a:#x} outside .text")
        if len(eends) != 1:
            fail(f"debug-edge expected one sequence end, got {eends}")
        if eends[0] > et_addr + et_size:
            fail(f"debug-edge sequence end {eends[0]:#x} exceeds .text")
        if eline_addrs and eends[0] <= max(eline_addrs):
            fail("debug-edge sequence end not after last code row")

        # Non-alloc debug/section metadata is still packed into the page gap
        # between the end of .text and the R-only segment: the hello image is
        # exactly R segment start + .data size (no metadata appended after
        # the writable segment).
        hello_fast = tmp / "hello.fast"
        hello_data, hello_elf = check_elf(hello_fast)
        hsecs = parse_sections(hello_fast)
        hloads = [p for p in hello_elf["phdrs"] if p["type"] == PT_LOAD]
        hrx, hro, hrw = hloads
        hexpect = hrw["offset"] + hrw["filesz"]
        if hello_fast.stat().st_size < hexpect:
            fail(f"hello fast image smaller than mapped segments: "
                 f"size {hello_fast.stat().st_size} < {hexpect}")
        rw_end = hrw["offset"] + hrw["filesz"]
        for sec in (".symtab", ".strtab", ".debug_line", ".debug_info",
                    ".debug_abbrev", ".debug_str", ".eh_frame",
                    ".eh_frame_hdr", ".shstrtab"):
            so = hsecs[sec]["offset"]
            se = so + hsecs[sec]["size"]
            # Metadata is packed into the text/rodata gap when it fits,
            # otherwise written after the writable segment's file extent;
            # it must never overlap a mapped segment.
            if not (se <= hro["offset"] or so >= rw_end):
                fail(f"hello {sec} metadata overlaps the mapped segments")
        check_executable_debug(hello_fast, hsecs, ("main",), "hello.lore")
        hro_bytes = hello_data[hro["offset"]:
                                hro["offset"] + hro["filesz"]]
        if b"hello" not in hro_bytes:
            fail("hello string missing from read-only .rodata")
        hrw_data = hello_data[hrw["offset"]:
                              hrw["offset"] + hrw["filesz"]]
        if b"hello" in hrw_data or any(b != 0 for b in hrw_data):
            fail("hello writable .data contains string or non-zero bytes")
        if hsecs[".rodata"]["size"] <= 0:
            fail("hello .rodata empty")

        # Metadata overflow fallback: a module with enough globals/symbols to
        # outgrow the text/rodata page gap appends debug/symbol metadata after
        # the writable segment without overlapping any mapped PT_LOAD, while
        # executable debug/unwind addresses still use final virtual addresses.
        overflow_src = tmp / "meta_overflow.lore"
        lines = ["global g%d: i32 = 0;" % i for i in range(300)]
        lines.append("fn main() -> i32 { return 0; }")
        write_lore(overflow_src, "\n".join(lines) + "\n")
        compare_case(harness, overflow_src, tmp, "meta_overflow", "", 0,
                     None, env=env)
        ov_fast = tmp / "meta_overflow.fast"
        ov_data, ov_elf = check_elf(ov_fast)
        ov_secs = parse_sections(ov_fast)
        ov_loads = [p for p in ov_elf["phdrs"] if p["type"] == PT_LOAD]
        mapped = [(p["offset"], p["offset"] + p["filesz"]) for p in ov_loads]
        image_end = max(end for _start, end in mapped)
        if ov_fast.stat().st_size <= image_end:
            fail("metadata overflow module metadata unexpectedly fit gap")
        for sec in (".symtab", ".strtab", ".debug_line", ".debug_info",
                    ".debug_abbrev", ".debug_str", ".eh_frame",
                    ".eh_frame_hdr", ".shstrtab"):
            if sec not in ov_secs:
                fail(f"metadata overflow module missing {sec}")
            s = ov_secs[sec]
            if s["offset"] < image_end:
                fail(f"{sec} overlaps mapped segments despite overflow")
            if s["offset"] + s["size"] > len(ov_data):
                fail(f"{sec} lies outside file")
            for lo, hi in mapped:
                if s["offset"] < hi and s["offset"] + s["size"] > lo:
                    fail(f"{sec} overlaps PT_LOAD [{lo:#x},{hi:#x})")
        check_executable_debug(ov_fast, ov_secs, ("main",),
                               "meta_overflow.lore")
        print("metadata overflow fallback: OK")

        # Determinism: identical bytes and statistics across rebuilds and
        # repeated runner executions (fresh harness processes each time).
        outs = []
        for i in range(3):
            out = tmp / f"det{i}.bin"
            res = run([harness, "emit-fast", ROOT / "tests/vm/fib.lore", out],
                      env=env)
            if res.returncode != 0:
                fail(f"determinism emit failed: {res.stderr}")
            outs.append(out.read_bytes())
        if outs[0] != outs[1] or outs[1] != outs[2]:
            fail("fast backend output is not deterministic across processes")
        stat_outs = []
        for _i in range(3):
            res = run([harness, "stats",
                       ROOT / "tests/stdlib/idioms_struct.lore"], env=env)
            if res.returncode != 0:
                fail(f"determinism stats failed: {res.stderr}")
            stat_outs.append(res.stdout)
        if len(set(stat_outs)) != 1:
            fail("fast backend statistics are not deterministic")
        if parse_kv(stat_outs[0])["peephole_immediates"] <= 0:
            fail("expected deterministic peephole stats")
        det_exe = tmp / "det_run.fast"
        res = run([harness, "emit-fast", ROOT / "tests/vm/fib.lore", det_exe],
                  env=env)
        if res.returncode != 0:
            fail(f"determinism run emit failed: {res.stderr}")
        det_exe.chmod(0o755)
        runs = []
        for _i in range(3):
            r = run([det_exe], env=env, timeout=10)
            runs.append((r.returncode, r.stdout, r.stderr))
        if len(set(runs)) != 1 or runs[0] != (0, "55\n", ""):
            fail(f"fast runner output is not deterministic: {runs}")
        print("determinism: OK")

        # Fault-injected allocation failures: every fast-dev allocation in
        # the emission pipeline is swept, and each failure must propagate as
        # a nonzero return, no output buffer, and an out-of-memory diagnostic.
        for sweep_fixture in (ROOT / "tests/vm/fib.lore",
                              ROOT / "tests/stdlib/idioms_arrays_strings.lore"):
            sw = run([harness, "oom-sweep", sweep_fixture], env=env)
            if sw.returncode != 0:
                fail(f"oom-sweep {sweep_fixture.name} failed: {sw.stderr}")
            parts = sw.stdout.split()
            if len(parts) < 2:
                fail(f"bad oom-sweep output: {sw.stdout!r}")
            success_at = int(parts[0].split("=")[1])
            failures = int(parts[1].split("=")[1])
            if success_at < 10 or failures != success_at:
                fail(f"unexpected oom-sweep stats: {sw.stdout!r}")
        print("oom fault injection: OK")

        # Runtime allocator overflow/mmap-failure traps: a synthetic module
        # calls __lang_rt_alloc with an alignment-wrapping size and with an
        # unmappable size; both must exit 1 with the OOM diagnostic.
        for kind in ("wrap", "mmap"):
            ov = tmp / f"alloc_{kind}.fast"
            res = run([harness, "alloc-overflow", kind, ov], env=env)
            if res.returncode != 0:
                fail(f"alloc-overflow {kind} emit failed: {res.stderr}")
            ov.chmod(0o755)
            orun = run([ov], timeout=10)
            if orun.returncode != 1 or "out of memory" not in orun.stderr:
                fail(f"alloc-overflow {kind}: expected OOM trap, got "
                     f"rc={orun.returncode} out={orun.stdout!r} "
                     f"err={orun.stderr!r}")
            if kind == "wrap":
                adec = decoded_lines(ov)
                if "input.lore" not in adec:
                    fail(f"missing fallback input.lore filename:\n{adec}")
        print("runtime allocator overflow/mmap traps: OK")

        # Runtime mmap failure trap parity under RLIMIT_AS (both backends
        # emit the same out-of-memory diagnostic and exit status).
        oom_src = tmp / "oom_runtime.lore"
        write_lore(oom_src, """fn main() -> i32 {
  i32[32] a = [0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0];
  i32 i = 0;
  while i < 200000 {
    a[0] = a[0] + 1;
    a = a;
    i = i + 1;
  }
  print_i32(a[0]);
  print_nl();
  return 0;
}
""")
        compare_case(harness, oom_src, tmp, "oom_runtime", "200000\n", 0,
                     None, env=env)
        if hasattr(resource, "RLIMIT_AS"):
            def _limit():
                lim = 2 * 1024 * 1024
                resource.setrlimit(resource.RLIMIT_AS, (lim, lim))
            lf = run([tmp / "oom_runtime.fast"], env=env, timeout=10,
                     preexec_fn=_limit)
            ld = run([tmp / "oom_runtime.direct"], env=env, timeout=10,
                     preexec_fn=_limit)
            if (lf.returncode, lf.stdout, lf.stderr) != \
               (ld.returncode, ld.stdout, ld.stderr):
                fail("fast/direct mmap-failure mismatch: "
                     f"fast={lf.returncode},{lf.stdout!r},{lf.stderr!r} "
                     f"direct={ld.returncode},{ld.stdout!r},{ld.stderr!r}")
            if lf.returncode != 1 or lf.stdout != "" or \
               "out of memory" not in lf.stderr:
                fail(f"unexpected fast mmap-failure result: "
                     f"rc={lf.returncode} out={lf.stdout!r} "
                     f"err={lf.stderr!r}")
            print("runtime mmap OOM trap parity: OK")
        else:
            print("runtime mmap OOM trap parity: skipped (no RLIMIT_AS)")

        # # Relocatable ELF64 ET_REL object emission and link round-trip.
        if not LANG.exists():
            fail(f"missing {LANG}; run `make -s all` first")
        # CLI fast executable path is deterministic across processes and
        # preserves fast/direct runtime parity.
        cli_src = tmp / "cli_hello.lore"
        write_lore(cli_src, 'fn main() -> i32 { print_str("ok\\n"); return 0; }\n')
        cli_outs = []
        for i in range(2):
            co = tmp / f"cli_hello{i}"
            res = run([LANG, "build", "--backend=fast", cli_src, "-o", co],
                      env=env)
            if res.returncode != 0:
                fail(f"CLI fast executable build failed: {res.stderr}")
            cli_outs.append(co.read_bytes())
        if cli_outs[0] != cli_outs[1]:
            fail("CLI fast executable build is not deterministic")
        cli_exe = tmp / "cli_hello0"
        cli_exe.chmod(0o755)
        for _i in range(2):
            cr = run([cli_exe], env=env, timeout=10)
            if cr.returncode != 0 or cr.stdout != "ok\n":
                fail(f"CLI fast executable run mismatch: {cr.returncode} "
                     f"{cr.stdout!r}")
        print("CLI fast executable determinism: OK")
        obj_cases = [
            ("hello", ROOT / "tests/vm/hello.lore", "hello\n", 0),
            ("fib", ROOT / "tests/vm/fib.lore", "55\n", 0),
            ("globals", globals_src, "3\n3\n", 0),
            ("arrays_str", ROOT / "tests/stdlib/idioms_arrays_strings.lore",
             "30\n9\n37\n", 0),
            ("struct", ROOT / "tests/stdlib/idioms_struct.lore",
             "10\n14\n", 0),
        ]
        for name, src, want, want_rc in obj_cases:
            obj1 = tmp / f"{name}.fast.o"
            obj2 = tmp / f"{name}.fast2.o"
            for out in (obj1, obj2):
                res = run([harness, "emit-fast-obj", src, out], env=env)
                if res.returncode != 0:
                    fail(f"{name}: emit-fast-obj failed: {res.stderr}")
            if obj1.read_bytes() != obj2.read_bytes():
                fail(f"{name}: object output is not deterministic")
            obj = check_object(obj1)
            syms = obj["symbols"]
            by = obj["by_name"]
            names = [s["name"] for s in syms]
            if "_start" in names:
                fail(f"{name}: object unexpectedly defines _start")
            mains = [s for s in syms if s["name"] == "main"]
            if len(mains) != 1 or mains[0]["bind"] != STB_GLOBAL or \
               mains[0]["type"] != STT_FUNC or \
               mains[0]["shndx"] != by[".text"]["index"]:
                fail(f"{name}: invalid main symbol: {mains}")
            if "lang_lit_nl" not in names or "lang_heap_cur" not in names:
                fail(f"{name}: missing expected data symbols")
            for dn in ("lang_lit_nl", "lang_heap_cur"):
                ds = [s for s in syms if s["name"] == dn][0]
                if ds["bind"] != STB_LOCAL or ds["type"] != STT_OBJECT:
                    fail(f"{name}: {dn} binding/type invalid: {ds}")
            rt = [s for s in syms if s["name"] == "__lang_rt_alloc"]
            if not rt or rt[0]["bind"] != STB_LOCAL or \
               rt[0]["type"] != STT_FUNC:
                fail(f"{name}: runtime helper not local FUNC: {rt}")
            first_global = obj["by_name"][".symtab"]["info"]
            for idx, sym in enumerate(syms):
                if idx == 0:
                    continue
                if idx < first_global and sym["bind"] != STB_LOCAL:
                    fail(f"{name}: non-local symbol before sh_info: {sym}")
                if idx >= first_global and sym["bind"] == STB_LOCAL:
                    fail(f"{name}: local symbol after sh_info: {sym}")
            # Relocations: normal text PC32/PLT32 entries use the -4 addend;
            # the fused `movq imm32, sym(%rip)` store has its 4-byte immediate
            # after the displacement, so its PC32 addend is -8 (instruction
            # end is 8 bytes past the displacement field). String-descriptor
            # pointer relocations live in writable .data as R_X86_64_64
            # (PIE/shared-safe) and .rodata has none.
            for r in obj["relocs"].get(".text", []):
                if r["type"] not in (R_X86_64_PC32, R_X86_64_PLT32):
                    fail(f"{name}: unexpected .rela.text type {r['type']}")
                if r["type"] == R_X86_64_PC32 and r["addend"] not in (-4, -8):
                    fail(f"{name}: .rela.text addend {r['addend']} != -4/-8")
                if r["sym"] >= len(syms):
                    fail(f"{name}: .rela.text bad symbol index")
            if obj["relocs"].get(".rodata", []):
                fail(f"{name}: unexpected .rodata relocations")
            for r in obj["relocs"].get(".data", []):
                if r["type"] != R_X86_64_64 or r["addend"] != 0:
                    fail(f"{name}: unexpected .rela.data {r}")
                tgt_sym = syms[r["sym"]]
                tgt = tgt_sym["name"]
                if not (tgt.startswith("lang_str_data_") or
                        tgt.startswith("__lang_fname_") or
                        tgt.startswith("__lang_ffile_") or
                        tgt_sym["type"] == 2):  # __lang_bt_meta code ptrs
                    fail(f"{name}: .rela.data bad target {tgt_sym}")
            text_rel_names = [syms[r["sym"]]["name"]
                              for r in obj["relocs"].get(".text", [])]
            if name == "globals":
                if len(obj["relocs"].get(".text", [])) == 0:
                    fail("globals: missing text relocations")
                if "lang_global_0" not in [s["name"] for s in syms] or \
                   "lang_global_0" not in text_rel_names:
                    fail("globals: missing .bss global symbol/relocation")
                if not any(syms[r["sym"]]["name"] == "lang_global_0" and
                           r["addend"] == -8
                           for r in obj["relocs"].get(".text", [])):
                    fail("globals: missing -8 fused immediate-store reloc")
                if by[".bss"]["size"] < 8:
                    fail("globals: .bss does not cover global")
            if name in ("hello", "arrays_str"):
                if not any(n.startswith("lang_str_desc_")
                           for n in text_rel_names):
                    fail(f"{name}: missing string descriptor relocation")
                if not any(syms[r["sym"]]["name"].startswith("lang_str_data_")
                           for r in obj["relocs"].get(".data", [])):
                    fail(f"{name}: missing .rela.data pointer relocation")
                desc = [s for s in syms
                        if s["name"].startswith("lang_str_desc_")]
                if not desc or any(s["shndx"] != by[".data"]["index"]
                                   for s in desc):
                    fail(f"{name}: string descriptors not in writable .data")
            # Section-relative DWARF debug/unwind metadata.
            text_size = by[".text"]["size"]
            dec = decoded_lines(obj1)
            if src.name not in dec:
                fail(f"{name}: missing source leaf in object .debug_line")
            if str(ROOT) in dec:
                fail(f"{name}: host path leaked into object .debug_line")
            orows = parse_decoded_rows(dec)
            if not orows:
                fail(f"{name}: no decoded rows in object .debug_line")
            for tok, addr in orows:
                if tok != "-" and not (0 <= addr < text_size):
                    fail(f"{name}: object debug row {addr:#x} outside .text")
            info_out = run(["readelf", "--debug-dump=info", str(obj1)])
            if info_out.returncode != 0 or "DW_TAG_compile_unit" not in \
               info_out.stdout or "main" not in info_out.stdout:
                fail(f"{name}: object .debug_info missing CU/main")
            frames_out = run(["readelf", "--debug-dump=frames", str(obj1)])
            if frames_out.returncode != 0 or "CIE" not in frames_out.stdout \
               or "FDE" not in frames_out.stdout:
                fail(f"{name}: object .eh_frame missing CIE/FDE")
            # Link round-trip with the built-in linker.
            linked = tmp / f"{name}.linked"
            res = run([LANG, "link", "-o", linked, obj1], env=env)
            if res.returncode != 0:
                fail(f"{name}: lang link object failed: {res.stderr}")
            linked.chmod(0o755)
            lr = run([linked], env=env, timeout=10)
            if lr.returncode != want_rc or lr.stdout != want:
                fail(f"{name}: linked fast object mismatch: rc={lr.returncode} "
                     f"out={lr.stdout!r} err={lr.stderr!r}")
        print("fast object emission + lang link round-trip: OK")

        # PIE and shared-object linking of fast objects: descriptors live in
        # writable .data so R_X86_64_64 string pointers become RELATIVE
        # dynamic relocations instead of rejected read-only absolute relocs.
        for name, src, want, want_rc in obj_cases:
            obj1 = tmp / f"{name}.fast.o"
            pie = tmp / f"{name}.fast.pie"
            res = run([LANG, "link", "--pie", "-o", pie, obj1], env=env)
            if res.returncode != 0:
                fail(f"{name}: lang link --pie object failed: {res.stderr}")
            pie.chmod(0o755)
            pr = run([pie], env=env, timeout=10)
            if pr.returncode != want_rc or pr.stdout != want:
                fail(f"{name}: PIE-linked fast object mismatch: "
                     f"rc={pr.returncode} out={pr.stdout!r} err={pr.stderr!r}")
            so = tmp / f"{name}.fast.so"
            res = run([LANG, "link", "--shared", "-o", so, obj1], env=env)
            if res.returncode != 0:
                fail(f"{name}: lang link --shared object failed: "
                     f"{res.stderr}")
            sdata = so.read_bytes()
            if len(sdata) < 64 or sdata[:4] != b"\x7fELF" or \
               struct.unpack_from("<H", sdata, 16)[0] != 3:
                fail(f"{name}: shared object is not ELF ET_DYN")
            if name in ("hello", "arrays_str"):
                rr = run(["readelf", "-r", so])
                if rr.returncode != 0 or "R_X86_64_RELATIVE" not in rr.stdout:
                    fail(f"{name}: shared object lacks RELATIVE data reloc")
        print("fast object PIE/shared linking: OK")

        # Fast-dev caller-saved pinned locals emit multi-range .debug_loc
        # lists: register locations while live and CFA-relative spill slots
        # across clobbering calls, with relocations in objects.
        loc_src = tmp / "loc_pins.lore"
        write_lore(loc_src, """fn add(a: i32, b: i32) -> i32 { return a + b; }
fn main() -> i32 {
  i32 a = 1;
  i32 b = 2;
  i32 c = 3;
  i32 d = 4;
  i32 e = 5;
  i32 f = 6;
  while a < 10 {
    a = add(a, 1);
    b = add(b, 2);
    c = add(c, 3);
    d = add(d, 4);
    e = add(e, 5);
    f = add(f, 6);
  }
  print_i32(a + b + c + d + e + f);
  print_nl();
  return 0;
}
""")
        loc_obj = tmp / "loc_pins.fast.o"
        res = run([LANG, "build", "--backend=fast", "--emit=obj",
                   loc_src, "-o", loc_obj], env=env)
        if res.returncode != 0:
            fail(f"loc_pins fast object build failed: {res.stderr}")
        lobj = parse_object(loc_obj)
        locsec = lobj["by_name"].get(".debug_loc")
        if locsec is None or locsec["size"] <= 0:
            fail("fast object missing non-empty .debug_loc location lists")
        if lobj["by_name"].get(".rela.debug_loc") is None:
            fail("fast object missing .rela.debug_loc relocation section")
        loc_dump = run(["readelf", "--debug-dump=loc", str(loc_obj)])
        if loc_dump.returncode != 0:
            fail(f"readelf --debug-dump=loc failed: {loc_dump.stderr}")
        for marker in ("DW_OP_reg10", "DW_OP_reg11", "DW_OP_fbreg"):
            if marker not in loc_dump.stdout:
                fail(f"fast .debug_loc missing {marker}:\n"
                     f"{loc_dump.stdout[:2000]}")
        if "base address" not in loc_dump.stdout:
            fail("fast .debug_loc missing base address selection entry")
        # Full CFI backtrace metadata (not symbol-only flag 2) for fast objs.
        ldata = loc_obj.read_bytes()
        bt_off = ldata.find(b"LBT1")
        if bt_off < 0:
            fail("fast object missing __lang_bt_meta LBT1 table")
        bt_flags = struct.unpack_from("<H", ldata, bt_off + 6)[0]
        bt_count = struct.unpack_from("<I", ldata, bt_off + 8)[0]
        bt_total = struct.unpack_from("<Q", ldata, bt_off + 24)[0]
        bt_cie_len = struct.unpack_from("<I", ldata, bt_off + 20)[0]
        if bt_flags != 0 or bt_count < 2 or bt_cie_len == 0:
            fail(f"fast LBT1 metadata flags/count/cie wrong: flags={bt_flags} "
                 f"count={bt_count} cie_len={bt_cie_len}")
        if bt_off + bt_total > len(ldata):
            fail("fast LBT1 metadata total length exceeds object")
        for i in range(bt_count):
            ent = bt_off + 32 + 48 * i
            size, cfi_len = struct.unpack_from("<QI", ldata, ent + 8), \
                struct.unpack_from("<I", ldata, ent + 36)[0]
            if size[0] == 0 or cfi_len == 0:
                fail(f"fast LBT1 entry {i} missing range/CFI")
        loc_exe = tmp / "loc_pins.fast.exe"
        res = run([LANG, "link", "-o", loc_exe, loc_obj], env=env)
        if res.returncode != 0:
            fail(f"loc_pins link failed: {res.stderr}")
        lrun = run([loc_exe], env=env, timeout=10)
        if lrun.returncode != 0 or lrun.stdout != "210\n":
            fail(f"loc_pins linked program wrong: rc={lrun.returncode} "
                 f"out={lrun.stdout!r}")
        llinked = parse_object(loc_exe)
        lby = llinked["by_name"]
        if ".debug_loc" not in lby or lby[".debug_loc"]["size"] <= 0:
            fail("linked fast executable missing merged .debug_loc")
        lexe_loc = run(["readelf", "--debug-dump=loc", str(loc_exe)])
        if lexe_loc.returncode != 0 or "DW_OP_reg10" not in \
                lexe_loc.stdout or "DW_OP_fbreg" not in lexe_loc.stdout:
            fail(f"linked fast .debug_loc invalid:\n{lexe_loc.stdout[:2000]}")
        verify = shutil.which("llvm-dwarfdump")
        if verify:
            vr = run([verify, "--verify", str(loc_exe)])
            if vr.returncode != 0:
                fail(f"llvm-dwarfdump --verify failed on fast .debug_loc: "
                     f"{vr.stdout}{vr.stderr}")
        print("fast caller-saved .debug_loc location lists + LBT1 CFI: OK")

        # Object with explicit startup symbol.
        startup_obj = tmp / "fib_startup.fast.o"
        res = run([harness, "emit-fast-obj-startup",
                   ROOT / "tests/vm/fib.lore", startup_obj], env=env)
        if res.returncode != 0:
            fail(f"emit-fast-obj-startup failed: {res.stderr}")
        sobj = check_object(startup_obj)
        sstart = [s for s in sobj["symbols"] if s["name"] == "_start"]
        if len(sstart) != 1 or sstart[0]["bind"] != STB_GLOBAL:
            fail(f"startup object bad _start symbol: {sstart}")
        s_linked = tmp / "fib_startup.linked"
        res = run([LANG, "link", "-o", s_linked, startup_obj], env=env)
        if res.returncode != 0:
            fail(f"startup object link failed: {res.stderr}")
        s_linked.chmod(0o755)
        sr = run([s_linked], env=env, timeout=10)
        if sr.returncode != 0 or sr.stdout != "55\n":
            fail(f"startup object run mismatch: {sr.returncode} {sr.stdout!r}")
        print("fast object startup option: OK")

        # External unresolved function -> undefined symbol + PLT32 relocation,
        # resolvable by linking a second object defining the symbol.
        ext_src = tmp / "extern_fn.lore"
        write_lore(ext_src, """
extern "C" fn helper(x: i32) -> i32;
fn main() -> i32 {
  unchecked "external helper" {
    print_i32(helper(5));
    print_nl();
  }
  return 0;
}
""")
        # Freestanding executables have no dynamic loader/CRT, so extern "C"
        # symbols stay unresolved; the failure must name the symbol and point
        # at the supported object emission + `lang link` workaround.
        ext_bad_exe = tmp / "extern_fn.fast"
        bad_exe = run([harness, "emit-fast", ext_src, ext_bad_exe], env=env)
        if bad_exe.returncode == 0:
            fail("extern emit-fast executable unexpectedly succeeded")
        if "helper" not in bad_exe.stderr or \
           "lang link" not in bad_exe.stderr or \
           "extern \"C\"" not in bad_exe.stderr:
            fail(f"extern executable diagnostic not precise: "
                 f"{bad_exe.stderr!r}")
        print("fast executable extern fallback diagnostic: OK")
        ext_obj = tmp / "extern_fn.fast.o"
        res = run([harness, "emit-fast-obj", ext_src, ext_obj], env=env)
        if res.returncode != 0:
            fail(f"extern emit-fast-obj failed: {res.stderr}")
        eobj = check_object(ext_obj)
        esyms = eobj["symbols"]
        esym_names = [s["name"] for s in esyms]
        if "helper" not in esym_names or "main" not in esym_names:
            fail(f"extern object symbols missing: {esym_names}")
        hsym = esyms[esym_names.index("helper")]
        if hsym["shndx"] != 0 or hsym["bind"] != STB_GLOBAL:
            fail(f"extern helper symbol should be undefined global: {hsym}")
        hrel = [r for r in eobj["relocs"].get(".text", [])
                if esyms[r["sym"]]["name"] == "helper"]
        if len(hrel) != 1 or hrel[0]["type"] != R_X86_64_PLT32 or \
           hrel[0]["addend"] != -4:
            fail(f"extern helper relocation invalid: {hrel}")
        bad_link = run([LANG, "link", "-o", tmp / "extern_missing", ext_obj],
                       env=env)
        if bad_link.returncode == 0 or "helper" not in bad_link.stderr:
            fail(f"unresolved external link should fail: {bad_link.stderr!r}")
        helper_obj = tmp / "helper.o"
        helper_obj.write_bytes(make_helper_object(bytes.fromhex("89f801f8c3")))
        ext_exe = tmp / "extern_linked"
        res = run([LANG, "link", "-o", ext_exe, ext_obj, helper_obj], env=env)
        if res.returncode != 0:
            fail(f"extern object link with helper failed: {res.stderr}")
        ext_exe.chmod(0o755)
        er = run([ext_exe], env=env, timeout=10)
        if er.returncode != 0 or er.stdout != "10\n":
            fail(f"extern object run mismatch: {er.returncode} {er.stdout!r}")
        print("fast object external function relocation: OK")

        # Deterministic GAS assembly emission; assemble + link if tools exist.
        as_bin = shutil.which("as")
        ld_bin = shutil.which("ld")
        for name, src, want, want_rc in obj_cases:
            s1 = tmp / f"{name}.fast.s"
            s2 = tmp / f"{name}.fast2.s"
            for out in (s1, s2):
                res = run([harness, "emit-fast-asm", src, out], env=env)
                if res.returncode != 0:
                    fail(f"{name}: emit-fast-asm failed: {res.stderr}")
            text = s1.read_text(encoding="utf-8")
            if text != s2.read_text(encoding="utf-8"):
                fail(f"{name}: assembly output is not deterministic")
            for needle in ("\t.text", "main:", "\t.section .rodata",
                           "\t.section .data", "\t.section .bss",
                           ".note.GNU-stack"):
                if needle not in text:
                    fail(f"{name}: asm missing {needle!r}")
            if str(ROOT) in text:
                fail(f"{name}: host path leaked into asm output")
            if as_bin:
                asm_obj = tmp / f"{name}.asm.o"
                res = run([as_bin, "--64", "-o", asm_obj, s1], env=env)
                if res.returncode != 0:
                    fail(f"{name}: as failed: {res.stderr}")
                linked = tmp / f"{name}.asm_linked"
                res = run([LANG, "link", "-o", linked, asm_obj], env=env)
                if res.returncode != 0:
                    fail(f"{name}: lang link asm object failed: {res.stderr}")
                linked.chmod(0o755)
                lr = run([linked], env=env, timeout=10)
                if lr.returncode != want_rc or lr.stdout != want:
                    fail(f"{name}: linked asm mismatch: rc={lr.returncode} "
                         f"out={lr.stdout!r} err={lr.stderr!r}")
                if ld_bin:
                    ld_exe = tmp / f"{name}.ld_linked"
                    res = run([ld_bin, "-o", ld_exe, asm_obj], env=env)
                    if res.returncode != 0:
                        fail(f"{name}: ld link asm failed: {res.stderr}")
                    ld_exe.chmod(0o755)
                    lr = run([ld_exe], env=env, timeout=10)
                    if lr.returncode != want_rc or lr.stdout != want:
                        fail(f"{name}: ld-linked asm mismatch: "
                             f"rc={lr.returncode} out={lr.stdout!r}")
        if as_bin:
            ext_s = tmp / "extern_fn.fast.s"
            res = run([harness, "emit-fast-asm", ext_src, ext_s], env=env)
            if res.returncode != 0:
                fail(f"extern emit-fast-asm failed: {res.stderr}")
            if "helper" not in ext_s.read_text(encoding="utf-8"):
                fail("extern asm missing helper symbol")
            ext_asm_obj = tmp / "extern_fn.asm.o"
            res = run([as_bin, "--64", "-o", ext_asm_obj, ext_s], env=env)
            if res.returncode != 0:
                fail(f"extern asm assemble failed: {res.stderr}")
            ext_asm_exe = tmp / "extern_asm_linked"
            res = run([LANG, "link", "-o", ext_asm_exe, ext_asm_obj,
                       helper_obj], env=env)
            if res.returncode != 0:
                fail(f"extern asm link failed: {res.stderr}")
            ext_asm_exe.chmod(0o755)
            er = run([ext_asm_exe], env=env, timeout=10)
            if er.returncode != 0 or er.stdout != "10\n":
                fail(f"extern asm run mismatch: {er.returncode} {er.stdout!r}")
        else:
            print("asm assemble/link checks: skipped (no as)")
        print("fast GAS assembly emission: OK")

        # Object allocation fault injection sweep.
        for sweep_fixture in (ROOT / "tests/vm/fib.lore",
                              ROOT / "tests/stdlib/idioms_arrays_strings.lore"):
            sw = run([harness, "oom-sweep-obj", sweep_fixture], env=env)
            if sw.returncode != 0:
                fail(f"oom-sweep-obj {sweep_fixture.name} failed: {sw.stderr}")
            parts = sw.stdout.split()
            if len(parts) < 2:
                fail(f"bad oom-sweep-obj output: {sw.stdout!r}")
            success_at = int(parts[0].split("=")[1])
            failures = int(parts[1].split("=")[1])
            if success_at < 10 or failures != success_at:
                fail(f"unexpected oom-sweep-obj stats: {sw.stdout!r}")
        print("object oom fault injection: OK")

        # Compile-time / template-copy benchmark receipts.  For every
        # corpus fixture the deterministic structural counters must stay
        # below the pre-optimization baseline while fast/direct execution
        # remains identical, and repeated stats invocations are timed to
        # report a compile-time receipt.
        bench_corpus = [
            ("hello", ROOT / "tests/vm/hello.lore", 421, 0),
            ("fib", ROOT / "tests/vm/fib.lore", 466, 2),
            ("exit7", ROOT / "tests/vm/exit7.lore", 410, 0),
            ("loops_rec",
             ROOT / "tests/stdlib/idioms_loops_recursion.lore", 709, 22),
            ("struct", ROOT / "tests/stdlib/idioms_struct.lore", 569, 19),
            ("arrays_str",
             ROOT / "tests/stdlib/idioms_arrays_strings.lore", 763, 38),
            ("enum_match",
             ROOT / "tests/stdlib/idioms_enum_match.lore", 739, 9),
            ("payload", ROOT / "tests/conformance/payload_patterns.lore",
             1284, 99),
            ("strings", ROOT / "tests/conformance/string_patterns.lore",
             927, 37),
            ("prelude", ROOT / "tests/stdlib/driver_prelude.lore", 1036, 29),
            ("math", ROOT / "tests/stdlib/driver_math.lore", 2476, 77),
        ]
        import time as _time
        total_old = 0
        total_new = 0
        total_slot_old = 0
        total_slot_new = 0
        compile_times = []
        receipt = []
        for name, path, old_copies, old_slots in bench_corpus:
            t0 = _time.perf_counter()
            bs = run([harness, "stats", path], env=env)
            compile_times.append((_time.perf_counter() - t0) * 1000.0)
            if bs.returncode != 0:
                fail(f"benchmark stats failed for {name}: {bs.stderr}")
            bkv = parse_kv(bs.stdout)
            bs2 = run([harness, "stats", path], env=env)
            if bs2.stdout != bs.stdout:
                fail(f"benchmark stats not deterministic for {name}")
            copies = bkv["template_copies"]
            if copies >= old_copies:
                fail(f"benchmark {name}: template_copies {copies} did not "
                     f"beat baseline {old_copies}")
            if bkv["code_bytes"] <= 0 or bkv["image_bytes"] <= 0:
                fail(f"benchmark {name}: empty code/image")
            for extra_key in ("fused_mem_compare_branches",
                              "fused_local_ops", "fused_local_loads",
                              "fused_compare_sets", "extra_register_writes",
                              "extra_register_reads",
                              "extra_register_spills",
                              "callee_register_writes",
                              "callee_register_reads",
                              "callee_register_preserves",
                              "callee_register_spills",
                              "rematerialized_constants",
                              "rematerialized_reads"):
                if extra_key not in bkv:
                    fail(f"benchmark {name}: missing stats field {extra_key}")
            slots = bkv["slot_stores"] + bkv["slot_loads"]
            if slots > old_slots:
                fail(f"benchmark {name}: slot traffic {slots} regressed "
                     f"over baseline {old_slots}")
            total_old += old_copies
            total_new += copies
            total_slot_old += old_slots
            total_slot_new += slots
            receipt.append((name, old_copies, copies,
                            bkv["code_bytes"],
                            bkv["fused_compare_branches"],
                            bkv["fused_load_op_stores"],
                            bkv["fused_local_copies"],
                            bkv["slot_stores"], bkv["slot_loads"],
                            bkv["slot_stores_elided"]))
            # Preserved execution parity for the benchmark fixture.
            fast_bin = tmp / f"bench_{name}.fast"
            direct_bin = tmp / f"bench_{name}.direct"
            rf = run([harness, "emit-fast", path, fast_bin], env=env)
            rd = run([harness, "emit-direct", path, direct_bin], env=env)
            if rf.returncode != 0 or rd.returncode != 0:
                fail(f"benchmark emit failed for {name}: "
                     f"{rf.stderr} {rd.stderr}")
            fast_bin.chmod(0o755)
            direct_bin.chmod(0o755)
            xf = run([fast_bin], env=env, timeout=10)
            xd = run([direct_bin], env=env, timeout=10)
            if (xf.returncode, xf.stdout, xf.stderr) != (
                    xd.returncode, xd.stdout, xd.stderr):
                fail(f"benchmark execution mismatch for {name}")
        if total_new >= total_old:
            fail(f"benchmark aggregate copies did not improve: "
                 f"{total_new} >= {total_old}")
        if total_slot_new >= total_slot_old:
            fail(f"benchmark aggregate slot traffic did not improve: "
                 f"{total_slot_new} >= {total_slot_old}")
        pct = 100.0 * (total_old - total_new) / total_old
        slot_pct = 100.0 * (total_slot_old - total_slot_new) / total_slot_old
        print(f"benchmark receipt: aggregate template_copies "
              f"{total_old} -> {total_new} (-{pct:.1f}%) slot_traffic "
              f"{total_slot_old} -> {total_slot_new} (-{slot_pct:.1f}%)")
        for row in receipt:
            print("benchmark receipt: %-8s copies %4d -> %4d  bytes=%d "
                  "fused_cmp=%d flos=%d copy=%d stores=%d loads=%d elided=%d"
                  % row)
        compile_times.sort()
        median_ms = compile_times[len(compile_times) // 2]
        print(f"benchmark receipt: median stats compile+emit "
              f"{median_ms:.2f} ms over {len(compile_times)} fixtures")
        if median_ms > 5000.0:
            fail(f"benchmark compile+emit unexpectedly slow: "
                 f"{median_ms:.1f} ms")
        print("benchmark receipts + preserved execution: OK")

        # Programs without main are rejected cleanly (frontend/IR check).
        nomain = tmp / "nomain.lore"
        write_lore(nomain, "fn helper(x: i32) -> i32 { return x + 1; }\n")
        res = run([harness, "emit-fast", nomain, tmp / "nomain.bin"],
                  env=env)
        if res.returncode == 0 or "main" not in res.stderr:
            fail(f"expected missing-main diagnostic, got rc={res.returncode} "
                 f"stderr={res.stderr!r}")
        print("diagnostics: OK")

        # Range-proof check elision: masked indices, bounded divisors and a
        # literal string index elide bounds/div/overflow checks with a stats
        # receipt while dynamic traps stay live and preserve VM parity.
        proof_src = tmp / "proof_range.lore"
        write_lore(proof_src, """\
fn masked_index(v: i32) -> i32 {
  i32[5] a = [10, 20, 30, 40, 50];
  i32 idx = v & 3;
  i32 idx2 = idx + 1;
  return a[idx2];
}
fn safe_arith(v: i32) -> i32 {
  i32 d = (v & 7) + 1;
  i32 q = v / d;
  i32 r = v % d;
  return q + r + d;
}
fn str_idx() -> u32 {
  str s = "abc";
  return s[1] as u32;
}
fn main() -> i32 {
  print_i32(masked_index(7)); print_nl();
  print_i32(masked_index(-1)); print_nl();
  print_i32(safe_arith(100)); print_nl();
  print_i32(safe_arith(-100)); print_nl();
  print_i32(str_idx() as i32); print_nl();
  return 0;
}
""")
        pstats = run([harness, "stats", proof_src], env=env)
        if pstats.returncode != 0:
            fail(f"proof stats failed: {pstats.stderr}")
        pkv = parse_kv(pstats.stdout)
        if pkv.get("proof_checks_elided", 0) < 6:
            fail(f"expected range proof elisions: {pkv}")
        pexe = tmp / "proof_range.fast"
        pemit = run([harness, "emit-fast", proof_src, pexe], env=env)
        if pemit.returncode != 0:
            fail(f"proof emit failed: {pemit.stderr}")
        pexe.chmod(0o755)
        prun = run([pexe])
        if (prun.returncode, prun.stdout) != (0, "50\n50\n25\n-15\n98\n"):
            fail(f"proof executable mismatch: rc={prun.returncode} "
                 f"out={prun.stdout!r}")
        dyn_src = tmp / "range_dynamic_trap.lore"
        write_lore(dyn_src, """\
fn idx(v: i32) -> i32 {
  i32[3] a = [1, 2, 3];
  return a[v & 7];
}
fn main() -> i32 {
  i32[3] a = [1, 2, 3];
  print_i32(a[1]); print_nl();
  print_i32(idx(7)); print_nl();
  return 0;
}
""")
        dex = tmp / "range_dynamic_trap.fast"
        if run([harness, "emit-fast", dyn_src, dex], env=env).returncode != 0:
            fail("dynamic trap emit failed")
        dex.chmod(0o755)
        drun = run([dex])
        if drun.returncode != 101 or drun.stdout != "2\n":
            fail(f"dynamic bounds trap lost: rc={drun.returncode} "
                 f"out={drun.stdout!r}")
        print("range proof elision + trap preservation: OK")

    print("fast dev backend tests: OK")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
