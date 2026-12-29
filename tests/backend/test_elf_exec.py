#!/usr/bin/env python3
"""Tests for the direct ELF64 executable emitter and static linker.

Covers src/backend/elf_exec.{h,c}:
  * ET_EXEC emission from code/rodata/data/bss with `_start` startup,
    stack alignment, exit syscall, W^X segment separation and bss sizing;
  * explicit entry point mode;
  * optional section table, symbol table and DWARF v4 .debug_line;
  * determinism (byte-identical rebuilds);
  * built-in static linker for ELF64 ET_REL objects with
    R_X86_64_64/32/32S/PC32/PLT32/PC64/GOTPCREL/REX_GOTPCRELX,
    symbol resolution, GOT slots, forced PLT stubs, bss and common
    symbols, relocatable output and round-tripping;
  * execution of emitted/linked programs plus readelf/objdump checks.

The harness is compiled with the project's strict warnings-as-errors
flags.  Standard library only; assembler/readelf/objdump are used when
available.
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
BACKEND = SRC / "backend" / "elf_exec.c"
SIZE_PASS = SRC / "backend" / "size_pass.c"
HARNESS = ROOT / "tests" / "backend" / "elf_exec_harness.c"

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
ET_REL = 1
ET_EXEC = 2
EM_X86_64 = 62
PF_X = 1
PF_W = 2
PF_R = 4

SHT_PROGBITS = 1
SHT_SYMTAB = 2
SHT_STRTAB = 3
SHT_RELA = 4
SHT_NOBITS = 8

SHF_ALLOC = 2
SHF_EXECINSTR = 4
SHF_WRITE = 1

R_X86_64_64 = 1
R_X86_64_PC32 = 2
R_X86_64_PLT32 = 4
R_X86_64_GOTPCREL = 9
R_X86_64_32 = 10
R_X86_64_32S = 11
R_X86_64_PC64 = 24
R_X86_64_GOTPCRELX = 41
R_X86_64_REX_GOTPCRELX = 42


def fail(msg):
    raise AssertionError(msg)


def run_cmd(cmd, cwd=None, expect=0):
    res = subprocess.run([str(c) for c in cmd], cwd=cwd,
                         capture_output=True, text=True)
    if expect is not None and res.returncode != expect:
        fail(f"command {' '.join(str(c) for c in cmd)} exited "
             f"{res.returncode} (expected {expect})\nstdout:\n{res.stdout}\n"
             f"stderr:\n{res.stderr}")
    return res


def compile_harness(tmp: Path) -> Path:
    cc = os.environ.get("CC", "cc")
    out = tmp / "elf_exec_harness"
    cmd = [cc, *CFLAGS, str(BACKEND), str(SIZE_PASS), str(HARNESS),
           "-o", str(out)]
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        print(res.stdout)
        print(res.stderr)
        fail("harness compilation failed (warnings are errors)")
    if res.stderr.strip():
        fail(f"compiler emitted warnings:\n{res.stderr}")
    return out


def parse_elf(data: bytes):
    if len(data) < 64 or data[:4] != b"\x7fELF":
        fail("not an ELF file")
    if data[4] != 2 or data[5] != 1 or data[6] != 1:
        fail("expected ELF64 little-endian v1")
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
    sections = []
    for i in range(e_shnum):
        off = e_shoff + i * e_shentsize
        (sh_name, sh_type, sh_flags, sh_addr, sh_offset, sh_size,
         sh_link, sh_info, sh_addralign,
         sh_entsize) = struct.unpack_from("<IIQQQQIIQQ", data, off)
        sections.append(dict(name_off=sh_name, type=sh_type,
                             flags=sh_flags, addr=sh_addr,
                             offset=sh_offset, size=sh_size,
                             link=sh_link, info=sh_info,
                             align=sh_addralign, entsize=sh_entsize,
                             name=""))
    shstr = b""
    if e_shnum and e_shstrndx < e_shnum:
        ss = sections[e_shstrndx]
        shstr = data[ss["offset"]:ss["offset"] + ss["size"]]
        for s in sections:
            if s["name_off"] < len(shstr):
                end = shstr.find(b"\0", s["name_off"])
                if end < 0:
                    end = len(shstr)
                s["name"] = shstr[s["name_off"]:end].decode("latin1")
    syms = []
    symtab_by_name = {}
    for s in sections:
        if s["type"] != SHT_SYMTAB or s["link"] >= len(sections):
            continue
        strsec = sections[s["link"]]
        strtab = data[strsec["offset"]:strsec["offset"] + strsec["size"]]
        count = s["size"] // 24
        for i in range(count):
            off = s["offset"] + i * 24
            st_name, st_info, st_other, st_shndx, st_value, st_size = \
                struct.unpack_from("<IBBHQQ", data, off)
            nm = ""
            if st_name < len(strtab):
                end = strtab.find(b"\0", st_name)
                nm = strtab[st_name:end].decode("latin1")
            entry = dict(name=nm, bind=st_info >> 4, type=st_info & 0xf,
                         other=st_other, shndx=st_shndx, value=st_value,
                         size=st_size, index=i)
            syms.append(entry)
            if nm:
                symtab_by_name[nm] = entry
    relas = {}
    for s in sections:
        if s["type"] != SHT_RELA:
            continue
        entries = []
        for i in range(s["size"] // 24):
            off = s["offset"] + i * 24
            r_offset, r_info, r_addend = struct.unpack_from("<QQq", data,
                                                             off)
            entries.append(dict(offset=r_offset, sym=r_info >> 32,
                                type=r_info & 0xffffffff,
                                addend=r_addend))
        relas[s["name"]] = entries
    return dict(type=e_type, machine=e_machine, version=e_version,
                entry=e_entry, phoff=e_phoff, shoff=e_shoff,
                ehsize=e_ehsize, phentsize=e_phentsize, phnum=e_phnum,
                shentsize=e_shentsize, shnum=e_shnum,
                shstrndx=e_shstrndx, phdrs=phdrs, sections=sections,
                syms=syms, symtab=symtab_by_name, relas=relas)


def section_by_name(info, name):
    for s in info["sections"]:
        if s["name"] == name:
            return s
    fail(f"missing section {name}")


def vaddr_to_off(info, vaddr):
    for ph in info["phdrs"]:
        if ph["type"] == PT_LOAD and \
                ph["vaddr"] <= vaddr < ph["vaddr"] + ph["filesz"]:
            return ph["offset"] + (vaddr - ph["vaddr"])
    fail(f"vaddr {vaddr:#x} not in any file-backed segment")


def check_exec_invariants(data: bytes, expect_writable=True):
    info = parse_elf(data)
    if info["type"] != ET_EXEC or info["machine"] != EM_X86_64:
        fail("expected ET_EXEC EM_X86_64")
    if info["ehsize"] != 64 or info["phentsize"] != 56:
        fail("bad ELF header sizes")
    phdrs = info["phdrs"]
    if not phdrs:
        fail("no program headers")
    for ph in phdrs:
        if ph["type"] != PT_LOAD:
            fail(f"unexpected phdr type {ph['type']}")
        if ph["align"] != 0x1000:
            fail("bad p_align")
        if ph["offset"] % 0x1000 != ph["vaddr"] % 0x1000:
            fail("p_offset/p_vaddr not congruent")
        if (ph["flags"] & PF_W) and (ph["flags"] & PF_X):
            fail("W+X segment emitted (violates W^X)")
        if ph["filesz"] > ph["memsz"]:
            fail("filesz > memsz")
    if any(ph["type"] == PT_INTERP for ph in phdrs):
        fail("PT_INTERP in freestanding executable")
    rx = phdrs[0]
    if rx["flags"] != (PF_R | PF_X):
        fail(f"first segment flags {rx['flags']} expected R|X")
    if not (rx["vaddr"] <= info["entry"] < rx["vaddr"] + rx["filesz"]):
        fail("entry point outside R+X segment")
    if expect_writable:
        if len(phdrs) != 2:
            fail(f"expected 2 PT_LOAD, got {len(phdrs)}")
        rw = phdrs[1]
        if rw["flags"] != (PF_R | PF_W):
            fail(f"second segment flags {rw['flags']} expected R|W")
        if rw["offset"] % 0x1000 or rw["vaddr"] % 0x1000:
            fail("writable segment not page aligned")
    return info


def run_exe(path: Path, expected_stdout: bytes, expected_rc: int):
    res = subprocess.run([str(path)], capture_output=True)
    if res.returncode != expected_rc:
        fail(f"{path.name}: exit {res.returncode}, expected {expected_rc}")
    if res.stdout != expected_stdout:
        fail(f"{path.name}: stdout {res.stdout!r}, expected "
             f"{expected_stdout!r}")


# --------------------------------------------------------------------- #
# Minimal handcrafted ELF64 ET_REL builder                               #
# --------------------------------------------------------------------- #

class Obj:
    def __init__(self):
        self.text = b""
        self.rodata = b""
        self.data = b""
        self.bss_size = 0
        self.symbols = []
        self.relocs = {"text": [], "rodata": [], "data": []}

    def sym(self, name, section, value=0, size=0, bind="global",
            typ="object"):
        self.symbols.append(dict(name=name, section=section, value=value,
                                 size=size, bind=bind, type=typ))
        return self

    def reloc(self, section, offset, symbol, rtype, addend=0):
        self.relocs[section].append((offset, symbol, rtype, addend))

    def build(self) -> bytes:
        sec_defs = [
            (".text", SHT_PROGBITS, SHF_ALLOC | SHF_EXECINSTR, self.text, 16),
            (".rodata", SHT_PROGBITS, SHF_ALLOC, self.rodata, 8),
            (".data", SHT_PROGBITS, SHF_ALLOC | SHF_WRITE, self.data, 8),
            (".bss", SHT_NOBITS, SHF_ALLOC | SHF_WRITE, b"", 16),
        ]
        sec_index = {".text": 1, ".rodata": 2, ".data": 3, ".bss": 4}
        # symbols: null, locals, globals
        ordered = [s for s in self.symbols if s["bind"] == "local"] + \
                  [s for s in self.symbols if s["bind"] != "local"]
        bind_val = {"local": 0, "global": 1, "weak": 2}
        type_val = {"notype": 0, "object": 1, "func": 2, "section": 3}
        sym_index = {}
        strtab = bytearray(b"\0")

        def add_str(st, s):
            if not s:
                return 0
            off = len(st)
            st.extend(s.encode() + b"\0")
            return off

        symtab = bytearray()
        # null symbol
        symtab.extend(struct.pack("<IBBHQQ", 0, 0, 0, 0, 0, 0))
        for s in ordered:
            name_off = add_str(strtab, s["name"])
            info = (bind_val[s["bind"]] << 4) | type_val[s["type"]]
            sec = s["section"]
            if sec == "undef":
                shndx, val = 0, 0
            elif sec == "abs":
                shndx, val = 0xfff1, s["value"] & 0xffffffffffffffff
            else:
                shndx = sec_index["." + sec]
                val = s["value"]
            symtab.extend(struct.pack("<IBBHQQ", name_off, info, 0,
                                      shndx, val, s["size"]))
            sym_index[s["name"]] = len(ordered) - \
                len([x for x in ordered if x["bind"] != "local"]) + 1 + \
                [x["name"] for x in ordered].index(s["name"])
        # recompute explicit mapping robustly (including duplicates names impossible)
        sym_index = {}
        for idx, s in enumerate(ordered, start=1):
            sym_index[s["name"]] = idx
        first_global = 1 + len([s for s in ordered if s["bind"] == "local"])

        # build relocation sections for groups that have entries
        rela_defs = []
        for secname in ("text", "rodata", "data"):
            entries = self.relocs[secname]
            if not entries:
                continue
            payload = bytearray()
            for off, symname, rtype, addend in entries:
                if symname not in sym_index:
                    fail(f"unknown reloc symbol {symname}")
                r_info = (sym_index[symname] << 32) | rtype
                payload.extend(struct.pack("<QQq", off, r_info, addend))
            rela_defs.append((".rela." + secname, bytes(payload),
                              sec_index["." + secname]))

        # file layout
        n_rela = len(rela_defs)
        # section indices: 1-4 groups, 5 symtab, 6 strtab, 7 shstr, 8.. rela
        symtab_idx, strtab_idx, shstr_idx = 5, 6, 7
        blob = bytearray(b"\0" * 64)
        offsets = {}

        def place(data, align):
            cur = len(blob)
            pad = (-cur) % align
            blob.extend(b"\0" * pad)
            offsets[len(offsets)] = len(blob)
            blob.extend(data)
            return len(blob) - len(data)

        sect_offsets = {}
        sect_sizes = {}
        for sd in sec_defs:
            name, typ, flags, data, align = sd
            if typ == SHT_NOBITS:
                pad = (-len(blob)) % align
                blob.extend(b"\0" * pad)
                sect_offsets[name] = len(blob)
                sect_sizes[name] = self.bss_size
            else:
                cur = len(blob)
                pad = (-cur) % align
                blob.extend(b"\0" * pad)
                sect_offsets[name] = len(blob)
                blob.extend(data)
                sect_sizes[name] = len(data)
        pad = (-len(blob)) % 8
        blob.extend(b"\0" * pad)
        symtab_off = len(blob)
        blob.extend(symtab)
        strtab_off = len(blob)
        blob.extend(strtab)
        shstr = bytearray(b"\0")
        sec_names = [n for n, *_ in sec_defs] + \
            [".symtab", ".strtab", ".shstrtab"] + \
            [r[0] for r in rela_defs]
        name_offs = {}
        for n in sec_names:
            name_offs[n] = len(shstr)
            shstr.extend(n.encode() + b"\0")
        shstr_off = len(blob)
        blob.extend(shstr)
        rela_offsets = []
        for rname, payload, target_idx in rela_defs:
            pad = (-len(blob)) % 8
            blob.extend(b"\0" * pad)
            rela_offsets.append((len(blob), len(payload), target_idx, rname))
            blob.extend(payload)
        shoff = len(blob)
        pad = (-shoff) % 8
        blob.extend(b"\0" * pad)
        shoff = len(blob)

        shdrs = []
        # null
        shdrs.append(struct.pack("<IIQQQQIIQQ", 0, 0, 0, 0, 0, 0, 0, 0, 0, 0))
        for name, typ, flags, data, align in sec_defs:
            shdrs.append(struct.pack(
                "<IIQQQQIIQQ", name_offs[name], typ, flags, 0,
                sect_offsets[name], sect_sizes[name], 0, 0, align, 0))
        shdrs.append(struct.pack(
            "<IIQQQQIIQQ", name_offs[".symtab"], SHT_SYMTAB, 0, 0,
            symtab_off, len(symtab), strtab_idx, first_global, 8, 24))
        shdrs.append(struct.pack(
            "<IIQQQQIIQQ", name_offs[".strtab"], SHT_STRTAB, 0, 0,
            strtab_off, len(strtab), 0, 0, 1, 0))
        shdrs.append(struct.pack(
            "<IIQQQQIIQQ", name_offs[".shstrtab"], SHT_STRTAB, 0, 0,
            shstr_off, len(shstr), 0, 0, 1, 0))
        for off, size, target_idx, rname in rela_offsets:
            shdrs.append(struct.pack(
                "<IIQQQQIIQQ", name_offs[rname], SHT_RELA, 0x40, 0,
                off, size, symtab_idx, target_idx, 8, 24))
        blob.extend(b"".join(shdrs))

        e_shnum = 1 + 4 + 3 + n_rela
        ident = b"\x7fELF\x02\x01\x01" + b"\0" * 9
        hdr = ident + struct.pack(
            "<HHIQQQIHHHHHH", ET_REL, EM_X86_64, 1, 0, 0, shoff, 0,
            64, 0, 0, 64, e_shnum, shstr_idx)
        blob[0:64] = hdr
        return bytes(blob)


def build_ar(members, thin=False, include_symtab=False):
    out = bytearray(b"!<thin>\n" if thin else b"!<arch>\n")

    def append(name_field, data):
        if isinstance(name_field, str):
            name_field = name_field.encode()
        hdr = (name_field.ljust(16, b" ") +
               b"0".ljust(12, b" ") + b"0".ljust(6, b" ") +
               b"0".ljust(6, b" ") + b"644".ljust(8, b" ") +
               str(len(data)).encode().ljust(10, b" ") + b"`\n")
        if len(hdr) != 60:
            fail("bad ar header length")
        out.extend(hdr)
        out.extend(data)
        if len(out) % 2:
            out.extend(b"\n")

    if include_symtab:
        append("/", b"\0" * 8)
    for name, data in members:
        append(name + "/", data)
    return bytes(out)


def build_handcrafted_ops_object() -> bytes:
    o = Obj()
    # main: mov answer@GOTPCREL(%rip), %rax; mov (%rax), %eax; ret
    o.text = bytes([0x48, 0x8b, 0x05, 0x00, 0x00, 0x00, 0x00,
                    0x8b, 0x00, 0xc3])
    o.rodata = bytes(8)  # pc64 slot
    data = bytearray(24)
    struct.pack_into("<I", data, 0, 42)
    o.data = bytes(data)
    o.bss_size = 32
    o.sym("main", "text", 0, len(o.text), "global", "func")
    o.sym("answer", "data", 0, 4, "global", "object")
    o.sym("absval", "abs", 0x1234, 0, "global", "object")
    o.sym("absneg", "abs", -2, 0, "global", "object")
    o.sym("bssobj", "bss", 0, 32, "local", "object")
    o.reloc("text", 3, "answer", R_X86_64_GOTPCREL, -4)
    o.reloc("data", 8, "main", R_X86_64_64, 0)
    o.reloc("data", 16, "absval", R_X86_64_32, 0)
    o.reloc("data", 20, "absneg", R_X86_64_32S, 0)
    o.reloc("rodata", 0, "main", R_X86_64_PC64, 0)
    return o.build()


def build_bad_undef_object() -> bytes:
    o = Obj()
    # call missing@PLT; ret
    o.text = bytes([0xe8, 0x00, 0x00, 0x00, 0x00, 0xc3])
    o.sym("main", "text", 0, len(o.text), "global", "func")
    o.sym("missing", "undef", 0, 0, "global", "notype")
    o.reloc("text", 1, "missing", R_X86_64_PLT32, -4)
    return o.build()


def build_main_ret_object(extra_data=b"") -> bytes:
    o = Obj()
    o.text = bytes([0x31, 0xc0, 0xc3])  # xor eax,eax; ret
    o.data = extra_data
    o.sym("main", "text", 0, len(o.text), "global", "func")
    return o.build()


def build_common_object_raw() -> bytes:
    # Object with .text (mov common_value(%rip),%eax; ret), symbols main
    # and SHN_COMMON common_value (align 8, size 4), and one PC32 reloc.
    text = bytes([0x8b, 0x05, 0x00, 0x00, 0x00, 0x00, 0xc3])
    strtab = b"\0main\0common_value\0"
    syms = bytearray()
    syms.extend(struct.pack("<IBBHQQ", 0, 0, 0, 0, 0, 0))
    # main: global func, shndx=1
    syms.extend(struct.pack("<IBBHQQ", 1, (1 << 4) | 2, 0, 1, 0,
                            len(text)))
    # common_value: global object, SHN_COMMON, st_value=alignment, st_size=4
    syms.extend(struct.pack("<IBBHQQ", 6, (1 << 4) | 1, 0, 0xfff2, 8, 4))
    rela = struct.pack("<QQq", 2, (2 << 32) | R_X86_64_PC32, -4)
    shstr = b"\0.text\0.symtab\0.strtab\0.shstrtab\0.rela.text\0"
    blob = bytearray(b"\0" * 64)
    sec_off = {}

    def place(payload, align):
        pad = (-len(blob)) % align
        blob.extend(b"\0" * pad)
        off = len(blob)
        blob.extend(payload)
        return off

    sec_off[".text"] = place(text, 16)
    sec_off[".symtab"] = place(bytes(syms), 8)
    sec_off[".strtab"] = place(strtab, 1)
    sec_off[".shstrtab"] = place(shstr, 1)
    sec_off[".rela.text"] = place(rela, 8)
    shoff = (-len(blob)) % 8
    blob.extend(b"\0" * shoff)
    shoff = len(blob)

    def nameoff(n):
        return shstr.index(n.encode())

    def shdr(nm, typ, flags, off, size, link=0, info=0, align=1, ent=0):
        return struct.pack("<IIQQQQIIQQ", nameoff(nm), typ, flags, 0, off,
                           size, link, info, align, ent)

    shdrs = [
        struct.pack("<IIQQQQIIQQ", 0, 0, 0, 0, 0, 0, 0, 0, 0, 0),
        shdr(".text", SHT_PROGBITS, SHF_ALLOC | SHF_EXECINSTR,
             sec_off[".text"], len(text), align=16),
        shdr(".symtab", SHT_SYMTAB, 0, sec_off[".symtab"], len(syms),
             link=3, info=2, align=8, ent=24),
        shdr(".strtab", SHT_STRTAB, 0, sec_off[".strtab"], len(strtab)),
        shdr(".shstrtab", SHT_STRTAB, 0, sec_off[".shstrtab"], len(shstr)),
        shdr(".rela.text", SHT_RELA, 0x40, sec_off[".rela.text"],
             len(rela), link=2, info=1, align=8, ent=24),
    ]
    blob.extend(b"".join(shdrs))
    ident = b"\x7fELF\x02\x01\x01" + b"\0" * 9
    blob[0:64] = ident + struct.pack(
        "<HHIQQQIHHHHHH", ET_REL, EM_X86_64, 1, 0, 0, shoff, 0,
        64, 0, 0, 64, 6, 4)
    return bytes(blob)


def main():
    tmp = Path(tempfile.mkdtemp(prefix="lang-elf-exec-test-"))
    try:
        harness = compile_harness(tmp)
        has_as = shutil.which("as") is not None

        # ---------------- direct executable emitter -------------------
        direct = tmp / "direct.bin"
        run_cmd([harness, "direct", direct, "0"])
        data = direct.read_bytes()
        info = check_exec_invariants(data, expect_writable=True)
        if len(info["phdrs"]) != 2:
            fail("direct should have 2 PT_LOAD segments")
        rx, rw = info["phdrs"]
        if rw["memsz"] < rw["filesz"] + 16:
            fail("bss not represented in p_memsz")
        # rodata and data bytes appear in their segments.
        ro = data[rx["offset"]:(rx["offset"] + rx["filesz"])]
        if b"ro\n" not in ro:
            fail("rodata bytes missing from R+X segment")
        if data[rw["offset"]:rw["offset"] + 4] != b"\x11\x22\x33\x44":
            fail("data bytes missing from R+W segment")
        os.chmod(direct, 0o755)
        run_exe(direct, b"ok\n", 7)

        direct2 = tmp / "direct2.bin"
        run_cmd([harness, "direct", direct2, "0"])
        if direct2.read_bytes() != data:
            fail("direct emitter output is not deterministic")

        explicit = tmp / "explicit.bin"
        run_cmd([harness, "explicit", explicit])
        einfo = check_exec_invariants(explicit.read_bytes(),
                                      expect_writable=False)
        if len(einfo["phdrs"]) != 1:
            fail("explicit no-data image should have 1 PT_LOAD")
        os.chmod(explicit, 0o755)
        run_exe(explicit, b"", 5)

        # Section/symbol/debug-line options.
        opts = tmp / "direct_opts.bin"
        run_cmd([harness, "direct", opts, "7"])
        odata = opts.read_bytes()
        oinfo = parse_elf(odata)
        check_exec_invariants(odata, expect_writable=True)
        names = [s["name"] for s in oinfo["sections"]]
        for required in (".text", ".rodata", ".data", ".bss", ".symtab",
                         ".strtab", ".debug_line", ".shstrtab"):
            if required not in names:
                fail(f"missing section {required}; got {names}")
        bss = section_by_name(oinfo, ".bss")
        if bss["type"] != SHT_NOBITS or bss["size"] != 16:
            fail("bad .bss section")
        for symname in ("_start", "main", "ro_sym", "data_sym",
                        "bss_sym"):
            if symname not in oinfo["symtab"]:
                fail(f"missing symbol {symname}")
        if oinfo["symtab"]["main"]["value"] < rx["vaddr"]:
            fail("main symbol not in R+X segment")
        os.chmod(opts, 0o755)
        run_exe(opts, b"ok\n", 7)

        if shutil.which("readelf"):
            res = run_cmd(["readelf", "-h", "-l", "-S", "-s",
                           "--debug-dump=decodedline", opts])
            if "direct.lore" not in res.stdout or "main" not in res.stdout:
                fail("readelf did not report expected symbols/line info")
            if "INTERP" in res.stdout:
                fail("readelf reports PT_INTERP")
            res_l = run_cmd(["readelf", "-l", opts])
            if "RWE" in res_l.stdout or "RWX" in res_l.stdout:
                fail("readelf reports RWX segment")
        if shutil.which("objdump"):
            res = run_cmd(["objdump", "-d", opts])
            if "<main>" not in res.stdout or "<_start>" not in res.stdout:
                fail("objdump did not disassemble main/_start")

        # Individual option bits still produce valid section tables.
        for optval, want_sym, want_dbg in ((1, False, False),
                                           (2, True, False),
                                           (4, False, True)):
            variant = tmp / f"direct_opt{optval}.bin"
            run_cmd([harness, "direct", variant, str(optval)])
            vinfo = parse_elf(variant.read_bytes())
            check_exec_invariants(variant.read_bytes())
            vnames = [sec["name"] for sec in vinfo["sections"]]
            if ".text" not in vnames or ".shstrtab" not in vnames:
                fail(f"opt {optval}: missing basic sections {vnames}")
            if (".symtab" in vnames) != want_sym:
                fail(f"opt {optval}: symbol table presence wrong")
            if (".debug_line" in vnames) != want_dbg:
                fail(f"opt {optval}: debug_line presence wrong")
            os.chmod(variant, 0o755)
            run_exe(variant, b"ok\n", 7)

        # ---------------- handcrafted relocations ---------------------
        ops_obj = tmp / "ops.o"
        ops_obj.write_bytes(build_handcrafted_ops_object())
        ops_exe = tmp / "ops.bin"
        run_cmd([harness, "link-exe", ops_exe, "3", "0", "auto", "-",
                 ops_obj])
        odata = ops_exe.read_bytes()
        oi = check_exec_invariants(odata, expect_writable=True)
        os.chmod(ops_exe, 0o755)
        run_exe(ops_exe, b"", 42)

        # Verify each relocation result in the linked image.
        main_addr = oi["symtab"]["main"]["value"]
        answer_addr = oi["symtab"]["answer"]["value"]
        data_sec = section_by_name(oi, ".data")
        ro_sec = section_by_name(oi, ".rodata")
        bss_sec = section_by_name(oi, ".bss")
        dbytes = odata[data_sec["offset"]:data_sec["offset"] +
                       data_sec["size"]]
        if struct.unpack_from("<I", dbytes, 0)[0] != 42:
            fail("data initializer wrong")
        if struct.unpack_from("<Q", dbytes, 8)[0] != main_addr:
            fail("R_X86_64_64 relocation wrong")
        if struct.unpack_from("<I", dbytes, 16)[0] != 0x1234:
            fail("R_X86_64_32 relocation wrong")
        if struct.unpack_from("<I", dbytes, 20)[0] != 0xfffffffe:
            fail("R_X86_64_32S relocation wrong")
        rbytes = odata[ro_sec["offset"]:ro_sec["offset"] +
                       ro_sec["size"]]
        if len(rbytes) < 16:
            fail("GOT slot missing from .rodata")
        pc64 = struct.unpack_from("<Q", rbytes, 0)[0]
        expect_pc64 = (main_addr - ro_sec["addr"]) & 0xffffffffffffffff
        if pc64 != expect_pc64:
            fail(f"R_X86_64_PC64 relocation wrong: {pc64:#x} != "
                 f"{expect_pc64:#x}")
        if struct.unpack_from("<Q", rbytes, 8)[0] != answer_addr:
            fail("GOT slot does not contain answer address")
        if bss_sec["type"] != SHT_NOBITS or bss_sec["size"] != 32:
            fail("bss section size wrong")
        if oi["symtab"]["bssobj"]["value"] < bss_sec["addr"] or \
           oi["symtab"]["bssobj"]["value"] >= bss_sec["addr"] + 32:
            fail("bss symbol outside .bss")

        ops_exe2 = tmp / "ops2.bin"
        run_cmd([harness, "link-exe", ops_exe2, "3", "0", "auto", "-",
                 ops_obj])
        if ops_exe2.read_bytes() != odata:
            fail("linked executable is not deterministic")

        if shutil.which("readelf"):
            run_cmd(["readelf", "-h", "-l", "-S", "-s", ops_exe])
        if shutil.which("objdump"):
            run_cmd(["objdump", "-d", ops_exe])

        # ---------------- relocatable output + roundtrip --------------
        merged = tmp / "merged.o"
        run_cmd([harness, "link-rel", merged, ops_obj])
        mdata = merged.read_bytes()
        mi = parse_elf(mdata)
        if mi["type"] != ET_REL or mi["machine"] != EM_X86_64:
            fail("relocatable output is not ET_REL x86-64")
        mnames = [s["name"] for s in mi["sections"]]
        for required in (".text", ".rodata", ".data", ".bss", ".symtab",
                         ".strtab", ".shstrtab", ".rela.text",
                         ".rela.rodata", ".rela.data"):
            if required not in mnames:
                fail(f"relocatable output missing {required}: {mnames}")
        types_seen = set()
        for rname in (".rela.text", ".rela.rodata", ".rela.data"):
            for r in mi["relas"][rname]:
                types_seen.add(r["type"])
        for t in (R_X86_64_64, R_X86_64_32, R_X86_64_32S, R_X86_64_PC64,
                  R_X86_64_GOTPCREL):
            if t not in types_seen:
                fail(f"relocatable output lost relocation type {t}")
        if shutil.which("readelf"):
            run_cmd(["readelf", "-h", "-S", "-s", "-r", merged])
        roundtrip = tmp / "roundtrip.bin"
        run_cmd([harness, "link-exe", roundtrip, "3", "0", "auto", "-",
                 merged])
        os.chmod(roundtrip, 0o755)
        check_exec_invariants(roundtrip.read_bytes(), expect_writable=True)
        run_exe(roundtrip, b"", 42)
        if roundtrip.read_bytes() != odata:
            fail("relocatable roundtrip differs from direct link")

        # ---------------- common symbol --------------------------------
        common_obj = tmp / "common.o"
        common_obj.write_bytes(build_common_object_raw())
        common_exe = tmp / "common.bin"
        run_cmd([harness, "link-exe", common_exe, "3", "0", "auto", "-",
                 common_obj])
        os.chmod(common_exe, 0o755)
        cinfo = check_exec_invariants(common_exe.read_bytes())
        if "common_value" not in cinfo["symtab"]:
            fail("common symbol missing from output")
        cval = cinfo["symtab"]["common_value"]["value"]
        bss = section_by_name(cinfo, ".bss")
        if not (bss["addr"] <= cval < bss["addr"] + max(bss["size"], 1)):
            fail("common symbol not allocated in .bss")
        run_exe(common_exe, b"", 0)

        # ---------------- weak symbols ---------------------------------
        def make_helper(val, bind):
            ho = Obj()
            ho.text = bytes([0xb8, val, 0x00, 0x00, 0x00, 0xc3])
            ho.sym("helper", "text", 0, len(ho.text), bind, "func")
            return ho.build()

        wmain = Obj()
        wmain.text = bytes([0x48, 0x83, 0xec, 0x08, 0xe8, 0, 0, 0, 0,
                            0x48, 0x83, 0xc4, 0x08, 0xc3])
        wmain.sym("main", "text", 0, len(wmain.text), "global", "func")
        wmain.sym("helper", "undef", 0, 0, "global", "notype")
        wmain.reloc("text", 5, "helper", R_X86_64_PLT32, -4)
        wmain_o = tmp / "wmain.o"
        weak_o = tmp / "weak.o"
        strong_o = tmp / "strong.o"
        wmain_o.write_bytes(wmain.build())
        weak_o.write_bytes(make_helper(1, "weak"))
        strong_o.write_bytes(make_helper(2, "global"))
        for order, name, expect_rc in (
                ((wmain_o, weak_o, strong_o), "ws.bin", 2),
                ((wmain_o, strong_o, weak_o), "sw.bin", 2),
                ((wmain_o, weak_o), "w.bin", 1)):
            out = tmp / name
            run_cmd([harness, "link-exe", out, "0", "0", "auto", "-",
                     *order])
            os.chmod(out, 0o755)
            run_exe(out, b"", expect_rc)

        # Weak undefined data symbol resolves to 0.
        wu = Obj()
        wu.text = bytes([0x48, 0x8d, 0x05, 0, 0, 0, 0, 0xc3])
        wu.sym("main", "text", 0, len(wu.text), "global", "func")
        wu.sym("ghost", "undef", 0, 0, "weak", "notype")
        wu.reloc("text", 3, "ghost", R_X86_64_PC32, -4)
        wu_o = tmp / "wu.o"
        wu_o.write_bytes(wu.build())
        wu_bin = tmp / "wu.bin"
        run_cmd([harness, "link-exe", wu_bin, "0", "0", "auto", "-",
                 wu_o])
        os.chmod(wu_bin, 0o755)
        run_exe(wu_bin, b"", 0)

        # ---------------- Unix archive (.a) inputs --------------------
        ar_main = Obj()
        ar_main.text = bytes([0x48, 0x83, 0xec, 0x08,
                              0xe8, 0, 0, 0, 0,
                              0x48, 0x83, 0xc4, 0x08,
                              0xc3])
        ar_main.sym("main", "text", 0, len(ar_main.text), "global",
                    "func")
        ar_main.sym("helper", "undef", 0, 0, "global", "notype")
        ar_main.reloc("text", 5, "helper", R_X86_64_PLT32, -4)
        ar_main_o = tmp / "ar_main.o"
        ar_main_o.write_bytes(ar_main.build())
        ar_helper = Obj()
        ar_helper.text = bytes([0xb8, 4, 0, 0, 0, 0xc3])
        ar_helper.sym("helper", "text", 0, len(ar_helper.text), "global",
                      "func")
        ar_dup = Obj()
        ar_dup.text = bytes([0xb8, 9, 0, 0, 0, 0xc3])
        ar_dup.sym("helper", "text", 0, len(ar_dup.text), "global",
                   "func")
        ar_unused = build_bad_undef_object()
        ar_lib = tmp / "libhelper.a"
        ar_lib.write_bytes(build_ar([
            ("helper.o", ar_helper.build()),
            ("dup.o", ar_dup.build()),
            ("unused.o", ar_unused),
        ], include_symtab=True))
        ar_exe = tmp / "ar_link.bin"
        run_cmd([harness, "link-exe", ar_exe, "0", "0", "auto", "-",
                 ar_main_o, ar_lib])
        os.chmod(ar_exe, 0o755)
        run_exe(ar_exe, b"", 4)
        bad_ar = tmp / "bad.a"
        bad_ar.write_bytes(b"!<arch>\nshort")
        res = run_cmd([harness, "link-exe-info", tmp / "bad_ar.bin", "0",
                       "0", "auto", "-", bad_ar], expect=1)
        if "error_code -4" not in res.stdout or \
                "malformed ar archive" not in res.stdout:
            fail(f"malformed archive info wrong: {res.stdout}")
        thin_ar = tmp / "thin.a"
        thin_ar.write_bytes(build_ar([("helper.o", ar_helper.build())],
                                     thin=True))
        res = run_cmd([harness, "link-exe-info", tmp / "thin.bin", "0",
                       "0", "auto", "-", thin_ar], expect=1)
        if "error_code -5" not in res.stdout or \
                "thin ar archives are not supported" not in res.stdout:
            fail(f"thin archive info wrong: {res.stdout}")

        # ---------------- section GC (--gc-sections) -------------------
        gc_main = Obj()
        gc_main.text = bytes([0x31, 0xc0, 0xc3])  # xor eax,eax; ret
        gc_main.sym("main", "text", 0, len(gc_main.text), "global", "func")
        gc_main_o = tmp / "gc_main.o"
        gc_main_o.write_bytes(gc_main.build())
        gc_dead = Obj()
        gc_dead.text = bytes([0xb8, 5, 0, 0, 0, 0xc3])
        gc_dead.rodata = b"DEAD"
        gc_dead.sym("dead", "text", 0, len(gc_dead.text), "global",
                    "func")
        gc_dead.sym("dead_msg", "rodata", 0, 4, "local", "object")
        gc_dead_o = tmp / "gc_dead.o"
        gc_dead_o.write_bytes(gc_dead.build())
        gc_nogc_bin = tmp / "gc_nogc.bin"
        run_cmd([harness, "link-exe", gc_nogc_bin, "3", "0", "auto",
                 "-", gc_main_o, gc_dead_o])
        gc_bin = tmp / "gc.bin"
        run_cmd([harness, "link-exe", gc_bin, "3", "2", "auto", "-",
                 gc_main_o, gc_dead_o])
        ninfo = check_exec_invariants(gc_nogc_bin.read_bytes(),
                                      expect_writable=False)
        ginfo = check_exec_invariants(gc_bin.read_bytes(),
                                      expect_writable=False)
        if section_by_name(ginfo, ".text")["size"] >= \
                section_by_name(ninfo, ".text")["size"]:
            fail("--gc-sections did not shrink .text")
        if section_by_name(ginfo, ".rodata")["size"] >= \
                section_by_name(ninfo, ".rodata")["size"]:
            fail("--gc-sections did not shrink .rodata")
        if "dead" in ginfo["symtab"]:
            fail("--gc-sections left dead symbol in output symbol table")
        if "dead" not in ninfo["symtab"]:
            fail("non-GC image missing dead symbol")
        os.chmod(gc_bin, 0o755)
        run_exe(gc_bin, b"", 0)
        gc_bin2 = tmp / "gc2.bin"
        run_cmd([harness, "link-exe", gc_bin2, "3", "2", "auto", "-",
                 gc_main_o, gc_dead_o])
        if gc_bin2.read_bytes() != gc_bin.read_bytes():
            fail("--gc-sections output is not deterministic")

        # ---------------- section ICF (--icf / --min-size) -------------
        icf_dup_a = Obj()
        icf_dup_a.text = bytes([0xb8, 7, 0, 0, 0, 0xc3])
        icf_dup_a.sym("dup_a", "text", 0, len(icf_dup_a.text), "global",
                      "func")
        icf_dup_a_o = tmp / "icf_dup_a.o"
        icf_dup_a_o.write_bytes(icf_dup_a.build())
        icf_dup_b = Obj()
        icf_dup_b.text = icf_dup_a.text
        icf_dup_b.sym("dup_b", "text", 0, len(icf_dup_b.text), "global",
                      "func")
        icf_dup_b_o = tmp / "icf_dup_b.o"
        icf_dup_b_o.write_bytes(icf_dup_b.build())
        icf_main = Obj()
        icf_main.text = bytes([0x48, 0x83, 0xec, 0x08,
                               0xe8, 0, 0, 0, 0,
                               0x89, 0xc7,
                               0xe8, 0, 0, 0, 0,
                               0x01, 0xf8,
                               0x48, 0x83, 0xc4, 0x08,
                               0xc3])
        icf_main.sym("main", "text", 0, len(icf_main.text), "global",
                     "func")
        icf_main.sym("dup_a", "undef", 0, 0, "global", "notype")
        icf_main.sym("dup_b", "undef", 0, 0, "global", "notype")
        icf_main.reloc("text", 5, "dup_a", R_X86_64_PLT32, -4)
        icf_main.reloc("text", 12, "dup_b", R_X86_64_PLT32, -4)
        icf_main_o = tmp / "icf_main.o"
        icf_main_o.write_bytes(icf_main.build())
        icf_dead = Obj()
        icf_dead.text = bytes([0xb8, 99, 0, 0, 0, 0xc3])
        icf_dead.rodata = b"DEAD"
        icf_dead.sym("dead", "text", 0, len(icf_dead.text), "global",
                     "func")
        icf_dead.sym("dead_msg", "rodata", 0, 4, "local", "object")
        icf_dead_o = tmp / "icf_dead.o"
        icf_dead_o.write_bytes(icf_dead.build())
        icf_objs = [icf_main_o, icf_dup_a_o, icf_dup_b_o, icf_dead_o]
        icf_plain = tmp / "icf_plain.bin"
        run_cmd([harness, "link-exe", icf_plain, "3", "0", "auto",
                 "-", *icf_objs])
        icf_only = tmp / "icf_only.bin"
        run_cmd([harness, "link-exe", icf_only, "3", "4", "auto",
                 "-", *icf_objs])
        icf_gc = tmp / "icf_gc.bin"
        run_cmd([harness, "link-exe", icf_gc, "3", "6", "auto",
                 "-", *icf_objs])
        pinfo = check_exec_invariants(icf_plain.read_bytes(),
                                      expect_writable=False)
        iinfo = check_exec_invariants(icf_only.read_bytes(),
                                      expect_writable=False)
        ginfo = check_exec_invariants(icf_gc.read_bytes(),
                                      expect_writable=False)
        if pinfo["symtab"]["dup_a"]["value"] == \
                pinfo["symtab"]["dup_b"]["value"]:
            fail("plain link folded duplicate functions")
        if iinfo["symtab"]["dup_a"]["value"] != \
                iinfo["symtab"]["dup_b"]["value"]:
            fail("--icf did not fold identical function sections")
        if ginfo["symtab"]["dup_a"]["value"] != \
                ginfo["symtab"]["dup_b"]["value"]:
            fail("--gc-sections --icf did not fold identical functions")
        if "dead" in ginfo["symtab"]:
            fail("--gc-sections --icf kept dead symbol")
        if "dead" not in iinfo["symtab"]:
            fail("--icf without GC dropped a live symbol")
        if section_by_name(iinfo, ".text")["size"] >= \
                section_by_name(pinfo, ".text")["size"]:
            fail("--icf did not shrink .text")
        if section_by_name(ginfo, ".text")["size"] >= \
                section_by_name(iinfo, ".text")["size"]:
            fail("--gc-sections --icf did not shrink .text further")
        for icf_path in (icf_plain, icf_only, icf_gc):
            os.chmod(icf_path, 0o755)
            run_exe(icf_path, b"", 14)
        icf_gc2 = tmp / "icf_gc2.bin"
        run_cmd([harness, "link-exe", icf_gc2, "3", "6", "auto",
                 "-", *icf_objs])
        if icf_gc2.read_bytes() != icf_gc.read_bytes():
            fail("--icf output is not deterministic")

        # Fixed-point folding through relocation targets across objects.
        fp_main = Obj()
        fp_main.text = icf_main.text
        fp_main.sym("main", "text", 0, len(fp_main.text), "global",
                    "func")
        fp_main.sym("wrap_a", "undef", 0, 0, "global", "notype")
        fp_main.sym("wrap_b", "undef", 0, 0, "global", "notype")
        fp_main.reloc("text", 5, "wrap_a", R_X86_64_PLT32, -4)
        fp_main.reloc("text", 12, "wrap_b", R_X86_64_PLT32, -4)
        fp_main_o = tmp / "fp_main.o"
        fp_main_o.write_bytes(fp_main.build())
        wrapper_body = bytes([0x48, 0x83, 0xec, 0x08,
                              0xe8, 0, 0, 0, 0,
                              0x48, 0x83, 0xc4, 0x08, 0xc3])
        fp_objs = [fp_main_o]
        for suf, value in (("a", 9), ("b", 9)):
            wrap = Obj()
            wrap.text = wrapper_body
            wrap.sym(f"wrap_{suf}", "text", 0, len(wrap.text),
                     "global", "func")
            wrap.sym(f"help_{suf}", "undef", 0, 0, "global", "notype")
            wrap.reloc("text", 5, f"help_{suf}", R_X86_64_PLT32, -4)
            wp = tmp / f"fp_wrap_{suf}.o"
            wp.write_bytes(wrap.build())
            fp_objs.append(wp)
            helper = Obj()
            helper.text = bytes([0xb8, value, 0, 0, 0, 0xc3])
            helper.sym(f"help_{suf}", "text", 0, len(helper.text),
                       "global", "func")
            hp = tmp / f"fp_help_{suf}.o"
            hp.write_bytes(helper.build())
            fp_objs.append(hp)
        fp_plain = tmp / "fp_plain.bin"
        run_cmd([harness, "link-exe", fp_plain, "3", "0", "auto",
                 "-", *fp_objs])
        fp_icf = tmp / "fp_icf.bin"
        run_cmd([harness, "link-exe", fp_icf, "3", "4", "auto",
                 "-", *fp_objs])
        fp_ninfo = check_exec_invariants(fp_plain.read_bytes(),
                                         expect_writable=False)
        fp_iinfo = check_exec_invariants(fp_icf.read_bytes(),
                                         expect_writable=False)
        if fp_iinfo["symtab"]["help_a"]["value"] != \
                fp_iinfo["symtab"]["help_b"]["value"]:
            fail("fixed-point ICF did not fold identical helpers")
        if fp_iinfo["symtab"]["wrap_a"]["value"] != \
                fp_iinfo["symtab"]["wrap_b"]["value"]:
            fail("fixed-point ICF did not fold equivalent wrappers")
        if section_by_name(fp_iinfo, ".text")["size"] >= \
                section_by_name(fp_ninfo, ".text")["size"]:
            fail("fixed-point ICF did not shrink .text")
        os.chmod(fp_icf, 0o755)
        run_exe(fp_icf, b"", 18)
        print("PASS: --icf section folding, GC+ICF, aliases, determinism")

        # ---------------- relocation overflow diagnostics --------------
        ov = Obj()
        ov.text = bytes([0xb8, 0, 0, 0, 0, 0xc3])
        ov.sym("main", "text", 0, len(ov.text), "global", "func")
        ov.sym("far", "abs", 0x100000000, 0, "global", "object")
        ov.reloc("text", 1, "far", R_X86_64_32, 0)
        ov_o = tmp / "overflow32.o"
        ov_o.write_bytes(ov.build())
        res = run_cmd([harness, "link-exe-info", tmp / "overflow.bin", "0",
                       "0", "auto", "-", ov_o], expect=1)
        fields = {}
        for line in res.stdout.splitlines():
            if " " in line:
                k, v = line.split(" ", 1)
                fields[k] = v
        if fields.get("rc") != "-8" or fields.get("error_code") != "-8":
            fail(f"overflow info rc wrong: {res.stdout}")
        if fields.get("error_object_index") != "0" or \
                fields.get("error_object") != str(ov_o):
            fail(f"overflow info object wrong: {res.stdout}")
        if fields.get("error_section") != ".text" or \
                fields.get("error_offset") != "1":
            fail(f"overflow info site wrong: {res.stdout}")
        if fields.get("error_type") != "10 R_X86_64_32" or \
                fields.get("error_symbol") != "far" or \
                fields.get("error_addend") != "0":
            fail(f"overflow info reloc wrong: {res.stdout}")
        if "overflow" not in fields.get("error_detail", ""):
            fail(f"overflow detail missing: {res.stdout}")

        ovpc = Obj()
        ovpc.text = bytes([0xe8, 0, 0, 0, 0, 0xc3])
        ovpc.sym("main", "text", 0, len(ovpc.text), "global", "func")
        ovpc.sym("far", "abs", 0x100000000, 0, "global", "object")
        ovpc.reloc("text", 1, "far", R_X86_64_PC32, -4)
        ovpc_o = tmp / "overflowpc.o"
        ovpc_o.write_bytes(ovpc.build())
        res = run_cmd([harness, "link-exe-info", tmp / "overflowpc.bin",
                       "0", "0", "auto", "-", ovpc_o], expect=1)
        if "error_type 2 R_X86_64_PC32" not in res.stdout or \
                "error_symbol far" not in res.stdout or \
                "error_section .text" not in res.stdout or \
                "error_offset 1" not in res.stdout:
            fail(f"PC32 overflow info wrong: {res.stdout}")

        # ---------------- error cases ----------------------------------
        bad_obj = tmp / "bad_undef.o"
        bad_obj.write_bytes(build_bad_undef_object())
        res = run_cmd([harness, "link-exe", tmp / "bad.bin", "0", "0",
                       "auto", "-", bad_obj], expect=1)
        if "-6" not in res.stderr:
            fail(f"expected undefined error -6, got: {res.stderr}")
        dup1 = tmp / "dup1.o"
        dup2 = tmp / "dup2.o"
        dup1.write_bytes(build_main_ret_object())
        dup2.write_bytes(build_main_ret_object())
        res = run_cmd([harness, "link-exe", tmp / "dup.bin", "0", "0",
                       "auto", "-", dup1, dup2], expect=1)
        if "-7" not in res.stderr:
            fail(f"expected duplicate error -7, got: {res.stderr}")

        # ---------------- assembled objects ---------------------------
        if has_as:
            main_s = tmp / "main.s"
            helper_s = tmp / "helper.s"
            main_s.write_text(
                ".text\n"
                ".globl main\n"
                ".type main,@function\n"
                "main:\n"
                "  sub $8, %rsp\n"
                "  call write_msg@PLT\n"
                "  mov counter(%rip), %eax\n"
                "  add $8, %rsp\n"
                "  ret\n"
                ".size main, .-main\n")
            helper_s.write_text(
                ".text\n"
                ".globl write_msg\n"
                ".type write_msg,@function\n"
                "write_msg:\n"
                "  mov $1, %eax\n"
                "  mov $1, %edi\n"
                "  lea msg(%rip), %rsi\n"
                "  mov $7, %edx\n"
                "  syscall\n"
                "  ret\n"
                ".size write_msg, .-write_msg\n"
                ".section .rodata\n"
                "msg: .ascii \"linked\\n\"\n"
                ".section .data\n"
                ".globl counter\n"
                ".align 4\n"
                "counter: .long 7\n"
                ".section .bss\n"
                ".globl scratch\n"
                ".align 16\n"
                "scratch: .zero 16\n")
            main_o = tmp / "main_a.o"
            helper_o = tmp / "helper_a.o"
            run_cmd(["as", "--64", "-o", main_o, main_s])
            run_cmd(["as", "--64", "-o", helper_o, helper_s])
            exe = tmp / "linked.bin"
            run_cmd([harness, "link-exe", exe, "7", "0", "auto", "-",
                     main_o, helper_o])
            os.chmod(exe, 0o755)
            check_exec_invariants(exe.read_bytes(), expect_writable=True)
            run_exe(exe, b"linked\n", 7)

            # Force PLT stubs; code size should grow and program still runs.
            plt_exe = tmp / "linked_plt.bin"
            run_cmd([harness, "link-exe", plt_exe, "7", "1", "auto", "-",
                     main_o, helper_o])
            os.chmod(plt_exe, 0o755)
            pinfo = check_exec_invariants(plt_exe.read_bytes(),
                                          expect_writable=True)
            run_exe(plt_exe, b"linked\n", 7)
            if section_by_name(pinfo, ".text")["size"] <= \
                    section_by_name(parse_elf(exe.read_bytes()),
                                    ".text")["size"]:
                fail("force_plt did not add PLT stubs to .text")
            if shutil.which("readelf"):
                run_cmd(["readelf", "-h", "-l", "-S", "-s", plt_exe])
            if shutil.which("objdump"):
                run_cmd(["objdump", "-d", plt_exe])
            ptext = section_by_name(pinfo, ".text")
            pdata = plt_exe.read_bytes()
            stub = pdata[ptext["offset"] + ptext["size"] - 16:
                          ptext["offset"] + ptext["size"]]
            if stub[:2] != b"\xff\x25" or stub[6:] != b"\x90" * 10:
                fail(f"PLT stub bytes wrong: {stub.hex()}")

            # Relocatable roundtrip of assembly objects.
            asm_merged = tmp / "asm_merged.o"
            run_cmd([harness, "link-rel", asm_merged, main_o, helper_o])
            if shutil.which("readelf"):
                run_cmd(["readelf", "-h", "-S", "-s", "-r", asm_merged])
            asm_round = tmp / "asm_round.bin"
            run_cmd([harness, "link-exe", asm_round, "0", "0", "auto", "-",
                     asm_merged])
            os.chmod(asm_round, 0o755)
            run_exe(asm_round, b"linked\n", 7)

            # Relocations against a local section symbol must keep the
            # section's merged placement when round-tripping through ET_REL.
            sec_a_s = tmp / "sec_a.s"
            sec_b_s = tmp / "sec_b.s"
            sec_a_s.write_text(
                ".section .rodata\n"
                ".globl first_msg\n"
                "first_msg: .asciz \"first\\n\"\n")
            sec_b_s.write_text(
                ".text\n"
                ".globl main\n"
                ".type main,@function\n"
                "main:\n"
                "  lea .rodata(%rip), %rsi\n"
                "  mov $1, %eax\n"
                "  mov $1, %edi\n"
                "  mov $7, %edx\n"
                "  syscall\n"
                "  xor %eax, %eax\n"
                "  ret\n"
                ".section .rodata\n"
                ".globl second_msg\n"
                "second_msg: .asciz \"second\\n\"\n")
            sec_a_o = tmp / "sec_a.o"
            sec_b_o = tmp / "sec_b.o"
            run_cmd(["as", "--64", "-o", sec_a_o, sec_a_s])
            run_cmd(["as", "--64", "-o", sec_b_o, sec_b_s])
            sec_direct = tmp / "sec_direct.bin"
            run_cmd([harness, "link-exe", sec_direct, "0", "0", "auto",
                     "-", sec_a_o, sec_b_o])
            os.chmod(sec_direct, 0o755)
            run_exe(sec_direct, b"second\n", 0)
            sec_merged = tmp / "sec_merged.o"
            run_cmd([harness, "link-rel", sec_merged, sec_a_o, sec_b_o])
            sec_round = tmp / "sec_round.bin"
            run_cmd([harness, "link-exe", sec_round, "0", "0", "auto",
                     "-", sec_merged])
            os.chmod(sec_round, 0o755)
            run_exe(sec_round, b"second\n", 0)

            # Assembled GOTPCREL (as emits R_X86_64_REX_GOTPCRELX on gas).
            got_s = tmp / "got.s"
            got_s.write_text(
                ".text\n"
                ".globl main\n"
                ".type main,@function\n"
                "main:\n"
                "  mov answer@GOTPCREL(%rip), %rax\n"
                "  mov (%rax), %eax\n"
                "  ret\n"
                ".size main, .-main\n"
                ".data\n"
                ".globl answer\n"
                ".align 4\n"
                "answer: .long 42\n")
            got_o = tmp / "got_a.o"
            run_cmd(["as", "--64", "-o", got_o, got_s])
            got_bin = tmp / "got.bin"
            run_cmd([harness, "link-exe", got_bin, "3", "0", "auto", "-",
                     got_o])
            os.chmod(got_bin, 0o755)
            check_exec_invariants(got_bin.read_bytes())
            run_exe(got_bin, b"", 42)

            # BSS must be zero-initialized at process start.
            bzero_s = tmp / "bzero.s"
            bzero_s.write_text(
                ".text\n"
                ".globl main\n"
                ".type main,@function\n"
                "main:\n"
                "  movzbl buf(%rip), %eax\n"
                "  test %eax, %eax\n"
                "  jne bad\n"
                "  xor %eax, %eax\n"
                "  ret\n"
                "bad:\n"
                "  mov $1, %eax\n"
                "  ret\n"
                ".size main, .-main\n"
                ".bss\n"
                ".globl buf\n"
                ".align 16\n"
                "buf: .zero 64\n")
            bzero_o = tmp / "bzero.o"
            run_cmd(["as", "--64", "-o", bzero_o, bzero_s])
            bzero_bin = tmp / "bzero.bin"
            run_cmd([harness, "link-exe", bzero_bin, "0", "0", "auto",
                     "-", bzero_o])
            os.chmod(bzero_bin, 0o755)
            binfo = parse_elf(bzero_bin.read_bytes())
            rw = binfo["phdrs"][1]
            if rw["memsz"] < 64:
                fail("bss memory not reserved")
            run_exe(bzero_bin, b"", 0)

            # .text.* / .rodata.* subsections are merged into .text/.rodata.
            sub_s = tmp / "sub.s"
            sub_s.write_text(
                ".section .text.hot,\"ax\",@progbits\n"
                ".globl main\n"
                ".type main,@function\n"
                "main:\n"
                "  sub $8, %rsp\n"
                "  call helper@PLT\n"
                "  add $8, %rsp\n"
                "  ret\n"
                ".section .text.helper,\"ax\",@progbits\n"
                ".globl helper\n"
                ".type helper,@function\n"
                "helper:\n"
                "  mov $1, %eax\n"
                "  mov $1, %edi\n"
                "  lea msg(%rip), %rsi\n"
                "  mov $4, %edx\n"
                "  syscall\n"
                "  mov $11, %eax\n"
                "  ret\n"
                ".section .rodata.str1.1,\"aMS\",@progbits,1\n"
                "msg: .asciz \"sub\\n\"\n")
            sub_o = tmp / "sub_a.o"
            run_cmd(["as", "--64", "-o", sub_o, sub_s])
            sub_bin = tmp / "sub.bin"
            run_cmd([harness, "link-exe", sub_bin, "7", "1", "auto",
                     "-", sub_o])
            os.chmod(sub_bin, 0o755)
            run_exe(sub_bin, b"sub\n", 11)

            # Explicit entry symbol mode (no generated startup).
            estart_s = tmp / "estart.s"
            estart_s.write_text(
                ".text\n"
                ".globl _start\n"
                ".type _start,@function\n"
                "_start:\n"
                "  mov $60, %eax\n"
                "  mov $9, %edi\n"
                "  syscall\n")
            estart_o = tmp / "estart.o"
            run_cmd(["as", "--64", "-o", estart_o, estart_s])
            estart_bin = tmp / "estart.bin"
            run_cmd([harness, "link-exe", estart_bin, "0", "0", "symbol",
                     "-", estart_o])
            os.chmod(estart_bin, 0o755)
            run_exe(estart_bin, b"", 9)

        print("ALL ELF_EXEC BACKEND TESTS PASSED")
        return 0
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    try:
        sys.exit(main())
    except AssertionError as exc:
        print(f"FAIL: {exc}", file=sys.stderr)
        sys.exit(1)
