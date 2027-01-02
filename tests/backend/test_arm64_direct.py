#!/usr/bin/env python3
"""Tests for the direct AArch64 backend (src/backend/arm64_direct.{h,c}).

Covers:
  - strict-warning harness build (flags match the Makefile),
  - deterministic GAS-style assembly rendering and clang cross-assembly,
  - deterministic ELF64 EM_AARCH64 relocatable objects (sections, symbols,
    relocations) plus optional readelf checks,
  - freestanding ELF64 executables (W^X, no PT_INTERP, readelf checks),
  - execution under qemu-aarch64-static when installed:
    hello/fib/loops/traps/asserts/prelude/stdlib idioms, strings, arrays,
    structs, enums, globals, >8 arguments, signed/unsigned overflow traps,
    narrow casts and hardware scalar FP/SIMD f64 arithmetic, negation,
    comparisons, conversions (i64/u64/f32), cast-range traps and branches,
  - optional behavior parity with the direct x86-64 backend when build/lang
    has been built.

Standard library only; skipped tool-dependent checks are reported gracefully.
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
HARNESS = ROOT / "tests" / "backend" / "arm64_direct_harness.c"
BACKEND_C = [
    SRC / "backend" / "arm64.c",
    SRC / "backend" / "arm64_direct.c",
    SRC / "backend" / "vector_loop.c",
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

EM_AARCH64 = 183
ET_REL = 1
ET_EXEC = 2
PT_INTERP = 3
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
    out = tmp / "arm64_direct_harness"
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


def parse_ehdr(data: bytes):
    if len(data) < 64 or data[:4] != b"\x7fELF":
        fail("not an ELF file")
    if data[4] != 2 or data[5] != 1 or data[6] != 1:
        fail("expected ELF64 little-endian v1")
    fields = struct.unpack_from("<HHIQQQIHHHHHH", data, 16)
    (e_type, e_machine, e_version, e_entry, e_phoff, e_shoff, e_flags,
     e_ehsize, e_phentsize, e_phnum, e_shentsize, e_shnum,
     e_shstrndx) = fields
    if e_machine != EM_AARCH64:
        fail(f"e_machine={e_machine}, expected EM_AARCH64")
    if e_version != 1 or e_ehsize != 64:
        fail("bad ELF version/header size")
    return {
        "type": e_type, "entry": e_entry, "phoff": e_phoff,
        "shoff": e_shoff, "phentsize": e_phentsize, "phnum": e_phnum,
        "shentsize": e_shentsize, "shnum": e_shnum,
        "shstrndx": e_shstrndx,
    }


def parse_phdrs(data: bytes, hdr):
    out = []
    for i in range(hdr["phnum"]):
        off = hdr["phoff"] + i * hdr["phentsize"]
        vals = struct.unpack_from("<IIQQQQQQ", data, off)
        p_type, p_flags, p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, \
            p_align = vals
        out.append({
            "type": p_type, "flags": p_flags, "offset": p_offset,
            "vaddr": p_vaddr, "filesz": p_filesz, "memsz": p_memsz,
            "align": p_align,
        })
    return out


def parse_sections(data: bytes, hdr):
    sections = []
    if hdr["shentsize"] != 64:
        fail(f"section header size {hdr['shentsize']}")
    for i in range(hdr["shnum"]):
        off = hdr["shoff"] + i * hdr["shentsize"]
        vals = struct.unpack_from("<IIQQQQIIQQ", data, off)
        (sh_name, sh_type, sh_flags, sh_addr, sh_offset, sh_size,
         sh_link, sh_info, sh_align, sh_entsize) = vals
        sections.append({
            "index": i, "name_off": sh_name, "type": sh_type,
            "flags": sh_flags, "addr": sh_addr, "offset": sh_offset,
            "size": sh_size, "link": sh_link, "info": sh_info,
            "align": sh_align, "entsize": sh_entsize,
        })
    shstr = sections[hdr["shstrndx"]]
    blob = data[shstr["offset"]:shstr["offset"] + shstr["size"]]
    for sec in sections:
        end = blob.find(b"\x00", sec["name_off"])
        if end < 0:
            fail("unterminated section name")
        sec["name"] = blob[sec["name_off"]:end].decode("utf-8", "replace")
    return sections


def parse_eh_frame_fdes(eh: bytes):
    fdes = []
    off = 0
    while off + 4 <= len(eh):
        length = struct.unpack_from("<I", eh, off)[0]
        if length == 0:
            break
        if length < 4 or off + 4 + length > len(eh):
            fail(f"malformed .eh_frame record at {off:#x}")
        cie_id = struct.unpack_from("<I", eh, off + 4)[0]
        if cie_id != 0:
            if length < 20:
                fail(f"short FDE at {off:#x}")
            low, rng = struct.unpack_from("<QQ", eh, off + 8)
            if rng > 0:
                fdes.append((low, off))
        off += 4 + length
    return fdes


def check_eh_frame_hdr(data: bytes, label: str):
    hdr = parse_ehdr(data)
    sections = parse_sections(data, hdr)
    by_name = {s["name"]: s for s in sections}
    for need in (".eh_frame", ".eh_frame_hdr"):
        if need not in by_name:
            fail(f"{label}: missing {need}")
    eh = by_name[".eh_frame"]
    ehdr = by_name[".eh_frame_hdr"]
    if ehdr["type"] != 1 or ehdr["flags"] != 0 or ehdr["align"] != 8:
        fail(f"{label}: bad .eh_frame_hdr metadata: {ehdr}")
    if ehdr["addr"] == 0 or eh["addr"] == 0:
        fail(f"{label}: unwind sections lack virtual addresses")
    if ehdr["addr"] != 0x400000 + ehdr["offset"]:
        fail(f"{label}: .eh_frame_hdr addr/offset mismatch: {ehdr}")
    if eh["addr"] != 0x400000 + eh["offset"]:
        fail(f"{label}: .eh_frame addr/offset mismatch: {eh}")
    b = data[ehdr["offset"]:ehdr["offset"] + ehdr["size"]]
    if len(b) < 12 or b[0] != 1 or b[1] != 0x1b or b[2] != 0x03 or \
            b[3] != 0x3b:
        fail(f"{label}: bad .eh_frame_hdr header bytes {list(b[:4])}")
    rel_ptr = struct.unpack_from("<i", b, 4)[0]
    if ehdr["addr"] + 4 + rel_ptr != eh["addr"]:
        fail(f"{label}: .eh_frame_hdr eh_frame_ptr mismatch")
    count = struct.unpack_from("<I", b, 8)[0]
    eh_bytes = data[eh["offset"]:eh["offset"] + eh["size"]]
    fdes = parse_eh_frame_fdes(eh_bytes)
    if count != len(fdes):
        fail(f"{label}: .eh_frame_hdr count {count} != {len(fdes)} FDEs")
    if len(b) != 12 + 8 * count:
        fail(f"{label}: .eh_frame_hdr size {len(b)} != {12 + 8 * count}")
    entries = []
    for i in range(count):
        low_rel, fde_rel = struct.unpack_from("<ii", b, 12 + 8 * i)
        entries.append((ehdr["addr"] + low_rel, ehdr["addr"] + fde_rel))
    if [e[0] for e in entries] != sorted(e[0] for e in entries):
        fail(f"{label}: .eh_frame_hdr table not sorted by PC")
    want = sorted((low, eh["addr"] + off) for low, off in fdes)
    if entries != want:
        fail(f"{label}: .eh_frame_hdr table {entries} != expected {want}")


def check_object(data: bytes):
    hdr = parse_ehdr(data)
    if hdr["type"] != ET_REL:
        fail(f"object e_type={hdr['type']}, expected ET_REL")
    if hdr["phnum"] != 0 or hdr["phoff"] != 0:
        fail("relocatable object has program headers")
    sections = parse_sections(data, hdr)
    names = [s["name"] for s in sections]
    for want in ("", ".bss", ".symtab", ".strtab", ".shstrtab",
                 ".note.GNU-stack", ".debug_line", ".debug_info",
                 ".debug_abbrev", ".debug_str", ".eh_frame"):
        if want not in names:
            fail(f"object missing section {want!r}: {names}")
    if ".eh_frame_hdr" in names:
        fail(f"relocatable object should not have .eh_frame_hdr: {names}")
    text_secs = [s for s in sections if s["name"].startswith(".text.")]
    if not text_secs:
        fail(f"object missing per-function .text.* sections: {names}")
    ro_secs = [s for s in sections if s["name"].startswith(".rodata.")]
    data_secs = [s for s in sections if s["name"].startswith(".data.")]
    rela_texts = [s for s in sections if s["name"].startswith(".rela.text.")]
    rela_datas = [s for s in sections if s["name"].startswith(".rela.data.")]
    if not ro_secs or not data_secs:
        fail(f"object missing split .rodata.*/.data.* sections: {names}")
    if not rela_texts:
        fail(f"object missing per-function .rela.text.* sections: {names}")
    by_name = {s["name"]: s for s in sections}
    note = by_name[".note.GNU-stack"]
    if note["type"] != 1 or note["flags"] != 0 or note["size"] != 0 or \
            note["align"] != 1:
        fail(f"bad .note.GNU-stack section: {note}")
    if any(s["size"] == 0 for s in text_secs):
        fail("empty .text.* section")
    if by_name[".bss"]["type"] != 8:
        fail(".bss must be NOBITS")
    # Backtrace metadata lives in .data.__lang_bt_meta and carries ABS64
    # function-symbol relocations; ordinary data sections stay relocation-free.
    if not any(s["name"].startswith(".rela.data.") for s in rela_datas):
        fail("missing .rela.data.__lang_bt_meta relocation section")
    for rd in rela_datas:
        if rd["type"] != 4 or rd["entsize"] != 24:
            fail(f"bad {rd['name']} metadata: {rd}")
        for i in range(rd["size"] // 24):
            off = rd["offset"] + i * 24
            _, r_info, _ = struct.unpack_from("<QQq", data, off)
            if (r_info & 0xffffffff) != 257:
                fail(f"unexpected {rd['name']} relocation type "
                     f"{r_info & 0xffffffff}")
    for secname in (".debug_line", ".debug_info", ".debug_abbrev",
                    ".debug_str"):
        dbg = by_name[secname]
        if dbg["type"] != 1 or dbg["flags"] != 0 or dbg["size"] == 0:
            fail(f"bad {secname} section metadata: {dbg}")
    ehf = by_name[".eh_frame"]
    if ehf["type"] != 1 or ehf["flags"] != 0 or ehf["size"] == 0 or \
            ehf["align"] != 8:
        fail(f"bad .eh_frame section metadata: {ehf}")
    rtypes = set()
    for rela in rela_texts:
        if rela["type"] != 4 or rela["entsize"] != 24:
            fail(f"bad {rela['name']}")
        for i in range(rela["size"] // 24):
            off = rela["offset"] + i * 24
            _, r_info, _ = struct.unpack_from("<QQq", data, off)
            rtypes.add(r_info & 0xffffffff)
    want_types = {275, 277, 282, 283}  # ADRP, ADD_LO12, JUMP26, CALL26
    missing = want_types - rtypes
    if missing:
        fail(f"object missing relocation types {sorted(missing)}")
    return sections, rtypes


def check_executable(data: bytes):
    hdr = parse_ehdr(data)
    if hdr["type"] != ET_EXEC:
        fail(f"exe e_type={hdr['type']}, expected ET_EXEC")
    if hdr["phoff"] != 64 or hdr["shentsize"] != 64:
        fail("freestanding executable header layout unexpected")
    if hdr["shoff"] == 0 or hdr["shnum"] != 12 or hdr["shstrndx"] != 11:
        fail(f"executable section metadata unexpected: "
             f"shoff={hdr['shoff']} shnum={hdr['shnum']} "
             f"shstrndx={hdr['shstrndx']}")
    sections = parse_sections(data, hdr)
    names = [s["name"] for s in sections]
    want_names = ["", ".text", ".rodata", ".data", ".bss", ".debug_line",
                  ".debug_info", ".debug_abbrev", ".debug_str", ".eh_frame",
                  ".eh_frame_hdr", ".shstrtab"]
    if names != want_names:
        fail(f"executable section names {names}, expected {want_names}")
    by_name = {s["name"]: s for s in sections}
    for secname in (".debug_line", ".debug_info", ".debug_abbrev",
                    ".debug_str"):
        if by_name[secname]["type"] != 1 or \
                by_name[secname]["flags"] != 0 or \
                by_name[secname]["size"] == 0:
            fail(f"bad executable {secname}: {by_name[secname]}")
    if by_name[".eh_frame"]["type"] != 1 or \
            by_name[".eh_frame"]["flags"] != 0 or \
            by_name[".eh_frame"]["size"] == 0 or \
            by_name[".eh_frame"]["align"] != 8:
        fail(f"bad executable .eh_frame: {by_name['.eh_frame']}")
    ehdr = by_name[".eh_frame_hdr"]
    if ehdr["type"] != 1 or ehdr["flags"] != 0 or ehdr["size"] == 0 or \
            ehdr["align"] != 8:
        fail(f"bad executable .eh_frame_hdr: {ehdr}")
    if by_name[".text"]["flags"] != 0x6 or by_name[".text"]["size"] == 0:
        fail(f"bad executable .text: {by_name['.text']}")
    phdrs = parse_phdrs(data, hdr)
    if len(phdrs) != 2:
        fail(f"expected 2 PT_LOAD segments, got {len(phdrs)}")
    for ph in phdrs:
        if ph["type"] != PT_LOAD:
            fail(f"unexpected program header type {ph['type']} (PT_INTERP?)")
        if (ph["flags"] & (PF_R | PF_W | PF_X)) == (PF_R | PF_W | PF_X):
            fail("W+X segment present")
        if ph["align"] != 0x1000:
            fail("segment alignment is not 0x1000")
    rx, rw = phdrs
    if rx["flags"] != (PF_R | PF_X) or rx["offset"] != 0:
        fail(f"first segment must be R|X at offset 0: {rx}")
    if not (rx["vaddr"] <= hdr["entry"] < rx["vaddr"] + rx["filesz"]):
        fail("entry point outside R+X segment")
    if rw["flags"] != (PF_R | PF_W):
        fail(f"second segment flags {rw['flags']}")
    if rw["offset"] % 0x1000 != 0 or rw["vaddr"] % 0x1000 != 0:
        fail("RW segment not page aligned")
    if rw["memsz"] == 0:
        fail("RW segment has zero memsz")
    return hdr, phdrs


def check_readelf(tmp: Path, obj: Path, exe: Path):
    readelf = shutil.which("readelf")
    if not readelf:
        print("readelf not found: skipping readelf checks")
        return
    res = run([readelf, "-h", obj])
    if res.returncode != 0:
        fail(f"readelf -h object failed: {res.stderr}")
    if "AArch64" not in res.stdout or "REL (Relocatable file)" not in res.stdout:
        fail(f"readelf object header unexpected:\n{res.stdout}")
    res = run([readelf, "-S", "-s", "-r", obj])
    if res.returncode != 0:
        fail(f"readelf object sections failed: {res.stderr}")
    for marker in (".text", ".data", ".bss", ".symtab", ".rela.text",
                   ".note.GNU-stack", ".debug_line", ".debug_info",
                   ".debug_abbrev", ".debug_str", ".eh_frame", "main",
                   "R_AARCH64_CALL26", "R_AARCH64_ADR_PRE",
                   "R_AARCH64_ADD_ABS"):
        if marker not in res.stdout:
            fail(f"readelf object output missing {marker}")
    res = run([readelf, "-h", "-l", exe])
    if res.returncode != 0:
        fail(f"readelf exe failed: {res.stderr}")
    if "AArch64" not in res.stdout or "EXEC" not in res.stdout:
        fail(f"readelf exe header unexpected:\n{res.stdout}")
    if "INTERP" in res.stdout:
        fail("executable contains PT_INTERP")
    print("readelf validation: OK")


def readelf_decoded(path: Path) -> str:
    readelf = shutil.which("readelf")
    if not readelf:
        return ""
    res = run([readelf, "--debug-dump=decodedline", str(path)])
    if res.returncode != 0:
        fail(f"readelf --debug-dump=decodedline failed: {res.stderr}")
    return res.stdout


def readelf_rawline(path: Path) -> str:
    readelf = shutil.which("readelf")
    if not readelf:
        return ""
    res = run([readelf, "--debug-dump=rawline", str(path)])
    if res.returncode != 0:
        fail(f"readelf --debug-dump=rawline failed: {res.stderr}")
    return res.stdout


def readelf_info_frames_fail(path: Path, what: str) -> str:
    readelf = shutil.which("readelf")
    if not readelf:
        return ""
    res = run([readelf, f"--debug-dump={what}", str(path)])
    if res.returncode != 0:
        fail(f"readelf --debug-dump={what} failed for {path.name}: "
             f"{res.stderr}")
    return res.stdout


def check_dwarf_info_unwind(path: Path, executable: bool):
    readelf = shutil.which("readelf")
    if not readelf:
        return
    info = readelf_info_frames_fail(path, "info")
    for marker in ("Version:       4", "DW_TAG_compile_unit",
                   "DW_TAG_subprogram", "DW_TAG_base_type",
                   "DW_TAG_formal_parameter", "DW_TAG_variable",
                   "DW_TAG_lexical_block", "DW_AT_name", "DW_AT_low_pc",
                   "DW_AT_high_pc", "DW_AT_decl_file", "DW_AT_decl_line",
                   "DW_AT_type", "DW_AT_location", "DW_OP_fbreg",
                   "DW_AT_frame_base", "DW_OP_call_frame_cfa"):
        if marker not in info:
            fail(f"{path.name}: .debug_info missing {marker!r}:\n"
                 f"{info[:2000]}")
    for fn in ("add", "main"):
        if f": {fn}" not in info:
            fail(f"{path.name}: .debug_info missing subprogram {fn!r}:\n"
                 f"{info}")
    for var in ("a", "b", "x", "y"):
        if f": {var}\n" not in info:
            fail(f"{path.name}: .debug_info missing parameter/local {var!r}:"
                 f"\n{info[:2000]}")
    if "DW_AT_decl_line   : 1" not in info or \
            "DW_AT_decl_line   : 5" not in info:
        fail(f"{path.name}: function declaration lines missing:\n"
             f"{info[:2000]}")
    if "debug-sample.lore" not in info:
        fail(f"{path.name}: .debug_info missing file name:\n{info}")
    addrs = [int(a, 16) for a in
             re.findall(r"DW_AT_low_pc\s*:\s*(0x[0-9a-fA-F]+)", info)]
    if not addrs:
        fail(f"{path.name}: no .debug_info low_pc values")
    if executable:
        if any(a < 0x400000 for a in addrs):
            fail(f"{path.name}: executable .debug_info low_pc not virtual: "
                 f"{addrs[:4]}")
    elif any(a >= 0x400000 for a in addrs):
        fail(f"{path.name}: object .debug_info low_pc not .text-relative: "
             f"{addrs[:4]}")

    comb = run([readelf, "--debug-dump=info,decodedline", str(path)])
    if comb.returncode != 0:
        fail(f"{path.name}: combined debug dump failed: {comb.stderr}")
    if "DW_TAG_subprogram" not in comb.stdout or \
            "Line number" not in comb.stdout:
        fail(f"{path.name}: combined info,decodedline missing tables")

    frames = readelf_info_frames_fail(path, "frames")
    for marker in ("CIE", "FDE", "Version:               1",
                   "Return address column: 30", "DW_CFA_def_cfa",
                   "DW_CFA_def_cfa_offset", "DW_CFA_offset"):
        if marker not in frames:
            fail(f"{path.name}: .eh_frame missing {marker!r}:\n"
                 f"{frames[:2000]}")
    if "r31 (sp)" not in frames or "r29 (x29)" not in frames or \
            "r30 (x30)" not in frames:
        fail(f"{path.name}: .eh_frame missing sp/x29/x30 rules:\n{frames}")
    pcs = re.findall(r"pc=([0-9a-fA-F]+)\.\.([0-9a-fA-F]+)", frames)
    if len(pcs) < 2:
        fail(f"{path.name}: expected >=2 FDEs, got {pcs}")
    for lo_s, hi_s in pcs:
        lo, hi = int(lo_s, 16), int(hi_s, 16)
        if hi <= lo:
            fail(f"{path.name}: empty FDE range {lo:#x}..{hi:#x}")
        if executable and lo < 0x400000:
            fail(f"{path.name}: executable FDE pc not virtual: {lo:#x}")
    if "DW_CFA_def_cfa_offset: 16" not in frames:
        fail(f"{path.name}: .eh_frame missing post-prologue CFA offset")

    unw = run([readelf, "--unwind", str(path)])
    if unw.returncode != 0:
        fail(f"{path.name}: readelf --unwind failed: {unw.stderr}")
    llvm_readelf = shutil.which("llvm-readelf")
    if llvm_readelf:
        lres = run([llvm_readelf, "--unwind", str(path)])
        if lres.returncode != 0:
            fail(f"{path.name}: llvm-readelf --unwind failed: {lres.stderr}")
        for marker in (".eh_frame", "CIE", "FDE", "DW_CFA_def_cfa",
                       "return_address_register: 30"):
            if marker not in lres.stdout:
                fail(f"{path.name}: llvm-readelf unwind missing "
                     f"{marker!r}:\n{lres.stdout[:2000]}")
    llvm_dwarf = shutil.which("llvm-dwarfdump")
    if llvm_dwarf:
        vres = run([llvm_dwarf, "--verify", str(path)])
        if vres.returncode != 0:
            fail(f"{path.name}: llvm-dwarfdump --verify failed: "
                 f"{vres.stdout}{vres.stderr}")
    dd = shutil.which("dwarfdump")
    if dd:
        dres = run([dd, "-i", "-l", "-F", str(path)])
        if dres.returncode != 0:
            fail(f"{path.name}: dwarfdump failed: {dres.stderr}")
        for marker in ("DW_TAG_formal_parameter", "DW_TAG_variable",
                       "DW_TAG_lexical_block", "DW_OP_fbreg", "fde:"):
            if marker not in dres.stdout:
                fail(f"{path.name}: dwarfdump missing {marker!r}:\n"
                     f"{dres.stdout[:2000]}")
    if executable:
        check_eh_frame_hdr(path.read_bytes(), path.name)
        frames = readelf_info_frames_fail(path, "frames")
        if "Contents of the .eh_frame_hdr section:" in frames and \
                ("Entries in search table:" not in frames or
                 "sdata4, datarel" not in frames):
            fail(f"{path.name}: readelf did not decode .eh_frame_hdr:\n"
                 f"{frames[-2000:]}")


def check_debug_lines(tmp: Path, harness: Path):
    if not shutil.which("readelf"):
        print("readelf not found: skipping DWARF line-table checks")
        return
    src = tmp / "debug-sample.lore"
    src.write_text(
        "fn add(a: i32, b: i32) -> i32 {\n"
        "    i32 x = a + b;\n"
        "    return x * 2;\n"
        "}\n"
        "fn main() -> i32 {\n"
        "    i32 y = add(2, 3);\n"
        "    print_i32(y);\n"
        "    print_nl();\n"
        "    return 0;\n"
        "}\n"
        "\n"
        "\n", encoding="utf-8")
    obj = tmp / "debug-sample.o"
    exe = tmp / "debug-sample.elf"
    emit(harness, ["emit-obj", str(src), str(obj)])
    emit(harness, ["emit-exe", str(src), str(exe)])

    # Absolute source path must not leak host directories: leaf only.
    for path, executable in ((obj, False), (exe, True)):
        dec = readelf_decoded(path)
        for line in ("2", "3", "6", "7", "8", "9"):
            if f"debug-sample.lore" not in dec:
                fail(f"missing debug file name in decodedline:\n{dec}")
        if str(tmp) in dec:
            fail(f"absolute host path leaked into .debug_line:\n{dec}")
        # Parse line rows with file/line/address columns.
        rows = []
        for row in dec.splitlines():
            m = re.match(r"^\s*\S+\s+(\d+|-)\s+(0x[0-9a-fA-F]+)\b", row)
            if m:
                rows.append((m.group(1), int(m.group(2), 16)))
        present = {ln for ln, _addr in rows}
        for line in ("2", "3", "6", "7", "8", "9"):
            if line not in present:
                fail(f"missing source line {line}: {sorted(present)}\n{dec}")
        addrs = [a for _ln, a in rows if _ln != "-"]
        if not addrs:
            fail(f"no debug line addresses:\n{dec}")
        if executable:
            if any(a < 0x400000 for a in addrs):
                fail(f"executable debug addresses not virtual: {addrs[:4]}")
        else:
            if any(a >= 0x400000 for a in addrs):
                fail(f"object debug addresses not .text-relative: {addrs[:4]}")
        raw = readelf_rawline(path)
        if "debug-sample.lore" not in raw:
            fail(f"missing file name in rawline:\n{raw}")
        check_dwarf_info_unwind(path, executable)
        info = readelf_info_frames_fail(path, "info")
        if str(tmp) in info:
            fail(f"absolute host path leaked into .debug_info:\n{info}")

    # Relative path policy: normalized relative path retained (directory+leaf).
    rel_obj = tmp / "relative.o"
    res = run([str(harness), "emit-obj", "tests/vm/hello.lore",
               str(rel_obj)], cwd=str(ROOT))
    if res.returncode != 0:
        fail(f"relative-path emit failed: {res.stderr}")
    raw_rel = readelf_rawline(rel_obj)
    if "tests/vm" not in raw_rel or "hello.lore" not in raw_rel:
        fail(f"relative source directory was not preserved:\n{raw_rel}")
    info_rel = readelf_info_frames_fail(rel_obj, "info")
    if "tests/vm/hello.lore" not in info_rel:
        fail(f".debug_info did not preserve relative source path:\n"
             f"{info_rel}")
    # Fallback file name when no source path is attached is exercised by
    # direct_arm64_emit_object tests in the C harness ("input.lore").
    print("DWARF .debug_line checks: OK")


def parse_decoded_rows(path: Path):
    dec = readelf_decoded(path)
    rows = []
    for row in dec.splitlines():
        m = re.match(r"^\s*\S+\s+(\d+|-)\s+(0x[0-9a-fA-F]+)\b", row)
        if m:
            rows.append((m.group(1), int(m.group(2), 16)))
    return dec, rows


def parse_text_section(path: Path):
    readelf = shutil.which("readelf")
    if not readelf:
        return None
    res = run([readelf, "-SW", str(path)])
    if res.returncode != 0:
        fail(f"readelf -SW failed: {res.stderr}")
    for line in res.stdout.splitlines():
        m = re.search(
            r"\]\s+\.text(?:\.\S+)?\s+\S+\s+([0-9a-fA-F]+)\s+"
            r"([0-9a-fA-F]+)\s+([0-9a-fA-F]+)", line)
        if m:
            return int(m.group(1), 16), int(m.group(2), 16), int(m.group(3), 16)
    fail(f"missing .text section in {path}:\n{res.stdout}")


def check_malformed_and_edge(tmp: Path, harness: Path):
    # Malformed-IR analyzer diagnostics and clean public-API rejection,
    # mirroring the direct x64 hardened analyzer coverage.
    malformed = [
        ("underflow", "stack underflow"),
        ("type-mismatch", "type mismatch"),
        ("bad-call", "call target"),
        ("bad-builtin", "invalid builtin call"),
        ("bad-builtin-arity", "invalid builtin call"),
        ("bad-label", "jump target label"),
        ("unresolved-label", "jump target label"),
        ("duplicate-label", "duplicate definition of label"),
        ("bad-local", "local index"),
        ("bad-global", "global index"),
        ("bad-string", "string index"),
        ("bad-struct-get", "invalid struct.get"),
    ]
    for case, needle in malformed:
        ar = emit(harness, ["analyze", case], expect_ok=False)
        if ar.returncode != 1:
            fail(f"analyze {case}: expected rc=1, got {ar.returncode} "
                 f"out={ar.stdout!r} err={ar.stderr!r}")
        if "E0000" not in ar.stderr or needle not in ar.stderr:
            fail(f"analyze {case}: missing diagnostic {needle!r}: "
                 f"{ar.stderr!r}")
        m = re.search(r"rc=1 issues=(\d+)", ar.stdout)
        if not m or int(m.group(1)) < 1:
            fail(f"analyze {case}: issue count missing: {ar.stdout!r}")
        mr = emit(harness, ["malformed", case], expect_ok=False)
        if mr.returncode != 1:
            fail(f"malformed {case}: expected clean rejection rc=1, got "
                 f"{mr.returncode} err={mr.stderr!r}")
        if "E0000" not in mr.stderr or needle not in mr.stderr:
            fail(f"malformed {case}: missing diagnostic {needle!r}: "
                 f"{mr.stderr!r}")
    print("malformed-IR analyzer/emit regression: OK")

    # Synthetic module without source_path: rows only for emitted code,
    # unreachable/zero-code lines absent, sequence end clamped, and the
    # deterministic "input.lore" fallback filename.
    for mode in ("obj", "exe"):
        out = tmp / f"edge.{mode}"
        emit(harness, [f"debug-edge-{mode}", str(out)])
        if not shutil.which("readelf"):
            continue
        addr, _off, size = parse_text_section(out)
        if size == 0:
            fail(f"debug-edge {mode}: empty .text")
        dec, rows = parse_decoded_rows(out)
        if "input.lore" not in dec:
            fail(f"debug-edge {mode}: fallback input.lore missing:\n{dec}")
        info = readelf_info_frames_fail(out, "info")
        if "input.lore" not in info:
            fail(f"debug-edge {mode}: fallback input.lore missing from "
                 f".debug_info:\n{info}")
        lines = {tok for tok, _a in rows}
        for present in ("10", "14"):
            if present not in lines:
                fail(f"debug-edge {mode}: missing line {present}:\n{dec}")
        for absent in ("11", "12", "13", "90", "91", "92"):
            if absent in lines:
                fail(f"debug-edge {mode}: zero-code/unreachable line {absent} "
                     f"got a row:\n{dec}")
        if not rows:
            fail(f"debug-edge {mode}: no decoded rows")
        prev = None
        end_rows = []
        for tok, a in rows:
            if prev is not None and a <= prev:
                fail(f"debug-edge {mode}: non-increasing row address {a:#x} "
                     f"after {prev:#x}:\n{dec}")
            prev = a
            if tok == "-":
                end_rows.append(a)
            elif not (addr <= a < addr + size):
                fail(f"debug-edge {mode}: row {a:#x} outside .text "
                     f"[{addr:#x},{addr + size:#x})")
        if len(end_rows) != 1:
            fail(f"debug-edge {mode}: expected one sequence end, got "
                 f"{end_rows}")
        end_a = end_rows[0]
        if end_a > addr + size:
            fail(f"debug-edge {mode}: end sequence {end_a:#x} exceeds .text "
                 f"end {addr + size:#x}")
        if end_a <= max(a for t, a in rows if t != "-"):
            fail(f"debug-edge {mode}: end sequence not after last code row")
        if mode == "exe":
            qemu = shutil.which("qemu-aarch64-static") or \
                shutil.which("qemu-aarch64")
            if qemu:
                os.chmod(out, 0o755)
                rr = run([qemu, str(out)])
                if rr.returncode != 0 or rr.stdout != "":
                    fail(f"debug-edge exe run failed: rc={rr.returncode} "
                         f"out={rr.stdout!r} err={rr.stderr!r}")
    print("debug-line row collection / fallback filename: OK")


def check_cli_paths(tmp: Path):
    lang = ROOT / "build" / "lang"
    if not lang.is_file() or not os.access(lang, os.X_OK):
        print("build/lang not built: skipping ARM64 CLI regression checks")
        return
    src = tmp / "cli-debug.lore"
    src.write_text(
        "fn add(a: i32, b: i32) -> i32 {\n"
        "    return a + b;\n"
        "}\n"
        "fn main() -> i32 {\n"
        "    print_i32(add(2, 3));\n"
        "    print_nl();\n"
        "    return 0;\n"
        "}\n", encoding="utf-8")
    for emit_kind in ("obj", "elf"):
        out = tmp / f"cli-debug.{emit_kind}"
        res = run([lang, "build", "--backend=arm64", f"--emit={emit_kind}",
                   str(src), "-o", str(out)])
        if res.returncode != 0:
            fail(f"CLI arm64 --emit={emit_kind} failed: {res.stderr}")
        if not shutil.which("readelf"):
            continue
        dec = readelf_decoded(out)
        if "cli-debug.lore" not in dec:
            fail(f"CLI arm64 {emit_kind}: missing leaf source filename:\n{dec}")
        if str(tmp) in dec:
            fail(f"CLI arm64 {emit_kind}: absolute host path leaked:\n{dec}")
        present = set(re.findall(r"cli-debug\.lore\s+(\d+)", dec))
        for line in ("2", "5", "6", "7"):
            if line not in present:
                fail(f"CLI arm64 {emit_kind}: missing source line {line}: "
                     f"{sorted(present)}")
    elf = tmp / "cli-debug.elf"
    if elf.exists() and shutil.which("qemu-aarch64-static"):
        os.chmod(elf, 0o755)
        rr = run([shutil.which("qemu-aarch64-static"), str(elf)])
        if rr.returncode != 0 or rr.stdout != "5\n":
            fail(f"CLI arm64 elf run failed: rc={rr.returncode} "
                 f"out={rr.stdout!r} err={rr.stderr!r}")
    # CLI arm64 build of a hardware-FP program runs and matches x86-64.
    fpcli = tmp / "cli-fp.lore"
    fpcli.write_text(
        'extern "lang" fn print_i64(x: i64);\n'
        'extern "lang" fn print_bool(b: bool);\n'
        'extern "lang" fn print_nl();\n'
        'fn main() -> i32 {\n'
        '  f64 a = 7.0 / 2.0;\n'
        '  f64 b = 0.0 / 0.0;\n'
        '  print_i64((a * 4.0) as i64); print_nl();\n'
        '  print_bool(b < 1.0); print_nl();\n'
        '  print_i64((-9.5) as i64); print_nl();\n'
        '  return 0;\n'
        '}\n', encoding="utf-8")
    fparm = tmp / "cli-fp.arm64"
    res = run([lang, "build", "--backend=arm64", str(fpcli), "-o",
               str(fparm)])
    if res.returncode != 0:
        fail(f"CLI arm64 f64 build failed: {res.stderr}")
    fpx64 = tmp / "cli-fp.x64"
    res = run([lang, "build", str(fpcli), "-o", str(fpx64)])
    if res.returncode != 0:
        fail(f"CLI x86-64 f64 build failed: {res.stderr}")
    qemu = shutil.which("qemu-aarch64-static") or shutil.which("qemu-aarch64")
    if qemu:
        os.chmod(fparm, 0o755)
        rr = run([qemu, str(fparm)])
        xr = run([fpx64])
        if (rr.returncode, rr.stdout, rr.stderr) != (xr.returncode,
                                                     xr.stdout, xr.stderr):
            fail(f"CLI arm64/x86 f64 mismatch: arm64=({rr.returncode}, "
                 f"{rr.stdout!r}, {rr.stderr!r}) "
                 f"x64=({xr.returncode}, {xr.stdout!r}, {xr.stderr!r})")
        if rr.stdout != "14\nfalse\n-9\n":
            fail(f"CLI arm64 f64 unexpected stdout {rr.stdout!r}")
    # CLI arm64 concurrency: `--emit=elf`/`--emit=obj` automatically select
    # the shared runtime like `lang build` does, so concurrency/Box modules
    # never fall into the single-threaded inline runtime.
    conc = ROOT / "tests" / "conformance" / "concurrency_core.lore"
    have_rt_asm = bool(
        os.environ.get("LANG_RUNTIME_AS") or os.environ.get("CLANG") or
        shutil.which("aarch64-linux-gnu-as") or shutil.which("clang"))
    if conc.is_file() and have_rt_asm:
        celf = tmp / "cli-conc.elf"
        res = run([lang, "build", "--backend=arm64", "--emit=elf",
                   str(conc), "-o", str(celf)])
        if res.returncode != 0:
            fail(f"CLI arm64 --emit=elf concurrency failed (auto shared "
                 f"runtime): {res.stderr}")
        celf2 = tmp / "cli-conc2.elf"
        res = run([lang, "build", "--backend=arm64", "--emit=elf",
                   str(conc), "-o", str(celf2)])
        if res.returncode != 0 or celf2.read_bytes() != celf.read_bytes():
            fail("CLI arm64 --emit=elf concurrency output not deterministic")
        sout = subprocess.run(
            [str(lang), "build", "--backend=arm64", "--emit=elf",
             str(conc)], stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        if sout.returncode != 0 or sout.stdout != celf.read_bytes():
            fail("CLI arm64 --emit=elf concurrency stdout emit mismatch: "
                 f"rc={sout.returncode} err={sout.stderr!r}")
        cobj = tmp / "cli-conc.o"
        res = run([lang, "build", "--backend=arm64", "--emit=obj",
                   str(conc), "-o", str(cobj)])
        if res.returncode != 0:
            fail(f"CLI arm64 --emit=obj concurrency failed: {res.stderr}")
        if shutil.which("readelf"):
            syms = run(["readelf", "-sW", str(cobj)]).stdout
            if "UND lang_rt_task_spawn" not in syms:
                fail("CLI arm64 --emit=obj concurrency did not select the "
                     "shared runtime ABI (lang_rt_task_spawn missing)")
            if "__lang_rt_print_u64" in syms:
                fail("CLI arm64 --emit=obj concurrency still emitted inline "
                     "runtime helpers")
        if qemu:
            os.chmod(celf, 0o755)
            rr = run([qemu, str(celf)], timeout=30)
            xexe = tmp / "cli-conc.x64"
            xr = run([lang, "build", str(conc), "-o", str(xexe)])
            if xr.returncode != 0:
                fail(f"CLI x86-64 concurrency build failed: {xr.stderr}")
            xrun = run([xexe], timeout=30)
            if (rr.returncode, rr.stdout, rr.stderr) != (xrun.returncode,
                                                         xrun.stdout,
                                                         xrun.stderr):
                fail("CLI arm64/x86 concurrency parity mismatch: "
                     f"arm64=({rr.returncode}, {rr.stdout!r}, "
                     f"{rr.stderr!r}) x64=({xrun.returncode}, "
                     f"{xrun.stdout!r}, {xrun.stderr!r})")
        print("ARM64 CLI concurrency auto shared-runtime selection: OK")
    # CLI compile diagnostics still fail closed with no output artifact.
    bad = tmp / "cli-bad.lore"
    bad.write_text("fn main() -> i32 { return missing_name; }\n",
                   encoding="utf-8")
    bad_out = tmp / "cli-bad.o"
    res = run([lang, "build", "--backend=arm64", "--emit=obj", str(bad),
               "-o", str(bad_out)])
    if res.returncode != 1:
        fail(f"CLI arm64 malformed source expected rc=1, got "
             f"{res.returncode}: {res.stderr}")
    if bad_out.exists():
        fail("CLI arm64 malformed source left an output artifact")
    print("ARM64 CLI emit/debug-line regression: OK")


def run_binary(qemu: str, path: Path):
    os.chmod(path, 0o755)
    return subprocess.run([qemu, str(path)], stdout=subprocess.PIPE,
                          stderr=subprocess.PIPE)


def emit_exe(harness: Path, src: Path, out: Path):
    emit(harness, ["emit-exe", str(src), str(out)])
    os.chmod(out, 0o755)
    return out


def make_tmp_tests(tmp: Path):
    core = tmp / "core_subset.lore"
    core.write_text('''\
extern "lang" fn print_i32(x: i32);
extern "lang" fn print_i64(x: i64);
extern "lang" fn print_u64(x: u64);
extern "lang" fn print_bool(b: bool);
extern "lang" fn print_nl();
extern "lang" fn assert(cond: bool);
extern "lang" fn str_len(s: str) -> usize;
extern "lang" fn str_concat(a: str, b: str) -> str;

global g_count: i32 = 7;
global g_big: u64 = 1234567890123u64;

struct Pair { a: i32, b: i64 }
enum Shape { Empty, Circle(i32), Rect(i32, i32) }

fn many(a: i32, b: i32, c: i32, d: i32, e: i32, f: i32, g: i32, h: i32,
        i: i32, j: i64) -> i64 {
  return (a + b + c + d + e + f + g + h + i) as i64 + j;
}
fn sum_loop(n: i32) -> i32 {
  i32 s = 0; i32 i = 0;
  while i < n {
    if i == 3 { i = i + 1; continue; }
    s = s + i; i = i + 1;
  }
  return s;
}
fn divmod(a: i64, b: i64) -> i64 { return (a / b) * 100i64 + (a % b); }
fn shape_score(s: Shape) -> i32 {
  match s {
    Shape::Empty => { return 0; },
    Shape::Circle => { return 10; },
    Shape::Rect => { return 20; },
  }
  return -1;
}
fn get_b(p: Pair) -> i64 { return p.b; }
fn main() -> i32 {
  assert(g_count == 7);
  assert(g_big == 1234567890123u64);
  g_count = g_count + 1;
  assert(g_count == 8);
  assert(many(1,2,3,4,5,6,7,8,9,100i64) == 145i64);
  assert(sum_loop(6) == 12);
  assert(divmod(17i64, 5i64) == 302i64);
  assert(divmod(-17i64, 5i64) == -302i64);
  assert(divmod(17i64, -5i64) == -298i64);

  str a = "";
  assert(str_len(a) == 0usize);
  str c = str_concat("hello", " world");
  assert(str_len(c) == 11usize);
  assert(c == "hello world");
  assert(c != "hello worl");
  assert(c < "hello worle");
  assert(c > "hello a");
  assert(c[0] == 104u8);
  assert(c[10] == 100u8);
  assert((255u8 as u32) == 255u32);
  assert((-1i8 as i32) == -1);
  assert((-300i16 as i32) == -300);

  i32[4] arr = [1, -2, 3, 4];
  i32[4] arr2 = arr;
  arr2[1] = 99;
  assert(arr[1] == -2);
  assert(arr2[1] == 99);
  assert(-7 / 2 == -3);
  assert(-7 % 2 == -1);
  assert((1 << 31) < 0);
  assert((1u32 << 31u32) == 2147483648u32);
  assert((-1i64 >> 1) == -1i64);
  assert((~0u32) == 4294967295u32);

  Pair p = Pair(1, 2i64);
  assert(get_b(p) == 2i64);
  p.b = p.b * 2i64;
  assert(p.b == 4i64);
  assert(shape_score(Shape::Empty) == 0);
  assert(shape_score(Shape::Circle(3)) == 10);
  assert(shape_score(Shape::Rect(3, 4)) == 20);

  print_i32(g_count); print_nl();
  print_i64(many(1,2,3,4,5,6,7,8,9,100i64)); print_nl();
  print_i32(sum_loop(6)); print_nl();
  print_i64(-123456789i64); print_nl();
  print_u64(18446744073709551615u64); print_nl();
  print_bool(c == "hello world"); print_nl();
  return 0;
}
''')
    f64 = tmp / "f64_subset.lore"
    f64.write_text('''\
extern "lang" fn print_bool(b: bool);
extern "lang" fn print_i64(x: i64);
extern "lang" fn print_nl();
extern "lang" fn assert(cond: bool);
fn main() -> i32 {
  f64 inf = 1.0 / 0.0;
  f64 nan = 0.0 / 0.0;
  assert(1.0 + 2.0 == 3.0);
  assert(0.5 + 0.25 == 0.75);
  assert(1.0 - 0.5 == 0.5);
  assert(2.0 * 3.0 == 6.0);
  assert(7.0 / 2.0 == 3.5);
  assert(-1.5 + 1.5 == 0.0);
  assert(-2.0 == -2.0);
  assert(1.5 < 2.5 && 1.5 <= 1.5 && 2.5 > 1.5 && 2.5 >= 2.5);
  assert(-0.0 == 0.0);
  assert(nan != nan);
  assert(!(nan == nan));
  assert(!(nan < 1.0) && !(nan <= 1.0) && !(nan > 1.0) && !(nan >= 1.0));
  assert(inf > 1.0e308);
  assert(-inf < -1.0e308);
  assert(0.1 + 0.2 > 0.3);
  assert((42) as f64 == 42.0);
  assert(((-42) as f64) == -0.0 - 42.0);
  assert((42) as i64 == 42i64);
  assert((42.9) as i64 == 42i64);
  assert((-42.9) as i64 == -42i64);
  assert((255.9) as u8 == 255u8);
  assert(5.0e-324 > 0.0);
  print_bool(inf == 1.0 / 0.0); print_nl();
  print_bool(nan != nan); print_nl();
  print_i64((42) as f64 as i64); print_nl();
  print_i64((-42.9) as i64); print_nl();
  return 0;
}
''')
    abort = tmp / "assert_fail.lore"
    abort.write_text('''\
extern "lang" fn assert(cond: bool);
fn main() -> i32 {
  assert(false);
  return 0;
}
''')
    hwfp = tmp / "hwfp.lore"
    hwfp.write_text('''\
extern "lang" fn print_i64(x: i64);
extern "lang" fn print_u64(x: u64);
extern "lang" fn print_bool(b: bool);
extern "lang" fn print_nl();
extern "lang" fn assert(cond: bool);

fn poly(a: f64, b: f64, c: f64) -> f64 {
  return a * b + c;
}
fn mix(i: i64, u: u64, d: f64) -> f64 {
  return (i as f64) * d + (u as f64);
}
fn pick(a: f64, b: f64) -> f64 {
  if a < b { return a; }
  return b;
}
fn main() -> i32 {
  f64 inf = 1.0 / 0.0;
  f64 nan = 0.0 / 0.0;
  // scalar arithmetic and negation in FP registers
  assert(poly(1.5, 4.0, -2.25) == 3.75);
  assert(pick(9.5, -3.5) == -3.5);
  assert(-(3.0 * -2.0) == 6.0);
  assert(7.0 / 4.0 == 1.75);
  assert(10.0 / 4.0 == 2.5);
  assert(inf * 2.0 == inf);
  assert(inf - inf != inf - inf);
  assert(1.0 + 2.0 * 3.0 == 7.0);
  // ordered/unordered comparisons and branches
  assert(!(nan == 1.0) && (nan != 1.0));
  assert(!(nan < nan) && !(nan <= nan) && !(nan > nan) && !(nan >= nan));
  assert(1.0 < 2.0 && 1.0 <= 1.0 && 2.0 > 1.0 && 1.0 >= 1.0);
  assert(!(2.0 < 1.0) && !(1.0 < 1.0) && !(1.0 > 2.0));
  assert(-0.0 == 0.0 && !(-0.0 < 0.0));
  if nan < 1.0 { assert(false); }
  if nan >= 1.0 { assert(false); }
  if !(nan != nan) { assert(false); }
  // integer <-> f64 conversions, both signednesses
  assert((0 as f64) == 0.0 && (-1 as f64) == -1.0);
  assert((9007199254740992i64 as f64) == 9007199254740992.0);
  assert((18446744073709551615u64 as f64) == 18446744073709551616.0);
  assert(mix(-7i64, 42u64, 2.0) == 28.0);
  assert((123.99) as i64 == 123i64);
  assert((-123.99) as i64 == -123i64);
  assert((0.0) as i64 == 0i64);
  assert((-0.0) as i64 == 0i64);
  assert((9223372036854775808.0) as i64 == -9223372036854775807i64 - 1i64);
  assert((1.5e19) as i64 == -9223372036854775807i64 - 1i64);
  assert((0.0) as u64 == 0u64);
  assert((-1.5) as u64 == 0u64);
  assert((-9223372036854775808.0) as u64 == 0u64);
  assert((1.5e19) as u64 == 15000000000000000000u64);
  assert((-1.5) as i32 == -1);
  assert((300.5) as u8 == 44u8);
  assert((128.7) as i8 == -128i8);
  // binary32 rounding through fcvt s,d / fcvt d,s
  assert(((0.1 as f32) as f64) != 0.1);
  assert(((0.5 as f32) as f64) == 0.5);
  assert(((16777217.0 as f32) as f64) == 16777216.0);
  assert(((1.0e300 as f32) as f64) > 1.0e38);
  assert(((1.0e-300 as f32) as f64) == 0.0);
  // subnormals must not be flushed to zero
  assert(5.0e-324 > 0.0);
  assert(5.0e-324 + 5.0e-324 == 1.0e-323);
  assert(2.2250738585072014e-308 / 2.0 > 0.0);
  assert(1.0e-320 * 2.0 == 2.0e-320);
  print_i64(poly(1.5, 4.0, -2.25) as i64); print_nl();
  print_u64((1.5e19) as u64); print_nl();
  print_bool(nan == nan); print_nl();
  print_bool(nan != nan); print_nl();
  return 0;
}
''')
    hwfpagg = tmp / "hwfp_agg.lore"
    hwfpagg.write_text('''\
extern "lang" fn print_i64(x: i64);
extern "lang" fn print_bool(b: bool);
extern "lang" fn print_nl();
extern "lang" fn assert(cond: bool);

global gsum: f64 = 0.0;
struct Vec { x: f64, y: f64 }

fn many(a: f64, b: f64, c: f64, d: f64, e: f64, f: f64, g: f64, h: f64,
        i: f64, j: f64) -> f64 {
  return a + b * 2.0 + c + d + e + f + g + h + i + j;
}
fn scale(v: Vec, k: f64) -> Vec {
  return Vec(v.x * k, v.y * k);
}
fn accum(v: f64) -> f64 {
  gsum = gsum + v;
  return gsum;
}
fn rec(n: i32, acc: f64) -> f64 {
  if n <= 0 { return acc; }
  return rec(n - 1, acc + (n as f64) * 0.5);
}
fn main() -> i32 {
  assert(many(1.0, 2.0, 3.0, 4.0, 5.0, 6.0, 7.0, 8.0, 9.0, 10.0) == 57.0);
  assert(rec(4, 0.0) == 5.0);
  Vec v = Vec(1.5, -2.5);
  Vec w = scale(v, 2.0);
  assert(w.x == 3.0 && w.y == -5.0);
  assert(accum(1.25) == 1.25);
  assert(accum(2.75) == 4.0);
  assert(gsum == 4.0);
  f64[3] arr = [1.5, 2.5, 3.5];
  assert(arr[0] + arr[1] + arr[2] == 7.5);
  arr[1] = arr[1] * 2.0;
  assert(arr[1] == 5.0);
  assert(scale(Vec(1.0, 2.0), 3.0).y + 4.0 == 10.0);
  print_i64((gsum * 1.5) as i64); print_nl();
  print_bool(rec(4, 0.0) == 5.0); print_nl();
  return 0;
}
''')
    ctraps = []
    trap_exprs = [
        ("nan_signed", "0.0 / 0.0", "i64"),
        ("inf_signed", "1.0 / 0.0", "i64"),
        ("neginf_signed", "-1.0 / 0.0", "i64"),
        ("pow2_64_u64", "1.8446744073709552e19", "u64"),
        ("pow2_64_signed", "1.8446744073709552e19", "i64"),
        ("below_neg2_63", "-9.2233720368547776e18", "i64"),
        ("below_neg2_63_u64", "-9.2233720368547776e18", "u64"),
        ("nan_u8", "0.0 / 0.0", "u8"),
        ("inf_i16", "1.0 / 0.0", "i16"),
    ]
    for name, expr, ty in trap_exprs:
        src = tmp / f"cast_trap_{name}.lore"
        src.write_text(
            'extern "lang" fn print_i64(x: i64);\n'
            'fn main() -> i32 {\n'
            f'  f64 v = {expr};\n'
            f'  print_i64((v as {ty}) as i64);\n'
            '  return 0;\n'
            '}\n')
        ctraps.append(src)
    agg = tmp / "agg_more.lore"
    agg.write_text('''\
extern "lang" fn print_i64(x: i64);
extern "lang" fn print_i32(x: i32);
extern "lang" fn print_bool(b: bool);
extern "lang" fn print_nl();
extern "lang" fn assert(cond: bool);

struct Inner { a: i32, b: i32 }
struct Outer { inner: Inner, flag: bool, pad: i32 }
struct Big { f0: i64, f1: i64, f2: i64, f3: i64, f4: i64,
             f5: i64, f6: i64, f7: i64, f8: i64, f9: i64 }

fn bump(o: Outer) -> Outer {
  o.inner.b = o.inner.b + 10;
  return o;
}
fn big_sum(b: Big) -> i64 {
  return b.f0 + b.f1 + b.f2 + b.f3 + b.f4 + b.f5 + b.f6 + b.f7 +
         b.f8 + b.f9;
}
fn main() -> i32 {
  // >8-word array copy exercises the unrolled/looped aggregate copy path.
  i64[12] arr = [1i64, 2i64, 3i64, 4i64, 5i64, 6i64, 7i64, 8i64,
                 9i64, 10i64, 11i64, 12i64];
  i64[12] cp = arr;
  cp[5] = 777i64;
  cp[11] = -5i64;
  assert(arr[5] == 6i64 && arr[11] == 12i64);
  assert(cp[5] == 777i64 && cp[11] == -5i64);
  // Nested struct value copy, field update, parameter/return copies.
  Outer o = Outer(Inner(3, 4), true, 9);
  Outer p = bump(o);
  assert(o.inner.b == 4 && p.inner.b == 14);
  assert(p.flag && p.pad == 9 && p.inner.a == 3);
  // >8-field struct copy and field update keep value semantics.
  Big b = Big(1i64, 2i64, 3i64, 4i64, 5i64, 6i64, 7i64, 8i64,
              9i64, 10i64);
  Big c = b;
  c.f0 = 100i64;
  c.f9 = 1000i64;
  assert(big_sum(b) == 55i64);
  assert(big_sum(c) == 1144i64);
  print_i64(cp[5] + arr[11]); print_nl();
  print_i64(big_sum(c) + (p.inner.b as i64)); print_nl();
  print_bool(p.flag && big_sum(b) == 55i64); print_nl();
  return 0;
}
''')
    return core, f64, abort, hwfp, hwfpagg, ctraps, agg


def parse_vec_stats(text: str):
    out = {}
    for line in text.splitlines():
        if "=" in line:
            k, v = line.split("=", 1)
            out[k.strip()] = int(v.strip())
    return out


def check_neon_vectorize(tmp: Path, harness: Path, qemu, lang_bin: Path,
                         have_lang: bool):
    """NEON packed-loop vectorization: execution, trap parity, odd tails,
    alias/constant-store safety, fallback and deterministic receipts."""
    qemu_bin = qemu or (shutil.which("qemu-aarch64-static") or
                        shutil.which("qemu-aarch64"))

    def run_pair(src: Path, want_rc: int, want_trap=None,
                 expect_out=None, compare_vm=True):
        exe = tmp / (src.stem + ".neon.arm64")
        emit(harness, ["emit-exe", str(src), str(exe)])
        if not qemu_bin:
            return None
        got = run_binary(qemu_bin, exe)
        got_out = got.stdout.decode()
        got_err = got.stderr.decode()
        want_out = (expect_out.decode() if isinstance(expect_out, bytes)
                    else expect_out)
        want_trap_s = (want_trap.decode() if isinstance(want_trap, bytes)
                       else want_trap)
        if got.returncode != want_rc:
            fail(f"{src.name}: neon rc={got.returncode}, expected {want_rc}; "
                 f"stderr={got_err!r}")
        if want_trap_s is not None and want_trap_s not in got_err:
            fail(f"{src.name}: neon stderr={got_err!r}, expected "
                 f"{want_trap_s!r}")
        if want_out is not None and got_out != want_out:
            fail(f"{src.name}: neon stdout={got_out!r}, expected "
                 f"{want_out!r}")
        if have_lang:
            if compare_vm:
                vm = run([lang_bin, "run", str(src)])
                if want_rc == 0 and (vm.returncode, vm.stdout) != (
                        got.returncode, got_out):
                    fail(f"{src.name}: neon/VM mismatch: vm="
                         f"{(vm.returncode, vm.stdout)!r} arm="
                         f"{(got.returncode, got_out)!r}")
                if want_trap_s is not None and (vm.returncode != 101 or
                                                want_trap_s not in vm.stderr):
                    fail(f"{src.name}: VM trap mismatch: {vm.returncode} "
                         f"{vm.stderr!r}")
            x64 = tmp / (src.stem + ".neon.x64")
            br = run([lang_bin, "build", str(src), "-o", str(x64)])
            if br.returncode != 0:
                fail(f"{src.name}: x64 build failed: {br.stderr}")
            xr = run([x64])
            if (xr.returncode, xr.stdout) != (got.returncode, got_out):
                fail(f"{src.name}: neon/x64 mismatch: x64="
                     f"{(xr.returncode, xr.stdout)!r} arm="
                     f"{(got.returncode, got_out)!r}")
            if want_trap_s is not None and (xr.returncode != 101 or
                                            want_trap_s not in xr.stderr):
                fail(f"{src.name}: x64 trap mismatch: {xr.stderr!r}")
        return got

    # 1. Exact receipts and determinism for one f64 loop with an odd tail.
    f64src = tmp / "neon_f64_odd.lore"
    f64src.write_text("""\
fn main() -> i32 {
  f64[17] a = [1.0,2.0,3.0,4.0,5.0,6.0,7.0,8.0,9.0,10.0,11.0,12.0,13.0,14.0,15.0,16.0,17.0];
  f64[17] b = [2.0,4.0,6.0,8.0,10.0,12.0,14.0,16.0,18.0,20.0,22.0,24.0,26.0,28.0,30.0,32.0,34.0];
  f64[17] c = [0.5,1.0,1.5,2.0,0.5,1.0,1.5,2.0,0.5,1.0,1.5,2.0,0.5,1.0,1.5,2.0,0.5];
  i32 i = 0;
  while i < 17 {
    a[i] = (a[i] + b[i]) * c[i] - b[i] / 2.0;
    i = i + 1;
  }
  i32 k = 0;
  while k < 17 {
    print_i32(a[k] as i32); print_nl();
    k = k + 1;
  }
  return 0;
}
""")
    asm = emit(harness, ["emit-asm", str(f64src), "1"]).stdout
    for marker in ("fadd v", "fmul v", "fsub v", "fdiv v", "ldr q",
                   "str q", "dup v", "movi v"):
        if marker not in asm:
            fail(f"NEON f64 assembly missing {marker!r}")
    stf1 = tmp / "neon1.elf"
    stf2 = tmp / "neon2.elf"
    r1 = run([harness, "emit-exe-stats", str(f64src), str(stf1), "1"])
    r2 = run([harness, "emit-exe-stats", str(f64src), str(stf2), "1"])
    if r1.returncode != 0 or r2.returncode != 0:
        fail(f"neon stats emit failed: {r1.stderr!r} {r2.stderr!r}")
    if r1.stdout != r2.stdout or stf1.read_bytes() != stf2.read_bytes():
        fail("NEON stats/ELF not deterministic")
    st = parse_vec_stats(r1.stdout)
    if (st.get("loops_vectorized") != 1 or
            st.get("vector_packed_elements") != 16 or
            st.get("vector_tail_elements") != 1 or
            st.get("vector_loop_bytes", 0) <= 0):
        fail(f"NEON f64 receipt mismatch: {st}")
    clang = shutil.which("clang")
    if clang:
        asmf = tmp / "neon_f64.s"
        asmf.write_text(asm)
        res = run([clang, "--target=aarch64-linux-gnu", "-c", str(asmf),
                   "-o", str(tmp / "neon_f64.o")])
        if res.returncode != 0:
            fail(f"clang failed to assemble NEON asm:\n{res.stderr}")
    run_pair(f64src, 0)

    # 2. Broad integer + f64 operation coverage, odd tails and alias snapshot.
    ops = tmp / "neon_ops.lore"
    ops.write_text("""\
fn main() -> i32 {
  i32[17] ia = [1,-2,3,-4,5,-6,7,-8,9,-10,11,-12,13,-14,15,-16,17];
  i32[17] ib = [3,1,4,1,5,9,2,6,5,3,5,8,9,7,9,3,2];
  i32 i0 = 0;
  while i0 < 17 { ia[i0] = (ia[i0] + ib[i0]) * 3 - (ia[i0] >> 2); i0 = i0 + 1; }
  i32 k0 = 0;
  while k0 < 17 { print_i32(ia[k0]); print_nl(); k0 = k0 + 1; }
  i32[17] ic = [0,1,-2,3,-4,5,-6,7,-8,9,-10,11,-12,13,-14,15,-16];
  i32 i1 = 0;
  while i1 < 17 { ic[i1] = -ic[i1] ^ 5; i1 = i1 + 1; }
  i32 i2 = 0;
  while i2 < 17 { ic[i2] = ~ic[i2]; i2 = i2 + 1; }
  i32 i3 = 0;
  while i3 < 17 { ic[i3] = ic[i3] & 255; i3 = i3 + 1; }
  i32 k1 = 0;
  while k1 < 17 { print_i32(ic[k1]); print_nl(); k1 = k1 + 1; }
  i64[17] la = [1,-2,3,-4,5,-6,7,-8,9,-10,11,-12,13,-14,15,-16,17];
  i64[17] lb = [3,1,4,1,5,9,2,6,5,3,5,8,9,7,9,3,2];
  i32 i4 = 0;
  while i4 < 17 { la[i4] = (la[i4] * lb[i4] + la[i4]) >> 1; i4 = i4 + 1; }
  i32 k2 = 0;
  while k2 < 17 { print_i64(la[k2]); print_nl(); k2 = k2 + 1; }
  f64[17] fa = [1.0,-2.0,3.0,-4.0,5.0,-6.0,7.0,-8.0,9.0,-10.0,11.0,-12.0,13.0,-14.0,15.0,-16.0,17.0];
  i32 i5 = 0;
  while i5 < 17 { fa[i5] = -(fa[i5] * 3.0 - 1.5) / 2.0; i5 = i5 + 1; }
  i32 k3 = 0;
  while k3 < 17 { print_i32(fa[k3] as i32); print_nl(); k3 = k3 + 1; }
  i32[16] copy_src = [3,1,4,1,5,9,2,6,5,3,5,8,9,7,9,3];
  i32[16] copy_dst = copy_src;
  i32 i6 = 0;
  while i6 < 16 { copy_dst[i6] = copy_src[i6]; i6 = i6 + 1; }
  i32 k4 = 0;
  while k4 < 16 { print_i32(copy_dst[k4]); print_nl(); k4 = k4 + 1; }
  return 0;
}
""")
    ops_asm = emit(harness, ["emit-asm", str(ops), "1"]).stdout
    for marker in ("add v", "sub v", "mul v", "smull v", "umull v",
                   "shl v", "sshr v", "fneg v", "not v",
                   "eor v", "and v", "cmeq v"):
        if marker not in ops_asm:
            fail(f"NEON integer assembly missing {marker!r}")
    run_pair(ops, 0)
    # Unsigned 32/64-bit packed multiply/shift wrap modulo width (native
    # direct parity; the VM intentionally traps unsigned overflow).
    uns = tmp / "neon_unsigned.lore"
    uns.write_text("""\
fn main() -> i32 {
  u32[17] ua = [4000000000u32,1u32,2u32,3u32,4u32,5u32,6u32,7u32,8u32,9u32,10u32,11u32,12u32,13u32,14u32,15u32,16u32];
  u32[17] ub = [7u32,3u32,5u32,2u32,9u32,4u32,6u32,8u32,1u32,3u32,5u32,7u32,9u32,2u32,4u32,6u32,8u32];
  i32 i0 = 0;
  while i0 < 17 { ua[i0] = (ua[i0] + ub[i0]) * 3u32; i0 = i0 + 1; }
  i32 i1 = 0;
  while i1 < 17 { ua[i1] = ua[i1] >> 5; i1 = i1 + 1; }
  i32 k0 = 0;
  while k0 < 17 { print_u32(ua[k0]); print_nl(); k0 = k0 + 1; }
  u64[17] uu = [1u64,2u64,3u64,4u64,5u64,6u64,7u64,8u64,9u64,10u64,11u64,12u64,13u64,14u64,15u64,16u64,17u64];
  u64[17] uv = [9000000000u64,1u64,2u64,3u64,4u64,5u64,6u64,7u64,8u64,9u64,10u64,11u64,12u64,13u64,14u64,15u64,16u64];
  i32 i2 = 0;
  while i2 < 17 { uu[i2] = uu[i2] * uv[i2] ^ (uv[i2] << 7); i2 = i2 + 1; }
  i32 k1 = 0;
  while k1 < 17 { print_u64(uu[k1]); print_nl(); k1 = k1 + 1; }
  return 0;
}
""")
    uns_asm = emit(harness, ["emit-asm", str(uns), "1"]).stdout
    for marker in ("mul v", "umull v", "ushr v", "shl v", "eor v"):
        if marker not in uns_asm:
            fail(f"NEON unsigned assembly missing {marker!r}")
    run_pair(uns, 0, compare_vm=False)

    # Constant broadcast stores (i32 and f64) with odd tails.
    cfill = tmp / "neon_const.lore"
    cfill.write_text("""\
fn main() -> i32 {
  i32[17] a = [0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0];
  i32 i = 0;
  while i < 17 { a[i] = 7; i = i + 1; }
  f64[17] b = [1.0,1.0,1.0,1.0,1.0,1.0,1.0,1.0,1.0,1.0,1.0,1.0,1.0,1.0,1.0,1.0,1.0];
  i32 i2 = 0;
  while i2 < 17 { b[i2] = 2.5; i2 = i2 + 1; }
  i32 k = 0;
  while k < 17 {
    print_i32(a[k]); print_nl();
    print_i32(b[k] as i32); print_nl();
    k = k + 1;
  }
  return 0;
}
""")
    cst = tmp / "neon_const.elf"
    cr = run([harness, "emit-exe-stats", str(cfill), str(cst), "1"])
    if cr.returncode != 0:
        fail(f"neon const stats failed: {cr.stderr!r}")
    cstv = parse_vec_stats(cr.stdout)
    if (cstv.get("loops_vectorized") != 2 or
            cstv.get("vector_packed_elements") != 32 or
            cstv.get("vector_tail_elements") != 2):
        fail(f"neon const receipt mismatch: {cstv}")
    run_pair(cfill, 0)

    # Alias snapshot: b = a then update a from both arrays.
    alias = tmp / "neon_alias.lore"
    alias.write_text("""\
fn main() -> i32 {
  f64[16] a = [1.0,2.0,3.0,4.0,5.0,6.0,7.0,8.0,9.0,10.0,11.0,12.0,13.0,14.0,15.0,16.0];
  f64[16] b = a;
  i32 i = 0;
  while i < 16 { a[i] = a[i] + b[i]; i = i + 1; }
  print_i32(a[0] as i32); print_nl();
  print_i32(a[15] as i32); print_nl();
  print_i32(b[0] as i32); print_nl();
  print_i32(b[15] as i32); print_nl();
  return 0;
}
""")
    run_pair(alias, 0, expect_out=b"2\n32\n1\n16\n")

    # 3. Trap parity in packed lanes and scalar tail, plus scalar fallback.
    def test_i32_trap(name, body, setup, init_a=None, init_b=None):
        av = init_a if init_a is not None else [1] * 17
        bv = init_b if init_b is not None else [1] * 17
        src = tmp / f"neon_{name}.lore"
        src.write_text(
            "fn main() -> i32 {\n"
            f"  i32[17] a = [{', '.join(map(str, av))}];\n"
            f"  i32[17] b = [{', '.join(map(str, bv))}];\n"
            f"{setup}"
            "  i32 i = 0;\n"
            f"  while i < 17 {{ a[i] = {body}; i = i + 1; }}\n"
            "  print_i32(a[0]); print_nl();\n  return 0;\n}\n")
        run_pair(src, 101, b"R0002", b"")

    for pos in (2, 3, 16):
        test_i32_trap(f"i32_add_trap_{pos}", "a[i] + b[i]",
                      f"  a[{pos}] = 2147483647;\n", [1] * 17, [1] * 17)
        test_i32_trap(f"i32_mul_trap_{pos}", "a[i] * b[i]",
                      f"  a[{pos}] = 46341;\n  b[{pos}] = 46341;\n",
                      [2] * 17, [3] * 17)
        test_i32_trap(f"i32_neg_trap_{pos}", "-a[i]",
                      f"  a[{pos}] = -2147483647 - 1;\n",
                      [1] * 17, [0] * 17)
    for pos in (2, 3, 16):
        src = tmp / f"neon_i64_add_trap_{pos}.lore"
        av = ["1"] * 17
        av[pos] = "9223372036854775807"
        src.write_text(
            "fn main() -> i32 {\n"
            f"  i64[17] a = [{', '.join(av)}];\n"
            f"  i64[17] b = [{', '.join(['1'] * 17)}];\n"
            "  i32 i = 0;\n"
            "  while i < 17 { a[i] = a[i] + b[i]; i = i + 1; }\n"
            "  print_i64(a[0]); print_nl();\n  return 0;\n}\n")
        run_pair(src, 101, b"R0002", b"")
        src = tmp / f"neon_i64_mul_trap_{pos}.lore"
        av = ["1"] * 17
        bv = ["3"] * 17
        if pos == 16:
            av[pos], bv[pos] = "4611686018427387904", "4"
        else:
            av[pos], bv[pos] = "4294967296", "2147483648"
        src.write_text(
            "fn main() -> i32 {\n"
            f"  i64[17] a = [{', '.join(av)}];\n"
            f"  i64[17] b = [{', '.join(bv)}];\n"
            "  i32 i = 0;\n"
            "  while i < 17 { a[i] = a[i] * b[i]; i = i + 1; }\n"
            "  print_i64(a[0]); print_nl();\n  return 0;\n}\n")
        run_pair(src, 101, b"R0002", b"")
    src = tmp / "neon_i64_neg_trap.lore"
    src.write_text(
        "fn main() -> i32 {\n"
        "  i64[17] a = [" + ", ".join(["1"] * 17) + "];\n"
        "  a[16] = -9223372036854775807 - 1;\n"
        "  i32 i = 0;\n"
        "  while i < 17 { a[i] = -a[i]; i = i + 1; }\n"
        "  print_i64(a[0]); print_nl();\n  return 0;\n}\n")
    run_pair(src, 101, b"R0002", b"")

    # Integer division falls back to scalar with exact R0003/R0002 traps.
    div0 = tmp / "neon_div0.lore"
    div0.write_text(
        "fn main() -> i32 {\n"
        "  i32[16] a = [" + ", ".join(["10"] * 16) + "];\n"
        "  i32[16] b = [" + ", ".join(["1"] * 16) + "];\n"
        "  b[5] = 0;\n"
        "  i32 i = 0;\n"
        "  while i < 16 { a[i] = a[i] / b[i]; i = i + 1; }\n"
        "  print_i32(a[0]); print_nl();\n  return 0;\n}\n")
    run_pair(div0, 101, b"R0003", b"")
    dt = tmp / "neon_div0.elf"
    dr = run([harness, "emit-exe-stats", str(div0), str(dt), "1"])
    if parse_vec_stats(dr.stdout).get("loops_vectorized") != 0:
        fail("division loop must stay scalar")
    divmin = tmp / "neon_divmin.lore"
    divmin.write_text(
        "fn main() -> i32 {\n"
        "  i32[16] a = [" + ", ".join(["10"] * 16) + "];\n"
        "  i32[16] b = [" + ", ".join(["1"] * 16) + "];\n"
        "  a[3] = -2147483647 - 1;\n  b[3] = -1;\n"
        "  i32 i = 0;\n"
        "  while i < 16 { a[i] = a[i] / b[i]; i = i + 1; }\n"
        "  print_i32(a[0]); print_nl();\n  return 0;\n}\n")
    run_pair(divmin, 101, b"R0002", b"")

    # f64 reduction and dynamic bounds stay scalar and match the reference.
    fallback = tmp / "neon_fallback.lore"
    fallback.write_text("""\
fn sum_all(a: f64[16]) -> f64 {
  f64 s = 0.0;
  i32 i = 0;
  while i < 16 { s = s + a[i]; i = i + 1; }
  return s;
}
fn scale_n(a: f64[16], n: i32) -> i32 {
  i32 i = 0;
  while i < n { a[i] = a[i] * 2.0; i = i + 1; }
  return a[0] as i32;
}
fn main() -> i32 {
  f64[16] a = [10000000000000000.0,1.0,-10000000000000000.0,1.0,10000000000000000.0,1.0,-10000000000000000.0,1.0,10000000000000000.0,1.0,-10000000000000000.0,1.0,10000000000000000.0,1.0,-10000000000000000.0,1.0];
  print_i32(sum_all(a) as i32); print_nl();
  print_i32(scale_n(a, 4)); print_nl();
  return 0;
}
""")
    fb = tmp / "neon_fallback.elf"
    fbr = run([harness, "emit-exe-stats", str(fallback), str(fb), "1"])
    if fbr.returncode != 0:
        fail(f"neon fallback stats failed: {fbr.stderr!r}")
    fbst = parse_vec_stats(fbr.stdout)
    if (fbst.get("loops_vectorized") != 0 or
            fbst.get("vector_packed_elements") != 0 or
            fbst.get("vector_tail_elements") != 0 or
            fbst.get("vector_loop_bytes") != 0):
        fail(f"fallback must not vectorize: {fbst}")
    run_pair(fallback, 0)

    # NEON integer min/max reductions with odd tails, scalar horizontal
    # combine, u64 sign-bias, exact receipts and f64 reduction fallback.
    red = tmp / "neon_reduce.lore"
    red.write_text("""\
fn main() -> i32 {
  i32[17] a = [3,1,4,-1,5,9,2,6,5,3,5,8,9,7,9,3,-7];
  i32 mn = 100;
  i32 i0 = 0;
  while i0 < 17 { if a[i0] < mn { mn = a[i0]; } i0 = i0 + 1; }
  print_i32(mn); print_nl();
  u32[17] b = [3u32,1u32,4000000000u32,1u32,5u32,9u32,2u32,6u32,5u32,3u32,5u32,8u32,9u32,7u32,9u32,3u32,4294967200u32];
  u32 mx = 0u32;
  i32 i1 = 0;
  while i1 < 17 { if b[i1] > mx { mx = b[i1]; } i1 = i1 + 1; }
  print_u32(mx); print_nl();
  i64[17] c = [3,1,4000000000000000000,-1,5,9,2,6,5,3,5,8,9,7,9,3,-7];
  i64 ci = 100;
  i32 i2 = 0;
  while i2 < 17 { if ci > c[i2] { ci = c[i2]; } i2 = i2 + 1; }
  print_i64(ci); print_nl();
  u64[17] d = [3u64,1u64,18446744073709551600u64,1u64,5u64,9u64,2u64,6u64,5u64,3u64,5u64,8u64,9u64,7u64,9u64,3u64,4000000000000000000u64];
  u64 du = 0u64;
  i32 i3 = 0;
  while i3 < 17 { if d[i3] > du { du = d[i3]; } i3 = i3 + 1; }
  print_u64(du); print_nl();
  f64[17] f = [1.0,-2.0,3.0,-4.0,5.0,-6.0,7.0,-8.0,9.0,-10.0,11.0,-12.0,13.0,-14.0,15.0,-16.0,-17.0];
  f64 fm = 100.0;
  i32 i4 = 0;
  while i4 < 17 { if f[i4] < fm { fm = f[i4]; } i4 = i4 + 1; }
  print_i32(fm as i32); print_nl();
  return 0;
}
""")
    red_asm = emit(harness, ["emit-asm", str(red), "1"]).stdout
    for marker in ("cmgt v", "not v", "orr v", "umov"):
        if marker not in red_asm:
            fail(f"NEON reduction assembly missing {marker!r}")
    rst1 = tmp / "neon_reduce1.elf"
    rst2 = tmp / "neon_reduce2.elf"
    rr1 = run([harness, "emit-exe-stats", str(red), str(rst1), "1"])
    rr2 = run([harness, "emit-exe-stats", str(red), str(rst2), "1"])
    if rr1.returncode != 0 or rr2.returncode != 0:
        fail(f"neon reduction stats failed: {rr1.stderr!r} {rr2.stderr!r}")
    if rr1.stdout != rr2.stdout or rst1.read_bytes() != rst2.read_bytes():
        fail("NEON reduction stats/ELF not deterministic")
    rstat = parse_vec_stats(rr1.stdout)
    if (rstat.get("loops_vectorized") != 4 or
            rstat.get("vector_reduction_loops") != 4 or
            rstat.get("vector_reduction_elements") != 68 or
            rstat.get("vector_packed_elements") != 64 or
            rstat.get("vector_tail_elements") != 4):
        fail(f"NEON reduction receipt mismatch: {rstat}")
    run_pair(red, 0)
    print("NEON packed-loop vectorization: OK")


def main() -> int:
    tmp = Path(tempfile.mkdtemp(prefix="lang-arm64-direct-test-"))
    try:
        harness = compile_harness(tmp)
        core, f64src, abort, hwfp, hwfpagg, ctraps, aggsrc = make_tmp_tests(tmp)

        # 1. Deterministic assembly and clang syntax cross-check.
        asm1 = emit(harness, ["emit-asm", str(ROOT / "tests/vm/fib.lore")]).stdout
        asm2 = emit(harness, ["emit-asm", str(ROOT / "tests/vm/fib.lore")]).stdout
        if asm1 != asm2:
            fail("assembly rendering is not deterministic")
        for marker in (".text", "main:", "lang_fn_0_fib:", "\tstp",
                       "\tbl ", "\tstr ", "\tldr ", "\tcmp "):
            if marker not in asm1:
                fail(f"assembly missing expected marker {marker!r}")
        f64asm = emit(harness, ["emit-asm", str(f64src)]).stdout
        hwfpasma = emit(harness, ["emit-asm", str(hwfp)]).stdout
        hwfpaggasm = emit(harness, ["emit-asm", str(hwfpagg)]).stdout
        peeph = tmp / "peeph_ids.lore"
        peeph.write_text('''\
extern "lang" fn print_i64(x: i64);
extern "lang" fn print_nl();
fn bitids(x: i64) -> i64 {
  i64 a = x & x;
  i64 b = x | x;
  i64 c = x ^ x;
  i64 d = x & -1i64;
  i64 e = x ^ 0i64;
  return a + b + c + d + e;
}
fn main() -> i32 {
  print_i64(bitids(5)); print_nl();
  return 0;
}
''')
        peephasm = emit(harness, ["emit-asm", str(peeph)]).stdout
        if "__lang_rt_f64" in hwfpaggasm:
            fail("aggregate f64 assembly uses software float helpers")
        if "__lang_rt_f64" in f64asm or "__lang_rt_f64" in hwfpasma:
            fail("f64 assembly still uses software float helpers")
        fpasm = f64asm + hwfpasma
        for marker in ("\tfadd d0", "\tfsub d0", "\tfmul d0",
                       "\tfdiv d0", "\tfneg d0", "\tfcmp d0, d1",
                       "\tscvtf d0", "\tucvtf d0", "\tfcvtzs x9, d0",
                       "\tfcvtzu x9, d0", "\tfcvt s0, d0",
                       "\tfcvt d0, s0", "\tfmov d0, x9",
                       "\tfmov x9, d0", "\tldr d0, [sp"):
            if marker not in fpasm:
                fail(f"f64 assembly missing hardware FP marker "
                     f"{marker!r}")
        # Integer-only programs must not grow any FP code.
        for marker in ("fadd", "fdiv", "scvtf", "fcvtzs"):
            if marker in asm1:
                fail(f"integer-only assembly unexpectedly contains {marker}")
        # Encoder peepholes elide self-moves and zero add/sub/shift-immediate
        # instructions across generated assembly.
        allasm = asm1 + f64asm + hwfpasma + hwfpaggasm + peephasm
        for pat in (r"\bmov (x\d+), \1\b", r"\badd (x\d+), \1, #0\b",
                    r"\bsub (x\d+), \1, #0\b",
                    r"\blsl (x\d+), \1, #0\b",
                    r"\blsr (x\d+), \1, #0\b",
                    r"\basr (x\d+), \1, #0\b",
                    r"\band (x\d+), \1, \1\b",
                    r"\borr (x\d+), \1, \1\b",
                    r"\beor (x\d+), \1, \1\b",
                    r"\band (x\d+), \1, #0x(?:0|ffffffffffffffff)\b",
                    r"\beor (x\d+), \1, #0x0\b"):
            if re.search(pat, allasm):
                fail(f"arm64 peephole missed redundant instruction {pat!r}")
        # Hardware-FP object and executable emission stay deterministic.
        fpobj1 = tmp / "hwfp1.o"
        fpobj2 = tmp / "hwfp2.o"
        emit(harness, ["emit-obj", str(hwfp), str(fpobj1)])
        emit(harness, ["emit-obj", str(hwfp), str(fpobj2)])
        if fpobj1.read_bytes() != fpobj2.read_bytes():
            fail("hardware-FP object emission is not deterministic")
        fpexe1 = tmp / "hwfp1.elf"
        fpexe2 = tmp / "hwfp2.elf"
        emit_exe(harness, hwfp, fpexe1)
        emit_exe(harness, hwfp, fpexe2)
        if fpexe1.read_bytes() != fpexe2.read_bytes():
            fail("hardware-FP executable emission is not deterministic")
        fibasm = tmp / "fib.s"
        fibasm.write_text(asm1)
        hwfpasmfile = tmp / "hwfp.s"
        hwfpasmfile.write_text(hwfpasma)
        clang = shutil.which("clang")
        if clang:
            for name, path in (("fib", fibasm), ("hwfp", hwfpasmfile)):
                res = run([clang, "--target=aarch64-linux-gnu", "-c",
                           str(path), "-o", str(tmp / f"{name}_clang.o")])
                if res.returncode != 0:
                    fail(f"clang failed to assemble rendered GAS text "
                         f"({name}):\n{res.stderr}")
            print("clang assembly cross-check: OK")
        else:
            print("clang not found: skipping assembly syntax cross-check")

        # 2. Deterministic ET_REL object + ELF/section/relocation checks.
        obj1 = tmp / "fib1.o"
        obj2 = tmp / "fib2.o"
        emit(harness, ["emit-obj", str(ROOT / "tests/vm/fib.lore"), str(obj1)])
        emit(harness, ["emit-obj", str(ROOT / "tests/vm/fib.lore"), str(obj2)])
        o1 = obj1.read_bytes()
        o2 = obj2.read_bytes()
        if o1 != o2:
            fail("object emission is not deterministic")
        objs, rtypes = check_object(o1)
        print(f"object: {len(o1)} bytes, .text={objs[1]['size']} bytes, "
              f"reloc types={sorted(rtypes)}")

        # 3. Deterministic freestanding ET_EXEC with W^X layout.
        hello1 = emit_exe(harness, ROOT / "tests/vm/hello.lore",
                          tmp / "hello1.arm64")
        hello2 = emit_exe(harness, ROOT / "tests/vm/hello.lore",
                          tmp / "hello2.arm64")
        h1 = hello1.read_bytes()
        if h1 != hello2.read_bytes():
            fail("executable emission is not deterministic")
        hdr, phdrs = check_executable(h1)
        if len(h1) > 4096:
            fail(f"hello executable {len(h1)} bytes exceeds 4 KiB budget")
        print(f"hello ELF size: {len(h1)} bytes, entry={hdr['entry']:#x}")
        check_readelf(tmp, obj1, hello1)
        check_debug_lines(tmp, harness)
        check_malformed_and_edge(tmp, harness)
        check_cli_paths(tmp)

        # 4. Execution (qemu-aarch64-static) + optional x86-64 parity.
        qemu = shutil.which("qemu-aarch64-static") or shutil.which("qemu-aarch64")
        lang_bin = ROOT / "build" / "lang"
        have_lang = lang_bin.is_file() and os.access(lang_bin, os.X_OK)
        cases = [
            (ROOT / "tests/vm/hello.lore", b"hello\n", 0, b""),
            (ROOT / "tests/vm/fib.lore", b"55\n", 0, b""),
            (ROOT / "tests/vm/exit7.lore", b"", 7, b""),
            (ROOT / "tests/vm/overflow.lore", b"", 101, b"R0002"),
            (ROOT / "tests/vm/divzero.lore", b"", 101, b"R0003"),
            (ROOT / "tests/vm/trap_bounds.lore", b"", 101, b"R0001"),
            (ROOT / "tests/conformance/trap_contract_requires.lore",
             b"", 101, b"R0004"),
            (ROOT / "tests/conformance/trap_contract_ensures.lore",
             b"", 101, b"R0004"),
            (ROOT / "tests/conformance/contract_runtime_ok.lore",
             b"", 0, b""),
            (ROOT / "tests/conformance/defer_labeled.lore",
             b"f21:41\n31:7\nd:0\n415\n", 0, b""),
            (ROOT / "tests/conformance/try_coalesce_errdefer.lore",
             b"-g7:!-g7:12\nd:de:12\n5:s9:3:s6\n", 0, b""),
            (ROOT / "tests/conformance/drop_semantics.lore",
             b"d1::t2d2:m5b5:m6m7d6:d8:t5d5:"
             b"d1-d2d310:d1+d420:d1d2d31:d7", 0, b""),
            (ROOT / "tests/conformance/drop_nested_aggregate.lore",
             b"m:d1d3:c15d4d6::::d13d10d11d7d9", 0, b""),
            (ROOT / "tests/conformance/drop_match_payload.lore",
             b"A1d11:d3B22:hd44:hd55:id713::x19d102:w8d81:"
             b"d1d2d31:e3:", 0, b""),
            (ROOT / "tests/conformance/drop_owner_nested.lore",
             b"::Es3O2s1", 0, b""),
            (ROOT / "tests/conformance/drop_partial_move.lore",
             b":d2:t1d1:d4d37|:t5d5::t6d6d70|d9:d8:d11d100|", 0, b""),
            (ROOT / "tests/conformance/drop_match_partial_errdefer.lore",
             b":t1d1:d23|:t3d3:d44|:t5d5:d66|t10d10!fed20|"
             b"t10d10;fd20|t1d1d11d2d12d3d131|:t30d30:d318|"
             b"BAd40d411|Ld50d510|rk", 0, b""),
            (ROOT / "tests/conformance/drop_array_move.lore",
             b":t1d1:d2::t3d3:d4|:t11d11:d10:d13d12|"
             b":d23:t20d20:d21d22d24|:t31d31:d30d32d33"
             b"t41d41!fed40|t41d41;fd40|"
             b"t1d1Ld11Ld2d12Ld3d131|rk|", 0, b""),
            (ROOT / "tests/conformance/drop_generic.lore",
             b"|t8d8|mmb6d6soki5d1", 0, b""),
            (ROOT / "tests/stdlib/driver_prelude.lore",
             b"4\ntrue\nfalse\n", 0, b""),
            (ROOT / "tests/stdlib/driver_math.lore",
             b"6\n42\n1024\n24\n1000\ntrue\n", 0, b""),
            (ROOT / "tests/stdlib/driver_io.lore",
             b"ab\nline\n42\n-7\n9\n10\ntrue\n8\n3\nfalse\nx=7\n"
             b"true\nx=7\ntrue8\ntrue\none\n5\n-42 99\ntrue\nlast\n"
             b"true\ntrue\n-1\ntrue\n-42\n5\nfalse\n", 0, b""),
            (ROOT / "tests/conformance/string_format_specs.lore",
             b"|   42|42   | 42  |00042|-0042|\n"
             b"ff FF 101 100 042\n"
             b"18446744073709551615 -9223372036854775808 -8000000000000000\n"
             b"3.141590 3.14 3.141590 3.141589999 -2.50 -02.50\n"
             b"  true    hi nan inf -inf\n", 0, b""),
            (ROOT / "tests/stdlib/driver_text.lore", b"5\ntrue\ntrue\n", 0, b""),
            (ROOT / "tests/stdlib/driver_testing.lore", b"testing-ok\n", 0, b""),
            (ROOT / "tests/stdlib/driver_testing_fail.lore", b"", 1,
             b"assertion failed"),
            (ROOT / "tests/stdlib/idioms_loops_recursion.lore",
             b"55\n120\n43\n", 0, b""),
            (ROOT / "tests/stdlib/idioms_enum_match.lore", b"10\n200\n", 0, b""),
            (ROOT / "tests/conformance/payload_patterns.lore",
             b"41\n100\n12\n3\n70\n", 0, b""),
            (ROOT / "tests/conformance/generics.lore",
             b"11\n27\n31\n120\n", 0, b""),
            (ROOT / "tests/conformance/traits_impls.lore",
             b"6:60:6:9:20\n", 0, b""),
            (ROOT / "tests/conformance/string_patterns.lore",
             b"1\n2\n7\n1\n5\n1\n", 0, b""),
            (ROOT / "tests/stdlib/idioms_struct.lore", b"10\n14\n", 0, b""),
            (ROOT / "tests/stdlib/idioms_arrays_strings.lore",
             b"30\n9\n37\n", 0, b""),
            (core, b"8\n145\n12\n-123456789\n18446744073709551615\ntrue\n",
             0, b""),
            (f64src, b"true\ntrue\n42\n-42\n", 0, b""),
            (hwfp, b"3\n15000000000000000000\nfalse\ntrue\n", 0, b""),
            (hwfpagg, b"6\ntrue\n", 0, b""),
            (aggsrc, b"789\n1158\ntrue\n", 0, b""),
            (peeph, b"20\n", 0, b""),
            (abort, b"", 1, b"assertion failed"),
        ]
        for trap_src in ctraps:
            cases.append((trap_src, b"", 101, b"R0002"))
        view_ro = tmp / "view_ro.lore"
        view_ro.write_text(
            "fn main() -> i32 {\n"
            "  i32 x = 1;\n"
            "  view i32 v = &x;\n"
            "  *v = 2;\n"
            "  return 0;\n"
            "}\n")
        view_dangle = tmp / "view_dangle.lore"
        view_dangle.write_text(
            "fn bad() -> view i32 {\n"
            "  i32 x = 1;\n"
            "  return &x;\n"
            "}\n"
            "fn main() -> i32 {\n"
            "  view i32 v = bad();\n"
            "  print_i32(*v);\n"
            "  return 0;\n"
            "}\n")
        view_box = tmp / "view_box.lore"
        view_box.write_text(
            "fn main() -> i32 {\n"
            "  Box[i32] b = box(7);\n"
            "  view i32 v = &*b;\n"
            "  box_free(b);\n"
            "  print_i32(*v);\n"
            "  return 0;\n"
            "}\n")
        view_trap_cases = (
            (view_ro, "view_ro", b"R0008"),
            (view_dangle, "view_dangle", b"R0007"),
            (view_box, "view_box", b"R0007"),
        )

        # Range-proof check elision in direct ARM64: masked array index and
        # bounded divisor checks are removed from the emitted assembly, while
        # a dynamically out-of-bounds index still traps with R0001 parity.
        proof_src = tmp / "proof_range_arm64.lore"
        proof_src.write_text("""\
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
fn main() -> i32 {
  print_i32(masked_index(7)); print_nl();
  print_i32(masked_index(-1)); print_nl();
  print_i32(safe_arith(100)); print_nl();
  print_i32(safe_arith(-100)); print_nl();
  return 0;
}
""", encoding="utf-8")
        pr = run([harness, "emit-asm", proof_src, "0"])
        if pr.returncode != 0:
            fail(f"arm64 proof asm emit failed: {pr.stderr!r}")
        asm_text = pr.stdout
        start = asm_text.find("lang_fn_0_masked_index:")
        end = asm_text.find(".globl", start + 1)
        if start < 0 or end < 0:
            fail("arm64 proof asm missing masked_index block")
        block = asm_text[start:end]
        if "b.ls" in block or "b.hs" in block or "b.lo" in block:
            fail("arm64 masked_index kept provably redundant bounds check")
        dyn_src = tmp / "range_dynamic_arm64.lore"
        dyn_src.write_text("""\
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
""", encoding="utf-8")
        dr = run([harness, "emit-asm", dyn_src, "0"])
        if dr.returncode != 0:
            fail(f"arm64 dynamic trap asm emit failed: {dr.stderr!r}")
        if "b.ls" not in dr.stdout and "b.lo" not in dr.stdout and \
           "b.hs" not in dr.stdout:
            fail("arm64 dynamic bounds check disappeared")
        if qemu:
            pex = emit_exe(harness, proof_src, tmp / "proof_range_arm64.exe")
            pbres = run_binary(qemu, pex)
            if pbres.returncode != 0 or pbres.stdout != b"50\n50\n25\n-15\n":
                fail(f"arm64 proof executable mismatch: rc={pbres.returncode} "
                     f"out={pbres.stdout!r}")
        print("range proof elision asm + dynamic trap preservation: OK")

        if not qemu:
            print("qemu-aarch64-static not found: skipping execution tests")
        else:
            for idx, (src, want_out, want_rc, want_err) in enumerate(cases):
                exe = tmp / f"case{idx}.arm64"
                if have_lang and src.name == "driver_io.lore":
                    # std::io/os builtins require the shared runtime; the
                    # in-process harness emits inline-runtime executables
                    # only, so use the CLI (which auto-selects shared mode).
                    db = run([lang_bin, "build", "--backend=arm64", str(src),
                              "-o", str(exe)])
                    if db.returncode != 0:
                        fail(f"{src.name}: arm64 CLI build failed: "
                             f"{db.stderr}")
                    os.chmod(exe, 0o755)
                else:
                    emit_exe(harness, src, exe)
                res = run_binary(qemu, exe)
                if res.returncode != want_rc:
                    fail(f"{src.name}: arm64 rc={res.returncode}, "
                         f"expected {want_rc}; stderr={res.stderr!r}")
                if res.stdout != want_out:
                    fail(f"{src.name}: arm64 stdout={res.stdout!r}, "
                         f"expected {want_out!r}")
                if want_err and want_err not in res.stderr:
                    fail(f"{src.name}: arm64 stderr={res.stderr!r}, "
                         f"expected substring {want_err!r}")
                if have_lang:
                    x64 = tmp / f"case{idx}.x64"
                    b = run([lang_bin, "build", str(src), "-o", str(x64)])
                    if b.returncode != 0:
                        fail(f"{src.name}: x64 build failed:\n{b.stderr}")
                    xr = subprocess.run([str(x64)],
                                        stdout=subprocess.PIPE,
                                        stderr=subprocess.PIPE)
                    if (xr.returncode, xr.stdout, xr.stderr) != (
                            res.returncode, res.stdout, res.stderr):
                        fail(f"{src.name}: arm64/x64 mismatch:\n"
                             f"  arm64 rc={res.returncode} out={res.stdout!r} "
                             f"err={res.stderr!r}\n"
                             f"  x64   rc={xr.returncode} out={xr.stdout!r} "
                             f"err={xr.stderr!r}")
            for src, name, want_err in view_trap_cases:
                exe = emit_exe(harness, src, tmp / f"{name}.arm64")
                res = run_binary(qemu, exe)
                if res.returncode != 101 or want_err not in res.stderr:
                    fail(f"{name}: arm64 rc={res.returncode}, "
                         f"stderr={res.stderr!r}")
            print(f"qemu execution: OK ({len(cases)} programs, {qemu})")
            print("qemu view runtime traps: OK")
            if have_lang:
                print("x86-64 direct backend parity: OK")
            else:
                print("build/lang not built: skipping x86-64 parity comparison")

        check_neon_vectorize(tmp, harness, qemu, lang_bin, have_lang)
        if not qemu:
            print("NEON vectorization compiled/deterministic/receipts: OK "
                  "(execution skipped: no qemu)")
        print("ALL ARM64 DIRECT BACKEND TESTS PASSED")
        return 0
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    try:
        sys.exit(main())
    except AssertionError as exc:
        print(f"FAIL: {exc}", file=sys.stderr)
        sys.exit(1)
