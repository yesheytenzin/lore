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

        print("ALL LINKER GAP TESTS PASSED")
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    main()
