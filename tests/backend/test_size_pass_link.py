#!/usr/bin/env python3
"""Integration tests for the size_pass-backed link-time ICF path.

Compiles tests/backend/elf_exec_harness.c with src/backend/elf_exec.c and
src/backend/size_pass.c using the project's strict warnings-as-errors flags,
then links handcrafted multi-section ELF64 x86-64 ET_REL objects with
`ELF_LINK_FLAG_ICF_SECTIONS` (and `ELF_LINK_FLAG_GC_SECTIONS` combinations)
and verifies:

  * dead section removal combined with identical function folding;
  * relocation and symbol rewriting (duplicate symbols become aliases of the
    surviving representative address, relocations in folded duplicates are
    dropped, folded targets resolve to the representative);
  * fixed-point folding through relocation targets (wrappers calling
    identical callees, self-recursive clones, ABS64 pointer tables);
  * conservative non-folding (different bytes, different targets, different
    addends, writable data, different bss targets, FORCE_PLT symbol keys);
  * GOTPCREL and PLT32 relocation handling and execution parity;
  * cross-object folding with local section-symbol relocations;
  * deterministic byte-identical output and executed exit-code parity.

Standard library only; no external ELF tools are required.
"""
import os
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SRC = ROOT / "src"
ELF_EXEC = SRC / "backend" / "elf_exec.c"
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

ET_REL = 1
EM_X86_64 = 62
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

FLAG_FORCE_PLT = 1
FLAG_GC = 2
FLAG_ICF = 4

BIND = {"local": 0, "global": 1, "weak": 2}
STYPE = {"notype": 0, "object": 1, "func": 2, "section": 3}
EXEC = SHF_ALLOC | SHF_EXECINSTR
RODATA = SHF_ALLOC
DATA = SHF_ALLOC | SHF_WRITE


def fail(msg):
    raise AssertionError(msg)


def compile_harness(tmp: Path) -> Path:
    cc = os.environ.get("CC", "cc")
    out = tmp / "elf_exec_harness"
    cmd = [cc, *CFLAGS, str(ELF_EXEC), str(SIZE_PASS), str(HARNESS),
           "-o", str(out)]
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        print(res.stdout)
        print(res.stderr)
        fail("elf_exec + size_pass harness compilation failed")
    if res.stderr.strip():
        fail(f"compiler emitted warnings:\n{res.stderr}")
    return out


# --------------------------------------------------------------------- #
# Multi-section ELF64 ET_REL builder                                      #
# --------------------------------------------------------------------- #

def build_object(sections, symbols, relocs):
    """Build an ELF64 x86-64 ET_REL object.

    sections: list of dict(name, data, flags, align[, type, size]).
    symbols: list of dict(key, name, section, value, size, bind, type);
        section is a section name, "undef" or "abs".  `key` is used only by
        relocs so that section symbols may have an empty ELF name.
    relocs: list of (section_name, offset, symbol_key, type, addend).
    """
    names = [s["name"] for s in sections]
    sec_index = {n: i + 1 for i, n in enumerate(names)}
    ordered = [s for s in symbols if s["bind"] == "local"] + \
              [s for s in symbols if s["bind"] != "local"]
    strtab = bytearray(b"\0")

    def add_str(s):
        if not s:
            return 0
        off = len(strtab)
        strtab.extend(s.encode() + b"\0")
        return off

    key_to_idx = {}
    symtab = bytearray(struct.pack("<IBBHQQ", 0, 0, 0, 0, 0, 0))
    for idx, s in enumerate(ordered, start=1):
        name_off = add_str(s["name"])
        info = (BIND[s["bind"]] << 4) | STYPE[s["type"]]
        sec = s["section"]
        if sec == "undef":
            shndx, val = 0, 0
        elif sec == "abs":
            shndx, val = 0xfff1, s["value"] & 0xffffffffffffffff
        else:
            shndx, val = sec_index[sec], s["value"]
        symtab.extend(struct.pack("<IBBHQQ", name_off, info, 0, shndx,
                                  val, s["size"]))
        key_to_idx[s["key"]] = idx
    first_global = 1 + len([s for s in ordered if s["bind"] == "local"])

    rela_by_sec = {}
    for secname, off, symkey, rtype, addend in relocs:
        rela_by_sec.setdefault(secname, []).append(
            (off, symkey, rtype, addend))
    rela_defs = []
    for secname in names:
        entries = rela_by_sec.get(secname)
        if not entries:
            continue
        payload = bytearray()
        for off, symkey, rtype, addend in entries:
            if symkey not in key_to_idx:
                fail(f"unknown relocation symbol key {symkey}")
            r_info = (key_to_idx[symkey] << 32) | rtype
            payload.extend(struct.pack("<QQq", off, r_info, addend))
        rela_defs.append((".rela." + secname.lstrip("."), bytes(payload),
                          sec_index[secname]))

    symtab_idx = 1 + len(sections)
    strtab_idx = symtab_idx + 1
    shstr_idx = strtab_idx + 1
    blob = bytearray(b"\0" * 64)
    offsets = {}
    sizes = {}
    for s in sections:
        align = s.get("align", 16)
        pad = (-len(blob)) % align
        blob.extend(b"\0" * pad)
        offsets[s["name"]] = len(blob)
        if s.get("type", SHT_PROGBITS) == SHT_NOBITS:
            sizes[s["name"]] = s.get("size", 0)
        else:
            blob.extend(s["data"])
            sizes[s["name"]] = len(s["data"])
    pad = (-len(blob)) % 8
    blob.extend(b"\0" * pad)
    symtab_off = len(blob)
    blob.extend(symtab)
    strtab_off = len(blob)
    blob.extend(strtab)
    all_names = names + [".symtab", ".strtab", ".shstrtab"] + \
        [r[0] for r in rela_defs]
    shstr = bytearray(b"\0")
    name_offs = {}
    for n in all_names:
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
    for s in sections:
        shdrs.append(struct.pack(
            "<IIQQQQIIQQ", name_offs[s["name"]],
            s.get("type", SHT_PROGBITS), s.get("flags", SHF_ALLOC), 0,
            offsets[s["name"]], sizes[s["name"]], 0, 0,
            s.get("align", 16), 0))
    shdrs.append(struct.pack(
        "<IIQQQQIIQQ", name_offs[".symtab"], SHT_SYMTAB, 0, 0, symtab_off,
        len(symtab), strtab_idx, first_global, 8, 24))
    shdrs.append(struct.pack(
        "<IIQQQQIIQQ", name_offs[".strtab"], SHT_STRTAB, 0, 0, strtab_off,
        len(strtab), 0, 0, 1, 0))
    shdrs.append(struct.pack(
        "<IIQQQQIIQQ", name_offs[".shstrtab"], SHT_STRTAB, 0, 0, shstr_off,
        len(shstr), 0, 0, 1, 0))
    for off, size, target_idx, rname in rela_offsets:
        shdrs.append(struct.pack(
            "<IIQQQQIIQQ", name_offs[rname], SHT_RELA, 0x40, 0, off, size,
            symtab_idx, target_idx, 8, 24))
    blob.extend(b"".join(shdrs))
    e_shnum = 1 + len(sections) + 3 + len(rela_defs)
    ident = b"\x7fELF\x02\x01\x01" + b"\0" * 9
    hdr = ident + struct.pack(
        "<HHIQQQIHHHHHH", ET_REL, EM_X86_64, 1, 0, 0, shoff, 0, 64, 0, 0,
        64, e_shnum, shstr_idx)
    blob[0:64] = hdr
    return bytes(blob)


def parse_exec(data):
    if len(data) < 64 or data[:4] != b"\x7fELF":
        fail("not an ELF file")
    (e_type, e_machine, _v, e_entry, _phoff, e_shoff, _f, _eh, _pe, _pn,
     e_shentsize, e_shnum, e_shstrndx) = struct.unpack_from(
         "<HHIQQQIHHHHHH", data, 16)
    if e_type != 2 or e_machine != EM_X86_64:
        fail("expected ET_EXEC EM_X86_64")
    secs = []
    for i in range(e_shnum):
        off = e_shoff + i * e_shentsize
        (sh_name, sh_type, sh_flags, sh_addr, sh_offset, sh_size, sh_link,
         sh_info, sh_align, sh_entsize) = struct.unpack_from(
             "<IIQQQQIIQQ", data, off)
        secs.append(dict(name_off=sh_name, type=sh_type, flags=sh_flags,
                         addr=sh_addr, offset=sh_offset, size=sh_size,
                         link=sh_link, info=sh_info, ent=sh_entsize,
                         name=""))
    shstr = data[secs[e_shstrndx]["offset"]:
                 secs[e_shstrndx]["offset"] + secs[e_shstrndx]["size"]]
    for s in secs:
        end = shstr.find(b"\0", s["name_off"])
        s["name"] = shstr[s["name_off"]:end].decode("latin1")
    syms = {}
    for s in secs:
        if s["type"] != SHT_SYMTAB:
            continue
        strsec = secs[s["link"]]
        strtab = data[strsec["offset"]:strsec["offset"] + strsec["size"]]
        for i in range(s["size"] // 24):
            off = s["offset"] + i * 24
            st_name, _info, _other, st_shndx, st_value, st_size = \
                struct.unpack_from("<IBBHQQ", data, off)
            nm = ""
            if st_name < len(strtab):
                end = strtab.find(b"\0", st_name)
                nm = strtab[st_name:end].decode("latin1")
            if nm:
                syms[nm] = (st_value, st_size, st_shndx)
    return {s["name"]: s for s in secs}, syms


def link_objects(harness, tmp, objects, flags, tag, expect_exit):
    paths = []
    for i, data in enumerate(objects):
        p = tmp / f"{tag}_{i}.o"
        p.write_bytes(data)
        paths.append(str(p))
    exe = tmp / f"{tag}.bin"
    res = subprocess.run(
        [str(harness), "link-exe", str(exe), "3", str(flags), "auto", "-",
         *paths], capture_output=True, text=True)
    if res.returncode != 0:
        fail(f"{tag}: linker failed rc={res.returncode}: {res.stderr}")
    data = exe.read_bytes()
    secs, syms = parse_exec(data)
    os.chmod(exe, 0o755)
    run = subprocess.run([str(exe)], capture_output=True)
    if run.returncode != expect_exit:
        fail(f"{tag}: exit {run.returncode}, expected {expect_exit}")
    return data, secs, syms


# --------------------------------------------------------------------- #
# Program fragments                                                       #
# --------------------------------------------------------------------- #

def main_two_calls():
    # sub rsp,8; call a; mov edi,eax; call b; add eax,edi; add rsp,8; ret
    return bytes([0x48, 0x83, 0xec, 0x08,
                  0xe8, 0, 0, 0, 0,
                  0x89, 0xc7,
                  0xe8, 0, 0, 0, 0,
                  0x01, 0xf8,
                  0x48, 0x83, 0xc4, 0x08,
                  0xc3])


def wrapper_body():
    # sub rsp,8; call callee; add rsp,8; ret
    return bytes([0x48, 0x83, 0xec, 0x08,
                  0xe8, 0, 0, 0, 0,
                  0x48, 0x83, 0xc4, 0x08,
                  0xc3])


def ret_const(value):
    return bytes([0xb8, value, 0x00, 0x00, 0x00, 0xc3])


# --------------------------------------------------------------------- #
# Tests                                                                   #
# --------------------------------------------------------------------- #

def test_basic_gc_icf(harness, tmp):
    secs = [
        dict(name=".text.main", flags=EXEC, data=main_two_calls()),
        dict(name=".text.dup_a", flags=EXEC, data=ret_const(7)),
        dict(name=".text.dup_b", flags=EXEC, data=ret_const(7)),
        dict(name=".text.dead", flags=EXEC, data=ret_const(99)),
    ]
    syms = [
        dict(key="main", name="main", section=".text.main", value=0,
             size=23, bind="global", type="func"),
        dict(key="dup_a", name="dup_a", section=".text.dup_a", value=0,
             size=6, bind="global", type="func"),
        dict(key="dup_b", name="dup_b", section=".text.dup_b", value=0,
             size=6, bind="global", type="func"),
        dict(key="dead", name="dead", section=".text.dead", value=0,
             size=6, bind="global", type="func"),
    ]
    relocs = [
        (".text.main", 5, "dup_a", R_X86_64_PLT32, -4),
        (".text.main", 12, "dup_b", R_X86_64_PLT32, -4),
    ]
    obj = build_object(secs, syms, relocs)

    plain_d, plain_s, plain_y = link_objects(harness, tmp, [obj], 0,
                                             "basic_plain", 14)
    gc_d, gc_s, gc_y = link_objects(harness, tmp, [obj], FLAG_GC,
                                    "basic_gc", 14)
    icf_d, icf_s, icf_y = link_objects(harness, tmp, [obj], FLAG_ICF,
                                       "basic_icf", 14)
    both_d, both_s, both_y = link_objects(harness, tmp, [obj],
                                          FLAG_GC | FLAG_ICF,
                                          "basic_gc_icf", 14)
    for tag, syms in (("plain", plain_y), ("gc", gc_y), ("icf", icf_y),
                      ("gc+icf", both_y)):
        if not syms["dup_a"] or not syms["dup_b"] or not syms["main"]:
            fail(f"{tag}: missing symbols")
    if plain_y["dup_a"][0] == plain_y["dup_b"][0]:
        fail("plain link unexpectedly folded duplicate functions")
    if icf_y["dup_a"][0] != icf_y["dup_b"][0]:
        fail("--icf did not fold identical function sections")
    if both_y["dup_a"][0] != both_y["dup_b"][0]:
        fail("--gc-sections --icf did not fold identical functions")
    if "dead" not in icf_y:
        fail("--icf without GC removed dead symbol")
    if "dead" in both_y:
        fail("--gc-sections --icf kept dead symbol")
    t_plain = plain_s[".text"]["size"]
    t_gc = gc_s[".text"]["size"]
    t_icf = icf_s[".text"]["size"]
    t_both = both_s[".text"]["size"]
    if not (t_plain > t_gc > t_both and t_plain > t_icf > t_both):
        fail(f"size ordering wrong: plain={t_plain} gc={t_gc} "
             f"icf={t_icf} both={t_both}")
    # Determinism.
    both_d2, _, _ = link_objects(harness, tmp, [obj], FLAG_GC | FLAG_ICF,
                                 "basic_gc_icf2", 14)
    if both_d2 != both_d:
        fail("ICF link output is not deterministic")
    print("PASS: basic fold, dead removal, alias symbols, determinism")

    # Representative alignment is raised to cover every folded member.
    asecs = [
        dict(name=".text.main", flags=EXEC, data=bytes([0x31, 0xc0, 0xc3]),
             align=16),
        dict(name=".text.a_rep", flags=EXEC, data=ret_const(3), align=16),
        dict(name=".text.b_member", flags=EXEC, data=ret_const(3),
             align=64),
    ]
    asyms = [
        dict(key="main", name="main", section=".text.main", value=0,
             size=3, bind="global", type="func"),
        dict(key="rep", name="aligned_rep", section=".text.a_rep", value=0,
             size=6, bind="global", type="func"),
        dict(key="mem", name="aligned_mem", section=".text.b_member",
             value=0, size=6, bind="global", type="func"),
    ]
    aobj = build_object(asecs, asyms, [])
    _, asec, asy = link_objects(harness, tmp, [aobj], FLAG_ICF,
                                "align", 0)
    if asy["aligned_rep"][0] != asy["aligned_mem"][0]:
        fail("aligned members did not fold")
    user_base = asec[".text"]["addr"] + 26  # generated startup length
    if (asy["aligned_rep"][0] - user_base) % 64 != 0:
        fail("folded representative did not inherit the maximum alignment")
    print("PASS: folded representative inherits maximum member alignment")


def test_fixed_point(harness, tmp):
    secs = [
        dict(name=".text.main", flags=EXEC, data=main_two_calls()),
        dict(name=".text.wrap_a", flags=EXEC, data=wrapper_body()),
        dict(name=".text.wrap_b", flags=EXEC, data=wrapper_body()),
        dict(name=".text.callee_a", flags=EXEC, data=ret_const(9)),
        dict(name=".text.callee_b", flags=EXEC, data=ret_const(9)),
    ]
    syms = [
        dict(key="main", name="main", section=".text.main", value=0,
             size=23, bind="global", type="func"),
        dict(key="wa", name="wrap_a", section=".text.wrap_a", value=0,
             size=14, bind="global", type="func"),
        dict(key="wb", name="wrap_b", section=".text.wrap_b", value=0,
             size=14, bind="global", type="func"),
        dict(key="ca", name="callee_a", section=".text.callee_a", value=0,
             size=6, bind="global", type="func"),
        dict(key="cb", name="callee_b", section=".text.callee_b", value=0,
             size=6, bind="global", type="func"),
    ]
    relocs = [
        (".text.main", 5, "wa", R_X86_64_PLT32, -4),
        (".text.main", 12, "wb", R_X86_64_PLT32, -4),
        (".text.wrap_a", 5, "ca", R_X86_64_PLT32, -4),
        (".text.wrap_b", 5, "cb", R_X86_64_PLT32, -4),
    ]
    obj = build_object(secs, syms, relocs)
    plain_d, plain_s, _ = link_objects(harness, tmp, [obj], 0,
                                       "fp_plain", 18)
    icf_d, icf_s, icf_y = link_objects(harness, tmp, [obj], FLAG_ICF,
                                       "fp_icf", 18)
    if icf_y["callee_a"][0] != icf_y["callee_b"][0]:
        fail("identical callees did not fold")
    if icf_y["wrap_a"][0] != icf_y["wrap_b"][0]:
        fail("wrappers with equivalent callee targets did not fold "
             "(partition refinement fixed point)")
    if plain_s[".text"]["size"] <= icf_s[".text"]["size"]:
        fail("fixed-point ICF did not shrink .text")


def test_conservative_and_recursive(harness, tmp):
    # Different bytes or different (non-equivalent) targets must not fold.
    secs = [
        dict(name=".text.main", flags=EXEC, data=main_two_calls()),
        dict(name=".text.c1", flags=EXEC, data=wrapper_body()),
        dict(name=".text.c2", flags=EXEC, data=wrapper_body()),
        dict(name=".text.t1", flags=EXEC, data=ret_const(1)),
        dict(name=".text.t2", flags=EXEC, data=ret_const(2)),
    ]
    syms = [
        dict(key="main", name="main", section=".text.main", value=0,
             size=23, bind="global", type="func"),
        dict(key="c1", name="c1", section=".text.c1", value=0, size=14,
             bind="global", type="func"),
        dict(key="c2", name="c2", section=".text.c2", value=0, size=14,
             bind="global", type="func"),
        dict(key="t1", name="t1", section=".text.t1", value=0, size=6,
             bind="global", type="func"),
        dict(key="t2", name="t2", section=".text.t2", value=0, size=6,
             bind="global", type="func"),
    ]
    relocs = [
        (".text.main", 5, "c1", R_X86_64_PLT32, -4),
        (".text.main", 12, "c2", R_X86_64_PLT32, -4),
        (".text.c1", 5, "t1", R_X86_64_PLT32, -4),
        (".text.c2", 5, "t2", R_X86_64_PLT32, -4),
    ]
    obj = build_object(secs, syms, relocs)
    _, _, y = link_objects(harness, tmp, [obj], FLAG_ICF, "neg", 3)
    if y["t1"][0] == y["t2"][0]:
        fail("differently-valued sections folded")
    if y["c1"][0] == y["c2"][0]:
        fail("relocations to non-equivalent targets were folded")

    # Same bytes and reloc target but a different addend must not fold.
    asecs = [
        dict(name=".text.main", flags=EXEC, data=ret_const(5)),
        dict(name=".text.p1", flags=EXEC, data=wrapper_body()),
        dict(name=".text.p2", flags=EXEC, data=wrapper_body()),
        dict(name=".text.tgt", flags=EXEC, data=ret_const(4)),
    ]
    asyms = [
        dict(key="main", name="main", section=".text.main", value=0,
             size=6, bind="global", type="func"),
        dict(key="p1", name="p1", section=".text.p1", value=0, size=14,
             bind="global", type="func"),
        dict(key="p2", name="p2", section=".text.p2", value=0, size=14,
             bind="global", type="func"),
        dict(key="tgt", name="tgt", section=".text.tgt", value=0, size=6,
             bind="global", type="func"),
    ]
    arelocs = [
        (".text.p1", 5, "tgt", R_X86_64_PLT32, -4),
        (".text.p2", 5, "tgt", R_X86_64_PLT32, 0),
    ]
    aobj = build_object(asecs, asyms, arelocs)
    _, _, ay = link_objects(harness, tmp, [aobj], FLAG_ICF, "addend", 5)
    if ay["p1"][0] == ay["p2"][0]:
        fail("sections with different relocation addends folded")

    # Self-recursive identical clones and ABS64 rodata pointer tables fold.
    rsecs = [
        dict(name=".text.main", flags=EXEC, data=ret_const(5)),
        dict(name=".text.rec_a", flags=EXEC,
             data=bytes([0xe8, 0, 0, 0, 0, 0xc3])),
        dict(name=".text.rec_b", flags=EXEC,
             data=bytes([0xe8, 0, 0, 0, 0, 0xc3])),
        dict(name=".rodata.pt1", flags=RODATA, data=bytes(8), align=8),
        dict(name=".rodata.pt2", flags=RODATA, data=bytes(8), align=8),
    ]
    rsyms = [
        dict(key="main", name="main", section=".text.main", value=0,
             size=6, bind="global", type="func"),
        dict(key="ra", name="rec_a", section=".text.rec_a", value=0,
             size=6, bind="global", type="func"),
        dict(key="rb", name="rec_b", section=".text.rec_b", value=0,
             size=6, bind="global", type="func"),
        dict(key="p1", name="pt1", section=".rodata.pt1", value=0, size=8,
             bind="global", type="object"),
        dict(key="p2", name="pt2", section=".rodata.pt2", value=0, size=8,
             bind="global", type="object"),
    ]
    rrelocs = [
        (".text.rec_a", 1, "ra", R_X86_64_PLT32, -4),
        (".text.rec_b", 1, "rb", R_X86_64_PLT32, -4),
        (".rodata.pt1", 0, "ra", R_X86_64_64, 0),
        (".rodata.pt2", 0, "rb", R_X86_64_64, 0),
    ]
    robj = build_object(rsecs, rsyms, rrelocs)
    _, rsec, ry = link_objects(harness, tmp, [robj], FLAG_ICF,
                               "recursive", 5)
    if ry["rec_a"][0] != ry["rec_b"][0]:
        fail("identical self-recursive clones did not fold")
    if ry["pt1"][0] != ry["pt2"][0]:
        fail("identical ABS64 pointer-table sections did not merge")
    if rsec[".rodata"]["size"] != 8:
        fail(f"rodata merge size wrong: {rsec['.rodata']['size']}")
    print("PASS: conservative non-folding, recursive clones, ABS64 merge")


def test_data_rodata(harness, tmp):
    secs = [
        dict(name=".text.main", flags=EXEC,
             data=bytes([0xb8, 1, 0, 0, 0,
                         0x89, 0x05, 0, 0, 0, 0,
                         0x8b, 0x05, 0, 0, 0, 0,
                         0xc3])),
        dict(name=".data.d1", flags=DATA, data=bytes(4), align=8),
        dict(name=".data.d2", flags=DATA, data=bytes(4), align=8),
        dict(name=".rodata.r1", flags=RODATA, data=b"ABCDEFGH", align=8),
        dict(name=".rodata.r2", flags=RODATA, data=b"ABCDEFGH", align=8),
    ]
    syms = [
        dict(key="main", name="main", section=".text.main", value=0,
             size=18, bind="global", type="func"),
        dict(key="d1", name="d1", section=".data.d1", value=0, size=4,
             bind="global", type="object"),
        dict(key="d2", name="d2", section=".data.d2", value=0, size=4,
             bind="global", type="object"),
        dict(key="r1", name="r1", section=".rodata.r1", value=0, size=8,
             bind="global", type="object"),
        dict(key="r2", name="r2", section=".rodata.r2", value=0, size=8,
             bind="global", type="object"),
    ]
    relocs = [
        (".text.main", 7, "d1", R_X86_64_PC32, -4),
        (".text.main", 13, "d2", R_X86_64_PC32, -4),
    ]
    obj = build_object(secs, syms, relocs)
    _, esec, ey = link_objects(harness, tmp, [obj], FLAG_ICF,
                               "data_rodata", 0)
    if ey["d1"][0] == ey["d2"][0]:
        fail("writable data sections were folded (aliases mutable state)")
    if esec[".data"]["size"] < 8:
        fail("writable data sections shrank (folded)")
    if ey["r1"][0] != ey["r2"][0]:
        fail("identical read-only data sections did not merge")
    if esec[".rodata"]["size"] != 8:
        fail(f"rodata size wrong: {esec['.rodata']['size']}")
    print("PASS: writable data never folded, read-only data merged")


def test_got_and_plt(harness, tmp):
    secs = [
        dict(name=".text.main", flags=EXEC,
             data=bytes([0x48, 0x83, 0xec, 0x08,
                         0xe8, 0, 0, 0, 0,
                         0x48, 0x83, 0xc4, 0x08,
                         0xc3])),
        dict(name=".text.got1", flags=EXEC,
             data=bytes([0x48, 0x8b, 0x05, 0, 0, 0, 0,
                         0x8b, 0x00, 0xc3])),
        dict(name=".text.got2", flags=EXEC,
             data=bytes([0x48, 0x8b, 0x05, 0, 0, 0, 0,
                         0x8b, 0x00, 0xc3])),
        dict(name=".data.ans", flags=DATA, data=struct.pack("<I", 42),
             align=8),
    ]
    syms = [
        dict(key="main", name="main", section=".text.main", value=0,
             size=14, bind="global", type="func"),
        dict(key="g1", name="got1", section=".text.got1", value=0,
             size=10, bind="global", type="func"),
        dict(key="g2", name="got2", section=".text.got2", value=0,
             size=10, bind="global", type="func"),
        dict(key="ans", name="answer", section=".data.ans", value=0,
             size=4, bind="global", type="object"),
    ]
    relocs = [
        (".text.main", 5, "g1", R_X86_64_PLT32, -4),
        (".text.got1", 3, "ans", R_X86_64_GOTPCREL, -4),
        (".text.got2", 3, "ans", R_X86_64_GOTPCREL, -4),
    ]
    obj = build_object(secs, syms, relocs)
    _, _, gy = link_objects(harness, tmp, [obj], FLAG_ICF, "got", 42)
    if gy["got1"][0] != gy["got2"][0]:
        fail("identical GOTPCREL sections did not fold")

    # FORCE_PLT: PLT stubs are keyed by symbol, so identical callers fold
    # only when they call the same symbol; the callee code still folds.
    psecs = [
        dict(name=".text.main", flags=EXEC, data=main_two_calls()),
        dict(name=".text.c1", flags=EXEC, data=wrapper_body()),
        dict(name=".text.c2", flags=EXEC, data=wrapper_body()),
        dict(name=".text.c3", flags=EXEC, data=wrapper_body()),
        dict(name=".text.f1", flags=EXEC, data=ret_const(4)),
        dict(name=".text.f2", flags=EXEC, data=ret_const(4)),
    ]
    psyms = [
        dict(key="main", name="main", section=".text.main", value=0,
             size=23, bind="global", type="func"),
        dict(key="c1", name="c1", section=".text.c1", value=0, size=14,
             bind="global", type="func"),
        dict(key="c2", name="c2", section=".text.c2", value=0, size=14,
             bind="global", type="func"),
        dict(key="c3", name="c3", section=".text.c3", value=0, size=14,
             bind="global", type="func"),
        dict(key="f1", name="f1", section=".text.f1", value=0, size=6,
             bind="global", type="func"),
        dict(key="f2", name="f2", section=".text.f2", value=0, size=6,
             bind="global", type="func"),
    ]
    prelocs = [
        (".text.main", 5, "c1", R_X86_64_PLT32, -4),
        (".text.main", 12, "c2", R_X86_64_PLT32, -4),
        (".text.c1", 5, "f1", R_X86_64_PLT32, -4),
        (".text.c2", 5, "f1", R_X86_64_PLT32, -4),
        (".text.c3", 5, "f2", R_X86_64_PLT32, -4),
    ]
    pobj = build_object(psecs, psyms, prelocs)
    _, _, py = link_objects(harness, tmp, [pobj], FLAG_FORCE_PLT | FLAG_ICF,
                            "force_plt", 8)
    if py["c1"][0] != py["c2"][0]:
        fail("PLT callers to the same symbol did not fold")
    if py["c3"][0] == py["c1"][0]:
        fail("PLT callers to different symbols folded (PLT key mismatch)")
    if py["f1"][0] != py["f2"][0]:
        fail("identical callee code did not fold under FORCE_PLT")
    print("PASS: GOTPCREL fold and FORCE_PLT symbol-keyed folding")


def test_cross_object_and_bss(harness, tmp):
    main_obj = build_object(
        [dict(name=".text.main", flags=EXEC, data=main_two_calls())],
        [dict(key="main", name="main", section=".text.main", value=0,
              size=23, bind="global", type="func"),
         dict(key="wa", name="wrap_a", section="undef", value=0, size=0,
              bind="global", type="notype"),
         dict(key="wb", name="wrap_b", section="undef", value=0, size=0,
              bind="global", type="notype")],
        [(".text.main", 5, "wa", R_X86_64_PLT32, -4),
         (".text.main", 12, "wb", R_X86_64_PLT32, -4)])

    def part(suf):
        return build_object(
            [dict(name=f".text.wrap{suf}", flags=EXEC,
                  data=wrapper_body()),
             dict(name=f".text.help{suf}", flags=EXEC, data=ret_const(6))],
            [dict(key=f"w{suf}", name=f"wrap{suf}",
                  section=f".text.wrap{suf}", value=0, size=14,
                  bind="global", type="func"),
             dict(key=f"h{suf}", name=f"help{suf}",
                  section=f".text.help{suf}", value=0, size=6,
                  bind="local", type="func"),
             dict(key=f"s{suf}", name="",
                  section=f".text.help{suf}", value=0, size=0,
                  bind="local", type="section")],
            [(f".text.wrap{suf}", 5, f"s{suf}", R_X86_64_PLT32, -4)])

    _, _, y = link_objects(harness, tmp,
                           [main_obj, part("_a"), part("_b")],
                           FLAG_ICF, "cross_object", 12)
    if y["wrap_a"][0] != y["wrap_b"][0]:
        fail("cross-object local section-symbol clones did not fold")

    # BSS targets: same global bss symbol folds, different ones do not.
    bsecs = [
        dict(name=".text.main", flags=EXEC, data=ret_const(0)),
        dict(name=".text.x1", flags=EXEC,
             data=bytes([0x8d, 0x05, 0, 0, 0, 0, 0xc3])),
        dict(name=".text.x2", flags=EXEC,
             data=bytes([0x8d, 0x05, 0, 0, 0, 0, 0xc3])),
        dict(name=".text.x3", flags=EXEC,
             data=bytes([0x8d, 0x05, 0, 0, 0, 0, 0xc3])),
        dict(name=".bss", type=SHT_NOBITS, flags=DATA, data=b"", size=16,
             align=8),
    ]
    bsyms = [
        dict(key="main", name="main", section=".text.main", value=0,
             size=6, bind="global", type="func"),
        dict(key="x1", name="x1", section=".text.x1", value=0, size=7,
             bind="global", type="func"),
        dict(key="x2", name="x2", section=".text.x2", value=0, size=7,
             bind="global", type="func"),
        dict(key="x3", name="x3", section=".text.x3", value=0, size=7,
             bind="global", type="func"),
        dict(key="b1", name="bvar1", section=".bss", value=0, size=8,
             bind="global", type="object"),
        dict(key="b2", name="bvar2", section=".bss", value=8, size=8,
             bind="global", type="object"),
    ]
    brelocs = [
        (".text.x1", 2, "b1", R_X86_64_PC32, -4),
        (".text.x2", 2, "b1", R_X86_64_PC32, -4),
        (".text.x3", 2, "b2", R_X86_64_PC32, -4),
    ]
    bobj = build_object(bsecs, bsyms, brelocs)
    _, _, by = link_objects(harness, tmp, [bobj], FLAG_ICF, "bss", 0)
    if by["x1"][0] != by["x2"][0]:
        fail("sections referencing the same bss symbol did not fold")
    if by["x3"][0] == by["x1"][0]:
        fail("sections referencing different bss symbols folded")
    print("PASS: cross-object section-symbol folding and bss targets")


def main():
    with tempfile.TemporaryDirectory(prefix="lang-size-pass-link-") as td:
        tmp = Path(td)
        harness = compile_harness(tmp)
        test_basic_gc_icf(harness, tmp)
        test_fixed_point(harness, tmp)
        test_conservative_and_recursive(harness, tmp)
        test_data_rodata(harness, tmp)
        test_got_and_plt(harness, tmp)
        test_cross_object_and_bss(harness, tmp)
    print("size_pass link integration tests OK")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except AssertionError as exc:
        print(f"FAIL: {exc}", file=sys.stderr)
        sys.exit(1)
