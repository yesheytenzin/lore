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
    (e_type, e_machine, _ver, e_entry, e_phoff, _shoff, _flags, _ehsize,
     phentsize, phnum, _shentsize, _shnum, _shstrndx) = fields
    phdrs = []
    for i in range(phnum):
        vals = struct.unpack_from("<IIQQQQQQ", data,
                                  e_phoff + i * phentsize)
        phdrs.append(dict(type=vals[0], flags=vals[1], offset=vals[2],
                          vaddr=vals[3], filesz=vals[5], memsz=vals[6],
                          align=vals[7]))
    return dict(type=e_type, machine=e_machine, entry=e_entry, phdrs=phdrs)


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
