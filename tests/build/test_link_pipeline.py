#!/usr/bin/env python3
"""Tests for the CLI-ready linker pipeline (src/build/link_pipeline.{h,c}).

Compiles a small C harness with the project's strict warnings-as-errors flags
and exercises:

  * linking handcrafted ELF64 x86-64 ET_REL objects into executables;
  * symbol/PLT/GOT resolution (PC32, PLT32, GOTPCREL, GOTPCRELX), forced PLT
    stubs, and deterministic byte-identical rebuilds;
  * merged relocatable output and round-tripping it back to an executable;
  * linking a direct_x64-produced ET_REL object and executing the result;
  * file-based linking, atomic output replacement, preservation of an
    existing target on failure, and temp-file cleanup;
  * structured diagnostics for undefined symbols, duplicate definitions,
    missing entry points, malformed ELF inputs, bad machine/type, `.bss`
    relocations, unsupported relocation types, and missing input files.

Standard library only; runs without readelf/objdump/as.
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
PIPELINE = SRC / "build" / "link_pipeline.c"
ELF_EXEC = SRC / "backend" / "elf_exec.c"
SIZE_PASS = SRC / "backend" / "size_pass.c"
HARNESS = ROOT / "tests" / "build" / "link_pipeline_harness.c"
DIRECT_HARNESS = ROOT / "tests" / "backend" / "direct_harness.c"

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

ET_REL = 1
ET_EXEC = 2
ET_DYN = 3
EM_X86_64 = 62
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


def run_cmd(cmd, expect=0, cwd=None):
    res = subprocess.run([str(c) for c in cmd], cwd=cwd,
                         capture_output=True, text=True)
    if expect is not None and res.returncode != expect:
        fail(f"command {' '.join(str(c) for c in cmd)} exited "
             f"{res.returncode} (expected {expect})\nstdout:\n{res.stdout}\n"
             f"stderr:\n{res.stderr}")
    return res


def run_binary(path, expected_stdout, expected_rc):
    res = subprocess.run([str(path)], capture_output=True)
    if res.returncode != expected_rc:
        fail(f"{Path(path).name}: exit {res.returncode}, expected "
             f"{expected_rc}\nstderr: {res.stderr!r}")
    if res.stdout != expected_stdout:
        fail(f"{Path(path).name}: stdout {res.stdout!r}, expected "
             f"{expected_stdout!r}")


def compile_harness(tmp: Path):
    cc = os.environ.get("CC", "cc")
    out = tmp / "link_pipeline_harness"
    cmd = [cc, *CFLAGS, str(PIPELINE), str(ELF_EXEC), str(SIZE_PASS),
           str(HARNESS), "-o", str(out)]
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        print(res.stdout)
        print(res.stderr)
        fail("link pipeline harness compilation failed")
    if res.stderr.strip():
        fail(f"compiler emitted warnings:\n{res.stderr}")
    direct = tmp / "direct_harness"
    sources = [
        DIRECT_HARNESS,
        *sorted((SRC / "ir").glob("*.c")),
        *sorted((SRC / "codegen").glob("*.c")),
        SRC / "backend" / "direct_x64.c",
        SRC / "backend" / "vector_loop.c",
        *sorted((SRC / "frontend").glob("*.c")),
    ]
    cmd = [cc, *CFLAGS, *[str(s) for s in sources], "-o", str(direct)]
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        print(res.stdout)
        print(res.stderr)
        fail("direct harness compilation failed")
    if res.stderr.strip():
        fail(f"compiler emitted warnings:\n{res.stderr}")
    return out, direct


# --------------------------------------------------------------------- #
# Minimal ELF64 ET_REL builder                                            #
# --------------------------------------------------------------------- #

class Obj:
    def __init__(self):
        self.text = b""
        self.rodata = b""
        self.data = b""
        self.bss_size = 0
        self.symbols = []
        self.relocs = {"text": [], "rodata": [], "data": [], "bss": []}

    def sym(self, name, section, value=0, size=0, bind="global",
            typ="object"):
        self.symbols.append(dict(name=name, section=section, value=value,
                                 size=size, bind=bind, type=typ))
        return self

    def reloc(self, section, offset, symbol, rtype, addend=0):
        self.relocs[section].append((offset, symbol, rtype, addend))
        return self

    def build(self) -> bytes:
        sec_defs = [
            (".text", SHT_PROGBITS, SHF_ALLOC | SHF_EXECINSTR, self.text, 16),
            (".rodata", SHT_PROGBITS, SHF_ALLOC, self.rodata, 8),
            (".data", SHT_PROGBITS, SHF_ALLOC | SHF_WRITE, self.data, 8),
            (".bss", SHT_NOBITS, SHF_ALLOC | SHF_WRITE, b"", 16),
        ]
        sec_index = {".text": 1, ".rodata": 2, ".data": 3, ".bss": 4}
        ordered = [s for s in self.symbols if s["bind"] == "local"] + \
                  [s for s in self.symbols if s["bind"] != "local"]
        bind_val = {"local": 0, "global": 1, "weak": 2}
        type_val = {"notype": 0, "object": 1, "func": 2, "section": 3,
                    "ifunc": 10}
        strtab = bytearray(b"\0")

        def add_str(st, s):
            if not s:
                return 0
            off = len(st)
            st.extend(s.encode() + b"\0")
            return off

        sym_index = {}
        symtab = bytearray()
        symtab.extend(struct.pack("<IBBHQQ", 0, 0, 0, 0, 0, 0))
        for idx, s in enumerate(ordered, start=1):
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
            sym_index[s["name"]] = idx
        first_global = 1 + len([s for s in ordered
                                if s["bind"] == "local"])

        rela_defs = []
        for secname in ("text", "rodata", "data", "bss"):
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

        n_rela = len(rela_defs)
        symtab_idx, strtab_idx, shstr_idx = 5, 6, 7
        blob = bytearray(b"\0" * 64)
        sect_offsets = {}
        sect_sizes = {}
        for name, typ, _flags, data, align in sec_defs:
            pad = (-len(blob)) % align
            blob.extend(b"\0" * pad)
            sect_offsets[name] = len(blob)
            if typ == SHT_NOBITS:
                sect_sizes[name] = self.bss_size
            else:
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

        shdrs = [struct.pack("<IIQQQQIIQQ", 0, 0, 0, 0, 0, 0, 0, 0, 0, 0)]
        for name, typ, flags, _data, align in sec_defs:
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


# --------------------------------------------------------------------- #
# Minimal ELF parser for verification                                     #
# --------------------------------------------------------------------- #

def parse_elf(data):
    if len(data) < 64 or data[:4] != b"\x7fELF":
        fail("not an ELF file")
    if data[4] != 2 or data[5] != 1 or data[6] != 1:
        fail("expected ELF64 little-endian v1")
    (e_type, e_machine, _e_version, e_entry, e_phoff, e_shoff, _e_flags,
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
         sh_link, sh_info, sh_addralign, sh_entsize) = \
            struct.unpack_from("<IIQQQQIIQQ", data, off)
        sections.append(dict(name_off=sh_name, type=sh_type,
                             flags=sh_flags, addr=sh_addr,
                             offset=sh_offset, size=sh_size,
                             link=sh_link, info=sh_info,
                             align=sh_addralign, entsize=sh_entsize,
                             name=""))
    if e_shnum and e_shstrndx < e_shnum:
        ss = sections[e_shstrndx]
        shstr = data[ss["offset"]:ss["offset"] + ss["size"]]
        for s in sections:
            if s["name_off"] < len(shstr):
                end = shstr.find(b"\0", s["name_off"])
                if end < 0:
                    end = len(shstr)
                s["name"] = shstr[s["name_off"]:end].decode("latin1")
    syms = {}
    all_syms = []
    for s in sections:
        if s["type"] != SHT_SYMTAB or s["link"] >= len(sections):
            continue
        strsec = sections[s["link"]]
        strtab = data[strsec["offset"]:strsec["offset"] + strsec["size"]]
        for i in range(s["size"] // 24):
            off = s["offset"] + i * 24
            st_name, st_info, st_other, st_shndx, st_value, st_size = \
                struct.unpack_from("<IBBHQQ", data, off)
            nm = ""
            if st_name < len(strtab):
                end = strtab.find(b"\0", st_name)
                nm = strtab[st_name:end].decode("latin1")
            e = dict(name=nm, bind=st_info >> 4, type=st_info & 0xf,
                     other=st_other, shndx=st_shndx, value=st_value,
                     size=st_size, index=i)
            all_syms.append(e)
            if nm:
                syms[nm] = e
    relas = {}
    for s in sections:
        if s["type"] != SHT_RELA:
            continue
        entries = []
        for i in range(s["size"] // 24):
            off = s["offset"] + i * 24
            r_offset, r_info, r_addend = struct.unpack_from("<QQq", data, off)
            entries.append(dict(offset=r_offset, sym=r_info >> 32,
                                type=r_info & 0xffffffff,
                                addend=r_addend))
        relas[s["name"]] = entries
    return dict(type=e_type, machine=e_machine, entry=e_entry,
                phoff=e_phoff, shoff=e_shoff, ehsize=e_ehsize,
                phentsize=e_phentsize, phnum=e_phnum,
                shentsize=e_shentsize, shnum=e_shnum,
                shstrndx=e_shstrndx, phdrs=phdrs, sections=sections,
                syms=syms, all_syms=all_syms, relas=relas)


def section_by_name(info, name):
    for s in info["sections"]:
        if s["name"] == name:
            return s
    fail(f"missing section {name}")


def check_exec(data, writable=None):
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
            fail(f"unexpected program header type {ph['type']}")
        if ph["align"] != 0x1000:
            fail("bad p_align")
        if ph["offset"] % 0x1000 != ph["vaddr"] % 0x1000:
            fail("p_offset/p_vaddr not congruent mod p_align")
        if (ph["flags"] & PF_W) and (ph["flags"] & PF_X):
            fail("W+X segment emitted")
        if ph["filesz"] > ph["memsz"]:
            fail("filesz > memsz")
    if any(ph["type"] == PT_INTERP for ph in phdrs):
        fail("PT_INTERP in freestanding executable")
    rx = phdrs[0]
    if rx["flags"] != (PF_R | PF_X):
        fail(f"first segment flags {rx['flags']} expected R|X")
    if not (rx["vaddr"] <= info["entry"] < rx["vaddr"] + rx["filesz"]):
        fail("entry point outside R+X segment")
    if len(phdrs) > 2:
        fail(f"unexpected {len(phdrs)} PT_LOAD segments")
    if len(phdrs) == 2:
        rw = phdrs[1]
        if rw["flags"] != (PF_R | PF_W):
            fail(f"second segment flags {rw['flags']} expected R|W")
        if rw["offset"] % 0x1000 or rw["vaddr"] % 0x1000:
            fail("writable segment not page aligned")
    if writable is True and len(phdrs) != 2:
        fail("expected a writable segment")
    if writable is False and len(phdrs) != 1:
        fail("expected no writable segment")
    return info


# --------------------------------------------------------------------- #
# Test object builders                                                    #
# --------------------------------------------------------------------- #

def build_main_helper():
    helper = Obj()
    msg = b"linked\n"
    helper.rodata = msg
    code = bytearray()
    code += bytes([0xb8, 0x01, 0x00, 0x00, 0x00])       # mov eax, 1
    code += bytes([0xbf, 0x01, 0x00, 0x00, 0x00])       # mov edi, 1
    code += bytes([0x48, 0x8d, 0x35, 0, 0, 0, 0])       # lea rsi, [rip+msg]
    code += bytes([0xba, 0x07, 0x00, 0x00, 0x00])       # mov edx, 7
    code += bytes([0x0f, 0x05])                          # syscall
    code += bytes([0xb8, 0x0b, 0x00, 0x00, 0x00])       # mov eax, 11
    code += bytes([0xc3])                                # ret
    helper.text = bytes(code)
    helper.sym("helper", "text", 0, len(code), "global", "func")
    helper.sym("msg", "rodata", 0, len(msg), "local", "object")
    helper.reloc("text", 13, "msg", R_X86_64_PC32, -4)

    main = Obj()
    main.text = bytes([0x48, 0x83, 0xec, 0x08,             # sub rsp, 8
                       0xe8, 0, 0, 0, 0,                   # call helper
                       0x48, 0x83, 0xc4, 0x08,             # add rsp, 8
                       0xc3])                              # ret
    main.sym("main", "text", 0, len(main.text), "global", "func")
    main.sym("helper", "undef", 0, 0, "global", "notype")
    main.reloc("text", 5, "helper", R_X86_64_PLT32, -4)
    return main, helper


def build_got_object(rtype=R_X86_64_GOTPCREL):
    obj = Obj()
    obj.text = bytes([0x48, 0x8b, 0x05, 0, 0, 0, 0,  # mov rax, [rip+got]
                      0x8b, 0x00,                     # mov eax, [rax]
                      0xc3])                          # ret
    obj.data = struct.pack("<I", 42)
    obj.sym("main", "text", 0, len(obj.text), "global", "func")
    obj.sym("answer", "data", 0, 4, "global", "object")
    obj.reloc("text", 3, "answer", rtype, -4)
    return obj


def build_undef_object():
    obj = Obj()
    obj.text = bytes([0x48, 0x83, 0xec, 0x08,
                      0xe8, 0, 0, 0, 0,
                      0x48, 0x83, 0xc4, 0x08,
                      0xc3])
    obj.sym("main", "text", 0, len(obj.text), "global", "func")
    obj.sym("missing", "undef", 0, 0, "global", "notype")
    obj.reloc("text", 5, "missing", R_X86_64_PLT32, -4)
    return obj


def build_main_ret_object(ret=7):
    obj = Obj()
    obj.text = bytes([0xb8, ret, 0x00, 0x00, 0x00, 0xc3])
    obj.sym("main", "text", 0, len(obj.text), "global", "func")
    return obj


def build_helper_only_object():
    obj = Obj()
    obj.text = bytes([0xc3])
    obj.sym("helper", "text", 0, 1, "global", "func")
    return obj


def write_obj(tmp, name, data):
    path = tmp / name
    path.write_bytes(data)
    return path


def _ar_append(out, name_field, data):
    if isinstance(name_field, str):
        name_field = name_field.encode()
    if len(name_field) > 16:
        fail(f"ar name field too long: {name_field!r}")
    hdr = (name_field.ljust(16, b" ") +
           b"0".ljust(12, b" ") + b"0".ljust(6, b" ") +
           b"0".ljust(6, b" ") + b"644".ljust(8, b" ") +
           str(len(data)).encode().ljust(10, b" ") + b"`\n")
    if len(hdr) != 60:
        fail(f"bad ar header length {len(hdr)}")
    out.extend(hdr)
    out.extend(data)
    if len(out) % 2:
        out.extend(b"\n")


def build_ar(members, thin=False, include_symtab=False, long_names=False,
             bsd_names=False):
    out = bytearray(b"!<thin>\n" if thin else b"!<arch>\n")
    long_offsets = {}
    long_data = bytearray()
    need_long = long_names or any(len(name) > 15 for name, _ in members)
    if need_long and not bsd_names:
        for name, _ in members:
            if name not in long_offsets:
                long_offsets[name] = len(long_data)
                long_data.extend(name.encode() + b"/\n")
        _ar_append(out, b"//", bytes(long_data))
    if include_symtab:
        _ar_append(out, b"/", b"\0" * 8)
    for name, data in members:
        if bsd_names:
            enc = name.encode()
            _ar_append(out, f"#1/{len(enc)}", enc + data)
        elif need_long and len(name) > 15:
            _ar_append(out, f"/{long_offsets[name]}", data)
        else:
            _ar_append(out, name + "/", data)
    return bytes(out)


def parse_diag_output(text):
    import json
    diags = []
    result = None
    for line in text.splitlines():
        line = line.strip()
        if not line:
            continue
        if line.startswith("result "):
            result = int(line.split()[1])
        else:
            obj = json.loads(line)
            if obj.get("schema_version") != 1:
                fail(f"bad diagnostic JSON schema: {line}")
            diags.append(obj)
    if result is None:
        fail(f"diag harness produced no result line: {text!r}")
    return result, diags


def run_diag(harness, args):
    res = run_cmd([harness, "diag", *args], expect=0)
    return parse_diag_output(res.stdout)


# --------------------------------------------------------------------- #
# Tests                                                                   #
# --------------------------------------------------------------------- #

def main():
    tmp = Path(tempfile.mkdtemp(prefix="lang-link-pipeline-"))
    try:
        harness, direct = compile_harness(tmp)

        # Selftest: options defaults, error names, atomic writer, API guards.
        st_dir = tmp / "selftest"
        st_dir.mkdir()
        res = run_cmd([harness, "selftest", st_dir])
        if "selftest: OK" not in res.stdout:
            fail("selftest did not report OK")
        leftovers = [p.name for p in st_dir.iterdir()
                     if p.name.startswith(".lang-link-")]
        if leftovers:
            fail(f"atomic writer left temp files: {leftovers}")
        print("PASS: harness selftest (options, diagnostics, atomic writer)")

        # Basic multi-object link: main -> helper via PLT32/PC32, exit 11.
        main_o = write_obj(tmp, "main.o", build_main_helper()[0].build())
        helper_o = write_obj(tmp, "helper.o", build_main_helper()[1].build())
        exe = tmp / "linked.bin"
        run_cmd([harness, "link-exe", exe, "3", "0", "auto", "-",
                 main_o, helper_o])
        data = exe.read_bytes()
        info = check_exec(data)
        for required in (".text", ".rodata", ".data", ".bss", ".symtab",
                         ".strtab"):
            section_by_name(info, required)
        if not (exe.stat().st_mode & 0o777) == 0o755:
            fail("executable output is not mode 0755")
        run_binary(exe, b"linked\n", 11)

        # Determinism: identical inputs/options -> byte-identical output.
        exe2 = tmp / "linked2.bin"
        run_cmd([harness, "link-exe", exe2, "3", "0", "auto", "-",
                 main_o, helper_o])
        if exe2.read_bytes() != data:
            fail("linked executable is not deterministic")

        # Reverse input order: same section content order? Linker preserves
        # input order, so output may differ; behavior must still be correct.
        exe_rev = tmp / "linked_rev.bin"
        run_cmd([harness, "link-exe", exe_rev, "0", "0", "auto", "-",
                 helper_o, main_o])
        check_exec(exe_rev.read_bytes())
        run_binary(exe_rev, b"linked\n", 11)

        # Force PLT stubs: .text grows and program still runs.
        plt_exe = tmp / "linked_plt.bin"
        run_cmd([harness, "link-exe", plt_exe, "3", "1", "auto", "-",
                 main_o, helper_o])
        plt_data = plt_exe.read_bytes()
        plt_info = check_exec(plt_data)
        run_binary(plt_exe, b"linked\n", 11)
        if section_by_name(plt_info, ".text")["size"] <= \
                section_by_name(info, ".text")["size"]:
            fail("FORCE_PLT did not grow .text")
        plt_text = section_by_name(plt_info, ".text")
        stub = plt_data[plt_text["offset"] + plt_text["size"] - 16:
                        plt_text["offset"] + plt_text["size"]]
        if stub[:2] != b"\xff\x25" or stub[6:] != b"\x90" * 10:
            fail(f"PLT stub bytes wrong: {stub.hex()}")
        print("PASS: multi-object PLT32/PC32 link, determinism, forced PLT")

        # GOTPCREL / GOTPCRELX resolution and execution.
        for rtype, tag in ((R_X86_64_GOTPCREL, "got"),
                           (R_X86_64_GOTPCRELX, "gotx"),
                           (R_X86_64_REX_GOTPCRELX, "gotrex")):
            got_o = write_obj(tmp, f"{tag}.o",
                              build_got_object(rtype).build())
            got_exe = tmp / f"{tag}.bin"
            run_cmd([harness, "link-exe", got_exe, "3", "0", "auto", "-",
                     got_o])
            got_info = check_exec(got_exe.read_bytes(), writable=True)
            run_binary(got_exe, b"", 42)
            if "answer" not in got_info["syms"]:
                fail(f"{tag}: answer symbol missing")
            got_ro = section_by_name(got_info, ".rodata")
            if got_ro["size"] < 8:
                fail(f"{tag}: GOT slot missing from .rodata")
            got_bytes = got_exe.read_bytes()
            slot = struct.unpack_from("<Q", got_bytes,
                                      got_ro["offset"])[0]
            if slot != got_info["syms"]["answer"]["value"]:
                fail(f"{tag}: GOT slot does not contain answer address")
        print("PASS: GOTPCREL / GOTPCRELX / REX_GOTPCRELX resolution")

        # GNU as's implicit undefined `_GLOBAL_OFFSET_TABLE_` pseudo-symbol
        # must not be reported as an unresolved symbol alongside real ones.
        pseudo_undef = build_undef_object()
        pseudo_undef.sym("_GLOBAL_OFFSET_TABLE_", "undef", 0, 0, "global",
                         "notype")
        pseudo_o = write_obj(tmp, "pseudo_undef.o", pseudo_undef.build())
        res = run_cmd([harness, "link-exe", tmp / "pseudo_fail.bin", "3", "0",
                       "auto", "-", pseudo_o], expect=1)
        if "undefined symbol 'missing'" not in res.stderr:
            fail(f"missing real undefined diagnostic: {res.stderr}")
        if "_GLOBAL_OFFSET_TABLE_" in res.stderr:
            fail(f"pseudo GOT symbol leaked into diagnostics: {res.stderr}")
        print("PASS: linker ignores _GLOBAL_OFFSET_TABLE_ pseudo-symbol")

        # Merged relocatable output and round-trip.
        merged = tmp / "merged.o"
        run_cmd([harness, "link-rel", merged, main_o, helper_o])
        mdata = merged.read_bytes()
        minfo = parse_elf(mdata)
        if minfo["type"] != ET_REL or minfo["machine"] != EM_X86_64:
            fail("merged output is not ET_REL x86-64")
        mnames = [s["name"] for s in minfo["sections"]]
        for required in (".text", ".rodata", ".data", ".bss", ".symtab",
                         ".strtab", ".shstrtab", ".rela.text"):
            if required not in mnames:
                fail(f"merged object missing {required}: {mnames}")
        types = {r["type"] for r in minfo["relas"].get(".rela.text", [])}
        if R_X86_64_PLT32 not in types or R_X86_64_PC32 not in types:
            fail(f"merged relocations lost types: {types}")
        if (merged.stat().st_mode & 0o777) != 0o644:
            fail("relocatable output is not mode 0644")
        merged2 = tmp / "merged2.o"
        run_cmd([harness, "link-rel", merged2, main_o, helper_o])
        if merged2.read_bytes() != mdata:
            fail("merged relocatable output is not deterministic")
        round_exe = tmp / "roundtrip.bin"
        run_cmd([harness, "link-exe", round_exe, "3", "0", "auto", "-",
                 merged])
        check_exec(round_exe.read_bytes())
        run_binary(round_exe, b"linked\n", 11)

        # GOT relocations survive relocatable round-trip too.
        got_o = write_obj(tmp, "gotrt.o",
                          build_got_object(R_X86_64_GOTPCREL).build())
        got_merged = tmp / "got_merged.o"
        run_cmd([harness, "link-rel", got_merged, got_o])
        gmi = parse_elf(got_merged.read_bytes())
        if R_X86_64_GOTPCREL not in \
                {r["type"] for r in gmi["relas"].get(".rela.text", [])}:
            fail("merged object lost GOTPCREL relocation")
        got_round = tmp / "got_round.bin"
        run_cmd([harness, "link-exe", got_round, "0", "0", "auto", "-",
                 got_merged])
        check_exec(got_round.read_bytes(), writable=True)
        run_binary(got_round, b"", 42)
        print("PASS: relocatable merge, relocation preservation, round-trip")

        # File API: link-files-exe/rel read objects and write atomically.
        files_exe = tmp / "files_exe.bin"
        run_cmd([harness, "link-files-exe", files_exe, main_o, helper_o])
        run_binary(files_exe, b"linked\n", 11)
        files_rel = tmp / "files_rel.o"
        run_cmd([harness, "link-files-rel", files_rel, main_o, helper_o])
        if parse_elf(files_rel.read_bytes())["type"] != ET_REL:
            fail("link-files-rel did not write ET_REL")
        if (files_rel.stat().st_mode & 0o777) != 0o644:
            fail("link-files-rel mode is not 0644")
        if [p.name for p in tmp.iterdir()
                if p.name.startswith(".lang-link-")]:
            fail("successful file linking left temporary files")

        # Atomic replacement preserves existing target on link failure.
        sentinel = tmp / "atomic_target.bin"
        sentinel.write_bytes(b"SENTINEL")
        os.chmod(sentinel, 0o600)
        undef_o = write_obj(tmp, "undef_atomic.o",
                            build_undef_object().build())
        res = run_cmd([harness, "link-files-exe", sentinel, undef_o],
                      expect=1)
        if "undefined symbol 'missing'" not in res.stderr:
            fail(f"missing diagnostic on failed link-files: {res.stderr}")
        if sentinel.read_bytes() != b"SENTINEL":
            fail("failed link modified existing output file")
        if (sentinel.stat().st_mode & 0o777) != 0o600:
            fail("failed link modified existing output mode")
        if [p.name for p in tmp.iterdir()
                if p.name.startswith(".lang-link-")]:
            fail("failed linking left temporary files")
        # Missing input file leaves target untouched and reports IO.
        res = run_cmd([harness, "link-files-exe", sentinel,
                       tmp / "does_not_exist.o"], expect=1)
        if "cannot read input object" not in res.stderr:
            fail(f"missing read diagnostic: {res.stderr}")
        if sentinel.read_bytes() != b"SENTINEL":
            fail("missing-input link modified existing output file")
        print("PASS: file API, modes, atomic replacement/preservation")

        # ---------------- archive (.a) inputs -------------------------
        chain_main = Obj()
        chain_main.text = bytes([0x48, 0x83, 0xec, 0x08,
                                 0xe8, 0, 0, 0, 0,
                                 0x48, 0x83, 0xc4, 0x08,
                                 0xc3])
        chain_main.sym("main", "text", 0, len(chain_main.text), "global",
                       "func")
        chain_main.sym("helper", "undef", 0, 0, "global", "notype")
        chain_main.reloc("text", 5, "helper", R_X86_64_PLT32, -4)
        chain_main_o = write_obj(tmp, "chain_main.o", chain_main.build())
        chain_h1 = Obj()
        chain_h1.text = bytes([0xe8, 0, 0, 0, 0, 0xc3])
        chain_h1.sym("helper", "text", 0, len(chain_h1.text), "global",
                     "func")
        chain_h1.sym("helper2", "undef", 0, 0, "global", "notype")
        chain_h1.reloc("text", 1, "helper2", R_X86_64_PLT32, -4)
        chain_h2 = Obj()
        chain_h2.text = bytes([0xb8, 17, 0, 0, 0, 0xc3])
        chain_h2.sym("helper2", "text", 0, len(chain_h2.text), "global",
                     "func")
        dup_help = Obj()
        dup_help.text = bytes([0xb8, 99, 0, 0, 0, 0xc3])
        dup_help.sym("helper", "text", 0, len(dup_help.text), "global",
                     "func")
        unused_mem = build_undef_object()
        lib_chain = write_obj(
            tmp, "libchain.a",
            build_ar([("h1.o", chain_h1.build()),
                      ("helper2.o", chain_h2.build()),
                      ("dup.o", dup_help.build()),
                      ("unused.o", unused_mem.build())],
                     include_symtab=True))
        arch_exe = tmp / "archive.bin"
        run_cmd([harness, "link-exe", arch_exe, "0", "0", "auto", "-",
                 chain_main_o, lib_chain])
        check_exec(arch_exe.read_bytes())
        run_binary(arch_exe, b"", 17)
        arch_files = tmp / "archive_files.bin"
        run_cmd([harness, "link-files-exe", arch_files, chain_main_o,
                 lib_chain])
        if arch_files.read_bytes() != arch_exe.read_bytes():
            fail("archive file link differs from in-memory link")
        run_binary(arch_files, b"", 17)
        # Long names via // table and BSD #1/ extended names.
        helper_obj_bytes = build_main_helper()[1].build()
        long_a = write_obj(
            tmp, "long.a",
            build_ar([("very_long_helper_object_name.o",
                       helper_obj_bytes)], long_names=True))
        long_exe = tmp / "long.bin"
        run_cmd([harness, "link-exe", long_exe, "0", "0", "auto", "-",
                 main_o, long_a])
        run_binary(long_exe, b"linked\n", 11)
        bsd_a = write_obj(
            tmp, "bsd.a",
            build_ar([("helper.o", helper_obj_bytes)], bsd_names=True))
        bsd_exe = tmp / "bsd.bin"
        run_cmd([harness, "link-exe", bsd_exe, "0", "0", "auto", "-",
                 main_o, bsd_a])
        run_binary(bsd_exe, b"linked\n", 11)
        # Malformed and thin archives produce structured diagnostics.
        malformed_ar = write_obj(tmp, "malformed.a",
                                 b"!<arch>\nshort")
        rc, diags = run_diag(harness, ["exe", "0", "0", "auto", "-",
                                       malformed_ar])
        if rc != -4 or not any(
                d["code"] == -4 and
                "malformed ar archive" in d["message"] and
                d["object"] == str(malformed_ar) for d in diags):
            fail(f"malformed archive diagnostics wrong: {rc} {diags}")
        good_ar = build_ar([("helper.o", helper_obj_bytes)])
        bad_fmag = bytearray(good_ar)
        bad_fmag[8 + 58] = ord("X")
        bad_fmag_o = write_obj(tmp, "badfmag.a", bytes(bad_fmag))
        rc, diags = run_diag(harness, ["exe", "0", "0", "auto", "-",
                                       bad_fmag_o])
        if rc != -4 or not any("bad member terminator" in d["message"]
                               for d in diags):
            fail(f"bad ar terminator diagnostics wrong: {rc} {diags}")
        bad_size = bytearray(good_ar)
        bad_size[8 + 48:8 + 58] = b"999999999 "
        bad_size_o = write_obj(tmp, "badsize.a", bytes(bad_size))
        rc, diags = run_diag(harness, ["exe", "0", "0", "auto", "-",
                                       bad_size_o])
        if rc != -4 or not any("extends past end of file" in d["message"]
                               for d in diags):
            fail(f"bad ar size diagnostics wrong: {rc} {diags}")
        # Thin archives are supported (see test_linker_gaps.py); a truncated
        # thin header still yields a structured malformed-thin diagnostic.
        thin_ar = write_obj(tmp, "thin.a", b"!<thin>\n" + b"x" * 60)
        rc, diags = run_diag(harness, ["exe", "0", "0", "auto", "-",
                                       thin_ar])
        if rc != -4 or not any("malformed thin archive" in d["message"]
                               for d in diags):
            fail(f"thin archive diagnostics wrong: {rc} {diags}")
        empty_ar = write_obj(tmp, "empty.a", b"!<arch>\n")
        rc, diags = run_diag(harness, ["exe", "0", "0", "auto", "-",
                                       empty_ar])
        if rc != -1 or not any("no input objects" in d["message"]
                               for d in diags):
            fail(f"empty archive diagnostics wrong: {rc} {diags}")
        print("PASS: Unix archive inputs (on-demand, long/BSD names, "
              "malformed/thin diagnostics)")

        # ---------------- --gc-sections -------------------------------
        dead_obj = Obj()
        dead_obj.text = bytes([0xb8, 3, 0, 0, 0, 0xc3])
        dead_obj.rodata = b"DEADSTR"
        dead_obj.data = bytes([0xde, 0xad, 0xbe, 0xef])
        dead_obj.sym("dead", "text", 0, len(dead_obj.text), "global",
                     "func")
        dead_obj.sym("dead_msg", "rodata", 0, len(dead_obj.rodata),
                     "local", "object")
        dead_obj.sym("dead_data", "data", 0, len(dead_obj.data),
                     "local", "object")
        dead_o = write_obj(tmp, "dead.o", dead_obj.build())
        nogc_bin = tmp / "nogc.bin"
        run_cmd([harness, "link-exe", nogc_bin, "3", "0", "auto", "-",
                 main_o, helper_o, dead_o])
        gc_bin = tmp / "gc.bin"
        run_cmd([harness, "link-exe", gc_bin, "3", "2", "auto", "-",
                 main_o, helper_o, dead_o])
        ni = check_exec(nogc_bin.read_bytes())
        gi = check_exec(gc_bin.read_bytes())
        for sec in (".text", ".rodata", ".data"):
            gsz = section_by_name(gi, sec)["size"]
            nsz = section_by_name(ni, sec)["size"]
            if nsz > 0 and gsz >= nsz:
                fail(f"--gc-sections did not shrink {sec}: {gsz} >= {nsz}")
        if "dead" in gi["syms"] or "dead_msg" in gi["syms"]:
            fail("--gc-sections kept dead symbols in output symbol table")
        if "dead" not in ni["syms"]:
            fail("non-GC image lost dead symbol")
        run_binary(gc_bin, b"linked\n", 11)
        gc_bin2 = tmp / "gc2.bin"
        run_cmd([harness, "link-exe", gc_bin2, "3", "2", "auto", "-",
                 main_o, helper_o, dead_o])
        if gc_bin2.read_bytes() != gc_bin.read_bytes():
            fail("--gc-sections output is not deterministic")
        # Reachable GOT/data references survive GC and execute.
        got_gc = tmp / "got_gc.bin"
        run_cmd([harness, "link-exe", got_gc, "3", "2", "auto", "-",
                 write_obj(tmp, "gotgc.o",
                           build_got_object(R_X86_64_GOTPCREL).build())])
        check_exec(got_gc.read_bytes(), writable=True)
        run_binary(got_gc, b"", 42)
        print("PASS: --gc-sections section GC, symbol filtering, "
              "determinism, GOT/data retention")

        # ---------------- --icf / --min-size (size_pass-backed) -------
        icf_dup_a = Obj()
        icf_dup_a.text = bytes([0xb8, 7, 0, 0, 0, 0xc3])
        icf_dup_a.sym("dup_a", "text", 0, len(icf_dup_a.text), "global",
                      "func")
        icf_dup_a_o = write_obj(tmp, "icf_dup_a.o", icf_dup_a.build())
        icf_dup_b = Obj()
        icf_dup_b.text = icf_dup_a.text
        icf_dup_b.sym("dup_b", "text", 0, len(icf_dup_b.text), "global",
                      "func")
        icf_dup_b_o = write_obj(tmp, "icf_dup_b.o", icf_dup_b.build())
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
        icf_main_o = write_obj(tmp, "icf_main.o", icf_main.build())
        icf_dead = Obj()
        icf_dead.text = bytes([0xb8, 99, 0, 0, 0, 0xc3])
        icf_dead.rodata = b"DEADICF"
        icf_dead.sym("dead_icf", "text", 0, len(icf_dead.text), "global",
                     "func")
        icf_dead.sym("dead_icf_msg", "rodata", 0, 7, "local", "object")
        icf_dead_o = write_obj(tmp, "icf_dead.o", icf_dead.build())
        icf_objs = [icf_main_o, icf_dup_a_o, icf_dup_b_o, icf_dead_o]
        icf_plain = tmp / "icf_plain.bin"
        run_cmd([harness, "link-exe", icf_plain, "3", "0", "auto", "-",
                 *icf_objs])
        icf_only = tmp / "icf_only.bin"
        run_cmd([harness, "link-exe", icf_only, "3", "4", "auto", "-",
                 *icf_objs])
        icf_gc = tmp / "icf_gc.bin"
        run_cmd([harness, "link-exe", icf_gc, "3", "6", "auto", "-",
                 *icf_objs])
        pinfo = check_exec(icf_plain.read_bytes())
        iinfo = check_exec(icf_only.read_bytes())
        giinfo = check_exec(icf_gc.read_bytes())
        if pinfo["syms"]["dup_a"]["value"] == \
                pinfo["syms"]["dup_b"]["value"]:
            fail("plain link folded duplicate functions")
        if iinfo["syms"]["dup_a"]["value"] != \
                iinfo["syms"]["dup_b"]["value"]:
            fail("--icf did not fold identical function sections")
        if giinfo["syms"]["dup_a"]["value"] != \
                giinfo["syms"]["dup_b"]["value"]:
            fail("--gc-sections --icf did not fold identical functions")
        if "dead_icf" in giinfo["syms"]:
            fail("--gc-sections --icf kept dead symbol")
        if "dead_icf" not in iinfo["syms"]:
            fail("--icf without GC dropped a live symbol")
        if section_by_name(iinfo, ".text")["size"] >= \
                section_by_name(pinfo, ".text")["size"]:
            fail("--icf did not shrink .text")
        if section_by_name(giinfo, ".text")["size"] >= \
                section_by_name(iinfo, ".text")["size"]:
            fail("--gc-sections --icf did not shrink .text further")
        for path, rc in ((icf_plain, 14), (icf_only, 14), (icf_gc, 14)):
            os.chmod(path, 0o755)
            run_binary(path, b"", rc)
        icf_gc2 = tmp / "icf_gc2.bin"
        run_cmd([harness, "link-exe", icf_gc2, "3", "6", "auto", "-",
                 *icf_objs])
        if icf_gc2.read_bytes() != icf_gc.read_bytes():
            fail("--icf output is not deterministic")

        # Fixed-point folding: wrappers fold only when their callee targets
        # are equivalent.  Different targets must stay separate.
        wrapper_body = bytes([0x48, 0x83, 0xec, 0x08,
                              0xe8, 0, 0, 0, 0,
                              0x48, 0x83, 0xc4, 0x08, 0xc3])

        def build_fp_objects(tag, val_a, val_b):
            m = Obj()
            m.text = icf_main.text
            m.sym("main", "text", 0, len(m.text), "global", "func")
            m.sym("wrap_a", "undef", 0, 0, "global", "notype")
            m.sym("wrap_b", "undef", 0, 0, "global", "notype")
            m.reloc("text", 5, "wrap_a", R_X86_64_PLT32, -4)
            m.reloc("text", 12, "wrap_b", R_X86_64_PLT32, -4)
            paths = [write_obj(tmp, f"{tag}_main.o", m.build())]
            for suf, val in (("a", val_a), ("b", val_b)):
                w = Obj()
                w.text = wrapper_body
                w.sym(f"wrap_{suf}", "text", 0, len(w.text), "global",
                      "func")
                w.sym(f"help_{suf}", "undef", 0, 0, "global", "notype")
                w.reloc("text", 5, f"help_{suf}", R_X86_64_PLT32, -4)
                paths.append(
                    write_obj(tmp, f"{tag}_wrap_{suf}.o", w.build()))
                h = Obj()
                h.text = bytes([0xb8, val, 0, 0, 0, 0xc3])
                h.sym(f"help_{suf}", "text", 0, len(h.text), "global",
                      "func")
                paths.append(
                    write_obj(tmp, f"{tag}_help_{suf}.o", h.build()))
            return paths

        fp_same = build_fp_objects("fpsame", 9, 9)
        fp_icf = tmp / "fp_icf.bin"
        run_cmd([harness, "link-exe", fp_icf, "3", "4", "auto", "-",
                 *fp_same])
        fp_plain = tmp / "fp_plain.bin"
        run_cmd([harness, "link-exe", fp_plain, "3", "0", "auto", "-",
                 *fp_same])
        fp_info = check_exec(fp_icf.read_bytes())
        fpn_info = check_exec(fp_plain.read_bytes())
        if fp_info["syms"]["help_a"]["value"] != \
                fp_info["syms"]["help_b"]["value"]:
            fail("fixed-point ICF did not fold helpers")
        if fp_info["syms"]["wrap_a"]["value"] != \
                fp_info["syms"]["wrap_b"]["value"]:
            fail("fixed-point ICF did not fold equivalent wrappers")
        if section_by_name(fp_info, ".text")["size"] >= \
                section_by_name(fpn_info, ".text")["size"]:
            fail("fixed-point ICF did not shrink .text")
        os.chmod(fp_icf, 0o755)
        run_binary(fp_icf, b"", 18)
        fp_diff = build_fp_objects("fpdiff", 1, 2)
        fp_neg = tmp / "fp_neg.bin"
        run_cmd([harness, "link-exe", fp_neg, "3", "4", "auto", "-",
                 *fp_diff])
        fpn = check_exec(fp_neg.read_bytes())
        if fpn["syms"]["help_a"]["value"] == \
                fpn["syms"]["help_b"]["value"]:
            fail("fixed-point ICF folded distinct helper sections")
        if fpn["syms"]["wrap_a"]["value"] == \
                fpn["syms"]["wrap_b"]["value"]:
            fail("fixed-point ICF folded wrappers with distinct targets")
        os.chmod(fp_neg, 0o755)
        run_binary(fp_neg, b"", 3)

        # Read-only data merges; writable data never folds.
        ro_a = Obj()
        ro_a.rodata = b"DUPRO!"
        ro_a.sym("ro_a", "rodata", 0, 7, "global", "object")
        ro_a_o = write_obj(tmp, "ro_a.o", ro_a.build())
        ro_b = Obj()
        ro_b.rodata = b"DUPRO!"
        ro_b.sym("ro_b", "rodata", 0, 7, "global", "object")
        ro_b_o = write_obj(tmp, "ro_b.o", ro_b.build())
        ro_main = build_main_ret_object(5)
        ro_main_o = write_obj(tmp, "ro_main.o", ro_main.build())
        ro_plain = tmp / "ro_plain.bin"
        run_cmd([harness, "link-exe", ro_plain, "3", "0", "auto", "-",
                 ro_main_o, ro_a_o, ro_b_o])
        ro_icf = tmp / "ro_icf.bin"
        run_cmd([harness, "link-exe", ro_icf, "3", "4", "auto", "-",
                 ro_main_o, ro_a_o, ro_b_o])
        rop = check_exec(ro_plain.read_bytes())
        roi = check_exec(ro_icf.read_bytes())
        if roi["syms"]["ro_a"]["value"] != roi["syms"]["ro_b"]["value"]:
            fail("--icf did not merge identical rodata sections")
        if section_by_name(roi, ".rodata")["size"] >= \
                section_by_name(rop, ".rodata")["size"]:
            fail("--icf did not shrink .rodata")
        da = Obj()
        da.data = struct.pack("<I", 0)
        da.sym("da", "data", 0, 4, "global", "object")
        da_o = write_obj(tmp, "da.o", da.build())
        db = Obj()
        db.data = struct.pack("<I", 0)
        db.sym("db", "data", 0, 4, "global", "object")
        db_o = write_obj(tmp, "db.o", db.build())
        da_plain = tmp / "data_plain.bin"
        run_cmd([harness, "link-exe", da_plain, "3", "0", "auto", "-",
                 ro_main_o, da_o, db_o])
        da_icf = tmp / "data_icf.bin"
        run_cmd([harness, "link-exe", da_icf, "3", "4", "auto", "-",
                 ro_main_o, da_o, db_o])
        dpi = check_exec(da_plain.read_bytes())
        dii = check_exec(da_icf.read_bytes())
        if dii["syms"]["da"]["value"] == dii["syms"]["db"]["value"]:
            fail("--icf folded writable data sections")
        if section_by_name(dii, ".data")["size"] < 8:
            fail("--icf shrank writable data sections")
        if section_by_name(dii, ".data")["size"] != \
                section_by_name(dpi, ".data")["size"]:
            fail("--icf changed writable data layout")
        print("PASS: --icf / --min-size folding, fixed point, rodata/data")

        # CLI flags: --icf and --min-size through `lang link` and help.
        lang_bin = ROOT / "build" / "lang"
        if lang_bin.exists():
            cli_plain = tmp / "cli_plain.bin"
            run_cmd([lang_bin, "link", "-o", cli_plain, *icf_objs])
            cli_icf = tmp / "cli_icf.bin"
            run_cmd([lang_bin, "link", "--icf", "-o", cli_icf,
                     *icf_objs])
            cli_min = tmp / "cli_min.bin"
            run_cmd([lang_bin, "link", "--min-size", "-o", cli_min,
                     *icf_objs])
            check_exec(cli_plain.read_bytes())
            check_exec(cli_icf.read_bytes())
            check_exec(cli_min.read_bytes())
            # `lang link` emits no section/symbol tables by default, so the
            # file size and execution parity demonstrate the shrinking layout:
            # --icf folds the duplicate function, --min-size additionally
            # garbage-collects the dead function and its .rodata string.
            if not (cli_plain.stat().st_size > cli_icf.stat().st_size >
                    cli_min.stat().st_size):
                fail("CLI --icf/--min-size did not shrink the executable")
            run_binary(cli_plain, b"", 14)
            run_binary(cli_icf, b"", 14)
            run_binary(cli_min, b"", 14)
            cli_help = run_cmd([lang_bin, "help"])
            if "--icf" not in cli_help.stdout or \
                    "--min-size" not in cli_help.stdout:
                fail("lang help does not document --icf/--min-size")
            # Relocatable output supports ICF and GC: globals are GC roots,
            # duplicate live sections fold onto one representative, and
            # unreferenced local sections are collected.
            cli_rel = tmp / "cli_icf_rel.o"
            run_cmd([lang_bin, "link", "--relocatable", "--icf", "-o",
                     cli_rel, icf_dup_a_o, icf_dup_b_o])
            if parse_elf(cli_rel.read_bytes())["type"] != ET_REL:
                fail("lang link --relocatable --icf is not ET_REL")
            rel_plain = tmp / "rel_plain.o"
            rel_icf = tmp / "rel_icf.o"
            rel_gc = tmp / "rel_gc.o"
            rel_gc_icf = tmp / "rel_gc_icf.o"
            run_cmd([lang_bin, "link", "--relocatable", "-o", rel_plain,
                     *icf_objs])
            run_cmd([lang_bin, "link", "--relocatable", "--icf", "-o",
                     rel_icf, *icf_objs])
            run_cmd([lang_bin, "link", "--relocatable", "--gc-sections",
                     "-o", rel_gc, *icf_objs])
            run_cmd([lang_bin, "link", "--relocatable", "--gc-sections",
                     "--icf", "-o", rel_gc_icf, *icf_objs])
            rp = parse_elf(rel_plain.read_bytes())
            ri = parse_elf(rel_icf.read_bytes())
            rg = parse_elf(rel_gc.read_bytes())
            rgi = parse_elf(rel_gc_icf.read_bytes())
            for info in (rp, ri, rg, rgi):
                if info["type"] != ET_REL:
                    fail("relocatable GC/ICF output is not ET_REL")
            plain_sz = section_by_name(rp, ".text")["size"]
            icf_sz = section_by_name(ri, ".text")["size"]
            gc_icf_sz = section_by_name(rgi, ".text")["size"]
            if not icf_sz < plain_sz:
                fail(f"relocatable --icf did not fold text: {icf_sz} >= "
                     f"{plain_sz}")
            if gc_icf_sz != icf_sz:
                fail(f"relocatable --gc-sections --icf changed live text: "
                     f"{gc_icf_sz} != {icf_sz}")
            # GC roots every defined global symbol in relocatable output, but
            # still collects unreferenced local-only sections.
            dead_local = Obj()
            dead_local.text = bytes([0xb8, 99, 0, 0, 0, 0xc3])
            dead_local.sym("dead_local", "text", 0, 6, "local", "func")
            dead_local_o = write_obj(tmp, "rel_dead_local.o",
                                     dead_local.build())
            rel_local_plain = tmp / "rel_local_plain.o"
            rel_local_gc = tmp / "rel_local_gc.o"
            run_cmd([lang_bin, "link", "--relocatable", "-o",
                     rel_local_plain, dead_local_o])
            run_cmd([lang_bin, "link", "--relocatable", "--gc-sections",
                     "-o", rel_local_gc, dead_local_o])
            lp = parse_elf(rel_local_plain.read_bytes())
            lg = parse_elf(rel_local_gc.read_bytes())
            if section_by_name(lg, ".text")["size"] >= \
                    section_by_name(lp, ".text")["size"]:
                fail("relocatable --gc-sections kept unreferenced local "
                     "section")
            if "dead_local" in lg["syms"]:
                fail("relocatable --gc-sections kept dead local symbol")
            if "dup_b" not in ri["syms"] or \
                    ri["syms"]["dup_b"]["value"] != \
                    ri["syms"]["dup_a"]["value"]:
                fail("relocatable --icf did not fold duplicate symbol")
            rel_rt = tmp / "rel_gc_icf_rt.bin"
            run_cmd([harness, "link-exe", rel_rt, "3", "0", "auto", "-",
                     rel_gc_icf])
            check_exec(rel_rt.read_bytes())
            run_binary(rel_rt, b"", 14)
            rel_rt2 = tmp / "rel_gc_icf_rt2.o"
            run_cmd([lang_bin, "link", "--relocatable", "--gc-sections",
                     "--icf", "-o", rel_rt2, *icf_objs])
            if rel_rt2.read_bytes() != rel_gc_icf.read_bytes():
                fail("relocatable GC/ICF output is not deterministic")
            print("PASS: lang link --icf / --min-size CLI flags and help")

            # Static PIE via lang build --emit=pie and lang link --pie.
            pie_src = tmp / "pie_src.lore"
            pie_src.write_text("fn main() -> i32 { return 9; }\n")
            pie_obj = tmp / "pie_src.o"
            run_cmd([lang_bin, "build", "--emit=obj", "-o", pie_obj, pie_src])
            pie_link = tmp / "pie_link.bin"
            run_cmd([lang_bin, "link", "--pie", "-o", pie_link, pie_obj])
            pli = parse_elf(pie_link.read_bytes())
            if pli["type"] != ET_DYN:
                fail("lang link --pie did not emit ET_DYN")
            if not any(p["type"] == 2 for p in pli["phdrs"]):
                fail("PIE output missing PT_DYNAMIC")
            run_binary(pie_link, b"", 9)
            pie_emit = tmp / "pie_emit.bin"
            run_cmd([lang_bin, "build", "--emit=pie", "-o", pie_emit,
                     pie_src])
            pei = parse_elf(pie_emit.read_bytes())
            if pei["type"] != ET_DYN:
                fail("lang build --emit=pie did not emit ET_DYN")
            run_binary(pie_emit, b"", 9)
            if "--pie" not in cli_help.stdout:
                fail("lang help does not document --pie")
            print("PASS: static PIE (--emit=pie / lang link --pie)")

            # Shared-object output via lang link --shared.
            sh_obj = Obj()
            sh_obj.text = b"\xb8\x2a\x00\x00\x00\xc3"
            sh_obj.sym("shared_fn", "text", 0, 6, "global", "func")
            sh_obj_o = write_obj(tmp, "shared_fn.o", sh_obj.build())
            sh_so = tmp / "libshared_cli.so"
            run_cmd([lang_bin, "link", "--shared", "-o", sh_so, sh_obj_o])
            sh_info = parse_elf(sh_so.read_bytes())
            if sh_info["type"] != ET_DYN:
                fail("lang link --shared did not emit ET_DYN")
            if not any(p["type"] == 2 for p in sh_info["phdrs"]):
                fail("shared output missing PT_DYNAMIC")
            if any(p["type"] == 3 for p in sh_info["phdrs"]):
                fail("shared output must not contain PT_INTERP")
            sh_names = {s["name"] for s in sh_info["sections"]}
            for need in (".dynsym", ".dynstr", ".hash", ".rela.dyn",
                         ".rela.plt", ".dynamic", ".plt", ".got"):
                if need not in sh_names:
                    fail(f"shared output missing {need}")
            sh_so2 = tmp / "libshared_cli2.so"
            run_cmd([lang_bin, "link", "--shared", "-o", sh_so2, sh_obj_o])
            if sh_so.read_bytes() != sh_so2.read_bytes():
                fail("lang link --shared output is not deterministic")
            if "--shared" not in cli_help.stdout:
                fail("lang help does not document --shared")
            bad = run_cmd([lang_bin, "link", "--shared", "--pie", "-o",
                           tmp / "shared_conflict.so", sh_obj_o], expect=2)
            if "cannot be combined" not in bad.stderr:
                fail("--shared/--pie conflict diagnostic missing")
            print("PASS: shared object output (--shared, determinism, help)")
        else:
            print("SKIP: build/lang not built; CLI --icf flag tests skipped")

        # Diagnostics + exit codes.
        rc, diags = run_diag(harness, ["exe", "0", "0", "auto", "-",
                                       undef_o])
        if rc != -6:
            fail(f"undefined link returned {rc}, expected -6")
        if not any(d["code"] == -6 and d["code_name"] == "undefined" and
                   d["severity"] == "error" and
                   "undefined symbol 'missing'" in d["message"] and
                   d["object"] == str(undef_o) for d in diags):
            fail(f"undefined diagnostics wrong: {diags}")

        dup_a = write_obj(tmp, "dup_a.o", build_main_ret_object().build())
        dup_b = write_obj(tmp, "dup_b.o", build_main_ret_object().build())
        rc, diags = run_diag(harness, ["exe", "0", "0", "auto", "-",
                                       dup_a, dup_b])
        if rc != -7:
            fail(f"duplicate link returned {rc}, expected -7")
        if not any(d["code"] == -7 and d["code_name"] == "duplicate" and
                   "duplicate strong definition of 'main'" in d["message"]
                   for d in diags):
            fail(f"duplicate diagnostics wrong: {diags}")

        noentry_o = write_obj(tmp, "noentry.o",
                              build_helper_only_object().build())
        rc, diags = run_diag(harness, ["exe", "0", "0", "auto", "-",
                                       noentry_o])
        if rc != -6:
            fail(f"missing entry returned {rc}, expected -6")
        if not any("no entry point" in d["message"] for d in diags):
            fail(f"missing-entry diagnostics wrong: {diags}")
        rc, diags = run_diag(harness, ["exe", "0", "0", "symbol", "nope",
                                       noentry_o])
        if rc != -6 or not any("entry symbol 'nope' is not defined"
                               in d["message"] for d in diags):
            fail(f"explicit-entry diagnostics wrong: {rc} {diags}")
        # Explicit startup mode with a default entry uses "main".
        rc, diags = run_diag(harness, ["exe", "0", "0", "startup", "-",
                                       noentry_o])
        if rc != -6:
            fail(f"startup missing main returned {rc}, expected -6")
        if not any("entry symbol 'main' is not defined" in d["message"]
                   for d in diags):
            fail(f"startup diagnostic wrong: {diags}")

        # Malformed inputs: truncation, bad magic, wrong type/machine.
        trunc = write_obj(tmp, "trunc.o", b"not elf")
        rc, diags = run_diag(harness, ["exe", "0", "0", "auto", "-", trunc])
        if rc != -4 or not any("truncated ELF header" in d["message"] and
                               d["object"] == str(trunc) for d in diags):
            fail(f"truncated diagnostics wrong: {rc} {diags}")
        badmagic = write_obj(tmp, "badmagic.o", b"XXXX" + b"\0" * 60)
        rc, diags = run_diag(harness, ["exe", "0", "0", "auto", "-",
                                       badmagic])
        if rc != -4 or not any("not an ELF file" in d["message"]
                               for d in diags):
            fail(f"bad-magic diagnostics wrong: {rc} {diags}")
        wrongtype_data = bytearray(build_main_ret_object().build())
        wrongtype_data[16:18] = struct.pack("<H", ET_EXEC)
        wrongtype = write_obj(tmp, "wrongtype.o", bytes(wrongtype_data))
        rc, diags = run_diag(harness, ["exe", "0", "0", "auto", "-",
                                       wrongtype])
        if rc != -5 or not any("expected an ET_REL relocatable object"
                               in d["message"] for d in diags):
            fail(f"wrong-type diagnostics wrong: {rc} {diags}")
        wrongmach_data = bytearray(build_main_ret_object().build())
        wrongmach_data[18:20] = struct.pack("<H", 40)  # EM_ARM (unsupported)
        wrongmach = write_obj(tmp, "wrongmach.o", bytes(wrongmach_data))
        rc, diags = run_diag(harness, ["exe", "0", "0", "auto", "-",
                                       wrongmach])
        if rc != -5 or not any("expected an x86-64 object" in d["message"]
                               for d in diags):
            fail(f"wrong-machine diagnostics wrong: {rc} {diags}")

        # Relocation targeting .bss is rejected with a precise diagnostic.
        bss_rel = Obj()
        bss_rel.text = bytes([0x31, 0xc0, 0xc3])  # xor eax,eax; ret
        bss_rel.bss_size = 8
        bss_rel.sym("main", "text", 0, len(bss_rel.text), "global", "func")
        bss_rel.sym("bss_obj", "bss", 0, 8, "global", "object")
        bss_rel.reloc("bss", 0, "main", R_X86_64_64, 0)
        bss_rel_o = write_obj(tmp, "bss_rel.o", bss_rel.build())
        rc, diags = run_diag(harness, ["exe", "0", "0", "auto", "-",
                                       bss_rel_o])
        if rc != -8 or not any("targets .bss" in d["message"]
                               for d in diags):
            fail(f".bss relocation diagnostics wrong: {rc} {diags}")

        # Relocation overflow diagnostics include symbol/section/offset/type.
        ov = Obj()
        ov.text = bytes([0xb8, 0, 0, 0, 0, 0xc3])
        ov.sym("main", "text", 0, len(ov.text), "global", "func")
        ov.sym("far", "abs", 0x100000000, 0, "global", "object")
        ov.reloc("text", 1, "far", R_X86_64_32, 0)
        ov_o = write_obj(tmp, "overflow32.o", ov.build())
        rc, diags = run_diag(harness, ["exe", "0", "0", "auto", "-",
                                       ov_o])
        if rc != -8:
            fail(f"overflow link returned {rc}, expected -8")
        if not any(d["code"] == -8 and d["code_name"] == "reloc" and
                   d["object"] == str(ov_o) and
                   "R_X86_64_32" in d["message"] and
                   "type 10" in d["message"] and
                   "section '.text'" in d["message"] and
                   "offset 0x1" in d["message"] and
                   "symbol 'far'" in d["message"] and
                   "overflow" in d["message"] for d in diags):
            fail(f"overflow diagnostics wrong: {diags}")
        ovpc = Obj()
        ovpc.text = bytes([0xe8, 0, 0, 0, 0, 0xc3])
        ovpc.sym("main", "text", 0, len(ovpc.text), "global", "func")
        ovpc.sym("far", "abs", 0x100000000, 0, "global", "object")
        ovpc.reloc("text", 1, "far", R_X86_64_PC32, -4)
        ovpc_o = write_obj(tmp, "overflowpc.o", ovpc.build())
        rc, diags = run_diag(harness, ["exe", "0", "0", "auto", "-",
                                       ovpc_o])
        if rc != -8 or not any("R_X86_64_PC32" in d["message"] and
                               "symbol 'far'" in d["message"] and
                               "section '.text'" in d["message"] and
                               "offset 0x1" in d["message"] for d in diags):
            fail(f"PC32 overflow diagnostics wrong: {rc} {diags}")

        # Unsupported relocation type: executable rejects; relocatable keeps.
        badrel = Obj()
        badrel.text = bytes([0xb8, 0x07, 0x00, 0x00, 0x00, 0xc3])
        badrel.sym("main", "text", 0, len(badrel.text), "global", "func")
        badrel.reloc("text", 0, "main", 99, 0)
        badrel_o = write_obj(tmp, "badrel.o", badrel.build())
        rc, diags = run_diag(harness, ["exe", "0", "0", "auto", "-",
                                       badrel_o])
        if rc != -5 or not any("type 99" in d["message"] and
                               "unsupported relocation" in d["message"]
                               for d in diags):
            fail(f"unsupported reloc diagnostics wrong: {rc} {diags}")
        rel_bad = tmp / "badrel_merged.o"
        run_cmd([harness, "link-rel", rel_bad, badrel_o])
        rbi = parse_elf(rel_bad.read_bytes())
        if 99 not in {r["type"] for r in rbi["relas"].get(".rela.text", [])}:
            fail("relocatable output did not preserve unknown relocation type")

        # STT_GNU_IFUNC symbols fail loudly instead of being mis-applied as
        # ordinary functions (no resolver call is synthesized).
        ifunc = Obj()
        ifunc.text = b"\xc3"
        ifunc.sym("main", "text", 0, 1, "global", "func")
        ifunc.sym("resolver", "text", 0, 1, "global", "ifunc")
        ifunc_o = write_obj(tmp, "ifunc.o", ifunc.build())
        for mode in ("exe", "rel"):
            rc, diags = run_diag(harness, [mode, "0", "0", "auto", "-",
                                           ifunc_o])
            if rc != -5 or not any(d["code"] == -5 and
                                   "STT_GNU_IFUNC" in d["message"]
                                   for d in diags):
                fail(f"IFUNC rejection ({mode}) wrong: rc={rc} diags={diags}")
        print("PASS: structured diagnostics for errors and edge cases")

        # Default human-readable diagnostics on stderr for object failures.
        res = run_cmd([harness, "link-exe", tmp / "fail.bin", "0", "0",
                       "auto", "-", undef_o], expect=1)
        if "lang: link:" not in res.stderr or "undefined symbol" not in \
                res.stderr:
            fail(f"human diagnostics missing: {res.stderr}")
        if (tmp / "fail.bin").exists():
            fail("failed link created output file")

        # direct_x64-produced object: emit via the existing direct harness,
        # link through the pipeline, and execute.
        src_file = tmp / "direct_link.lore"
        src_file.write_text(
            'fn main() -> i32 {\n'
            '    print_str("direct-link");\n'
            '    print_nl();\n'
            '    return 13;\n'
            '}\n')
        direct_obj = tmp / "direct_link.o"
        run_cmd([direct, "emit-obj", src_file, direct_obj, "0"])
        direct_exe = tmp / "direct_link.bin"
        run_cmd([harness, "link-exe", direct_exe, "0", "0", "auto", "-",
                 direct_obj])
        check_exec(direct_exe.read_bytes())
        run_binary(direct_exe, b"direct-link\n", 13)
        direct_exe2 = tmp / "direct_link2.bin"
        run_cmd([harness, "link-exe", direct_exe2, "0", "0", "auto", "-",
                 direct_obj])
        if direct_exe2.read_bytes() != direct_exe.read_bytes():
            fail("direct_x64 object link is not deterministic")
        direct_syms = tmp / "direct_syms.bin"
        run_cmd([harness, "link-exe", direct_syms, "3", "0", "auto", "-",
                 direct_obj])
        sym_info = check_exec(direct_syms.read_bytes())
        if "_start" not in sym_info["syms"] or "main" not in sym_info["syms"]:
            fail("direct_x64 object entry/main symbols missing from output")
        run_binary(direct_syms, b"direct-link\n", 13)
        direct_files = tmp / "direct_files.bin"
        run_cmd([harness, "link-files-exe", direct_files, direct_obj])
        if direct_files.read_bytes() != direct_exe.read_bytes():
            fail("link-files output differs from in-memory link output")
        run_binary(direct_files, b"direct-link\n", 13)
        direct_merged = tmp / "direct_merged.o"
        run_cmd([harness, "link-rel", direct_merged, direct_obj])
        if parse_elf(direct_merged.read_bytes())["type"] != ET_REL:
            fail("direct object relocatable merge is not ET_REL")
        direct_round = tmp / "direct_round.bin"
        run_cmd([harness, "link-exe", direct_round, "0", "0", "auto", "-",
                 direct_merged])
        run_binary(direct_round, b"direct-link\n", 13)
        print("PASS: direct_x64-produced object link and execution")

        # Per-function direct object sections: dead direct function GC,
        # duplicate direct function ICF, symbol/relocation correctness,
        # determinism and runtime parity.
        synth_obj = tmp / "direct_sections.o"
        run_cmd([direct, "emit-sections-obj", synth_obj])
        si = parse_elf(synth_obj.read_bytes())
        if si["type"] != ET_REL:
            fail("per-function direct object is not ET_REL")
        secnames = {s["name"] for s in si["sections"]}
        for required in (".text.lang_fn_0_dead_fn",
                         ".text.lang_fn_1_dup_a",
                         ".text.lang_fn_2_dup_b", ".text.main",
                         ".rela.text.main", ".symtab"):
            if required not in secnames:
                fail(f"per-function direct object missing {required}")
        if any(n == ".text" for n in secnames):
            fail("per-function direct object still has a single .text section")
        for name in ("lang_fn_0_dead_fn", "lang_fn_1_dup_a",
                     "lang_fn_2_dup_b", "main"):
            if name not in si["syms"]:
                fail(f"per-function direct object missing symbol {name}")
        if not any(n.startswith(".rela.text.lang_fn_1_dup_a")
                   for n in secnames):
            fail("per-function direct object missing function relocation")
        # Each function symbol must be defined in its own section.
        seen_shndx = {}
        for name in ("lang_fn_0_dead_fn", "lang_fn_1_dup_a",
                     "lang_fn_2_dup_b", "main"):
            shndx = si["syms"][name]["shndx"]
            if shndx == 0 or shndx in seen_shndx:
                fail(f"direct function symbols share/undef section: "
                     f"{name} -> {shndx}")
            seen_shndx[shndx] = name

        direct_plain = tmp / "direct_sections_plain.bin"
        direct_icf = tmp / "direct_sections_icf.bin"
        direct_gc = tmp / "direct_sections_gc.bin"
        direct_gcicf = tmp / "direct_sections_gcicf.bin"
        direct_gcicf2 = tmp / "direct_sections_gcicf2.bin"
        for out, flags in ((direct_plain, "0"), (direct_icf, "4"),
                           (direct_gc, "2"), (direct_gcicf, "6"),
                           (direct_gcicf2, "6")):
            run_cmd([harness, "link-exe", out, "3", flags, "auto", "-",
                     synth_obj])
        if direct_gcicf.read_bytes() != direct_gcicf2.read_bytes():
            fail("direct object --gc-sections --icf output not deterministic")
        for out in (direct_plain, direct_icf, direct_gc, direct_gcicf):
            run_binary(out, b"", 14)

        pi = parse_elf(direct_plain.read_bytes())
        ii = parse_elf(direct_icf.read_bytes())
        gi = parse_elf(direct_gc.read_bytes())
        gii = parse_elf(direct_gcicf.read_bytes())
        if "lang_fn_0_dead_fn" not in pi["syms"]:
            fail("plain link dropped direct dead function before GC")
        if "lang_fn_0_dead_fn" in gi["syms"] or \
                "lang_fn_0_dead_fn" in gii["syms"]:
            fail("--gc-sections left dead direct function symbol")
        if pi["syms"]["lang_fn_1_dup_a"]["value"] == \
                pi["syms"]["lang_fn_2_dup_b"]["value"]:
            fail("plain link already folded duplicate direct functions")
        if ii["syms"]["lang_fn_1_dup_a"]["value"] != \
                ii["syms"]["lang_fn_2_dup_b"]["value"]:
            fail("--icf did not fold identical direct functions")
        if gii["syms"]["lang_fn_1_dup_a"]["value"] != \
                gii["syms"]["lang_fn_2_dup_b"]["value"]:
            fail("--gc-sections --icf did not fold identical direct functions")
        if section_by_name(ii, ".text")["size"] >= \
                section_by_name(pi, ".text")["size"]:
            fail("--icf did not shrink direct .text")
        if section_by_name(gi, ".text")["size"] >= \
                section_by_name(pi, ".text")["size"]:
            fail("--gc-sections did not shrink direct .text")
        if section_by_name(gii, ".text")["size"] >= \
                section_by_name(ii, ".text")["size"]:
            fail("direct GC+ICF .text not smaller than ICF only")
        print("PASS: direct per-function section GC/ICF, symbols and parity")

        print("ALL LINK PIPELINE TESTS PASSED")
        return 0
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    try:
        sys.exit(main())
    except AssertionError as exc:
        print(f"FAIL: {exc}", file=sys.stderr)
        sys.exit(1)
