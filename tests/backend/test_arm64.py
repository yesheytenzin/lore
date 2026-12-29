#!/usr/bin/env python3
"""Tests for the AArch64 encoder/assembler/ELF backend foundation.

Covers src/backend/arm64.{h,c}:
  - instruction encodings and error paths (via the C harness `check`),
  - deterministic GAS-style assembly rendering,
  - ELF64 EM_AARCH64 relocatable object structure (sections/symbols/relocs)
    and byte-for-byte determinism,
  - optional cross-check against clang's AArch64 integrated assembler:
    our `.text` bytes and `.rela.text` entries must match exactly,
  - freestanding ELF64 executables run under qemu-aarch64-static (when
    installed): hello, writable-data hello, empty message, and a
    loop/stack/arithmetic program exiting with 55.

Standard library only; ELF parsing uses struct.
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
BACKEND = SRC / "backend" / "arm64.c"
HARNESS = ROOT / "tests" / "backend" / "arm64_harness.c"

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

ELF_HEADER_FMT = "<HHIQQQIHHHHHH"
ET_REL = 1
ET_EXEC = 2
EM_AARCH64 = 183
PT_LOAD = 1
PT_INTERP = 3
PF_X = 1
PF_W = 2
PF_R = 4
SHT_PROGBITS = 1
SHT_SYMTAB = 2
SHT_STRTAB = 3
SHT_RELA = 4
SHT_NOBITS = 8
SHF_WRITE = 1
SHF_ALLOC = 2
SHF_EXECINSTR = 4
SHF_INFO_LINK = 0x40
STB_LOCAL = 0
STB_GLOBAL = 1
STT_NOTYPE = 0
STT_OBJECT = 1
STT_FUNC = 2
STT_SECTION = 3
R_AARCH64_ABS64 = 257
R_AARCH64_MOVW_UABS_G0_NC = 264
R_AARCH64_MOVW_UABS_G1_NC = 266
R_AARCH64_MOVW_UABS_G2_NC = 268
R_AARCH64_MOVW_UABS_G3 = 269
R_AARCH64_ADR_PREL_PG_HI21 = 275
R_AARCH64_ADD_ABS_LO12_NC = 277
R_AARCH64_CONDBR19 = 280
R_AARCH64_JUMP26 = 282
R_AARCH64_CALL26 = 283
R_AARCH64_LDST64_ABS_LO12_NC = 286
BUDGET = 4096


def fail(msg):
    raise AssertionError(msg)


def compile_harness(tmp: Path) -> Path:
    cc = os.environ.get("CC", "cc")
    out = tmp / "arm64_harness"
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


def run_harness(harness: Path, args):
    res = subprocess.run([str(harness), *args], capture_output=True, text=True)
    if res.returncode != 0:
        fail(f"harness {' '.join(args)} failed: {res.stderr}")
    return res.stdout


def parse_elf_header(data: bytes):
    if len(data) < 64:
        fail("file shorter than ELF64 header")
    if data[:4] != b"\x7fELF":
        fail("bad ELF magic")
    if data[4] != 2 or data[5] != 1 or data[6] != 1:
        fail(f"expected ELF64 little-endian v1, got {data[4]}/{data[5]}/{data[6]}")
    fields = struct.unpack_from(ELF_HEADER_FMT, data, 16)
    (e_type, e_machine, e_version, e_entry, e_phoff, e_shoff, e_flags,
     e_ehsize, e_phentsize, e_phnum, e_shentsize, e_shnum,
     e_shstrndx) = fields
    if e_machine != EM_AARCH64:
        fail(f"e_machine={e_machine}, expected EM_AARCH64 ({EM_AARCH64})")
    if e_version != 1:
        fail(f"e_version={e_version}")
    if e_ehsize != 64:
        fail(f"e_ehsize={e_ehsize}")
    return {
        "type": e_type, "machine": e_machine, "entry": e_entry,
        "phoff": e_phoff, "shoff": e_shoff, "flags": e_flags,
        "phentsize": e_phentsize, "phnum": e_phnum,
        "shentsize": e_shentsize, "shnum": e_shnum,
        "shstrndx": e_shstrndx,
    }


def parse_program_headers(data: bytes, hdr):
    phdrs = []
    if hdr["phnum"]:
        if hdr["phentsize"] != 56:
            fail(f"phentsize={hdr['phentsize']}, expected 56")
    for i in range(hdr["phnum"]):
        off = hdr["phoff"] + i * hdr["phentsize"]
        if off + 56 > len(data):
            fail("program header outside file")
        (p_type, p_flags, p_offset, p_vaddr, p_paddr, p_filesz, p_memsz,
         p_align) = struct.unpack_from("<IIQQQQQQ", data, off)
        phdrs.append({
            "type": p_type, "flags": p_flags, "offset": p_offset,
            "vaddr": p_vaddr, "paddr": p_paddr, "filesz": p_filesz,
            "memsz": p_memsz, "align": p_align,
        })
    return phdrs


def parse_sections(data: bytes, hdr):
    if hdr["type"] == ET_REL and hdr["shentsize"] != 64:
        fail(f"shentsize={hdr['shentsize']}, expected 64")
    sections = []
    for i in range(hdr["shnum"]):
        off = hdr["shoff"] + i * hdr["shentsize"]
        if off + 64 > len(data):
            fail("section header outside file")
        (sh_name, sh_type, sh_flags, sh_addr, sh_offset, sh_size,
         sh_link, sh_info, sh_addralign, sh_entsize) = struct.unpack_from(
            "<IIQQQQIIQQ", data, off)
        sections.append({
            "index": i, "name_off": sh_name, "type": sh_type,
            "flags": sh_flags, "addr": sh_addr, "offset": sh_offset,
            "size": sh_size, "link": sh_link, "info": sh_info,
            "align": sh_addralign, "entsize": sh_entsize,
        })
    if hdr["shstrndx"] >= len(sections):
        fail("e_shstrndx out of range")
    shstr = sections[hdr["shstrndx"]]
    shstr_data = data[shstr["offset"]:shstr["offset"] + shstr["size"]]

    def cstr(blob, start):
        if start >= len(blob):
            fail(f"string offset {start} out of range")
        end = blob.find(b"\x00", start)
        if end < 0:
            fail("unterminated string table entry")
        return blob[start:end].decode("utf-8", "replace")

    for sec in sections:
        sec["name"] = cstr(shstr_data, sec["name_off"])
    return sections, shstr_data


def parse_symbols(data: bytes, sections):
    syms = []
    for sec in sections:
        if sec["type"] != SHT_SYMTAB:
            continue
        if sec["entsize"] != 24:
            fail(f"symtab entsize={sec['entsize']}, expected 24")
        strtab = sections[sec["link"]]
        str_data = data[strtab["offset"]:strtab["offset"] + strtab["size"]]
        count = sec["size"] // 24
        for i in range(count):
            off = sec["offset"] + i * 24
            st_name, st_info, st_other, st_shndx, st_value, st_size = (
                struct.unpack_from("<IBBHQQ", data, off))
            if st_name == 0 and st_shndx != 0 and st_shndx < len(sections):
                name = sections[st_shndx]["name"]
            elif st_name == 0:
                name = ""
            else:
                end = str_data.find(b"\x00", st_name)
                if end < 0:
                    fail("unterminated symbol name")
                name = str_data[st_name:end].decode("utf-8", "replace")
            syms.append({
                "index": i, "name": name, "raw_name_off": st_name,
                "bind": st_info >> 4, "type": st_info & 0xf,
                "other": st_other, "shndx": st_shndx,
                "value": st_value, "size": st_size,
            })
        return syms, sec
    fail("no .symtab section")
    return [], None


def parse_rela(data: bytes, sections, syms, sec_name=".rela.text"):
    out = []
    for sec in sections:
        if sec["name"] != sec_name:
            continue
        if sec["type"] != SHT_RELA or sec["entsize"] != 24:
            fail(f"{sec_name} must be SHT_RELA with entsize 24")
        if sec["link"] == 0:
            fail(f"{sec_name} sh_link must reference .symtab")
        count = sec["size"] // 24
        for i in range(count):
            off = sec["offset"] + i * 24
            r_offset, r_info, r_addend = struct.unpack_from("<QQq", data, off)
            r_sym = r_info >> 32
            r_type = r_info & 0xffffffff
            if r_sym >= len(syms):
                fail(f"relocation symbol index {r_sym} out of range")
            out.append({
                "offset": r_offset, "type": r_type,
                "sym_index": r_sym, "sym_name": syms[r_sym]["name"],
                "addend": r_addend,
            })
        return out, sec
    fail(f"no section {sec_name}")
    return [], None


def check_exec_elf(data: bytes, writable: bool, allow_zero_rw: bool = False):
    hdr = parse_elf_header(data)
    if hdr["type"] != ET_EXEC:
        fail(f"e_type={hdr['type']}, expected ET_EXEC")
    if hdr["shoff"] != 0 or hdr["shnum"] != 0:
        fail("freestanding executable should not have section headers")
    if hdr["phoff"] != 64:
        fail(f"e_phoff={hdr['phoff']}, expected 64")
    phdrs = parse_program_headers(data, hdr)
    if len(phdrs) != (2 if writable else 1):
        fail(f"expected {2 if writable else 1} PT_LOAD, got {len(phdrs)}")
    for ph in phdrs:
        if ph["type"] != PT_LOAD:
            fail(f"unexpected phdr type {ph['type']} (PT_INTERP forbidden)")
        if ph["filesz"] > ph["memsz"]:
            fail("filesz > memsz")
        if ph["offset"] % 0x1000 != ph["vaddr"] % 0x1000:
            fail("p_offset and p_vaddr not congruent mod page size")
        if ph["align"] != 0x1000:
            fail(f"p_align={ph['align']}, expected 0x1000")
    rx = phdrs[0]
    if rx["flags"] != (PF_R | PF_X) or rx["offset"] != 0:
        fail(f"first segment must be R|X at offset 0, got {rx}")
    if not (rx["vaddr"] <= hdr["entry"] < rx["vaddr"] + rx["filesz"]):
        fail("entry point outside R+X segment")
    if not (0x400000 <= hdr["entry"] < 0x410000):
        fail(f"unexpected entry {hdr['entry']:#x}")
    if writable:
        rw = phdrs[1]
        if rw["flags"] != (PF_R | PF_W):
            fail(f"second segment flags {rw['flags']}, expected R|W")
        if rw["offset"] % 0x1000 != 0 or rw["vaddr"] % 0x1000 != 0:
            fail("writable segment not page aligned")
        if rw["filesz"] == 0 and not allow_zero_rw:
            fail("expected writable data payload")
        if rw["memsz"] == 0:
            fail("empty writable segment")
    return hdr, phdrs


def run_binary(qemu, path: Path, expected_stdout: bytes, expected_rc: int):
    os.chmod(path, 0o755)
    res = subprocess.run([qemu, str(path)], capture_output=True)
    if res.returncode != expected_rc:
        fail(f"{path.name}: exit {res.returncode}, expected {expected_rc}; "
             f"stderr={res.stderr!r}")
    if res.stdout != expected_stdout:
        fail(f"{path.name}: stdout {res.stdout!r}, expected {expected_stdout!r}")


def emit(harness: Path, args):
    return run_harness(harness, args)


def check_object(tmp: Path, obj: bytes):
    hdr = parse_elf_header(obj)
    if hdr["type"] != ET_REL:
        fail(f"e_type={hdr['type']}, expected ET_REL")
    if hdr["phnum"] != 0 or hdr["phoff"] != 0:
        fail("relocatable object must not have program headers")
    if hdr["shnum"] != 9 or hdr["shstrndx"] != 6:
        fail(f"unexpected shnum/shstrndx {hdr['shnum']}/{hdr['shstrndx']}")
    sections, _ = parse_sections(obj, hdr)
    names = [sec["name"] for sec in sections]
    expected_names = [
        "", ".text", ".data", ".bss", ".symtab", ".strtab", ".shstrtab",
        ".rela.text", ".note.GNU-stack",
    ]
    if names != expected_names:
        fail(f"section names {names}, expected {expected_names}")
    text, data, bss = sections[1], sections[2], sections[3]
    if text["type"] != SHT_PROGBITS or text["flags"] != (
            SHF_ALLOC | SHF_EXECINSTR):
        fail(f"bad .text flags/type: {text}")
    if data["type"] != SHT_PROGBITS or data["flags"] != (
            SHF_ALLOC | SHF_WRITE):
        fail(f"bad .data flags/type: {data}")
    if bss["type"] != SHT_NOBITS or bss["flags"] != (
            SHF_ALLOC | SHF_WRITE) or bss["size"] != 32:
        fail(f"bad .bss: {bss}")
    symtab = sections[4]
    if symtab["type"] != SHT_SYMTAB or symtab["link"] != 5 or \
            symtab["info"] != 6 or symtab["entsize"] != 24:
        fail(f"bad .symtab: {symtab}")
    rela = sections[7]
    if rela["type"] != SHT_RELA or rela["link"] != 4 or rela["info"] != 1 or \
            rela["entsize"] != 24 or rela["flags"] != SHF_INFO_LINK:
        fail(f"bad .rela.text: {rela}")
    note = sections[8]
    if note["type"] != SHT_PROGBITS or note["flags"] != 0 or \
            note["size"] != 0 or note["align"] != 1:
        fail(f"bad .note.GNU-stack: {note}")

    syms, _ = parse_symbols(obj, sections)
    if len(syms) != 9:
        fail(f"expected 9 symbols, got {len(syms)}")
    by_name = {s["name"]: s for s in syms}
    if syms[0]["name"] != "" or syms[0]["bind"] != STB_LOCAL:
        fail("symbol 0 must be null")
    expect_syms = [
        (".text", 1, 0, STB_LOCAL, STT_SECTION, 0, 0),
        (".data", 2, 0, STB_LOCAL, STT_SECTION, 0, 0),
        (".bss", 3, 0, STB_LOCAL, STT_SECTION, 0, 0),
        ("msg", 2, 0, STB_LOCAL, STT_OBJECT, 0, 9),
        ("bss_buf", 3, 0, STB_LOCAL, STT_OBJECT, 0, 16),
        ("_start", 1, 0, STB_GLOBAL, STT_FUNC, 0, text["size"]),
        ("global_data", 2, 8, STB_GLOBAL, STT_OBJECT, 8, 4),
        ("ext_func", 0, 0, STB_GLOBAL, STT_NOTYPE, 0, 0),
    ]
    for name, shndx, value, bind, stype, val2, size in expect_syms:
        s = by_name.get(name)
        if s is None:
            fail(f"missing symbol {name}")
        if (s["shndx"], s["value"], s["bind"], s["type"], s["size"]) != (
                shndx, value, bind, stype, size):
            fail(f"bad symbol {name}: {s}")
        if value != val2:
            fail(f"internal test expectation error for {name}")
    if syms[1]["bind"] != STB_LOCAL or syms[symtab["info"]]["bind"] != STB_GLOBAL:
        fail("sh_info must point at first global symbol")

    relocs, _ = parse_rela(obj, sections, syms)
    if len(relocs) != 19:
        fail(f"expected 19 relocations, got {len(relocs)}")
    # Expected relocations for the sample program (offset in .text, type,
    # symbol, addend).  Local label branches are resolved in place, so only
    # cross-section/absolute fixups appear here.  The sample emits a block of
    # scalar FP/SIMD instructions after the address-materialisation fixups
    # (shifting the tail and the .L0 label by 20 * 4 = 0x50 bytes).
    loop_off = 0x170
    expected_relocs = [
        (0xB0, R_AARCH64_ADR_PREL_PG_HI21, "msg", 0),
        (0xB4, R_AARCH64_ADD_ABS_LO12_NC, "msg", 0),
        (0xB8, R_AARCH64_ADR_PREL_PG_HI21, ".text", loop_off),
        (0xBC, R_AARCH64_ADD_ABS_LO12_NC, ".text", loop_off),
        (0xC0, R_AARCH64_LDST64_ABS_LO12_NC, "msg", 0),
        (0xC4, R_AARCH64_LDST64_ABS_LO12_NC, "msg", 0),
        (0xC8, R_AARCH64_LDST64_ABS_LO12_NC, ".text", loop_off),
        (0xCC, R_AARCH64_LDST64_ABS_LO12_NC, ".text", loop_off),
        (0xD0, R_AARCH64_MOVW_UABS_G0_NC, "msg", 0),
        (0xD4, R_AARCH64_MOVW_UABS_G1_NC, "msg", 0),
        (0xD8, R_AARCH64_MOVW_UABS_G2_NC, "msg", 0),
        (0xDC, R_AARCH64_MOVW_UABS_G3, "msg", 0),
        (0xE0, R_AARCH64_MOVW_UABS_G0_NC, ".text", loop_off),
        (0xE4, R_AARCH64_MOVW_UABS_G1_NC, ".text", loop_off),
        (0xE8, R_AARCH64_MOVW_UABS_G2_NC, ".text", loop_off),
        (0xEC, R_AARCH64_MOVW_UABS_G3, ".text", loop_off),
        (0x144, R_AARCH64_CALL26, "ext_func", 0),
        (0x14C, R_AARCH64_CONDBR19, "ext_func", 0),
        (0x154, R_AARCH64_CONDBR19, "ext_func", 0),
    ]
    got = [(r["offset"], r["type"], r["sym_name"], r["addend"])
           for r in relocs]
    if got != expected_relocs:
        fail(f"relocations mismatch:\n got={got}\nwant={expected_relocs}")
    return sections, syms, relocs


def section_bytes(obj: bytes, sections, name):
    for sec in sections:
        if sec["name"] == name:
            return obj[sec["offset"]:sec["offset"] + sec["size"]]
    fail(f"missing section {name}")
    return b""


def check_with_clang(tmp: Path, our_obj: bytes, asm_path: Path):
    clang = shutil.which("clang")
    if not clang:
        print("clang not found: skipping assembler cross-check")
        return
    clang_obj = tmp / "sample_clang.o"
    res = subprocess.run(
        [clang, "--target=aarch64-linux-gnu", "-c", str(asm_path),
         "-o", str(clang_obj)],
        capture_output=True, text=True)
    if res.returncode != 0:
        fail(f"clang failed to assemble rendered GAS text:\n{res.stderr}")
    cdata = clang_obj.read_bytes()
    chdr = parse_elf_header(cdata)
    if chdr["machine"] != EM_AARCH64:
        fail("clang object wrong machine")
    csecs, _ = parse_sections(cdata, chdr)
    ours_secs, ours_syms, ours_relocs = check_object(tmp, our_obj)

    our_text = section_bytes(our_obj, ours_secs, ".text")
    clang_text = section_bytes(cdata, csecs, ".text")
    if our_text != clang_text:
        # Show the first differing word to make failures actionable.
        for i in range(0, min(len(our_text), len(clang_text)), 4):
            if our_text[i:i + 4] != clang_text[i:i + 4]:
                fail(f".text differs vs clang at offset {i:#x}: "
                     f"ours={our_text[i:i+4].hex()} "
                     f"clang={clang_text[i:i+4].hex()}")
        fail(f".text size differs vs clang: {len(our_text)} vs "
             f"{len(clang_text)}")

    clang_syms, _ = parse_symbols(cdata, csecs)
    clang_relocs, _ = parse_rela(cdata, csecs, clang_syms)
    our_tuple = [(r["offset"], r["type"], r["sym_name"], r["addend"])
                 for r in ours_relocs]
    clang_tuple = [(r["offset"], r["type"], r["sym_name"], r["addend"])
                   for r in clang_relocs]
    if our_tuple != clang_tuple:
        fail(f"relocations differ vs clang:\n ours={our_tuple}\n "
             f"clang={clang_tuple}")
    print("clang cross-check: .text bytes and .rela.text match exactly")


def check_readelf(obj_path: Path, hello_path: Path):
    readelf = shutil.which("readelf")
    if not readelf:
        print("readelf not found: skipping readelf sanity check")
        return
    res = subprocess.run([readelf, "-h", str(obj_path)],
                         capture_output=True, text=True)
    if res.returncode != 0:
        fail(f"readelf -h object failed: {res.stderr}")
    if "AArch64" not in res.stdout or "REL (Relocatable file)" not in res.stdout:
        fail(f"readelf object header unexpected:\n{res.stdout}")
    res = subprocess.run([readelf, "-S", "-s", "-r", str(obj_path)],
                         capture_output=True, text=True)
    if res.returncode != 0:
        fail(f"readelf object sections failed: {res.stderr}")
    # readelf's default report truncates long relocation names; the exact
    # type numbers are already checked by check_object().
    for marker in (".text", ".data", ".bss", ".symtab", ".rela.text",
                   "R_AARCH64_ADR_PRE", "R_AARCH64_MOVW_UA",
                   "R_AARCH64_CALL26"):
        if marker not in res.stdout:
            fail(f"readelf object output missing {marker}")
    res = subprocess.run([readelf, "-h", "-l", str(hello_path)],
                         capture_output=True, text=True)
    if res.returncode != 0:
        fail(f"readelf -h -l hello failed: {res.stderr}")
    if "AArch64" not in res.stdout or "EXEC" not in res.stdout:
        fail(f"readelf hello header unexpected:\n{res.stdout}")
    if "INTERP" in res.stdout:
        fail("hello must be static/freestanding (no PT_INTERP)")
    print("readelf validation: OK")


def main():
    tmp = Path(tempfile.mkdtemp(prefix="lang-arm64-test-"))
    try:
        harness = compile_harness(tmp)

        # 1. Internal encoding/error checks.
        out = run_harness(harness, ["check"])
        if "arm64 internal checks: OK" not in out:
            fail(f"unexpected check output: {out!r}")
        print("internal encoding checks: OK")

        # 2. Comprehensive sample object + assembly rendering.
        obj1 = tmp / "sample1.o"
        asm1 = tmp / "sample1.s"
        obj2 = tmp / "sample2.o"
        asm2 = tmp / "sample2.s"
        emit(harness, ["sample", str(obj1), str(asm1)])
        emit(harness, ["sample", str(obj2), str(asm2)])
        o1 = obj1.read_bytes()
        o2 = obj2.read_bytes()
        a1 = asm1.read_text()
        a2 = asm2.read_text()
        if o1 != o2:
            fail("object emission is not deterministic across identical runs")
        if a1 != a2:
            fail("assembly rendering is not deterministic across identical runs")
        if not a1.startswith(".text\n"):
            fail("assembly must start with .text")
        if ".L0:\n" not in a1 or ".L1:\n" not in a1:
            fail("assembly labels missing")
        if "\tadd x0, x0, :lo12:msg\n" not in a1:
            fail("assembly missing adrp/add lo12 rendering")
        if "\tbl ext_func\n" not in a1:
            fail("assembly missing symbol branch rendering")
        if "\tmovk x7, #:abs_g1_nc:msg\n" not in a1:
            fail("assembly missing abs_g1 movk rendering")
        for marker in ("\tfadd d0, d1, d2\n", "\tfdiv d3, d4, d5\n",
                       "\tfneg d4, d5\n", "\tfcmp d6, #0.0\n",
                       "\tfcsel d7, d8, d9, ge\n",
                       "\tfmov d10, x11\n", "\tfmov x12, d13\n",
                       "\tscvtf d14, x15\n", "\tfcvtzu x20, d21\n",
                       "\tfcvt d22, s23\n", "\tfcvt s24, d25\n",
                       "\tldr d26, [x27, #16]\n", "\tstur d31, [x0, #8]\n"):
            if marker not in a1:
                fail(f"assembly missing FP rendering {marker!r}")
        sections, syms, relocs = check_object(tmp, o1)
        print(f"object: {len(o1)} bytes, .text={len(section_bytes(o1, sections, '.text'))} bytes, "
              f"{len(syms)} symbols, {len(relocs)} relocations")
        check_with_clang(tmp, o1, asm1)

        # 3. Freestanding executable + qemu execution.
        qemu = shutil.which("qemu-aarch64-static") or shutil.which("qemu-aarch64")
        hello_msg = b"hello, arm64\n"
        hello1 = tmp / "hello1.elf"
        hello2 = tmp / "hello2.elf"
        emit(harness, ["hello", hello_msg.decode(), str(hello1)])
        emit(harness, ["hello", hello_msg.decode(), str(hello2)])
        hdata = hello1.read_bytes()
        if hdata != hello2.read_bytes():
            fail("executable emission is not deterministic")
        if len(hdata) > BUDGET:
            fail(f"hello ELF {len(hdata)} bytes exceeds budget {BUDGET}")
        hdr, phdrs = check_exec_elf(hdata, writable=False)
        print(f"hello ELF size: {len(hdata)} bytes, entry={hdr['entry']:#x}")
        check_readelf(obj1, hello1)
        if qemu:
            run_binary(qemu, hello1, hello_msg, 0)
            print(f"qemu hello: OK ({qemu})")

            # Empty message: no write, exit 0.
            empty = tmp / "empty.elf"
            emit(harness, ["hello", "", str(empty)])
            edata = empty.read_bytes()
            if len(edata) > BUDGET:
                fail(f"empty ELF {len(edata)} bytes exceeds budget {BUDGET}")
            check_exec_elf(edata, writable=False)
            run_binary(qemu, empty, b"", 0)
            print("qemu empty-message hello: OK")

            # Writable data uses a page-aligned second PT_LOAD R+W.
            writable_msg = b"writable arm64\n"
            writable = tmp / "writable.elf"
            emit(harness, ["hello_writable", writable_msg.decode(),
                           str(writable)])
            wdata = writable.read_bytes()
            check_exec_elf(wdata, writable=True)
            run_binary(qemu, writable, writable_msg, 0)
            print("qemu writable-data hello: OK")

            # Loop/arithmetic/stack program exits with 1..10 sum = 55.
            compute = tmp / "compute.elf"
            emit(harness, ["compute", str(compute)])
            cdata = compute.read_bytes()
            check_exec_elf(cdata, writable=False)
            run_binary(qemu, compute, b"", 55)
            print("qemu compute loop/stack: OK (exit 55)")

            # BSS-only program: store/load through .bss symbol, exit 42.
            bss = tmp / "bss.elf"
            emit(harness, ["bss", str(bss)])
            bdata = bss.read_bytes()
            check_exec_elf(bdata, writable=True, allow_zero_rw=True)
            run_binary(qemu, bss, b"", 42)
            print("qemu bss store/load: OK (exit 42)")

            # Scalar FP/SIMD program: (int)(9.0 / 2.0) = 4, and 4.0 < 4.5.
            fp = tmp / "fp.elf"
            emit(harness, ["fp", str(fp)])
            fdata = fp.read_bytes()
            check_exec_elf(fdata, writable=False)
            run_binary(qemu, fp, b"", 4)
            print("qemu scalar FP (fdiv/fcvtzs/fcmp/branch): OK (exit 4)")
        else:
            print("qemu-aarch64-static not found: skipping execution tests")

        print("ALL ARM64 BACKEND TESTS PASSED")
        return 0
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    try:
        sys.exit(main())
    except AssertionError as exc:
        print(f"FAIL: {exc}", file=sys.stderr)
        sys.exit(1)
