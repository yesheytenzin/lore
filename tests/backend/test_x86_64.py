#!/usr/bin/env python3
"""Tests for the deterministic x86-64 encoder, GAS emitter and ELF64
relocatable object writer (src/backend/x86_64.{h,c}).

The C harness is built with the project's strict warnings-as-errors flags.
It performs in-process known-byte/error tests, emits a canonical straight
line stream, emits a full runtime object with .rodata/.data/.bss, symbols,
.rela.text and .rela.data, emits a width-4 .rela.data probe, and runs a
W^X JIT test (mmap RW -> mprotect RX -> call).  This script validates the
outputs with an independent ELF parser, objdump/readelf when available,
GNU as (via cc), and by linking with cc against a C caller and executing.
"""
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
BACKEND = SRC / "backend" / "x86_64.c"
HARNESS = ROOT / "tests" / "backend" / "x86_64_harness.c"
RUNTIME = ROOT / "tests" / "backend" / "x86_64_runtime.c"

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

SHT_PROGBITS = 1
SHT_SYMTAB = 2
SHT_STRTAB = 3
SHT_RELA = 4
SHT_NOBITS = 8
SHF_WRITE = 1
SHF_ALLOC = 2
SHF_EXECINSTR = 4
STB_LOCAL = 0
STB_GLOBAL = 1
STB_WEAK = 2
STT_FUNC = 2
STT_OBJECT = 1
R_X86_64_64 = 1
R_X86_64_PC32 = 2
R_X86_64_PLT32 = 4
R_X86_64_32 = 10


class Fail(AssertionError):
    pass


def fail(msg):
    raise Fail(msg)


def run(cmd, check=True, cwd=None):
    res = subprocess.run([str(c) for c in cmd], capture_output=True,
                         text=True, cwd=cwd)
    if check and res.returncode != 0:
        print("command:", " ".join(str(c) for c in cmd))
        if res.stdout:
            print(res.stdout)
        if res.stderr:
            print(res.stderr)
        fail(f"command failed with rc {res.returncode}")
    return res


def compile_harness(tmp: Path) -> Path:
    cc = os.environ.get("CC", "cc")
    out = tmp / "x86_64_harness"
    cmd = [cc, *CFLAGS, str(BACKEND), str(HARNESS), "-o", str(out)]
    print("compile harness:", " ".join(cmd))
    res = run(cmd, check=False)
    if res.returncode != 0:
        print(res.stdout)
        print(res.stderr)
        fail("harness compilation failed (warnings are errors)")
    if res.stderr.strip():
        fail(f"compiler emitted warnings:\n{res.stderr}")
    return out


def parse_elf64_object(data: bytes):
    if len(data) < 64:
        fail("object shorter than ELF64 header")
    if data[:4] != b"\x7fELF":
        fail("bad ELF magic")
    if data[4] != 2 or data[5] != 1 or data[6] != 1:
        fail(f"expected ELF64 LE v1, got class={data[4]} data={data[5]} ver={data[6]}")
    (e_type, e_machine, e_version, e_entry, e_phoff, e_shoff, e_flags,
     e_ehsize, e_phentsize, e_phnum, e_shentsize, e_shnum,
     e_shstrndx) = struct.unpack_from("<HHIQQQIHHHHHH", data, 16)
    if e_type != 1:
        fail(f"e_type={e_type}, expected ET_REL (1)")
    if e_machine != 62:
        fail(f"e_machine={e_machine}, expected EM_X86_64 (62)")
    if e_version != 1 or e_ehsize != 64:
        fail("bad ELF version/header size")
    if e_phoff != 0 or e_phnum != 0 or e_phentsize != 0:
        fail("ET_REL object must not have program headers")
    if e_shentsize != 64:
        fail(f"e_shentsize={e_shentsize}, expected 64")
    if e_shnum == 0 or e_shoff == 0:
        fail("missing section header table")
    if e_shstrndx >= e_shnum:
        fail("bad e_shstrndx")

    raw_shdrs = []
    for i in range(e_shnum):
        off = e_shoff + i * e_shentsize
        if off + 64 > len(data):
            fail("section header out of range")
        (sh_name, sh_type, sh_flags, sh_addr, sh_offset, sh_size,
         sh_link, sh_info, sh_addralign, sh_entsize) = struct.unpack_from(
             "<IIQQQQIIQQ", data, off)
        raw_shdrs.append({
            "index": i, "name_off": sh_name, "type": sh_type,
            "flags": sh_flags, "addr": sh_addr, "offset": sh_offset,
            "size": sh_size, "link": sh_link, "info": sh_info,
            "align": sh_addralign, "entsize": sh_entsize,
        })
    shstr = raw_shdrs[e_shstrndx]
    if shstr["offset"] + shstr["size"] > len(data):
        fail("shstrtab out of range")
    shstr_bytes = data[shstr["offset"]:shstr["offset"] + shstr["size"]]

    def get_str(table, off):
        if off >= len(table):
            fail("string offset out of range")
        end = table.find(b"\0", off)
        if end < 0:
            fail("unterminated string in string table")
        return table[off:end].decode("ascii", errors="replace")

    sections = {}
    ordered = []
    for sh in raw_shdrs:
        sh["name"] = get_str(shstr_bytes, sh["name_off"]) if sh["name_off"] else ""
        if sh["type"] == SHT_NOBITS:
            sh["data"] = b""
        else:
            if sh["offset"] + sh["size"] > len(data):
                fail(f"section {sh['name']} out of range")
            sh["data"] = data[sh["offset"]:sh["offset"] + sh["size"]]
        if sh["name"]:
            if sh["name"] in sections:
                fail(f"duplicate section {sh['name']}")
            sections[sh["name"]] = sh
        ordered.append(sh)

    symtab = sections[".symtab"]
    strtab = sections[".strtab"]
    if symtab["type"] != SHT_SYMTAB or strtab["type"] != SHT_STRTAB:
        fail("bad .symtab/.strtab types")
    if symtab["link"] != strtab["index"]:
        fail(".symtab sh_link does not point to .strtab")
    if symtab["entsize"] != 24 or symtab["size"] % 24 != 0:
        fail("bad .symtab entry size")
    syms = []
    for i in range(symtab["size"] // 24):
        off = symtab["offset"] + i * 24
        st_name, st_info, st_other, st_shndx, st_value, st_size = \
            struct.unpack_from("<IBBHQQ", data, off)
        syms.append({
            "index": i,
            "name": get_str(strtab["data"], st_name) if st_name else "",
            "bind": st_info >> 4,
            "type": st_info & 0xf,
            "other": st_other,
            "shndx": st_shndx,
            "value": st_value,
            "size": st_size,
        })
    if not syms or syms[0]["name"] != "":
        fail("symbol table entry 0 must be null")
    if symtab["info"] < 1 or symtab["info"] > len(syms):
        fail(f"bad .symtab sh_info {symtab['info']}")
    for s in syms[:symtab["info"]]:
        if s["bind"] != STB_LOCAL:
            fail(f"non-local symbol {s['name']} before sh_info")
    for s in syms[symtab["info"]:]:
        if s["bind"] == STB_LOCAL:
            fail(f"local symbol {s['name']} at/after sh_info")

    relas = {}
    for name in (".rela.text", ".rela.data"):
        if name not in sections:
            continue
        sec = sections[name]
        if sec["type"] != SHT_RELA or sec["entsize"] != 24 or sec["size"] % 24 != 0:
            fail(f"bad {name} section")
        if sec["link"] != symtab["index"]:
            fail(f"{name} sh_link does not point to .symtab")
        entries = []
        for i in range(sec["size"] // 24):
            off = sec["offset"] + i * 24
            r_offset, r_info, r_addend = struct.unpack_from("<QQq", data, off)
            sym_idx = r_info >> 32
            r_type = r_info & 0xffffffff
            if sym_idx >= len(syms):
                fail(f"{name} relocation symbol index out of range")
            entries.append({
                "offset": r_offset, "type": r_type,
                "symbol": syms[sym_idx]["name"], "addend": r_addend,
            })
        relas[name] = entries

    return {
        "data": data, "sections": sections, "ordered": ordered,
        "symbols": syms, "relas": relas, "e_shoff": e_shoff,
        "e_shnum": e_shnum,
    }


def sym_by_name(elf, name):
    for s in elf["symbols"]:
        if s["name"] == name:
            return s
    fail(f"symbol {name} not found")
    return None


def check_wx_sections(elf):
    names = set(elf["sections"].keys())
    for req in (".text", ".rodata", ".data", ".bss", ".symtab", ".strtab",
                ".shstrtab"):
        if req not in names:
            fail(f"missing required section {req}")
    text = elf["sections"][".text"]
    rodata = elf["sections"][".rodata"]
    data = elf["sections"][".data"]
    bss = elf["sections"][".bss"]
    if not (text["flags"] & SHF_ALLOC) or not (text["flags"] & SHF_EXECINSTR):
        fail(".text must be ALLOC|EXECINSTR")
    if text["flags"] & SHF_WRITE:
        fail(".text must not be writable (W^X)")
    if rodata["flags"] != SHF_ALLOC:
        fail(f".rodata flags {rodata['flags']:#x}, expected ALLOC only")
    if data["flags"] != (SHF_ALLOC | SHF_WRITE):
        fail(f".data flags {data['flags']:#x}, expected ALLOC|WRITE")
    if bss["type"] != SHT_NOBITS:
        fail(".bss must be SHT_NOBITS")
    if bss["flags"] != (SHF_ALLOC | SHF_WRITE):
        fail(f".bss flags {bss['flags']:#x}, expected ALLOC|WRITE")
    for name in (".text", ".rodata", ".data", ".bss"):
        sec = elf["sections"][name]
        if sec["flags"] & SHF_EXECINSTR and sec["flags"] & SHF_WRITE:
            fail(f"{name} is both writable and executable (W^X violation)")
        if sec["align"] > 1 and sec["offset"] % sec["align"] != 0:
            fail(f"{name} offset {sec['offset']:#x} not aligned to {sec['align']}")
        if name != ".text" and sec["flags"] & SHF_EXECINSTR:
            fail(f"{name} must not be executable")
    if ".note.GNU-stack" not in names:
        fail("missing .note.GNU-stack (mark stack non-executable)")
    stack = elf["sections"][".note.GNU-stack"]
    if stack["flags"] != 0 or stack["size"] != 0:
        fail(".note.GNU-stack must be empty with no flags")


def check_all_object(elf, data: bytes):
    check_wx_sections(elf)
    sections = elf["sections"]

    # Section link/info metadata.
    if ".rela.text" in sections:
        rt = sections[".rela.text"]
        if rt["info"] != sections[".text"]["index"]:
            fail(".rela.text sh_info must reference .text")
        if rt["align"] != 8 or rt["entsize"] != 24:
            fail("bad .rela.text alignment/entsize")
    if ".rela.data" in sections:
        rd = sections[".rela.data"]
        if rd["info"] != sections[".data"]["index"]:
            fail(".rela.data sh_info must reference .data")
        if rd["align"] != 8 or rd["entsize"] != 24:
            fail("bad .rela.data alignment/entsize")

    # Symbols: names, bindings, types, section association, sizes.
    addmul = sym_by_name(elf, "addmul")
    if addmul["bind"] != STB_GLOBAL or addmul["type"] != STT_FUNC:
        fail("addmul must be a global FUNC")
    if addmul["shndx"] != sections[".text"]["index"] or addmul["size"] == 0:
        fail("addmul section/size wrong")
    data_value = sym_by_name(elf, "data_value")
    if data_value["bind"] != STB_GLOBAL or data_value["type"] != STT_OBJECT:
        fail("data_value must be global OBJECT")
    if data_value["shndx"] != sections[".data"]["index"] or data_value["size"] != 8:
        fail("data_value metadata wrong")
    counter = sym_by_name(elf, "counter")
    if counter["shndx"] != sections[".bss"]["index"] or counter["size"] != 8:
        fail("counter must be in .bss with size 8")
    if counter["value"] != 0 or sections[".bss"]["size"] < 8:
        fail("counter value / .bss size wrong")
    greeting_ptr = sym_by_name(elf, "greeting_ptr")
    if greeting_ptr["shndx"] != sections[".data"]["index"]:
        fail("greeting_ptr must be in .data")
    greeting_text = sym_by_name(elf, "greeting_text")
    if greeting_text["bind"] != STB_LOCAL or greeting_text["shndx"] != sections[".rodata"]["index"]:
        fail("greeting_text must be a local .rodata OBJECT")
    ext = sym_by_name(elf, "extern_double")
    if ext["shndx"] != 0 or ext["bind"] != STB_GLOBAL:
        fail("extern_double must be undefined global")
    if sym_by_name(elf, "helper")["type"] != STT_FUNC:
        fail("helper must be FUNC")
    for s in elf["symbols"][1:]:
        if s["shndx"] != 0 and s["type"] in (STT_FUNC, STT_OBJECT):
            if s["shndx"] not in (sections[".text"]["index"],
                                  sections[".rodata"]["index"],
                                  sections[".data"]["index"],
                                  sections[".bss"]["index"]):
                fail(f"symbol {s['name']} has unexpected section {s['shndx']}")
            limit = elf["ordered"][s["shndx"]]["size"]
            if s["value"] > limit or s["size"] > limit - s["value"]:
                fail(f"symbol {s['name']} outside section")

    # Relocations: both .rela.text and .rela.data with expected kinds/symbols.
    if ".rela.text" not in elf["relas"]:
        fail("missing .rela.text relocations")
    if ".rela.data" not in elf["relas"]:
        fail("missing .rela.data relocations")
    trels = elf["relas"][".rela.text"]
    if not trels:
        fail("empty .rela.text")
    for r in trels:
        if r["type"] in (R_X86_64_PC32, R_X86_64_PLT32):
            if r["addend"] != -4:
                fail(f"relative relocation addend {r['addend']} should be -4")
        else:
            fail(f"unexpected .rela.text type {r['type']}")
        if r["offset"] < 2 or r["offset"] + 4 > sections[".text"]["size"]:
            fail("text relocation offset out of range")
    tsyms = {r["symbol"] for r in trels}
    for req in ("extern_double", "data_value", "greeting_ptr", "counter",
                "divisor", "helper"):
        if req not in tsyms:
            fail(f"missing text relocation against {req} (have {sorted(tsyms)})")
    if ["counter" for r in trels if r["symbol"] == "counter"].__len__() != 2:
        fail("expected two RIP-relative counter relocations")
    plt = [r for r in trels if r["symbol"] == "extern_double"]
    if len(plt) != 1 or plt[0]["type"] != R_X86_64_PLT32:
        fail("extern_double call must use R_X86_64_PLT32")
    if [r for r in trels if r["symbol"] == "helper"][0]["type"] != R_X86_64_PLT32:
        fail("helper jump_sym must use R_X86_64_PLT32")
    pc32 = [r for r in trels if r["symbol"] == "data_value"]
    if len(pc32) != 1 or pc32[0]["type"] != R_X86_64_PC32:
        fail("data_value load must use R_X86_64_PC32")

    drels = elf["relas"][".rela.data"]
    if len(drels) != 1:
        fail(f"expected one .rela.data relocation, got {len(drels)}")
    dr = drels[0]
    if dr["symbol"] != "greeting_text" or dr["type"] != R_X86_64_64 or dr["addend"] != 0:
        fail(f"unexpected .rela.data entry {dr}")
    if dr["offset"] != greeting_ptr["value"]:
        fail(".rela.data offset does not match greeting_ptr value")
    if sections[".data"]["data"][dr["offset"]:dr["offset"] + 8] != b"\0" * 8:
        fail("relocated .data bytes must be zero before linking")
    if b"hello from x86-64 backend\n\0" not in sections[".rodata"]["data"]:
        fail("greeting bytes missing from .rodata")

    # Deterministic object: no build-id, no timestamps/sections beyond ours.
    if ".note.gnu.build-id" in sections:
        fail("unexpected build-id section")
    if b"202" in data[:64]:
        fail("unexpected timestamp-like data in ELF header")

    # Symbols must be deterministically ordered: locals then globals sorted.
    local_names = [s["name"] for s in elf["symbols"][1:sections[".symtab"]["info"]]]
    global_names = [s["name"] for s in elf["symbols"][sections[".symtab"]["info"]:]]
    if local_names != sorted(local_names):
        fail(f"local symbols not sorted: {local_names}")
    if global_names != sorted(global_names):
        fail(f"global symbols not sorted: {global_names}")


def check_reloc32_object(elf):
    if ".rela.data" not in elf["relas"]:
        fail("reloc32 object missing .rela.data")
    rels = elf["relas"][".rela.data"]
    if len(rels) != 1:
        fail(f"reloc32 expected 1 .rela.data entry, got {rels}")
    r = rels[0]
    if r["type"] != R_X86_64_32 or r["symbol"] != "target" or r["addend"] != 5:
        fail(f"unexpected reloc32 .rela.data entry: {r}")
    if r["offset"] != 4:
        fail(f"reloc32 .rela.data offset {r['offset']}, expected 4")
    trels = elf["relas"].get(".rela.text", [])
    if len(trels) != 1 or trels[0]["type"] != R_X86_64_PC32 or trels[0]["symbol"] != "ptr32":
        fail(f"unexpected reloc32 .rela.text entries: {trels}")


def check_tools(tmp: Path, all_o: Path, all_s: Path):
    readelf = shutil.which("readelf")
    objdump = shutil.which("objdump")
    if readelf:
        res = run([readelf, "-h", str(all_o)])
        if "REL (Relocatable file)" not in res.stdout or "X86-64" not in res.stdout:
            fail("readelf -h did not report ET_REL x86-64")
        if "Warning" in res.stderr or "Error" in res.stderr:
            fail(f"readelf -h diagnostics: {res.stderr}")
        res = run([readelf, "-SW", str(all_o)])
        section_line = re.compile(
            r"^\s*\[\s*\d+\]\s+(\S+)\s+(\S+)\s+([0-9a-fA-F]+)\s+"
            r"([0-9a-fA-F]+)\s+([0-9a-fA-F]+)\s+([0-9a-fA-F]+)\s+"
            r"(\S*)\s+(\d+)\s+(\d+)\s+(\d+)\s*$")
        seen_flags = {}
        for line in res.stdout.splitlines():
            m = section_line.match(line)
            if not m:
                continue
            name, _typ, _addr, _off, _size, _es, flags_str = (
                m.group(1), m.group(2), m.group(3), m.group(4), m.group(5),
                m.group(6), m.group(7))
            seen_flags[name] = set(flags_str)
        for req in (".text", ".rodata", ".data", ".bss"):
            if req not in seen_flags:
                fail(f"readelf -S missing {req}")
        if seen_flags[".text"] != {"A", "X"}:
            fail(f"readelf .text flags {seen_flags['.text']}")
        if seen_flags[".rodata"] != {"A"}:
            fail(f"readelf .rodata flags {seen_flags['.rodata']}")
        for name in (".data", ".bss"):
            if seen_flags[name] != {"W", "A"}:
                fail(f"readelf {name} flags {seen_flags[name]}")
        res = run([readelf, "-rW", str(all_o)])
        for need in ("R_X86_64_PLT32", "R_X86_64_PC32", "R_X86_64_64"):
            if need not in res.stdout:
                fail(f"readelf -r missing {need}")
        res = run([readelf, "-sW", str(all_o)])
        for need in ("addmul", "data_value", "greeting_ptr", "counter", "extern_double"):
            if need not in res.stdout:
                fail(f"readelf -s missing {need}")
        print("readelf checks: OK")
    else:
        print("readelf not found; skipping readelf cross-check")

    if objdump:
        res = run([objdump, "-dr", str(all_o)])
        dis = res.stdout
        if "(bad)" in dis:
            fail("objdump reported undecodable instructions")
        for mnemonic in ("mov", "lea", "add", "sub", "imul", "idiv", "cmp",
                         "test", "sete", "seta", "jne", "jle", "jg", "jmp",
                         "call", "ret", "push", "pop", "xor", "and", "or",
                         "shl", "shr", "neg", "not", "cvtsi2sd",
                         "cvttsd2si", "addsd", "subsd", "mulsd", "divsd",
                         "ucomisd", "syscall"):
            if mnemonic not in dis:
                fail(f"objdump disassembly missing mnemonic {mnemonic}")
        # The textual GAS output should likewise assemble and contain the
        # same instruction families.
        asm_text = all_s.read_text()
        for token in (".globl", ".type", ".size", ".section", "addsd",
                      "ucomisd", "syscall", ".quad", ".zero", ".note.GNU-stack"):
            if token not in asm_text:
                fail(f"assembly text missing {token}")
        print("objdump checks: OK")
    else:
        print("objdump not found; skipping objdump cross-check")


def main():
    tmp = Path(tempfile.mkdtemp(prefix="lang-x86_64-test-"))
    try:
        harness = compile_harness(tmp)
        cc = os.environ.get("CC", "cc")

        res = run([harness, "selftest"])
        if "SELFTEST OK" not in res.stdout:
            fail("selftest did not report OK")
        print("harness selftest: OK")

        res = run([harness, "jit"])
        if "JIT OK" not in res.stdout:
            fail("jit did not report OK")
        print("W^X mmap/mprotect JIT execution: OK")

        # Canonical straight-line instruction stream: our object bytes must
        # match GNU as assembling our emitted textual assembly byte-for-byte.
        canon_s = tmp / "canon.s"
        canon_o = tmp / "canon.o"
        run([harness, "emit-canon", canon_s, canon_o])
        canon_elf = parse_elf64_object(canon_o.read_bytes())
        check_wx_sections(canon_elf)
        canon_as_o = tmp / "canon_as.o"
        run([cc, "-c", str(canon_s), "-o", str(canon_as_o)])
        canon_as_elf = parse_elf64_object(canon_as_o.read_bytes())
        ours_text = canon_elf["sections"][".text"]["data"]
        gas_text = canon_as_elf["sections"][".text"]["data"]
        if len(ours_text) < 400:
            fail(f"canonical text unexpectedly short: {len(ours_text)}")
        if ours_text != gas_text:
            for i, (a, b) in enumerate(zip(ours_text, gas_text)):
                if a != b:
                    fail(f"canonical byte mismatch at {i}: ours {a:#04x} gas {b:#04x}")
            fail(f"canonical length mismatch: ours {len(ours_text)} gas {len(gas_text)}")
        print(f"canonical straight-line encoding: {len(ours_text)} bytes match GNU as: OK")

        # Full module: deterministic asm and relocatable object.
        all_s = tmp / "all.s"
        all_o = tmp / "all.o"
        run([harness, "emit-all", all_s, all_o])
        all_s2 = tmp / "all2.s"
        all_o2 = tmp / "all2.o"
        run([harness, "emit-all", all_s2, all_o2])
        obj_bytes = all_o.read_bytes()
        asm_bytes = all_s.read_bytes()
        if obj_bytes != all_o2.read_bytes():
            fail("object output is not deterministic")
        if asm_bytes != all_s2.read_bytes():
            fail("assembly text output is not deterministic")
        print(f"determinism: object {len(obj_bytes)} bytes, asm {len(asm_bytes)} bytes identical: OK")

        elf = parse_elf64_object(obj_bytes)
        check_all_object(elf, obj_bytes)
        print("ELF64 object structure, W^X sections, symbols, relocations: OK")

        check_tools(tmp, all_o, all_s)

        # Assemble our textual assembly with the system assembler (via cc),
        # then link both objects against the same C runtime caller.
        all_as_o = tmp / "all_as.o"
        run([cc, "-c", str(all_s), "-o", str(all_as_o)])
        check_wx_sections(parse_elf64_object(all_as_o.read_bytes()))

        runtime_o = tmp / "runtime.o"
        run([cc, "-std=c11", *CFLAGS, "-c", str(RUNTIME), "-o", str(runtime_o)])

        for label, obj in (("ours", all_o), ("gas-asm", all_as_o)):
            exe = tmp / f"rt_{label.replace('-', '_')}"
            run([cc, str(runtime_o), str(obj), "-o", str(exe)])
            res = run([exe])
            if "RUNTIME OK" not in res.stdout:
                print(res.stdout)
                print(res.stderr)
                fail(f"runtime harness ({label}) did not report OK")
            print(f"link + execute with cc ({label}): OK")

        # Width-4 .rela.data relocation uses R_X86_64_32.
        reloc32_o = tmp / "reloc32.o"
        run([harness, "emit-reloc32", reloc32_o])
        reloc32_elf = parse_elf64_object(reloc32_o.read_bytes())
        check_wx_sections(reloc32_elf)
        check_reloc32_object(reloc32_elf)
        if shutil.which("readelf"):
            r = run([readelf_path(), "-rW", str(reloc32_o)])
            if "R_X86_64_32" not in r.stdout or "R_X86_64_PC32" not in r.stdout:
                fail("readelf -r on reloc32.o missing expected types")
        print("width-4 .rela.data R_X86_64_32 relocation: OK")

        print("ALL x86-64 ENCODER/ASM/OBJECT TESTS PASSED")
        return 0
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


def readelf_path():
    return shutil.which("readelf") or "readelf"


if __name__ == "__main__":
    try:
        sys.exit(main())
    except Fail as exc:
        print(f"FAIL: {exc}", file=sys.stderr)
        sys.exit(1)
    except AssertionError as exc:
        print(f"FAIL: {exc}", file=sys.stderr)
        sys.exit(1)
