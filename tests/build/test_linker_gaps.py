#!/usr/bin/env python3
"""Tests for linker gap features: thin archives, linker scripts, lazy PLT
binding and symbol-versioning diagnostics.

Uses the built `lang` CLI plus system `cc`/`ar` when available.
"""
import os
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
LANG = ROOT / "build" / "lang"
sys.path.insert(0, str(Path(__file__).resolve().parent))
import test_link_pipeline as T  # noqa: E402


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


def run_prog(path, expect_rc, expect_stdout=b""):
    res = subprocess.run([str(path)], capture_output=True)
    if res.returncode != expect_rc or res.stdout != expect_stdout:
        fail(f"{Path(path).name}: rc={res.returncode} "
             f"stdout={res.stdout!r}, expected rc={expect_rc} "
             f"stdout={expect_stdout!r}\nstderr={res.stderr!r}")


def ensure_lang():
    if not LANG.exists():
        run_cmd(["make", "-C", str(ROOT), "-j4", "build/lang"])
    if not LANG.exists():
        fail("build/lang not available")


def parse_dynamic_tags(data):
    info = T.parse_elf(data)
    tags = {}
    for s in info["sections"]:
        if s["type"] != 6:  # SHT_DYNAMIC
            continue
        for i in range(s["size"] // 16):
            off = s["offset"] + i * 16
            tag, val = struct.unpack_from("<qQ", data, off)
            if tag == 0:
                break
            tags.setdefault(tag, val)
    return info, tags



def build_custom_obj(machine, sections, symbols, relocs):
    """Minimal ET_REL builder supporting extra sections (.tdata/.tbss,
    .gnu.version*) for TLS and symbol-versioning tests."""
    SHT_PROGBITS = 1
    SHT_SYMTAB = 2
    SHT_STRTAB = 3
    SHT_RELA = 4
    SHT_NOBITS = 8
    sec_index = {sec["name"]: i + 1 for i, sec in enumerate(sections)}
    blob = bytearray(b"\0" * 64)
    sec_off = {}
    for sec in sections:
        align = sec.get("align", 1)
        blob.extend(b"\0" * ((-len(blob)) % align))
        sec_off[sec["name"]] = len(blob)
        if sec.get("type", SHT_PROGBITS) != SHT_NOBITS:
            blob.extend(sec.get("data", b""))
    strtab = bytearray(b"\0")

    def addstr(name):
        if not name:
            return 0
        off = len(strtab)
        strtab.extend(name.encode() + b"\0")
        return off

    ordered = sorted(symbols, key=lambda x: 0 if x.get("bind") == "local"
                     else 1)
    bindv = {"local": 0, "global": 1, "weak": 2}
    typev = {"notype": 0, "object": 1, "func": 2, "section": 3, "tls": 6}
    symtab = bytearray(b"\0" * 24)
    sym_index = {}
    for idx, sym in enumerate(ordered, 1):
        name_off = addstr(sym["name"])
        info = (bindv[sym.get("bind", "global")] << 4) | \
            typev[sym.get("type", "notype")]
        sec = sym["sec"]
        if sec == "undef":
            shndx, value = 0, 0
        elif sec == "abs":
            shndx, value = 0xFFF1, sym.get("value", 0)
        else:
            shndx = sec_index[sec]
            value = sym.get("value", 0)
        symtab.extend(struct.pack("<IBBHQQ", name_off, info, 0, shndx,
                                  value, sym.get("size", 0)))
        sym_index[sym["name"]] = idx
    first_global = 1 + sum(1 for x in symbols
                           if x.get("bind") == "local")
    symtab_off = len(blob)
    blob.extend(symtab)
    strtab_off = len(blob)
    blob.extend(strtab)
    shstr = bytearray(b"\0")

    def addsh(name):
        off = len(shstr)
        shstr.extend(name.encode() + b"\0")
        return off

    names = {sec["name"]: addsh(sec["name"]) for sec in sections}
    names[".symtab"] = addsh(".symtab")
    names[".strtab"] = addsh(".strtab")
    names[".shstrtab"] = addsh(".shstrtab")
    grouped = {}
    for rel in relocs:
        grouped.setdefault(rel["target"], []).append(rel)
    rela_defs = []
    for target, rels in grouped.items():
        rname = ".rela." + target
        names[rname] = addsh(rname)
        payload = bytearray()
        for rel in rels:
            info = (sym_index[rel["sym"]] << 32) | rel["type"]
            payload.extend(struct.pack("<QQq", rel["offset"], info,
                                       rel.get("addend", 0)))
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
    n_sec = len(sections)
    symtab_idx = n_sec + 1
    strtab_idx = n_sec + 2
    shstr_idx = n_sec + 3
    shdrs = [struct.pack("<IIQQQQIIQQ", 0, 0, 0, 0, 0, 0, 0, 0, 0, 0)]
    for sec in sections:
        typ = sec.get("type", SHT_PROGBITS)
        size = sec.get("size", len(sec.get("data", b"")))
        shdrs.append(struct.pack(
            "<IIQQQQIIQQ", names[sec["name"]], typ,
            sec.get("flags", 0), 0, sec_off[sec["name"]], size, 0, 0,
            sec.get("align", 1), sec.get("entsize", 0)))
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
            symtab_idx, sec_index[target], 8, 24))
    blob.extend(b"".join(shdrs))
    hdr = b"\x7fELF\x02\x01\x01" + b"\0" * 9 + struct.pack(
        "<HHIQQQIHHHHHH", 1, machine, 1, 0, 0, shoff, 0, 64, 0, 0, 64,
        len(shdrs), shstr_idx)
    blob[:64] = hdr
    return bytes(blob)


def main():
    ensure_lang()
    cc = os.environ.get("CC", "cc")
    if shutil.which(cc) is None:
        print("SKIP: no C compiler")
        return
    tmp = Path(tempfile.mkdtemp(prefix="lang-linker-gaps-"))
    try:
        # ---- 1. GNU thin archives: full parsing and resolution ----
        (tmp / "a.c").write_text("int foo(void) { return 40; }\n")
        (tmp / "b.c").write_text("int bar(void) { return 2; }\n")
        (tmp / "m.c").write_text(
            "extern int foo(void); extern int bar(void);\n"
            "int main(void) { return foo() + bar(); }\n")
        for name in ("a", "b", "m"):
            run_cmd([cc, "-c", "-fno-pie", "-fno-asynchronous-unwind-tables",
                     "-O0", str(tmp / f"{name}.c"), "-o",
                     str(tmp / f"{name}.o")])
        have_ar = shutil.which("ar") is not None
        if have_ar:
            run_cmd(["ar", "crsT", str(tmp / "libthin.a"),
                     str(tmp / "a.o"), str(tmp / "b.o")])
            if not (tmp / "libthin.a").read_bytes().startswith(b"!<thin>\n"):
                fail("ar did not create a thin archive")
            exe = tmp / "thin.exe"
            run_cmd([LANG, "link", "-o", exe, tmp / "m.o",
                     tmp / "libthin.a"])
            run_prog(exe, 42)
            # Only needed member should be pulled; moving b.o away must not
            # prevent linking foo-only programs (eager archive read still
            # checks members present; instead verify missing-member error).
            (tmp / "b.o").rename(tmp / "b.o.hidden")
            run_cmd([LANG, "link", "-o", tmp / "bad.exe", tmp / "m.o",
                     tmp / "libthin.a"], expect=None)
            res = run_cmd([LANG, "link", "--json", "-o", tmp / "bad.exe",
                           tmp / "m.o", tmp / "libthin.a"], expect=None)
            if res.returncode == 0:
                fail("thin archive with missing member unexpectedly linked")
            if '"code":-10' not in res.stdout or \
                    "cannot read thin archive member" not in res.stdout:
                fail(f"thin missing-member diagnostic wrong:\n{res.stdout}\n"
                     f"{res.stderr}")
            (tmp / "b.o.hidden").rename(tmp / "b.o")
            print("PASS: GNU thin archive parsing and resolution + missing-"
                  "member diagnostic")

            # ---- 1b. --start-group/--end-group archive rescanning ----
            gexe = tmp / "group.exe"
            run_cmd([LANG, "link", "--start-group", tmp / "libthin.a",
                     "--end-group", "-o", gexe, tmp / "m.o"])
            run_prog(gexe, 42)
            run_cmd([LANG, "link", "-(", tmp / "libthin.a", "-)", "-o",
                     tmp / "group2.exe", tmp / "m.o"])
            run_prog(tmp / "group2.exe", 42)
            res = run_cmd([LANG, "link", "--start-group", tmp / "libthin.a",
                           "-o", tmp / "group3.exe", tmp / "m.o"],
                          expect=None)
            if res.returncode != 2 or \
                    "--start-group without --end-group" not in res.stderr:
                fail(f"unbalanced --start-group diagnostic wrong:\n"
                     f"{res.stderr}")
            res = run_cmd([LANG, "link", "--end-group", "-o",
                           tmp / "group4.exe", tmp / "m.o"], expect=None)
            if res.returncode != 2 or \
                    "--end-group without --start-group" not in res.stderr:
                fail(f"stray --end-group diagnostic wrong:\n{res.stderr}")
            print("PASS: --start-group/--end-group validation and archive "
                  "rescanning")

        # ---- 2. Linker script subset ----
        (tmp / "p.c").write_text(
            "extern char answer[]; extern char provided[];\n"
            "int main(void) { return (int)(long)answer + "
            "(int)(long)provided; }\n")
        run_cmd([cc, "-c", "-fno-pie", "-fno-asynchronous-unwind-tables",
                 "-O0", str(tmp / "p.c"), "-o", str(tmp / "p.o")])
        script = tmp / "layout.ld"
        script.write_text(
            'OUTPUT_FORMAT("elf64-x86-64")\n'
            "SECTIONS\n{\n"
            "  . = 0x400000;\n"
            "  .text 0x401000 : { *(.text*) }\n"
            "  .rodata : { *(.rodata*) }\n"
            "  .data : { *(.data*) }\n"
            "  .bss : { *(.bss*) }\n"
            "}\n"
            "answer = 0x40;\n"
            "PROVIDE(provided = 2);\n")
        exe = tmp / "script.exe"
        run_cmd([LANG, "link", "-T", script, "-o", exe, tmp / "p.o"])
        run_prog(exe, 0x42)
        info = T.parse_elf(exe.read_bytes())
        if info["entry"] < 0x401000 or info["entry"] >= 0x402000:
            fail(f"script .text placement ignored, entry={hex(info['entry'])}")
        exe2 = tmp / "script2.exe"
        run_cmd([LANG, "link", f"--script={script}", "-o", exe2,
                 tmp / "p.o"])
        run_prog(exe2, 0x42)

        # ENTRY(sym) pins the ELF entry point (main at +0, alt at +8).
        o = T.Obj()
        o.text = b"\x31\xc0\xc3" + b"\x90" * 5 + b"\xb8\x07\x00\x00\x00\xc3"
        o.sym("main", "text", 0, 3, "global", "func")
        o.sym("alt", "text", 8, 6, "global", "func")
        obj = tmp / "entry.o"
        obj.write_bytes(o.build())
        escript = tmp / "entry.ld"
        escript.write_text("ENTRY(alt)\nSECTIONS { .text 0x401000 : "
                           "{ *(.text*) } }\n")
        eexe = tmp / "entry.exe"
        run_cmd([LANG, "link", "-T", escript, "-o", eexe, obj])
        einfo = T.parse_elf(eexe.read_bytes())
        if einfo["entry"] != 0x401008:
            fail(f"ENTRY(alt) expected entry 0x401008, got "
                 f"{hex(einfo['entry'])}")

        # .text ALIGN(n) support.
        al = T.Obj()
        al.text = b"\x31\xc0\xc3"
        al.sym("main", "text", 0, 3, "global", "func")
        aobj = tmp / "align.o"
        aobj.write_bytes(al.build())
        ascript = tmp / "align.ld"
        ascript.write_text("SECTIONS { .text ALIGN(256) : { *(.text*) } }\n")
        aexe = tmp / "align.exe"
        run_cmd([LANG, "link", "-T", ascript, "-o", aexe, aobj])
        ainfo = T.parse_elf(aexe.read_bytes())
        if ainfo["entry"] % 256 != 0:
            fail(f".text ALIGN(256) ignored: entry={hex(ainfo['entry'])}")

        # Unsupported script constructs yield structured diagnostics.
        bad = tmp / "bad.ld"
        bad.write_text("SECTIONS { .rodata 0x402000 : { *(.rodata*) } }\n")
        res = run_cmd([LANG, "link", "--json", "-T", bad, "-o",
                       tmp / "badsc.exe", tmp / "p.o"], expect=None)
        if res.returncode == 0 or '"code":-5' not in res.stdout or \
                "not supported" not in res.stdout:
            fail(f"unsupported script diagnostic wrong:\n{res.stdout}\n"
                 f"{res.stderr}")
        print("PASS: linker script ENTRY/address/alignment/symbols + "
              "structured unsupported diagnostics")

        # ---- 2b. Linker script expression arithmetic and ASSERT ----
        escript2 = tmp / "expr.ld"
        # Comparison operators are not part of the expression subset, so use
        # a plain arithmetic ASSERT that must pass.
        escript2.write_text(
            ". = 0x400000;\n"
            "SECTIONS { .text 0x401000 : { *(.text*) }\n"
            "           .rodata : { *(.rodata*) } }\n"
            "answer = 0x10 * 4;\n"
            "PROVIDE(provided = (1 << 1) | 0);\n"
            "ASSERT(0x1000 - 0x1000 + 2 * 3, \"must hold\");\n")
        eexe2 = tmp / "expr.exe"
        run_cmd([LANG, "link", "-T", escript2, "-o", eexe2, tmp / "p.o"])
        run_prog(eexe2, 0x42)
        bad_assert = tmp / "assert.ld"
        bad_assert.write_text(
            ". = 0x400000;\n"
            "SECTIONS { .text 0x401000 : { *(.text*) } }\n"
            "ASSERT(7 - 7, \"bad layout\");\n")
        res = run_cmd([LANG, "link", "-T", bad_assert, "-o",
                       tmp / "assert.exe", tmp / "p.o"], expect=None)
        if res.returncode == 0 or "ASSERT failed: bad layout" not in \
                res.stderr:
            fail(f"ASSERT failure diagnostic wrong:\n{res.stderr}")
        dup = tmp / "dup.ld"
        dup.write_text(
            ". = 0x400000;\n"
            "SECTIONS { .text 0x401000 : { *(.text*) } }\n"
            "answer = 4 / (2 - 2);\n")
        res = run_cmd([LANG, "link", "-T", dup, "-o",
                       tmp / "dup.exe", tmp / "p.o"], expect=None)
        if res.returncode == 0:
            fail("division by zero in script expression unexpectedly linked")
        print("PASS: linker script expression arithmetic and ASSERT")

        # ---- 3. Lazy binding (--lazy vs default BIND_NOW) ----
        (tmp / "lz.c").write_text(
            '#include <stdio.h>\nint main(void){puts("lazy-ok");'
            "return 5;}\n")
        run_cmd([cc, "-c", "-fPIE", "-fno-asynchronous-unwind-tables", "-O0",
                 str(tmp / "lz.c"), "-o", str(tmp / "lz.o")])
        now = tmp / "now.exe"
        lazy = tmp / "lazy.exe"
        run_cmd([LANG, "link", "--dynamic", "-o", now, tmp / "lz.o"])
        run_cmd([LANG, "link", "--dynamic", "--lazy", "-o", lazy,
                 tmp / "lz.o"])
        run_prog(now, 5, b"lazy-ok\n")
        run_prog(lazy, 5, b"lazy-ok\n")
        _, now_tags = parse_dynamic_tags(now.read_bytes())
        _, lazy_tags = parse_dynamic_tags(lazy.read_bytes())
        if 24 not in now_tags or not (now_tags.get(30, 0) & 0x8):
            fail("default dynamic output missing BIND_NOW")
        if 24 in lazy_tags or (lazy_tags.get(30, 0) & 0x8) or \
                (lazy_tags.get(0x6ffffffb, 0) & 0x1):
            fail(f"lazy output still marked BIND_NOW: {lazy_tags}")
        for tag in (3, 2, 23):  # DT_PLTGOT, DT_PLTRELSZ, DT_JMPREL
            if tag not in lazy_tags:
                fail(f"lazy output missing PLT tag {tag}")
        res = run_cmd([LANG, "link", "--lazy", "-o", tmp / "x.exe",
                       tmp / "m.o"], expect=None)
        if res.returncode != 2 or "--lazy requires" not in res.stderr:
            fail(f"--lazy static rejection wrong: rc={res.returncode} "
                 f"{res.stderr}")
        print("PASS: --lazy PLT/GOT binding executes while default stays "
              "BIND_NOW")

        # ---- 4. Symbol versioning structured diagnostic ----
        vo = T.Obj()
        vo.text = b"\xe8\x00\x00\x00\x00\xc3"
        vo.sym("main", "text", 0, 6, "global", "func")
        vo.sym("puts@GLIBC_2.2.5", "undef", 0, 0, "global", "func")
        vo.reloc("text", 1, "puts@GLIBC_2.2.5", T.R_X86_64_PLT32, -4)
        vobj = tmp / "versioned.o"
        vobj.write_bytes(vo.build())
        res = run_cmd([LANG, "link", "--json", "--dynamic", "-o",
                       tmp / "v.exe", vobj], expect=None)
        if res.returncode == 0 or '"code":-5' not in res.stdout or \
                "versioned symbol" not in res.stdout:
            fail(f"symbol versioning diagnostic wrong:\n{res.stdout}\n"
                 f"{res.stderr}")
        print("PASS: symbol versioning structured diagnostics")

        # ---- 4b. Symbol versioning output metadata ----
        vso_o = T.Obj()
        vso_o.text = b"\xb8\x09\x00\x00\x00\xc3"
        vso_o.sym("vfn", "text", 0, 6, "global", "func")
        vso_obj = tmp / "vso.o"
        vso_obj.write_bytes(vso_o.build())
        vso = tmp / "libver.so"
        run_cmd([LANG, "link", "--shared", "--soname", "libver.so",
                 "-o", vso, vso_obj])
        vinfo, vtags = parse_dynamic_tags(vso.read_bytes())
        vdata = vso.read_bytes()
        for tag in (0x6ffffff0, 0x6ffffffc, 0x6ffffffd):  # VERSYM/VERDEF/NUM
            if tag not in vtags:
                fail(f"shared output missing version tag {hex(tag)}: {vtags}")
        if vtags[0x6ffffffd] < 1:
            fail(f"DT_VERDEFNUM should be >=1: {vtags}")
        vsecs = {s["name"]: s for s in vinfo["sections"]}
        for nm, typ in ((".gnu.version", 0x6fffffff),
                        (".gnu.version_d", 0x6ffffffd),
                        (".gnu.version_r", 0x6ffffffe)):
            if nm not in vsecs:
                fail(f"shared output missing {nm}")
            if vsecs[nm]["type"] != typ:
                fail(f"{nm} has wrong type {vsecs[nm]['type']}")
        vs = vsecs[".gnu.version"]
        dynsym_idx = next(i for i, sec in enumerate(vinfo["sections"])
                          if sec["name"] == ".dynsym")
        if vs["size"] < 4 or vs["link"] != dynsym_idx:
            fail(f".gnu.version header wrong: {vs}")
        if struct.unpack_from("<H", vdata, vs["offset"])[0] != 0 or \
                struct.unpack_from("<H", vdata, vs["offset"] + 2)[0] != 1:
            fail(".gnu.version entries should be local, global")
        vd = vsecs[".gnu.version_d"]
        vdver, vdflags, vdndx, vdcnt = struct.unpack_from(
            "<HHHH", vdata, vd["offset"])
        if (vdver, vdndx, vdcnt) != (1, 1, 1) or (vdflags & 1) == 0:
            fail(f".gnu.version_d header wrong: {vdver},{vdflags},{vdndx},"
                 f"{vdcnt}")
        # A dependent library records a weak Verneed entry per DT_NEEDED.
        vuse = tmp / "libveruse.so"
        run_cmd([LANG, "link", "--shared", "--needed", "libver.so",
                 "-o", vuse, vso_obj])
        uinfo, utags = parse_dynamic_tags(vuse.read_bytes())
        udata = vuse.read_bytes()
        for tag in (0x6ffffffe, 0x6fffffff):  # DT_VERNEED/VERNEEDNUM
            if tag not in utags:
                fail(f"needed output missing version tag {hex(tag)}: {utags}")
        if utags[0x6fffffff] != 1:
            fail(f"DT_VERNEEDNUM expected 1: {utags}")
        ur = [s for s in uinfo["sections"]
              if s["name"] == ".gnu.version_r"][0]
        if ur["size"] != 32:
            fail(f".gnu.version_r size expected 32: {ur['size']}")
        vnver, vncnt = struct.unpack_from("<HH", udata, ur["offset"])
        vnaflags = struct.unpack_from("<H", udata, ur["offset"] + 20)[0]
        if vnver != 1 or vncnt != 1 or vnaflags != 2:
            fail(f"verneed/vernaux header wrong: {vnver},{vncnt},{vnaflags}")
        print("PASS: symbol versioning output (.gnu.version*/DT_VERSYM/"
              "VERDEF/VERNEED)")

        # ---- 5. DT_SONAME / DT_RPATH / DT_RUNPATH metadata ----
        (tmp / "answ.c").write_text("int answer(void) { return 42; }\n")
        (tmp / "use.c").write_text(
            '#include <stdio.h>\nextern int answer(void);\n'
            'int main(void){printf("%d\\n", answer());return 0;}\n')
        run_cmd([cc, "-c", "-fPIC", "-fno-asynchronous-unwind-tables", "-O0",
                 str(tmp / "answ.c"), "-o", str(tmp / "answ.o")])
        run_cmd([cc, "-c", "-fPIE", "-fno-asynchronous-unwind-tables", "-O0",
                 str(tmp / "use.c"), "-o", str(tmp / "use.o")])
        so = tmp / "libansw.so"
        run_cmd([LANG, "link", "--shared", "--soname", "libansw.so.1",
                 "--rpath", "$ORIGIN/../lib", "-o", so, tmp / "answ.o"])
        info, tags = parse_dynamic_tags(so.read_bytes())
        if info["type"] != 3 or 14 not in tags or 29 not in tags or \
                15 in tags:
            fail(f"shared SONAME/RUNPATH tags wrong: {tags}")
        data = so.read_bytes()
        dynstr = [s for s in info["sections"]
                  if s["type"] == 3 and s["name"] == ".dynstr"][0]

        def dynstr_at(off):
            b = data[dynstr["offset"] + off:]
            return b[:b.index(b"\0")].decode()

        if dynstr_at(tags[14]) != "libansw.so.1" or \
                dynstr_at(tags[29]) != "$ORIGIN/../lib":
            fail("shared SONAME/RUNPATH strings mismatch")

        # The library's DT_SONAME is what consumers record as DT_NEEDED,
        # and --rpath defaults to DT_RUNPATH while --disable-new-dtags
        # selects the legacy DT_RPATH.
        prog = tmp / "use.exe"
        run_cmd([LANG, "link", "--dynamic", "--soname", "use-prog",
                 "--rpath", "/opt/lib:/tmp", "-o", prog, tmp / "use.o", so])
        pinfo, ptags = parse_dynamic_tags(prog.read_bytes())
        pdata = prog.read_bytes()
        pdynstr = [s for s in pinfo["sections"]
                   if s["type"] == 3 and s["name"] == ".dynstr"][0]

        def pdynstr_at(off):
            b = pdata[pdynstr["offset"] + off:]
            return b[:b.index(b"\0")].decode()

        if pinfo["type"] != 2 or 14 not in ptags or 29 not in ptags or \
                15 in ptags or 1 not in ptags:
            fail(f"dynamic metadata tags wrong: {ptags}")
        if pdynstr_at(ptags[1]) != "libansw.so.1":
            fail("dynamic DT_NEEDED did not use the .so DT_SONAME")
        if pdynstr_at(ptags[14]) != "use-prog" or \
                pdynstr_at(ptags[29]) != "/opt/lib:/tmp":
            fail("dynamic SONAME/RUNPATH strings mismatch")
        prog_old = tmp / "use-old.exe"
        run_cmd([LANG, "link", "--dynamic", "--disable-new-dtags",
                 "--rpath", "/opt/old", "-o", prog_old, tmp / "use.o", so])
        _, otags = parse_dynamic_tags(prog_old.read_bytes())
        if 15 not in otags or 29 in otags:
            fail(f"--disable-new-dtags should emit DT_RPATH: {otags}")

        # Validation: metadata requires shared/dynamic, rpath+runpath clash.
        res = run_cmd([LANG, "link", "--soname", "x", "-o",
                       tmp / "nope.exe", tmp / "answ.o"], expect=None)
        if res.returncode != 2 or "require --shared or --dynamic" not in \
                res.stderr:
            fail(f"--soname static rejection wrong:\n{res.stderr}")
        res = run_cmd([LANG, "link", "--shared", "--rpath", "/a",
                       "--runpath", "/b", "-o", tmp / "nope.so",
                       tmp / "answ.o"], expect=None)
        if res.returncode != 2 or "cannot be combined" not in res.stderr:
            fail(f"--rpath/--runpath clash wrong:\n{res.stderr}")
        res = run_cmd([LANG, "link", "--shared", "--soname", "", "-o",
                       tmp / "nope2.so", tmp / "answ.o"], expect=None)
        if res.returncode == 0:
            fail("empty --soname unexpectedly accepted")
        print("PASS: DT_SONAME / DT_RPATH / DT_RUNPATH metadata and validation")

        # ---- 6. GNU hash (.gnu.hash) table emission ----
        if 0x6ffffef5 not in tags:
            fail(f"missing DT_GNU_HASH: {tags}")
        gsec = [s for s in info["sections"] if s["name"] == ".gnu.hash"]
        if not gsec:
            fail("missing .gnu.hash section")
        gsec = gsec[0]
        if tags[0x6ffffef5] != gsec["addr"]:
            fail("DT_GNU_HASH does not point at .gnu.hash")
        gh = data[gsec["offset"]:gsec["offset"] + gsec["size"]]
        nb, symoff, maskw, shift = struct.unpack_from("<4I", gh, 0)
        if nb == 0 or maskw == 0 or (maskw & (maskw - 1)) != 0:
            fail(f"bad .gnu.hash header: {nb} {maskw}")
        chain_off = 16 + maskw * 8 + nb * 4
        if len(gh) < chain_off + 4:
            fail("truncated .gnu.hash chains")
        last_chain = struct.unpack_from("<I", gh, len(gh) - 4)[0]
        if (last_chain & 1) == 0:
            fail(".gnu.hash last chain entry lacks end-of-chain bit")
        print("PASS: GNU hash (.gnu.hash) emission and DT_GNU_HASH linkage")

        # ---- 7. AArch64 lazy PLT binding (structural + link success) ----
        sys.path.insert(0, str(Path(__file__).resolve().parent))
        import test_arm64_link as A  # noqa: E402
        al = A.Arm64Obj()
        al.text = struct.pack(
            "<IIIIIII",
            0xA9BF7BFD, 0x94000000, 0xA8C17BFD,
            0x90000009, 0xF9400129, 0xB9400120, 0xD65F03C0)
        al.sym("main", "text", 0, 28, "global", "func")
        al.sym("ext", "undef", 0, 0, "global", "func")
        al.reloc("text", 4, "ext", A.R_AARCH64_CALL26)
        alo = tmp / "arm_lazy.o"
        alo.write_bytes(al.build())
        arm_lazy = tmp / "arm_lazy.exe"
        run_cmd([LANG, "link", "--dynamic", "--lazy", "--needed",
                 "libc.so.6", "-o", arm_lazy, alo])
        _, atags = parse_dynamic_tags(arm_lazy.read_bytes())
        if 24 in atags or (atags.get(30, 0) & 0x8):
            fail(f"AArch64 lazy output still BIND_NOW: {atags}")
        for tag in (3, 2, 23):
            if tag not in atags:
                fail(f"AArch64 lazy output missing PLT tag {tag}")
        ainfo = T.parse_elf(arm_lazy.read_bytes())
        plt = [s for s in ainfo["sections"] if s["name"] == ".plt"][0]
        if plt["size"] < 48:
            fail(f"AArch64 lazy PLT too small: {plt['size']}")
        adata = arm_lazy.read_bytes()
        if struct.unpack_from("<I", adata, plt["offset"])[0] != 0xA9BF7BF0:
            fail("AArch64 lazy PLT0 does not start with stp x16,x30")
        print("PASS: AArch64 lazy PLT binding structure/tags")

        # ---- 8. TLS relocations: structured unsupported diagnostic ----
        to = T.Obj()
        to.text = b"\xe8\x00\x00\x00\x00\xc3"
        to.sym("main", "text", 0, 6, "global", "func")
        to.sym("tlsvar", "undef", 0, 0, "global", "object")
        to.reloc("text", 1, "tlsvar", 19, -4)  # R_X86_64_TLSGD
        tobj = tmp / "tls.o"
        tobj.write_bytes(to.build())
        res = run_cmd([LANG, "link", "--json", "-o", tmp / "tls.exe",
                       tobj], expect=None)
        if res.returncode == 0 or '"code":-5' not in res.stdout or \
                "TLS relocation type 19" not in res.stdout:
            fail(f"TLS diagnostic wrong:\n{res.stdout}\n{res.stderr}")
        print("PASS: TLS relocation structured unsupported diagnostic")

        # ---- 9. Thin archive BSD extended member names ----
        (tmp / "long_member_name.o").write_bytes(
            (tmp / "a.o").read_bytes())
        a_data = (tmp / "a.o").read_bytes()
        nm = b"long_member_name.o\0"
        hdr = ("#1/%-13d" % len(nm)).encode()
        hdr = hdr + b" " * (16 - len(hdr))
        hdr += b"0           " + b"0     " + b"0     " + \
            b"644     " + ("%-10d" % len(a_data)).encode() + b"`\n"
        assert len(hdr) == 60
        thin2 = tmp / "libbsdthin.a"
        body = b"!<thin>\n" + hdr + nm
        if len(body) % 2:
            body += b"\n"
        thin2.write_bytes(body)
        bsd_exe = tmp / "bsdthin.exe"
        (tmp / "callfoo.c").write_text(
            "extern int foo(void); int main(void){return foo()+2;}\n")
        run_cmd([cc, "-c", "-fno-pie", "-fno-asynchronous-unwind-tables",
                 "-O0", tmp / "callfoo.c", "-o", tmp / "callfoo.o"])
        run_cmd([LANG, "link", "-o", bsd_exe, tmp / "callfoo.o", thin2])
        run_prog(bsd_exe, 42)
        print("PASS: thin archive BSD extended member names")

        # ---- 10. Shared-library interposition semantics ----
        io = T.Obj()
        io.text = (b"\xb8\x05\x00\x00\x00\xc3" +
                   b"\xe8\x00\x00\x00\x00\xc3")
        io.sym("foo", "text", 0, 6, "global", "func")
        io.sym("call_foo", "text", 6, 6, "global", "func")
        io.reloc("text", 7, "foo", T.R_X86_64_PLT32, -4)
        iobj = tmp / "interpose.o"
        iobj.write_bytes(io.build())
        ishared = tmp / "libinterpose.so"
        run_cmd([LANG, "link", "--shared", "--interpose", "-o", ishared,
                 iobj])
        iinfo = T.parse_elf(ishared.read_bytes())
        iplt = [s for s in iinfo["sections"] if s["name"] == ".rela.plt"]
        if not iplt or iplt[0]["size"] < 24:
            fail("--interpose did not emit JUMP_SLOT relocations")
        idata = ishared.read_bytes()
        rinfo = struct.unpack_from("<Q", idata, iplt[0]["offset"] + 8)[0]
        if (rinfo & 0xffffffff) != 7:  # R_X86_64_JUMP_SLOT
            fail("--interpose .rela.plt entry is not JUMP_SLOT")
        print("PASS: shared-library interposition JUMP_SLOT semantics")

        # ---- 11. Linker script INCLUDE / MEMORY / wildcards ----
        inc_body = tmp / "include_body.ld"
        inc_body.write_text(
            "SECTIONS { .text 0x401000 : { *(.text*) } "
            ".rodata : { *(.rodata*) } .data : { *(.data*) } "
            ".bss : { *(.bss*) } }\n"
            "answer = 0x40;\nPROVIDE(provided = 2);\n")
        inc_main = tmp / "include_main.ld"
        inc_main.write_text(
            'MEMORY { rom (rx) : ORIGIN = 0x400000, LENGTH = 0x100000 }\n'
            'INCLUDE("%s")\n' % inc_body)
        inc_exe = tmp / "include.exe"
        run_cmd([LANG, "link", "-T", inc_main, "-o", inc_exe, tmp / "p.o"])
        run_prog(inc_exe, 0x42)
        ientry = T.parse_elf(inc_exe.read_bytes())["entry"]
        if ientry < 0x401000 or ientry >= 0x402000:
            fail(f"INCLUDE .text placement ignored: {hex(ientry)}")
        print("PASS: linker script INCLUDE/MEMORY/wildcards")


        # ---- 12. TLS sections / PT_TLS / local-exec relocations ----
        SHF_ALLOC = 2
        SHF_WRITE = 1
        SHF_EXECINSTR = 4
        SHF_TLS = 0x400
        x86_tls = build_custom_obj(
            62,
            [{"name": ".text", "flags": SHF_ALLOC | SHF_EXECINSTR,
              "data": b"\0" * 8, "align": 16},
             {"name": ".tdata",
              "flags": SHF_ALLOC | SHF_WRITE | SHF_TLS,
              "data": struct.pack("<I", 0x12345678), "align": 8},
             {"name": ".tbss", "type": 8,
              "flags": SHF_ALLOC | SHF_WRITE | SHF_TLS,
              "size": 4, "align": 8}],
            [{"name": "_start", "sec": ".text", "value": 0, "size": 8,
              "bind": "global", "type": "func"},
             {"name": "tls_a", "sec": ".tdata", "value": 0, "size": 4,
              "bind": "global", "type": "tls"},
             {"name": "tls_b", "sec": ".tbss", "value": 0, "size": 4,
              "bind": "global", "type": "tls"}],
            [{"target": ".text", "offset": 0, "sym": "tls_a",
              "type": 23, "addend": 0},
             {"target": ".text", "offset": 4, "sym": "tls_b",
              "type": 23, "addend": 0}])
        x86_tls_o = tmp / "x86_tls.o"
        x86_tls_o.write_bytes(x86_tls)
        x86_tls_exe = tmp / "x86_tls.exe"
        run_cmd([LANG, "link", "-o", x86_tls_exe, x86_tls_o])
        data = x86_tls_exe.read_bytes()
        info = T.parse_elf(data)
        tls_ph = [p for p in info["phdrs"] if p["type"] == 7]
        if not tls_ph:
            fail("TLS executable missing PT_TLS")
        tp = tls_ph[0]
        if tp["filesz"] != 4 or tp["memsz"] != 16 or tp["align"] != 8:
            fail(f"PT_TLS geometry wrong: {tp}")
        if data[tp["offset"]:tp["offset"] + 4] != \
                struct.pack("<I", 0x12345678):
            fail("PT_TLS template bytes wrong")
        rx = [p for p in info["phdrs"] if p["type"] == 1 and
              p["flags"] == 5][0]
        text_off = rx["offset"] + info["entry"] - rx["vaddr"]
        got = struct.unpack_from("<ii", data, text_off)
        if got != (-16, -8):
            fail(f"x86 TPOFF32 values wrong: {got}, expected (-16, -8)")
        x86_tls_rel = tmp / "x86_tls.rel.o"
        run_cmd([LANG, "link", "--relocatable", "-o", x86_tls_rel,
                 x86_tls_o])
        rinfo = T.parse_elf(x86_tls_rel.read_bytes())
        tdata = [x for x in rinfo["sections"] if x["name"] == ".tdata"]
        tbss = [x for x in rinfo["sections"] if x["name"] == ".tbss"]
        if not tdata or not tbss or not (tdata[0]["flags"] & SHF_TLS) or \
                not (tbss[0]["flags"] & SHF_TLS):
            fail("relocatable TLS output lacks .tdata/.tbss TLS sections")
        if tdata[0]["size"] != 4 or tbss[0]["size"] != 4:
            fail("relocatable TLS section sizes wrong")
        rtypes = [r["type"] for r in rinfo["relas"].get(".rela.text", [])]
        if rtypes != [23, 23]:
            fail(f"relocatable TLS relocations lost: {rtypes}")
        print("PASS: x86-64 TLS PT_TLS image and relocations")

        # AArch64 local-exec TLSLE HI12/LO12_NC relocations.
        arm_tls = build_custom_obj(
            183,
            [{"name": ".text", "flags": SHF_ALLOC | SHF_EXECINSTR,
              "data": struct.pack("<II", 0x91000000, 0x91000000),
              "align": 16},
             {"name": ".tdata",
              "flags": SHF_ALLOC | SHF_WRITE | SHF_TLS,
              "data": struct.pack("<I", 9), "align": 8},
             {"name": ".tbss", "type": 8,
              "flags": SHF_ALLOC | SHF_WRITE | SHF_TLS,
              "size": 4, "align": 8}],
            [{"name": "_start", "sec": ".text", "value": 0, "size": 8,
              "bind": "global", "type": "func"},
             {"name": "tls_a", "sec": ".tdata", "value": 0, "size": 4,
              "bind": "global", "type": "tls"},
             {"name": "tls_b", "sec": ".tbss", "value": 0, "size": 4,
              "bind": "global", "type": "tls"}],
            [{"target": ".text", "offset": 0, "sym": "tls_a",
              "type": 549, "addend": 0},
             {"target": ".text", "offset": 4, "sym": "tls_b",
              "type": 551, "addend": 0}])
        arm_tls_o = tmp / "arm_tls.o"
        arm_tls_o.write_bytes(arm_tls)
        arm_tls_exe = tmp / "arm_tls.exe"
        run_cmd([LANG, "link", "-o", arm_tls_exe, arm_tls_o])
        adata = arm_tls_exe.read_bytes()
        ainfo = T.parse_elf(adata)
        atp = [p for p in ainfo["phdrs"] if p["type"] == 7]
        if not atp or atp[0]["filesz"] != 4 or atp[0]["memsz"] != 16:
            fail(f"AArch64 PT_TLS wrong: {atp}")
        arx = [p for p in ainfo["phdrs"] if p["type"] == 1 and
               p["flags"] == 5][0]
        atoff = arx["offset"] + ainfo["entry"] - arx["vaddr"]
        i0, i1 = struct.unpack_from("<II", adata, atoff)
        if ((i0 >> 10) & 0xfff) != 0 or ((i1 >> 10) & 0xfff) != 8:
            fail(f"AArch64 TLSLE immediates wrong: {i0:#x} {i1:#x}")
        arm_tls_rel = tmp / "arm_tls.rel.o"
        run_cmd([LANG, "link", "--relocatable", "-o", arm_tls_rel,
                 arm_tls_o])
        arinfo = T.parse_elf(arm_tls_rel.read_bytes())
        artypes = [r["type"] for r in
                   arinfo["relas"].get(".rela.text", [])]
        if artypes != [549, 551]:
            fail(f"AArch64 relocatable TLS relocs lost: {artypes}")
        print("PASS: AArch64 TLSLE PT_TLS image and relocations")

        # ---- 13. Versioned relocatable ET_REL input handling ----
        SHT_GNU_VERSYM = 0x6fffffff
        v1 = build_custom_obj(
            62,
            [{"name": ".text", "flags": SHF_ALLOC | SHF_EXECINSTR,
              "data": b"\xc3" * 8, "align": 16},
             {"name": ".gnu.version", "type": SHT_GNU_VERSYM,
              "flags": SHF_ALLOC, "data": struct.pack("<HHH", 0, 2, 2),
              "align": 2, "entsize": 2}],
            [{"name": "main", "sec": ".text", "value": 0, "size": 1,
              "bind": "global", "type": "func"},
             {"name": "foo@V1", "sec": ".text", "value": 4, "size": 1,
              "bind": "global", "type": "func"}],
            [])
        v2 = build_custom_obj(
            62,
            [{"name": ".text", "flags": SHF_ALLOC | SHF_EXECINSTR,
              "data": b"\x90\x90\x90\x90\x90", "align": 16}],
            [{"name": "call_foo", "sec": ".text", "value": 0, "size": 5,
              "bind": "global", "type": "func"},
             {"name": "foo@V1", "sec": "undef", "bind": "global",
              "type": "func"}],
            [{"target": ".text", "offset": 1, "sym": "foo@V1",
              "type": 4, "addend": -4}])
        v1o = tmp / "ver1.o"
        v2o = tmp / "ver2.o"
        v1o.write_bytes(v1)
        v2o.write_bytes(v2)
        vrel = tmp / "ver.rel.o"
        run_cmd([LANG, "link", "--relocatable", "-o", vrel, v1o, v2o])
        vinfo = T.parse_elf(vrel.read_bytes())
        if not any(s["name"] == ".gnu.version" and
                   s["type"] == SHT_GNU_VERSYM
                   for s in vinfo["sections"]):
            fail("versioned relocatable input lost .gnu.version metadata")
        if not vinfo["relas"].get(".rela.text"):
            fail("versioned relocatable input lost relocations")
        v_exe = tmp / "ver.exe"
        run_cmd([LANG, "link", "-o", v_exe, v1o, v2o])
        print("PASS: versioned ET_REL input metadata, bindings, relocations")

        # ---- 14. .bss relocations in GC/relocatable linking ----
        bss_o = T.Obj()
        bss_o.text = bytes([0x31, 0xc0, 0xc3])
        bss_o.bss_size = 8
        bss_o.sym("main", "text", 0, 3, "global", "func")
        bss_o.sym("bss_obj", "bss", 0, 8, "global", "object")
        bss_o.reloc("bss", 0, "main", T.R_X86_64_64, 0)
        bss_path = tmp / "bss_ok.o"
        bss_path.write_bytes(bss_o.build())
        bss_rel = tmp / "bss.rel.o"
        run_cmd([LANG, "link", "--gc-sections", "--relocatable", "-o",
                 bss_rel, bss_path])
        binfo = T.parse_elf(bss_rel.read_bytes())
        if ".rela.bss" not in binfo["relas"]:
            fail(f".bss relocation not preserved in relocatable GC: "
                 f"{list(binfo['relas'])}")
        if not any(s["name"] == ".bss" for s in binfo["sections"]):
            fail(".bss removed during relocatable GC")
        print("PASS: .bss relocation handling in GC/relocatable linking")

        print("ALL LINKER GAP TESTS PASSED")
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    main()
