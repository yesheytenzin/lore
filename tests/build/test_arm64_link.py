#!/usr/bin/env python3
"""Tests for AArch64 (EM_AARCH64) support in the built-in ELF linker.

Covers:
  * linking handcrafted AArch64 ET_REL objects into static ET_EXEC and static
    PIE ET_DYN images (EM_AARCH64, ET_EXEC/ET_DYN, PT_LOAD, PT_DYNAMIC);
  * AArch64 RELA relocations: ADRP/ADD page+low12, LDST64 low12, ABS64 data
    pointer (with self-relocating PIE startup), JUMP26/CALL26 branches,
    ADR_GOT_PAGE/LD64_GOT_LO12_NC GOT slots and forced PLT stubs;
  * deterministic byte-identical rebuilds;
  * merged relocatable ET_REL output round-tripping back to an executable;
  * mixed x86-64/AArch64 inputs rejected with a structured diagnostic;
  * linking objects emitted by the direct_arm64 backend (via build/lang when
    available) and executing them under qemu-aarch64-static.
"""
from __future__ import annotations

import os
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SRC = ROOT / "src"
HARNESS = ROOT / "tests" / "build" / "link_pipeline_harness.c"
CFLAGS = [
    "-std=c11", f"-I{SRC}", "-D_POSIX_C_SOURCE=200809L",
    "-D_DEFAULT_SOURCE=1", "-Wall", "-Wextra", "-Wpedantic", "-Wshadow",
    "-Wconversion", "-Wcast-qual", "-Wstrict-prototypes",
    "-Wmissing-prototypes", "-Wvla", "-Wformat=2", "-fno-common",
    "-Werror=implicit-function-declaration", "-Werror",
]
ET_REL = 1
ET_EXEC = 2
ET_DYN = 3
EM_X86_64 = 62
EM_AARCH64 = 183
PT_LOAD = 1
PT_DYNAMIC = 2
SHT_PROGBITS = 1
SHT_SYMTAB = 2
SHT_STRTAB = 3
SHT_RELA = 4
SHT_NOBITS = 8
SHF_WRITE = 1
SHF_ALLOC = 2
SHF_EXECINSTR = 4

R_AARCH64_ABS64 = 257
R_AARCH64_ADR_PREL_PG_HI21 = 275
R_AARCH64_ADD_ABS_LO12_NC = 277
R_AARCH64_LDST64_ABS_LO12_NC = 286
R_AARCH64_JUMP26 = 282
R_AARCH64_CALL26 = 283
R_AARCH64_ADR_GOT_PAGE = 311
R_AARCH64_LD64_GOT_LO12_NC = 312
R_AARCH64_MOVW_UABS_G0 = 263
R_AARCH64_GLOB_DAT = 1025
R_AARCH64_JUMP_SLOT = 1026
R_AARCH64_RELATIVE = 1027
SHT_HASH = 5
SHT_DYNAMIC = 6
SHT_DYNSYM = 11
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
PT_INTERP = 3


def fail(msg):
    raise AssertionError(msg)


def run(cmd, timeout=10):
    return subprocess.run([str(c) for c in cmd], capture_output=True,
                          text=True, timeout=timeout)


def compile_harness(tmp: Path) -> Path:
    cc = os.environ.get("CC", "cc")
    out = tmp / "link_pipeline_harness"
    cmd = [cc, *CFLAGS, str(SRC / "build" / "link_pipeline.c"),
           str(SRC / "backend" / "elf_exec.c"),
           str(SRC / "backend" / "size_pass.c"), str(HARNESS),
           "-o", str(out)]
    res = run(cmd, timeout=60)
    if res.returncode != 0:
        print(res.stdout)
        print(res.stderr)
        fail("harness compilation failed (warnings are errors)")
    if res.stderr.strip():
        fail(f"compiler emitted warnings:\n{res.stderr}")
    print("strict-warning linker harness build: OK")
    return out


class Arm64Obj:
    def __init__(self, machine=EM_AARCH64):
        self.machine = machine
        self.text = b""
        self.rodata = b""
        self.data = b""
        self.bss = 0
        self.symbols = []
        self.relocs = []

    def sym(self, name, sec, value=0, size=0, bind="global",
            typ="notype"):
        self.symbols.append(dict(name=name, sec=sec, value=value, size=size,
                                 bind=bind, type=typ))

    def reloc(self, target, offset, symbol, rtype, addend=0):
        self.relocs.append((target, offset, symbol, rtype, addend))

    def build(self) -> bytes:
        sec_defs = [
            (".text", SHT_PROGBITS, SHF_ALLOC | SHF_EXECINSTR, self.text, 16),
            (".rodata", SHT_PROGBITS, SHF_ALLOC, self.rodata, 8),
            (".data", SHT_PROGBITS, SHF_ALLOC | SHF_WRITE, self.data, 8),
            (".bss", SHT_NOBITS, SHF_ALLOC | SHF_WRITE, b"", 16),
        ]
        sec_index = {name: i + 1 for i, (name, *_) in enumerate(sec_defs)}
        blob = bytearray(b"\0" * 64)
        sec_off = {}
        for name, typ, _flags, body, align in sec_defs:
            pad = (-len(blob)) % align
            blob.extend(b"\0" * pad)
            sec_off[name] = len(blob)
            if typ != SHT_NOBITS:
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
        typev = {"notype": 0, "object": 1, "func": 2, "section": 3}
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
            size = self.bss if name == ".bss" else len(body)
            shdrs.append(struct.pack(
                "<IIQQQQIIQQ", names[name], typ, flags, 0, sec_off[name],
                size, 0, 0, align, 0))
        symtab_idx, strtab_idx, shstr_idx = 5, 6, 7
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
    if data[4] != 2 or data[5] != 1 or data[6] != 1:
        fail("expected ELF64 little-endian v1")
    fields = struct.unpack_from("<HHIQQQIHHHHHH", data, 16)
    (e_type, e_machine, _ver, e_entry, e_phoff, e_shoff, _flags, _ehsize,
     phentsize, phnum, shentsize, shnum, shstrndx) = fields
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


def parse_dynamic_arm64(data: bytes):
    info = parse_elf(data)
    secs = info["sections"]
    by_name = {sh["name"]: sh for sh in secs}
    dynsym = []
    for sh in secs:
        if sh["type"] != SHT_DYNSYM:
            continue
        strsh = secs[sh["link"]]
        strtab = data[strsh["offset"]:strsh["offset"] + strsh["size"]]
        for i in range(sh["size"] // 24):
            off = sh["offset"] + i * 24
            name_off, sinfo, _other, shndx, value, size = \
                struct.unpack_from("<IBBHQQ", data, off)
            end = strtab.find(b"\0", name_off)
            nm = strtab[name_off:end].decode("latin1") if end >= 0 else ""
            dynsym.append(dict(name=nm, bind=sinfo >> 4, type=sinfo & 0xf,
                               shndx=shndx, value=value, size=size))
    tags = {}
    needed = []
    dynsh = by_name.get(".dynamic")
    dynstr = by_name.get(".dynstr")
    if dynsh is not None:
        dstr = data[dynstr["offset"]:dynstr["offset"] + dynstr["size"]] \
            if dynstr is not None else b""
        for i in range(dynsh["size"] // 16):
            tag, val = struct.unpack_from("<QQ", data,
                                          dynsh["offset"] + i * 16)
            if tag not in tags:
                tags[tag] = val
            if tag == DT_NEEDED and val < len(dstr):
                end = dstr.find(b"\0", val)
                needed.append(dstr[val:end].decode("latin1"))
            if tag == DT_NULL:
                break
    relas = {}
    for nm in (".rela.dyn", ".rela.plt"):
        sh = by_name.get(nm)
        entries = []
        if sh is not None:
            for i in range(sh["size"] // 24):
                off, rinfo, addend = struct.unpack_from(
                    "<QQq", data, sh["offset"] + i * 24)
                entries.append(dict(offset=off, type=rinfo & 0xffffffff,
                                    sym=rinfo >> 32, addend=addend))
        relas[nm] = entries
    return dict(info=info, sections=secs, by_name=by_name, dynsym=dynsym,
                dynsym_by_name={e["name"]: e for e in dynsym if e["name"]},
                tags=tags, needed=needed, relas=relas)


def check_arm64_dyn_common(parsed, etype):
    info = parsed["info"]
    if info["machine"] != EM_AARCH64 or info["type"] != etype:
        fail(f"bad AArch64 dynamic header: {info}")
    loads = [p for p in info["phdrs"] if p["type"] == PT_LOAD]
    if len(loads) < 2:
        fail("dynamic output needs RX/RW PT_LOAD segments")
    for p in loads:
        if (p["flags"] & 2) and (p["flags"] & 1):
            fail("dynamic output has RWX PT_LOAD")
    if not any(p["type"] == PT_DYNAMIC for p in info["phdrs"]):
        fail("dynamic output missing PT_DYNAMIC")
    if not any(p["type"] == 0x6474e551 and not (p["flags"] & 1)
               for p in info["phdrs"]):
        fail("dynamic output missing non-exec PT_GNU_STACK")
    for sec in (".text", ".plt", ".rodata", ".dynsym", ".dynstr", ".hash",
                ".rela.dyn", ".rela.plt", ".data", ".got", ".got.plt",
                ".dynamic", ".bss"):
        if sec not in parsed["by_name"]:
            fail(f"missing section {sec}")
    tags = parsed["tags"]
    for tag in (DT_HASH, DT_STRTAB, DT_SYMTAB, DT_STRSZ, DT_SYMENT):
        if tag not in tags:
            fail(f"missing dynamic tag {tag}")
    for tag, secname in ((DT_HASH, ".hash"), (DT_STRTAB, ".dynstr"),
                         (DT_SYMTAB, ".dynsym")):
        if tags[tag] != parsed["by_name"][secname]["addr"]:
            fail(f"dynamic tag {tag} mismatch for {secname}")
    if tags.get(DT_STRTAB) is None:
        fail("missing strtab")
    if parsed["dynsym"] and parsed["dynsym"][0]["name"] != "":
        fail("bad null dynsym entry")
    hsh = parsed["by_name"][".hash"]
    raw = parsed["info"]["data"]
    vals = struct.unpack_from(f"<{hsh['size'] // 4}I", raw, hsh["offset"])
    nbucket, nchain = vals[0], vals[1]
    if 2 + nbucket + nchain != len(vals):
        fail("AArch64 .hash size mismatch")
    if nchain != len(parsed["dynsym"]):
        fail("AArch64 .hash nchain mismatch")
    buckets = vals[2:2 + nbucket]
    chains = vals[2 + nbucket:]

    def arm_elf_hash(name):
        h = 0
        for b in name.encode("latin1"):
            h = ((h << 4) + b) & 0xFFFFFFFF
            g = h & 0xF0000000
            if g:
                h ^= g >> 24
            h &= ~g & 0xFFFFFFFF
        return h
    for i in range(1, len(parsed["dynsym"])):
        nm = parsed["dynsym"][i]["name"]
        if not nm:
            continue
        cur = buckets[arm_elf_hash(nm) % nbucket]
        found = False
        steps = 0
        while cur != 0:
            if cur == i:
                found = True
                break
            cur = chains[cur]
            steps += 1
            if steps > nchain:
                break
        if not found:
            fail(f"AArch64 dynsym {nm} not reachable via .hash")




def check_readelf(path: Path, needles):
    if not shutil.which("readelf"):
        return
    res = run(["readelf", "-h", "-l", "-S", "-d", "-r", "-s", path])
    if res.returncode != 0:
        fail(f"readelf failed for {path.name}: {res.stderr}")
    for needle in needles:
        if needle not in res.stdout:
            fail(f"readelf output missing {needle!r} for {path.name}")


def run_qemu(qemu, path, expected_rc):
    res = subprocess.run([str(qemu), str(path)], capture_output=True,
                         timeout=5)
    if res.returncode != expected_rc:
        fail(f"{Path(path).name}: exit {res.returncode}, expected "
             f"{expected_rc} (stdout={res.stdout!r}, stderr={res.stderr!r})")


def main() -> int:
    with tempfile.TemporaryDirectory() as td:
        tmp = Path(td)
        harness = compile_harness(tmp)
        qemu = shutil.which("qemu-aarch64-static") or \
            shutil.which("qemu-aarch64")

        def link_bin(out, kind, flags, objs, expect=0):
            args = [harness, f"link-{kind}", out, "0", str(flags),
                    "auto", "-", *objs]
            res = run(args, timeout=10)
            if expect is not None and res.returncode != expect:
                fail(f"link {' '.join(map(str, objs))} failed "
                     f"({res.returncode}): {res.stderr}")
            return res

        def write_obj(name, obj):
            path = tmp / name
            path.write_bytes(obj.build())
            return path

        # 1. Static ET_EXEC: minimal main returning 42.
        text42 = struct.pack("<II", 0xD2800540, 0xD65F03C0)
        o42 = Arm64Obj()
        o42.text = text42
        o42.sym("main", "text", 0, 8, "global", "func")
        p42 = write_obj("ret42.o", o42)
        exe42 = tmp / "ret42.exe"
        link_bin(exe42, "exe", 0, [p42])
        hdr = parse_elf(exe42.read_bytes())
        if hdr["machine"] != EM_AARCH64 or hdr["type"] != ET_EXEC:
            fail(f"bad static executable header: {hdr}")
        if hdr["entry"] == 0 or not any(p["type"] == PT_LOAD and
                                        p["flags"] & 1 for p in hdr["phdrs"]):
            fail("static ARM64 executable lacks executable PT_LOAD")
        # Determinism.
        exe42b = tmp / "ret42b.exe"
        link_bin(exe42b, "exe", 0, [p42])
        if exe42.read_bytes() != exe42b.read_bytes():
            fail("ARM64 static executable rebuild is not deterministic")
        if qemu:
            run_qemu(qemu, exe42, 42)
        print("ARM64 static ET_EXEC relocations/layout: OK")

        # 2. ADRP+ADD data pointer, ABS64 data relocation, static PIE.
        # main: adrp x9,slot; add x9,x9,#lo; ldr x0,[x9]; ldr w0,[x0]; ret
        oabs = Arm64Obj()
        oabs.text = struct.pack("<IIIII", 0x90000009, 0x91000129,
                                0xF9400120, 0xB9400000, 0xD65F03C0)
        oabs.data = struct.pack("<QI", 0, 42)
        oabs.sym("main", "text", 0, 20, "global", "func")
        oabs.sym("slot", "data", 0, 8, "local", "object")
        oabs.sym("target", "data", 8, 4, "local", "object")
        oabs.reloc("text", 0, "slot", R_AARCH64_ADR_PREL_PG_HI21)
        oabs.reloc("text", 4, "slot", R_AARCH64_ADD_ABS_LO12_NC)
        oabs.reloc("data", 0, "target", R_AARCH64_ABS64)
        pabs = write_obj("abs.o", oabs)
        for kind, etype in (("exe", ET_EXEC), ("pie", ET_DYN)):
            out = tmp / f"abs.{kind}"
            link_bin(out, kind, 0, [pabs])
            hdr = parse_elf(out.read_bytes())
            if hdr["machine"] != EM_AARCH64 or hdr["type"] != etype:
                fail(f"bad ARM64 {kind} header: {hdr}")
            if kind == "pie":
                if not any(p["type"] == PT_DYNAMIC for p in hdr["phdrs"]):
                    fail("ARM64 static PIE lacks PT_DYNAMIC")
            if qemu:
                run_qemu(qemu, out, 42)
        print("ARM64 ADRP/ADD + ABS64 static ET_EXEC/PIE: OK")

        # 3. ADRP/ADD + store/load in writable BSS.
        obss = Arm64Obj()
        obss.text = struct.pack(
            "<IIIIII", 0x90000009, 0x91000129, 0x528000EA, 0xB900012A,
            0xB9400120, 0xD65F03C0)
        obss.bss = 8
        obss.sym("main", "text", 0, 24, "global", "func")
        obss.sym("var", "bss", 0, 4, "global", "object")
        obss.reloc("text", 0, "var", R_AARCH64_ADR_PREL_PG_HI21)
        obss.reloc("text", 4, "var", R_AARCH64_ADD_ABS_LO12_NC)
        pbss = write_obj("bss.o", obss)
        for kind in ("exe", "pie"):
            out = tmp / f"bss.{kind}"
            link_bin(out, kind, 0, [pbss])
            if qemu:
                run_qemu(qemu, out, 7)
        print("ARM64 BSS data relocations: OK")

        # 4. GOT relocations (ADR_GOT_PAGE + LD64_GOT_LO12_NC) and LDST64.
        ogot = Arm64Obj()
        ogot.text = struct.pack("<IIII", 0x90000009, 0xF9400129,
                                0xB9400120, 0xD65F03C0)
        ogot.data = struct.pack("<I", 99)
        ogot.sym("main", "text", 0, 16, "global", "func")
        ogot.sym("target", "data", 0, 4, "global", "object")
        ogot.reloc("text", 0, "target", R_AARCH64_ADR_GOT_PAGE)
        ogot.reloc("text", 4, "target", R_AARCH64_LD64_GOT_LO12_NC)
        pgot = write_obj("got.o", ogot)
        for kind in ("exe", "pie"):
            out = tmp / f"got.{kind}"
            link_bin(out, kind, 0, [pgot])
            if qemu:
                run_qemu(qemu, out, 99)
        print("ARM64 GOT relocations: OK")

        # 5. JUMP26/CALL26 branches and forced PLT stubs.
        ojmp = Arm64Obj()
        ojmp.text = struct.pack("<III", 0x14000000, 0xD28000A0,
                                0xD65F03C0)
        ojmp.sym("main", "text", 0, 4, "global", "func")
        ojmp.sym("helper", "text", 4, 8, "global", "func")
        ojmp.reloc("text", 0, "helper", R_AARCH64_JUMP26)
        pjmp = write_obj("jump.o", ojmp)
        ocall = Arm64Obj()
        ocall.text = struct.pack("<IIIIII", 0xA9BF7BFD, 0x94000000,
                                 0xA8C17BFD, 0xD65F03C0, 0xD28000A0,
                                 0xD65F03C0)
        ocall.sym("main", "text", 0, 16, "global", "func")
        ocall.sym("helper", "text", 16, 8, "global", "func")
        ocall.reloc("text", 4, "helper", R_AARCH64_CALL26)
        pcall = write_obj("call.o", ocall)
        for kind in ("exe", "pie"):
            for flags in (0, 1):  # 1 = FORCE_PLT
                for obj, label in ((pjmp, "jump"), (pcall, "call")):
                    out = tmp / f"{label}.{kind}.{flags}"
                    link_bin(out, kind, flags, [obj])
                    if qemu:
                        run_qemu(qemu, out, 5)
        print("ARM64 JUMP26/CALL26 and forced PLT: OK")

        # 6. Relocatable ARM64 output round-trips back to an executable.
        rel = tmp / "merged.o"
        res = run([harness, "link-rel", rel, p42], timeout=10)
        if res.returncode != 0:
            fail(f"ARM64 relocatable link failed: {res.stderr}")
        if parse_elf(rel.read_bytes())["machine"] != EM_AARCH64:
            fail("ARM64 relocatable output has wrong e_machine")
        exe_rt = tmp / "rt.exe"
        link_bin(exe_rt, "exe", 0, [rel])
        if qemu:
            run_qemu(qemu, exe_rt, 42)
        print("ARM64 relocatable output round-trip: OK")

        # 7. Mixed machine inputs are rejected.
        ox86 = Arm64Obj(machine=EM_X86_64)
        ox86.text = b"\xc3"
        ox86.sym("main", "text", 0, 1, "global", "func")
        px86 = write_obj("x86.o", ox86)
        res = run([harness, "diag", "exe", "0", "0", "auto", "-", p42,
                   px86], timeout=10)
        if "cannot mix x86-64 and AArch64" not in res.stdout:
            fail(f"mixed-machine link did not report diagnostic: "
                 f"{res.stdout}\n{res.stderr}")
        print("ARM64 mixed-machine diagnostic: OK")

        # 7b. AArch64 shared library (--shared): dynsym/dynstr/hash,
        # GOT/PLT, RELATIVE/GLOB_DAT/JUMP_SLOT/ABS64, DT_NEEDED.
        so = Arm64Obj()
        so.text = (struct.pack("<II", 0x52800540, 0xD65F03C0) +
                   struct.pack("<II", 0x94000000, 0xD65F03C0) +
                   struct.pack("<IIII", 0x90000009, 0xF9400129,
                               0xB9400120, 0xD65F03C0))
        so.data = struct.pack("<QQ", 0, 0)
        so.sym("foo", "text", 0, 8, "global", "func")
        so.sym("call_ext", "text", 8, 8, "global", "func")
        so.sym("get_value", "text", 16, 16, "global", "func")
        so.sym("handler", "data", 0, 8, "global", "object")
        so.sym("extptr", "data", 8, 8, "global", "object")
        so.sym("ext", "undef", 0, 0, "global", "func")
        so.sym("value", "undef", 0, 0, "global", "object")
        so.reloc("text", 8, "ext", R_AARCH64_CALL26)
        so.reloc("text", 16, "value", R_AARCH64_ADR_GOT_PAGE)
        so.reloc("text", 20, "value", R_AARCH64_LD64_GOT_LO12_NC)
        so.reloc("data", 0, "foo", R_AARCH64_ABS64)
        so.reloc("data", 8, "ext", R_AARCH64_ABS64)
        so_o = write_obj("arm_lib.o", so)
        so_so = tmp / "libarm.so"
        res = run([harness, "link-shared", so_so, "--needed", "libm.so.6",
                   so_o], timeout=10)
        if res.returncode != 0:
            fail(f"AArch64 shared link failed: {res.stderr}")
        sp = parse_dynamic_arm64(so_so.read_bytes())
        check_arm64_dyn_common(sp, ET_DYN)
        if sp["info"]["entry"] != 0:
            fail("AArch64 shared object entry must be 0")
        if any(p["type"] == PT_INTERP for p in sp["info"]["phdrs"]):
            fail("AArch64 shared object must not have PT_INTERP")
        if sp["needed"] != ["libm.so.6"]:
            fail(f"bad AArch64 shared DT_NEEDED: {sp['needed']}")
        if sp["dynsym_by_name"].get("foo", {}).get("shndx", 0) == 0:
            fail("foo not exported defined in AArch64 dynsym")
        for name in ("ext", "value"):
            e = sp["dynsym_by_name"].get(name)
            if e is None or e["shndx"] != 0:
                fail(f"missing undefined AArch64 dynsym {name}")
        rdyn = sp["relas"][".rela.dyn"]
        rplt = sp["relas"][".rela.plt"]
        counts = {}
        for r in rdyn:
            counts[r["type"]] = counts.get(r["type"], 0) + 1
        if counts.get(R_AARCH64_RELATIVE) != 1 or \
                counts.get(R_AARCH64_GLOB_DAT) != 1 or \
                counts.get(R_AARCH64_ABS64) != 1:
            fail(f"unexpected AArch64 .rela.dyn: {rdyn}")
        if len(rplt) != 1 or rplt[0]["type"] != R_AARCH64_JUMP_SLOT:
            fail(f"unexpected AArch64 .rela.plt: {rplt}")
        if sp["dynsym"][rplt[0]["sym"]]["name"] != "ext":
            fail("AArch64 JUMP_SLOT symbol is not ext")
        for r in rdyn:
            nm = sp["dynsym"][r["sym"]]["name"] if r["sym"] else ""
            if r["type"] == R_AARCH64_GLOB_DAT and nm != "value":
                fail("AArch64 GLOB_DAT symbol is not value")
            if r["type"] == R_AARCH64_ABS64 and nm != "ext":
                fail("AArch64 ABS64 symbol is not ext")
        if sp["tags"].get(DT_RELACOUNT) != 1:
            fail("AArch64 DT_RELACOUNT mismatch")
        if sp["tags"].get(DT_PLTREL) != 7:
            fail("AArch64 DT_PLTREL is not DT_RELA")
        if sp["tags"].get(DT_JMPREL) != \
                sp["by_name"][".rela.plt"]["addr"]:
            fail("AArch64 DT_JMPREL mismatch")
        check_readelf(so_so, [
            "DYN (Shared object file)", "AArch64", "R_AARCH64_RELATIV",
            "R_AARCH64_GLOB_DA", "R_AARCH64_JUMP_SL",
            "R_AARCH64_ABS64", "libm.so.6", ".dynsym", ".rela.plt"])
        so_so2 = tmp / "libarm2.so"
        res = run([harness, "link-shared", so_so2, "--needed", "libm.so.6",
                   so_o], timeout=10)
        if res.returncode != 0 or so_so2.read_bytes() != so_so.read_bytes():
            fail("AArch64 shared output is not deterministic")
        # AArch64 .so positional input: parsed as a shared dependency.
        with_so = tmp / "libarm_dep.so"
        res = run([harness, "link-shared", with_so, so_o, so_so],
                  timeout=10)
        if res.returncode != 0:
            fail(f"AArch64 shared input link failed: {res.stderr}")
        sp2 = parse_dynamic_arm64(with_so.read_bytes())
        if "libarm.so" not in sp2["needed"]:
            fail(f"AArch64 shared input not in DT_NEEDED: {sp2['needed']}")
        print("ARM64 --shared ET_DYN output/dyn tables/PLT/GOT: OK")

        # 7c. AArch64 dynamic executable (--dynamic): PT_INTERP, DT_NEEDED,
        # generated startup calling main/exit, PLT/GOT relocations.
        de = Arm64Obj()
        de.text = struct.pack("<IIIIIII",
                              0xA9BF7BFD, 0x94000000, 0xA8C17BFD,
                              0x90000009, 0xF9400129, 0xB9400120,
                              0xD65F03C0)
        de.sym("main", "text", 0, 28, "global", "func")
        de.sym("ext", "undef", 0, 0, "global", "func")
        de.sym("gvar", "undef", 0, 0, "global", "object")
        de.reloc("text", 4, "ext", R_AARCH64_CALL26)
        de.reloc("text", 12, "gvar", R_AARCH64_ADR_GOT_PAGE)
        de.reloc("text", 16, "gvar", R_AARCH64_LD64_GOT_LO12_NC)
        de_o = write_obj("arm_dyn_main.o", de)
        de_exe = tmp / "arm_dyn.exe"
        res = run([harness, "link-dynamic", de_exe, "--needed", "libc.so.6",
                   de_o], timeout=10)
        if res.returncode != 0:
            fail(f"AArch64 dynamic link failed: {res.stderr}")
        dp = parse_dynamic_arm64(de_exe.read_bytes())
        check_arm64_dyn_common(dp, ET_EXEC)
        interp = [p for p in dp["info"]["phdrs"] if p["type"] == PT_INTERP]
        if len(interp) != 1:
            fail("AArch64 dynamic executable missing PT_INTERP")
        raw = de_exe.read_bytes()
        interp_bytes = raw[interp[0]["offset"]:
                           interp[0]["offset"] + interp[0]["filesz"]]
        if interp_bytes != b"/lib/ld-linux-aarch64.so.1\0":
            fail(f"bad AArch64 PT_INTERP: {interp_bytes!r}")
        if dp["needed"] != ["libc.so.6"]:
            fail(f"bad AArch64 dynamic DT_NEEDED: {dp['needed']}")
        for name in ("ext", "gvar", "exit"):
            e = dp["dynsym_by_name"].get(name)
            if e is None or e["shndx"] != 0:
                fail(f"missing undefined dynamic dynsym {name}")
        if dp["dynsym_by_name"].get("main", {}).get("shndx", 0) == 0:
            fail("main not defined in AArch64 dynamic dynsym")
        rdyn = dp["relas"][".rela.dyn"]
        rplt = dp["relas"][".rela.plt"]
        if len(rdyn) != 1 or rdyn[0]["type"] != R_AARCH64_GLOB_DAT:
            fail(f"unexpected AArch64 dynamic .rela.dyn: {rdyn}")
        if dp["dynsym"][rdyn[0]["sym"]]["name"] != "gvar":
            fail("AArch64 dynamic GLOB_DAT symbol is not gvar")
        plt_names = [dp["dynsym"][r["sym"]]["name"] for r in rplt
                     if r["type"] == R_AARCH64_JUMP_SLOT]
        if sorted(plt_names) != ["exit", "ext"]:
            fail(f"unexpected AArch64 dynamic JUMP_SLOTs: {plt_names}")
        text_sec = dp["by_name"][".text"]
        plt_sec = dp["by_name"][".plt"]
        if dp["info"]["entry"] != text_sec["addr"] + 32:
            fail("AArch64 dynamic startup entry offset mismatch")
        if plt_sec["size"] < 32:
            fail("AArch64 dynamic .plt too small")
        first_stub = struct.unpack_from("<I", raw, plt_sec["offset"])[0]
        if (first_stub & 0x9F000000) != 0x90000000 or \
                (first_stub & 0x1F) != 16:
            fail(f"bad AArch64 PLT stub opcode: {first_stub:#x}")
        check_readelf(de_exe, [
            "EXEC (Executable file)", "AArch64",
            "/lib/ld-linux-aarch64.so.1", "libc.so.6",
            "R_AARCH64_GLOB_DA", "R_AARCH64_JUMP_SL",
            "ext", "gvar", "exit"])
        de_custom = tmp / "arm_dyn_custom.exe"
        res = run([harness, "link-dynamic", de_custom,
                   "--dynamic-linker", "/custom/ld-aarch64.so.1",
                   "--needed", "libc.so.6", de_o], timeout=10)
        if res.returncode != 0:
            fail(f"AArch64 custom-linker link failed: {res.stderr}")
        dp2 = parse_dynamic_arm64(de_custom.read_bytes())
        ci = [p for p in dp2["info"]["phdrs"] if p["type"] == PT_INTERP][0]
        craw = de_custom.read_bytes()
        if craw[ci["offset"]:ci["offset"] + ci["filesz"]] != \
                b"/custom/ld-aarch64.so.1\0":
            fail("AArch64 custom --dynamic-linker not applied")
        res = run([harness, "link-dynamic", tmp / "arm_dyn2.exe",
                   "--needed", "libc.so.6", de_o], timeout=10)
        if res.returncode != 0 or \
                (tmp / "arm_dyn2.exe").read_bytes() != raw:
            fail("AArch64 dynamic output is not deterministic")
        print("ARM64 --dynamic executable PT_INTERP/DT_NEEDED/PLT/GOT: OK")

        # 7d. AArch64 --icf: identical function folding via size_pass with
        # relocation-aware ELF verification; executes correctly under qemu.
        dup_a = Arm64Obj()
        dup_a.text = struct.pack("<II", 0x528000E0, 0xD65F03C0)
        dup_a.sym("dup_a", "text", 0, 8, "global", "func")
        dup_b = Arm64Obj()
        dup_b.text = struct.pack("<II", 0x528000E0, 0xD65F03C0)
        dup_b.sym("dup_b", "text", 0, 8, "global", "func")
        imain = Arm64Obj()
        imain.text = struct.pack("<IIIIIII",
                                 0xA9BF7BFD, 0x94000000, 0x2A0003F3,
                                 0x94000000, 0x0B130000, 0xA8C17BFD,
                                 0xD65F03C0)
        imain.sym("main", "text", 0, 28, "global", "func")
        imain.sym("dup_a", "undef", 0, 0, "global", "func")
        imain.sym("dup_b", "undef", 0, 0, "global", "func")
        imain.reloc("text", 4, "dup_a", R_AARCH64_CALL26)
        imain.reloc("text", 12, "dup_b", R_AARCH64_CALL26)
        pa = write_obj("arm_dup_a.o", dup_a)
        pb = write_obj("arm_dup_b.o", dup_b)
        pm = write_obj("arm_icf_main.o", imain)
        plain = tmp / "arm_icf_plain.bin"
        folded = tmp / "arm_icf_folded.bin"
        folded_gc = tmp / "arm_icf_gc.bin"
        def link_icf(path, flags):
            res = run([harness, "link-exe", path, "3", str(flags),
                       "auto", "-", pm, pa, pb], timeout=10)
            if res.returncode != 0:
                fail(f"AArch64 ICF link failed: {res.stderr}")
        link_icf(plain, 0)
        link_icf(folded, 4)
        link_icf(folded_gc, 6)

        def text_size(path):
            return next(sh["size"] for sh in parse_elf(path.read_bytes())
                        ["sections"] if sh["name"] == ".text")
        if text_size(folded) >= text_size(plain):
            fail("AArch64 --icf did not fold identical functions")
        if text_size(folded_gc) > text_size(folded):
            fail("AArch64 --gc-sections --icf grew text")
        folded2 = tmp / "arm_icf_folded2.bin"
        link_icf(folded2, 4)
        if folded2.read_bytes() != folded.read_bytes():
            fail("AArch64 --icf output is not deterministic")
        if qemu:
            for path in (plain, folded, folded_gc):
                run_qemu(qemu, path, 14)
        print("ARM64 --icf identical function folding + qemu: OK")

        def section_size(path, name):
            return next(sh["size"] for sh in parse_elf(path.read_bytes())
                        ["sections"] if sh["name"] == name)

        def link_flags(kind, path, flags, objs):
            res = run([harness, f"link-{kind}", path, "3", str(flags),
                       "auto", "-", *objs], timeout=10)
            if res.returncode != 0:
                fail(f"AArch64 {kind} link with flags {flags} failed: "
                     f"{res.stderr}")

        # 7d2. AArch64 --icf folds identical read-only constants.
        cmain = Arm64Obj()
        cmain.text = struct.pack(
            "<IIIIIIII", 0x90000009, 0x91000129, 0xB9400120, 0x9000000A,
            0x9100014A, 0xB940014A, 0x0B0A0000, 0xD65F03C0)
        cmain.sym("main", "text", 0, 32, "global", "func")
        const_objs = []
        for idx, (name, page_off) in enumerate((("const_a", 0),
                                                ("const_b", 12))):
            cmain.sym(name, "undef", 0, 0, "global", "object")
            cmain.reloc("text", page_off, name, R_AARCH64_ADR_PREL_PG_HI21)
            cmain.reloc("text", page_off + 4, name,
                        R_AARCH64_ADD_ABS_LO12_NC)
            cobj = Arm64Obj()
            # Distinct code so that only the constants can fold.
            cobj.text = struct.pack("<II", 0x52800000 | ((idx + 1) << 5),
                                    0xD65F03C0)
            cobj.rodata = struct.pack("<Q", 21)
            cobj.sym(f"unused_{name}", "text", 0, 8, "global", "func")
            cobj.sym(name, "rodata", 0, 8, "global", "object")
            const_objs.append(write_obj(f"arm_{name}.o", cobj))
        const_objs.insert(0, write_obj("arm_const_main.o", cmain))
        const_plain = tmp / "arm_const_plain.bin"
        const_fold = tmp / "arm_const_fold.bin"
        link_flags("exe", const_plain, 0, const_objs)
        link_flags("exe", const_fold, 4, const_objs)
        if section_size(const_fold, ".rodata") >= \
                section_size(const_plain, ".rodata"):
            fail("AArch64 --icf did not fold identical constants")
        if qemu:
            for path in (const_plain, const_fold):
                run_qemu(qemu, path, 42)
        print("ARM64 --icf identical constant folding: OK")

        # 7d3. The generated startup calls __lang_rt_init without a
        # relocation: --gc-sections must keep it while dropping dead code
        # placed before it.
        gmain = Arm64Obj()
        gmain.text = struct.pack("<IIII", 0x90000009, 0x91000129,
                                 0xB9400120, 0xD65F03C0)
        gmain.bss = 8
        gmain.sym("main", "text", 0, 16, "global", "func")
        gmain.sym("var", "bss", 0, 4, "global", "object")
        gmain.reloc("text", 0, "var", R_AARCH64_ADR_PREL_PG_HI21)
        gmain.reloc("text", 4, "var", R_AARCH64_ADD_ABS_LO12_NC)
        gdead = Arm64Obj()
        gdead.text = struct.pack("<16I", *([0xD503201F] * 15), 0xD65F03C0)
        gdead.sym("dead", "text", 0, 64, "global", "func")
        ginit = Arm64Obj()
        ginit.text = struct.pack("<IIIII", 0x90000009, 0x91000129,
                                 0x528000EA, 0xB900012A, 0xD65F03C0)
        ginit.sym("__lang_rt_init", "text", 0, 20, "local", "func")
        ginit.sym("var", "undef", 0, 0, "global", "object")
        ginit.reloc("text", 0, "var", R_AARCH64_ADR_PREL_PG_HI21)
        ginit.reloc("text", 4, "var", R_AARCH64_ADD_ABS_LO12_NC)
        init_objs = [write_obj("arm_gc_main.o", gmain),
                     write_obj("arm_gc_dead.o", gdead),
                     write_obj("arm_gc_init.o", ginit)]
        init_code = struct.pack("<II", 0x528000EA, 0xB900012A)
        for kind in ("exe", "pie"):
            sizes = {}
            for flags in (0, 2, 6):
                out = tmp / f"arm_gc_init_{flags}.{kind}"
                link_flags(kind, out, flags, init_objs)
                sizes[flags] = section_size(out, ".text")
                if init_code not in out.read_bytes():
                    fail(f"AArch64 {kind} flags {flags} dropped "
                         "__lang_rt_init")
                if qemu:
                    run_qemu(qemu, out, 7)
            if sizes[2] >= sizes[0] or sizes[6] > sizes[2]:
                fail(f"AArch64 {kind} --gc-sections kept dead code: {sizes}")
        print("ARM64 --gc-sections keeps startup __lang_rt_init: OK")

        # 7e. AArch64 shared diagnostic: non-PIC MOVW absolute relocation.
        bad = Arm64Obj()
        bad.text = struct.pack("<II", 0xD2800000, 0xD65F03C0)
        bad.data = struct.pack("<Q", 0)
        bad.sym("main", "text", 0, 8, "global", "func")
        bad.sym("value", "data", 0, 8, "global", "object")
        bad.reloc("text", 0, "value", R_AARCH64_MOVW_UABS_G0)
        bad_o = write_obj("arm_bad_shared.o", bad)
        res = run([harness, "diag", "shared", "0", "0", "auto", "-",
                   bad_o], timeout=10)
        if "result -5" not in res.stdout or \
                "shared-compatible" not in res.stdout:
            fail(f"AArch64 shared MOVW diagnostic missing: "
                 f"{res.stdout}\n{res.stderr}")
        print("ARM64 shared non-PIC relocation diagnostic: OK")

        # 8. Link objects produced by the direct_arm64 backend when
        # build/lang is available (built by the gate before tests).
        lang = ROOT / "build" / "lang"
        if lang.exists() and os.access(lang, os.X_OK):
            src_file = tmp / "prog.lore"
            src_file.write_text(
                'extern "lang" fn print_i64(x: i64);\n'
                'extern "lang" fn print_nl();\n'
                'fn fib(n: i64) -> i64 {\n'
                '  if n < 2 { return n; }\n'
                '  return fib(n - 1) + fib(n - 2);\n'
                '}\n'
                'fn main() -> i32 {\n'
                '  print_i64(fib(10)); print_nl();\n'
                '  return 0;\n'
                '}\n')
            dobj = tmp / "prog.o"
            res = run([lang, "build", "--backend=arm64", "--emit=obj",
                       src_file, "-o", dobj], timeout=30)
            if res.returncode != 0:
                fail(f"direct_arm64 object build failed: {res.stderr}")
            for kind, etype in (("exe", ET_EXEC), ("pie", ET_DYN)):
                out = tmp / f"direct.{kind}"
                link_bin(out, kind, 0, [dobj])
                hdr = parse_elf(out.read_bytes())
                if hdr["machine"] != EM_AARCH64 or hdr["type"] != etype:
                    fail(f"bad direct_arm64 linked header: {hdr}")
                if qemu:
                    qres = subprocess.run([str(qemu), str(out)],
                                          capture_output=True, timeout=5)
                    if qres.returncode != 0 or qres.stdout != b"55\n":
                        fail(f"direct_arm64 {kind} run failed: rc="
                             f"{qres.returncode} out={qres.stdout!r} "
                             f"err={qres.stderr!r}")
            print("direct_arm64 object static/PIE link + qemu: OK")
            # Direct-object trap backtrace: the built-in linker startup must
            # call __lang_rt_init so BSS-held frame descriptors are ready.
            trap_src = tmp / "trap_prog.lore"
            trap_src.write_text(
                'fn inner(x: i32) -> i32 { return 100 / x; }\n'
                'fn middle(x: i32) -> i32 { return inner(x) + 1; }\n'
                'fn main() -> i32 { return middle(0); }\n')
            trap_obj = tmp / "trap_prog.o"
            res = run([lang, "build", "--backend=arm64", "--emit=obj",
                       trap_src, "-o", trap_obj], timeout=30)
            if res.returncode != 0:
                fail(f"direct_arm64 trap object build failed: {res.stderr}")
            trap_out = tmp / "trap_prog.exe"
            link_bin(trap_out, "exe", 0, [trap_obj])
            if qemu:
                qres = subprocess.run([str(qemu), str(trap_out)],
                                      capture_output=True, timeout=5)
                err = qres.stderr.decode("utf-8", "replace")
                if qres.returncode != 101 or \
                        "at inner (trap_prog.lore:" not in err or \
                        "at middle (trap_prog.lore:" not in err or \
                        "at main (trap_prog.lore:" not in err:
                    fail(f"direct_arm64 object trap backtrace failed: "
                         f"rc={qres.returncode} stderr={err!r}")
            print("direct_arm64 object trap backtrace + qemu: OK")
            # GC/ICF over real per-function/per-constant sections. Functions
            # push distinct frame descriptors, so only constants (such as the
            # repeated __lang_ffile_N file names) are expected to fold.
            sec_src = tmp / "sections_prog.lore"
            sec_src.write_text(
                'fn dup_a(x: i32) -> i32 { return x * 3 + 1; }\n'
                'fn dup_b(y: i32) -> i32 { return y * 3 + 1; }\n'
                'fn main() -> i32 {\n'
                '  print_str("sections"); print_nl();\n'
                '  print_i32(dup_a(4)); print_nl();\n'
                '  print_i32(dup_b(5)); print_nl();\n'
                '  return 0;\n'
                '}\n')
            sec_obj = tmp / "sections_prog.o"
            res = run([lang, "build", "--backend=arm64", "--emit=obj",
                       sec_src, "-o", sec_obj], timeout=30)
            if res.returncode != 0:
                fail(f"direct_arm64 sections build failed: {res.stderr}")
            names = {sh["name"] for sh in
                     parse_elf(sec_obj.read_bytes())["sections"]}
            for want in (".text.main", ".text.lang_fn_0_dup_a",
                         ".text.lang_fn_1_dup_b", ".text.__lang_rt_init",
                         ".rodata.lang_str_data_0"):
                if want not in names:
                    fail(f"direct_arm64 object missing {want}: {names}")
            for kind in ("exe", "pie"):
                outs = {}
                for flags in (0, 2, 4, 6):
                    out = tmp / f"sections_{flags}.{kind}"
                    link_flags(kind, out, flags, [sec_obj])
                    outs[flags] = out
                    again = tmp / f"sections_{flags}_again.{kind}"
                    link_flags(kind, again, flags, [sec_obj])
                    if out.read_bytes() != again.read_bytes():
                        fail(f"direct_arm64 {kind} flags {flags} link is "
                             "not deterministic")
                    if qemu:
                        qres = subprocess.run([str(qemu), str(out)],
                                              capture_output=True, timeout=5)
                        if qres.returncode != 0 or \
                                qres.stdout != b"sections\n13\n16\n":
                            fail(f"direct_arm64 {kind} flags {flags} run "
                                 f"failed: rc={qres.returncode} "
                                 f"out={qres.stdout!r} err={qres.stderr!r}")
                if section_size(outs[2], ".text") >= \
                        section_size(outs[0], ".text"):
                    fail(f"direct_arm64 {kind} --gc-sections kept unused "
                         "runtime helpers")
                if section_size(outs[4], ".rodata") >= \
                        section_size(outs[0], ".rodata"):
                    fail(f"direct_arm64 {kind} --icf did not fold constants")
            print("direct_arm64 per-section GC/ICF: OK")
        else:
            print("build/lang not built: skipping direct_arm64 link test")

        if not qemu:
            print("qemu-aarch64-static not found: execution checks skipped")
    print("ALL ARM64 LINKER TESTS PASSED")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except Exception as exc:  # noqa: BLE001
        print(f"FAIL: {exc}")
        sys.exit(1)
