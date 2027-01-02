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


QEMU_AARCH64 = shutil.which("qemu-aarch64-static") or \
    shutil.which("qemu-aarch64")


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



def _eh_uleb(data, pos, end):
    v = 0
    shift = 0
    while pos < end:
        b = data[pos]
        pos += 1
        v |= (b & 0x7f) << shift
        if (b & 0x80) == 0:
            return v, pos
        shift += 7
        if shift > 63:
            break
    fail("malformed encoded LEB128 in .eh_frame")


def _eh_sleb(data, pos, end):
    v = 0
    shift = 0
    while pos < end:
        b = data[pos]
        pos += 1
        v |= (b & 0x7f) << shift
        shift += 7
        if (b & 0x80) == 0:
            if shift < 64 and (b & 0x40):
                v |= -(1 << shift)
            return v, pos
        if shift > 70:
            break
    fail("malformed signed LEB128 in .eh_frame")


def _eh_skip(data, pos, end, enc):
    fmt = enc & 0x0f
    if fmt in (0x01, 0x09):
        if fmt == 0x01:
            _, pos = _eh_uleb(data, pos, end)
        else:
            _, pos = _eh_sleb(data, pos, end)
        return pos
    widths = {0x00: 8, 0x02: 2, 0x03: 4, 0x04: 8,
              0x0a: 2, 0x0b: 4, 0x0c: 8}
    if fmt not in widths:
        fail(f"unsupported .eh_frame encoding {enc:#x}")
    if pos + widths[fmt] > end:
        fail("truncated .eh_frame augmentation")
    return pos + widths[fmt]


def _eh_read_value(data, pos, end, enc, field_addr):
    if enc == 0xff or (enc & 0x80):
        fail(f"unsupported .eh_frame value encoding {enc:#x}")
    fmt = enc & 0x0f
    app = enc & 0x70
    if app not in (0x00, 0x10):
        fail(f"unsupported .eh_frame application bits {enc:#x}")
    if fmt == 0x01:
        val, pos = _eh_uleb(data, pos, end)
    elif fmt == 0x09:
        val, pos = _eh_sleb(data, pos, end)
    else:
        widths = {0x00: 8, 0x02: 2, 0x03: 4, 0x04: 8,
                  0x0a: 2, 0x0b: 4, 0x0c: 8}
        if fmt not in widths:
            fail(f"unsupported .eh_frame value format {enc:#x}")
        w = widths[fmt]
        if pos + w > end:
            fail("truncated .eh_frame value")
        raw = int.from_bytes(data[pos:pos + w], "little")
        pos += w
        if fmt in (0x0a, 0x0b, 0x0c) and raw & (1 << (8 * w - 1)):
            raw -= 1 << (8 * w)
        val = raw
    if app == 0x10:
        val += field_addr
    return val, pos


def parse_eh_frame_fdes(eh: bytes, eh_vaddr: int):
    """Parse CIE/FDE records including standard zR augmentation encodings."""
    cies = {}
    fdes = []
    off = 0
    while off + 4 <= len(eh):
        length = struct.unpack_from("<I", eh, off)[0]
        if length == 0:
            break
        end = off + 4 + length
        if length < 4 or end > len(eh):
            fail(f"malformed .eh_frame record at {off:#x}")
        cie_id = struct.unpack_from("<I", eh, off + 4)[0]
        if cie_id == 0:
            pos = off + 8
            version = eh[pos]
            pos += 1
            if version not in (1, 3):
                fail(f"unsupported CIE version {version}")
            aug_end = eh.index(0, pos, end)
            aug = eh[pos:aug_end].decode("ascii")
            pos = aug_end + 1
            if aug and not aug.startswith("z"):
                fail(f"unsupported CIE augmentation {aug!r}")
            _, pos = _eh_uleb(eh, pos, end)
            _, pos = _eh_sleb(eh, pos, end)
            if version == 1:
                pos += 1
            else:
                _, pos = _eh_uleb(eh, pos, end)
            fde_enc = 0
            if aug:
                alen, pos = _eh_uleb(eh, pos, end)
                aug_data_end = pos + alen
                if aug_data_end > end:
                    fail("CIE augmentation data overruns record")
                for ch in aug[1:]:
                    if ch == "R":
                        fde_enc = eh[pos]
                        pos += 1
                    elif ch == "L":
                        pos += 1
                    elif ch == "P":
                        penc = eh[pos]
                        pos += 1
                        pos = _eh_skip(eh, pos, aug_data_end, penc)
                    elif ch == "S":
                        pass
                    else:
                        fail(f"unsupported CIE augmentation char {ch!r}")
                if pos != aug_data_end:
                    fail("CIE augmentation length mismatch")
            cies[off] = fde_enc
        else:
            cie_off = off + 4 - cie_id
            if cie_off not in cies:
                fail(f"FDE at {off:#x} references missing CIE {cie_off:#x}")
            enc = cies[cie_off]
            pos = off + 8
            field_addr = eh_vaddr + pos
            low, pos = _eh_read_value(eh, pos, end, enc, field_addr)
            rng, pos = _eh_read_value(eh, pos, end, enc & 0x0f, 0)
            if rng < 0:
                fail(f"negative FDE range at {off:#x}")
            if rng > 0:
                fdes.append((low, off, rng))
        off = end
    return fdes


def check_eh_hdr_sections(data: bytes, label: str, expect_hdr: bool):
    info = T.parse_elf(data)
    by = {s["name"]: s for s in info["sections"]}
    if ".eh_frame" not in by:
        fail(f"{label}: missing .eh_frame")
    eh = by[".eh_frame"]
    if ".eh_frame_hdr" in by and not expect_hdr:
        fail(f"{label}: relocatable object must not have .eh_frame_hdr")
    if not expect_hdr:
        return info
    if ".eh_frame_hdr" not in by:
        fail(f"{label}: missing .eh_frame_hdr")
    hdr = by[".eh_frame_hdr"]
    for name, sec in ((".eh_frame", eh), (".eh_frame_hdr", hdr)):
        if sec["flags"] & 0x7:
            fail(f"{label}: {name} must be non-alloc flags={sec['flags']:#x}")
        if sec["align"] != 8:
            fail(f"{label}: {name} alignment {sec['align']} != 8")
        if sec["addr"] == 0:
            fail(f"{label}: {name} lacks a final virtual sh_addr")
    if eh["addr"] - eh["offset"] != hdr["addr"] - hdr["offset"]:
        fail(f"{label}: .eh_frame/.eh_frame_hdr address bases differ")
    ehb = data[eh["offset"]:eh["offset"] + eh["size"]]
    hb = data[hdr["offset"]:hdr["offset"] + hdr["size"]]
    if len(hb) < 12 or hb[:4] != bytes((1, 0x1b, 0x03, 0x3b)):
        fail(f"{label}: malformed .eh_frame_hdr header {hb[:4].hex()}")
    rel = struct.unpack_from("<i", hb, 4)[0]
    if hdr["addr"] + 4 + rel != eh["addr"]:
        fail(f"{label}: .eh_frame_hdr eh_frame_ptr mismatch")
    count = struct.unpack_from("<I", hb, 8)[0]
    if len(hb) != 12 + 8 * count:
        fail(f"{label}: .eh_frame_hdr size/count mismatch")
    fdes = parse_eh_frame_fdes(ehb, eh["addr"])
    if count != len(fdes):
        fail(f"{label}: .eh_frame_hdr count {count} != {len(fdes)} FDEs")
    entries = []
    for i in range(count):
        low_rel, fde_rel = struct.unpack_from("<ii", hb, 12 + 8 * i)
        entries.append((hdr["addr"] + low_rel, hdr["addr"] + fde_rel))
    want = sorted((low, eh["addr"] + off) for low, off, _rng in fdes)
    if entries != want:
        fail(f"{label}: .eh_frame_hdr table mismatch\n{entries}\n{want}")
    if [e[0] for e in entries] != sorted(e[0] for e in entries):
        fail(f"{label}: .eh_frame_hdr table not sorted")
    text = by.get(".text")
    if text is not None:
        for low, _fde in entries:
            if not (text["addr"] <= low < text["addr"] + text["size"]):
                fail(f"{label}: FDE low {low:#x} outside .text "
                     f"[{text['addr']:#x},{text['addr'] + text['size']:#x})")
    return info


def check_eh_tools(path: Path, label: str, expect_hdr: bool):
    fr = run_cmd(["readelf", "--debug-dump=frames", str(path)])
    if "CIE" not in fr.stdout or "FDE" not in fr.stdout or \
            "DW_CFA_def_cfa" not in fr.stdout:
        fail(f"{label}: readelf frames missing CIE/FDE/CFA")
    if expect_hdr and "Contents of the .eh_frame_hdr section:" not in \
            fr.stdout:
        fail(f"{label}: readelf did not decode .eh_frame_hdr")
    interp = run_cmd(["readelf", "--debug-dump=frames-interp", str(path)])
    if "CFA" not in interp.stdout or "FDE" not in interp.stdout:
        fail(f"{label}: readelf frames-interp missing CFA/FDE")
    run_cmd(["readelf", "--unwind", str(path)])
    llvm_readelf = shutil.which("llvm-readelf")
    if llvm_readelf:
        lr = run_cmd([llvm_readelf, "--unwind", str(path)])
        if "return_address_register" not in lr.stdout:
            fail(f"{label}: llvm-readelf --unwind missing RA column")
    llvm_dwarf = shutil.which("llvm-dwarfdump")
    if llvm_dwarf:
        vr = run_cmd([llvm_dwarf, "--verify", str(path)], expect=None)
        if vr.returncode != 0 or "No errors" not in vr.stdout:
            fail(f"{label}: llvm-dwarfdump --verify failed:\n"
                 f"{vr.stdout}{vr.stderr}")
    dd = shutil.which("dwarfdump")
    if dd and expect_hdr:
        dr = run_cmd([dd, "-F", str(path)])
        if "fde:" not in dr.stdout or "cfa=" not in dr.stdout:
            fail(f"{label}: dwarfdump -F missing FDE/CFA")


def build_custom_obj(machine, sections, symbols, relocs, rel_format="rela"):
    """Minimal ET_REL builder supporting extra sections (.tdata/.tbss,
    .gnu.version*) for TLS and symbol-versioning tests. `rel_format="rel"`
    emits SHT_REL entries with addends stored in the target section bytes."""
    SHT_PROGBITS = 1
    SHT_SYMTAB = 2
    SHT_STRTAB = 3
    SHT_RELA = 4
    SHT_REL = 9
    SHT_NOBITS = 8
    use_rel = rel_format == "rel"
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
    typev = {"notype": 0, "object": 1, "func": 2, "section": 3,
             "tls": 6, "ifunc": 10}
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
        rname = (".rel." if use_rel else ".rela.") + target
        names[rname] = addsh(rname)
        payload = bytearray()
        for rel in rels:
            info = (sym_index[rel["sym"]] << 32) | rel["type"]
            if use_rel:
                payload.extend(struct.pack("<QQ", rel["offset"], info))
            else:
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
        link = sec.get("link", 0)
        if isinstance(link, str):
            link = symtab_idx if link == ".symtab" else sec_index[link]
        shdrs.append(struct.pack(
            "<IIQQQQIIQQ", names[sec["name"]], typ,
            sec.get("flags", 0), 0, sec_off[sec["name"]], size, link,
            sec.get("info", 0), sec.get("align", 1), sec.get("entsize", 0)))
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
            "<IIQQQQIIQQ", names[rname], SHT_REL if use_rel else SHT_RELA,
            0x40, 0, off, size, symtab_idx, sec_index[target], 8,
            16 if use_rel else 24))
    blob.extend(b"".join(shdrs))
    hdr = b"\x7fELF\x02\x01\x01" + b"\0" * 9 + struct.pack(
        "<HHIQQQIHHHHHH", 1, machine, 1, 0, 0, shoff, 0, 64, 0, 0, 64,
        len(shdrs), shstr_idx)
    blob[:64] = hdr
    return bytes(blob)


def main():
    ensure_lang()
    if QEMU_AARCH64 is None:
        fail("qemu-aarch64-static/qemu-aarch64 is required for AArch64 "
             "debug/unwind tests")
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

        # ---- 4. Dynamic named version bindings & malformed diagnostics ----
        vo = T.Obj()
        vo.text = b"\xe8\x00\x00\x00\x00\xc3"
        vo.sym("main", "text", 0, 6, "global", "func")
        vo.sym("puts@GLIBC_2.2.5", "undef", 0, 0, "global", "func")
        vo.reloc("text", 1, "puts@GLIBC_2.2.5", T.R_X86_64_PLT32, -4)
        vobj = tmp / "versioned.o"
        vobj.write_bytes(vo.build())
        vexe = tmp / "v.exe"
        run_cmd([LANG, "link", "--dynamic", "-o", vexe, vobj])
        vd_bytes = vexe.read_bytes()
        vd_info, vd_tags = parse_dynamic_tags(vd_bytes)
        vd_secs = {s["name"]: s for s in vd_info["sections"]}
        dynstr_s = vd_secs[".dynstr"]

        def rd_str(buf, sec, off):
            tail = buf[sec["offset"] + off:]
            return tail[:tail.index(b"\0")].decode()

        dynsym_s = vd_secs[".dynsym"]
        versym_s = vd_secs[".gnu.version"]
        verneed_s = vd_secs[".gnu.version_r"]
        puts_versym = None
        for si in range(dynsym_s["size"] // 24):
            noff = struct.unpack_from("<I", vd_bytes,
                                      dynsym_s["offset"] + si * 24)[0]
            sname = rd_str(vd_bytes, dynstr_s, noff)
            if sname == "puts":
                puts_versym = struct.unpack_from(
                    "<H", vd_bytes, versym_s["offset"] + si * 2)[0]
        if puts_versym is None or puts_versym < 2:
            fail(f"puts@GLIBC_2.2.5 not bound to version index >=2: "
                 f"{puts_versym}")
        vn_file = struct.unpack_from("<I", vd_bytes, verneed_s["offset"] + 4)[0]
        vna_flags, vna_other, vna_name = struct.unpack_from(
            "<HHI", vd_bytes, verneed_s["offset"] + 20)
        if rd_str(vd_bytes, dynstr_s, vn_file) != "libc.so.6" or \
                rd_str(vd_bytes, dynstr_s, vna_name) != "GLIBC_2.2.5" or \
                vna_other != puts_versym or vna_flags != 0:
            fail("puts@GLIBC_2.2.5 .gnu.version_r entry wrong")
        # Malformed versioned symbol name still yields structured diagnostic.
        badv = T.Obj()
        badv.text = b"\xc3"
        badv.sym("main", "text", 0, 1, "global", "func")
        badv.sym("broken@", "undef", 0, 0, "global", "func")
        badv_o = tmp / "badver.o"
        badv_o.write_bytes(badv.build())
        res = run_cmd([LANG, "link", "--json", "--dynamic", "-o",
                       tmp / "badver.exe", badv_o], expect=None)
        if res.returncode == 0 or '"code":-4' not in res.stdout or \
                "malformed versioned symbol" not in res.stdout:
            fail(f"malformed versioned symbol diagnostic wrong:\n"
                 f"{res.stdout}\n{res.stderr}")
        print("PASS: dynamic named version bindings + malformed diagnostics")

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

        # ---- 8. TLS impossible-case structured diagnostics ----
        # TLSDESC targeting a non-TLS symbol in a static executable is rejected cleanly.
        to = T.Obj()
        to.text = b"\x48\x8d\x05\x00\x00\x00\x00\xc3"
        to.data = b"\x01\x00\x00\x00"
        to.sym("main", "text", 0, 8, "global", "func")
        to.sym("not_tls", "data", 0, 4, "global", "object")
        to.reloc("text", 3, "not_tls", 34, -4)  # R_X86_64_GOTPC32_TLSDESC
        tobj = tmp / "tls_desc_static.o"
        tobj.write_bytes(to.build())
        res = run_cmd([LANG, "link", "--json", "-o", tmp / "tls.exe",
                       tobj], expect=None)
        if res.returncode == 0 or '"code":-5' not in res.stdout or \
                "TLS descriptor" not in res.stdout:
            fail(f"TLS static TLSDESC diagnostic wrong:\n{res.stdout}\n"
                 f"{res.stderr}")
        print("PASS: TLS impossible-case structured diagnostics")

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

        # ---- 15. Dynamic/general TLS models (x86-64 shared/static) ----
        x86_dyn_tls = build_custom_obj(
            62,
            [{"name": ".text", "flags": SHF_ALLOC | SHF_EXECINSTR,
              "data": b"\x90" * 40, "align": 16},
             {"name": ".tdata",
              "flags": SHF_ALLOC | SHF_WRITE | SHF_TLS,
              "data": struct.pack("<II", 0x11223344, 0x55667788),
              "align": 8},
             {"name": ".tbss", "type": 8,
              "flags": SHF_ALLOC | SHF_WRITE | SHF_TLS,
              "size": 8, "align": 8}],
            [{"name": "tls_fn", "sec": ".text", "value": 0, "size": 40,
              "bind": "global", "type": "func"},
             {"name": "tls_d", "sec": ".tdata", "value": 0, "size": 4,
              "bind": "global", "type": "tls"},
             {"name": "tls_b", "sec": ".tbss", "value": 0, "size": 8,
              "bind": "global", "type": "tls"},
             {"name": "ext_tls", "sec": "undef", "bind": "global",
              "type": "tls"}],
            [{"target": ".text", "offset": 4, "sym": "tls_d",
              "type": 19, "addend": -4},     # R_X86_64_TLSGD
             {"target": ".text", "offset": 12, "sym": "tls_b",
              "type": 20, "addend": -4},     # R_X86_64_TLSLD
             {"target": ".text", "offset": 16, "sym": "tls_b",
              "type": 21, "addend": 0},      # R_X86_64_DTPOFF32
             {"target": ".text", "offset": 24, "sym": "ext_tls",
              "type": 22, "addend": -4},     # R_X86_64_GOTTPOFF
             {"target": ".text", "offset": 32, "sym": "tls_d",
              "type": 34, "addend": -4},     # R_X86_64_GOTPC32_TLSDESC
             {"target": ".text", "offset": 36, "sym": "tls_d",
              "type": 35, "addend": 0}])     # R_X86_64_TLSDESC_CALL
        x86_dtls_o = tmp / "x86_dtls.o"
        x86_dtls_o.write_bytes(x86_dyn_tls)
        x86_dtls_so = tmp / "libx86tls.so"
        x86_dtls_so2 = tmp / "libx86tls2.so"
        run_cmd([LANG, "link", "--shared", "-o", x86_dtls_so, x86_dtls_o])
        run_cmd([LANG, "link", "--shared", "-o", x86_dtls_so2, x86_dtls_o])
        if x86_dtls_so.read_bytes() != x86_dtls_so2.read_bytes():
            fail("x86-64 shared TLS output not deterministic")
        sd = x86_dtls_so.read_bytes()
        sinfo, stags = parse_dynamic_tags(sd)
        if not any(p["type"] == 7 for p in sinfo["phdrs"]):
            fail("x86-64 shared TLS output missing PT_TLS")
        if (stags.get(30, 0) & 0x10) == 0:  # DF_STATIC_TLS
            fail(f"x86-64 shared GOTTPOFF missing DF_STATIC_TLS: {stags}")
        srela = [r["type"] for r in sinfo["relas"].get(".rela.dyn", [])]
        for expected_t in (16, 17, 18, 36):  # DTPMOD64, DTPOFF64, TPOFF64, TLSDESC
            if expected_t not in srela:
                fail(f"x86-64 shared TLS missing dynamic reloc {expected_t}: "
                     f"{srela}")
        # Verify DTPOFF32 for tls_b (at .tbss offset 8) was patched to 8.
        stext = [s for s in sinfo["sections"] if s["name"] == ".text"][0]
        dtpoff_val = struct.unpack_from("<i", sd, stext["offset"] + 16)[0]
        if dtpoff_val != 8:
            fail(f"x86-64 shared DTPOFF32 expected 8, got {dtpoff_val}")
        # Local-exec TPOFF32 in --shared must still fail cleanly.
        res = run_cmd([LANG, "link", "--json", "--shared", "-o",
                       tmp / "bad_le.so", x86_tls_o], expect=None)
        if res.returncode == 0 or '"code":-5' not in res.stdout or \
                "local-exec TLS" not in res.stdout:
            fail(f"x86-64 shared TPOFF32 diagnostic wrong:\n{res.stdout}")
        # Static executable with GOTTPOFF + TLSGD + TLSLD + DTPOFF32.
        x86_st_tls = build_custom_obj(
            62,
            [{"name": ".text", "flags": SHF_ALLOC | SHF_EXECINSTR,
              "data": b"\x90" * 32, "align": 16},
             {"name": ".tdata",
              "flags": SHF_ALLOC | SHF_WRITE | SHF_TLS,
              "data": struct.pack("<I", 0xdeadbeef), "align": 8},
             {"name": ".tbss", "type": 8,
              "flags": SHF_ALLOC | SHF_WRITE | SHF_TLS,
              "size": 4, "align": 8}],
            [{"name": "_start", "sec": ".text", "value": 0, "size": 32,
              "bind": "global", "type": "func"},
             {"name": "tls_a", "sec": ".tdata", "value": 0, "size": 4,
              "bind": "global", "type": "tls"},
             {"name": "tls_b", "sec": ".tbss", "value": 0, "size": 4,
              "bind": "global", "type": "tls"}],
            [{"target": ".text", "offset": 4, "sym": "tls_a",
              "type": 22, "addend": -4},   # GOTTPOFF
             {"target": ".text", "offset": 12, "sym": "tls_b",
              "type": 19, "addend": -4},   # TLSGD
             {"target": ".text", "offset": 20, "sym": "tls_b",
              "type": 20, "addend": -4},   # TLSLD
             {"target": ".text", "offset": 24, "sym": "tls_b",
              "type": 21, "addend": 0}])   # DTPOFF32
        x86_st_tls_o = tmp / "x86_st_tls.o"
        x86_st_tls_o.write_bytes(x86_st_tls)
        x86_st_tls_exe = tmp / "x86_st_tls.exe"
        run_cmd([LANG, "link", "-o", x86_st_tls_exe, x86_st_tls_o])
        st_bytes = x86_st_tls_exe.read_bytes()
        st_info = T.parse_elf(st_bytes)
        st_rx = [p for p in st_info["phdrs"] if p["type"] == 1 and
                 p["flags"] == 5][0]
        st_text_off = st_rx["offset"] + st_info["entry"] - st_rx["vaddr"]
        gottpoff_disp = struct.unpack_from("<i", st_bytes, st_text_off + 4)[0]
        got_va = st_info["entry"] + 4 + 4 + gottpoff_disp
        got_foff = st_rx["offset"] + (got_va - st_rx["vaddr"])
        got_tpoff = struct.unpack_from("<q", st_bytes, got_foff)[0]
        if got_tpoff != -16:
            fail(f"x86-64 static GOTTPOFF slot expected -16, got {got_tpoff}")
        st_dtpoff = struct.unpack_from("<i", st_bytes, st_text_off + 24)[0]
        if st_dtpoff != 8:
            fail(f"x86-64 static DTPOFF32 expected 8, got {st_dtpoff}")
        print("PASS: x86-64 GD/LD/IE/TLSDESC TLS models (static + shared)")

        # ---- 16. Dynamic/general TLS models (AArch64 shared/static) ----
        arm_dyn_tls = build_custom_obj(
            183,
            [{"name": ".text", "flags": SHF_ALLOC | SHF_EXECINSTR,
              "data": struct.pack(
                  "<11I",
                  0x90000000, 0x91000000,  # TLSGD adrp + add
                  0x90000000, 0x91000000, 0x91000000,  # TLSLD adrp + add + dtprel
                  0x90000000, 0xf9400000,  # TLSIE adrp + ldr
                  0x90000000, 0xf9400000, 0x91000000, 0xd63f0020),  # TLSDESC
              "align": 16},
             {"name": ".tdata",
              "flags": SHF_ALLOC | SHF_WRITE | SHF_TLS,
              "data": struct.pack("<II", 1, 2), "align": 8},
             {"name": ".tbss", "type": 8,
              "flags": SHF_ALLOC | SHF_WRITE | SHF_TLS,
              "size": 8, "align": 8}],
            [{"name": "arm_tls_fn", "sec": ".text", "value": 0, "size": 44,
              "bind": "global", "type": "func"},
             {"name": "atls_d", "sec": ".tdata", "value": 0, "size": 4,
              "bind": "global", "type": "tls"},
             {"name": "atls_b", "sec": ".tbss", "value": 0, "size": 8,
              "bind": "global", "type": "tls"},
             {"name": "aext_tls", "sec": "undef", "bind": "global",
              "type": "tls"}],
            [{"target": ".text", "offset": 0, "sym": "atls_d", "type": 513},
             {"target": ".text", "offset": 4, "sym": "atls_d", "type": 514},
             {"target": ".text", "offset": 8, "sym": "atls_b", "type": 518},
             {"target": ".text", "offset": 12, "sym": "atls_b", "type": 519},
             {"target": ".text", "offset": 16, "sym": "atls_b", "type": 530},
             {"target": ".text", "offset": 20, "sym": "aext_tls", "type": 541},
             {"target": ".text", "offset": 24, "sym": "aext_tls", "type": 542},
             {"target": ".text", "offset": 28, "sym": "atls_d", "type": 562},
             {"target": ".text", "offset": 32, "sym": "atls_d", "type": 563},
             {"target": ".text", "offset": 36, "sym": "atls_d", "type": 564},
             {"target": ".text", "offset": 40, "sym": "atls_d", "type": 569}])
        arm_dtls_o = tmp / "arm_dtls.o"
        arm_dtls_o.write_bytes(arm_dyn_tls)
        arm_dtls_so = tmp / "libarmtls.so"
        run_cmd([LANG, "link", "--shared", "-o", arm_dtls_so, arm_dtls_o])
        asd = arm_dtls_so.read_bytes()
        asinfo, astags = parse_dynamic_tags(asd)
        if not any(p["type"] == 7 for p in asinfo["phdrs"]):
            fail("AArch64 shared TLS output missing PT_TLS")
        if (astags.get(30, 0) & 0x10) == 0:
            fail(f"AArch64 shared TLSIE missing DF_STATIC_TLS: {astags}")
        asrela = [r["type"] for r in asinfo["relas"].get(".rela.dyn", [])]
        for expected_t in (1028, 1029, 1030, 1031):
            if expected_t not in asrela:
                fail(f"AArch64 shared TLS missing dynamic reloc {expected_t}: "
                     f"{asrela}")
        astext = [s for s in asinfo["sections"] if s["name"] == ".text"][0]
        dtprel_insn = struct.unpack_from("<I", asd, astext["offset"] + 16)[0]
        if ((dtprel_insn >> 10) & 0xfff) != 8:
            fail(f"AArch64 TLSLD DTPREL_LO12_NC expected 8, got "
                 f"{(dtprel_insn >> 10) & 0xfff}")
        # AArch64 TLSLE in --shared rejected cleanly.
        res = run_cmd([LANG, "link", "--json", "--shared", "-o",
                       tmp / "arm_bad_le.so", arm_tls_o], expect=None)
        if res.returncode == 0 or '"code":-5' not in res.stdout:
            fail(f"AArch64 shared TLSLE diagnostic wrong:\n{res.stdout}")
        # AArch64 static executable with TLSIE + TLSGD + TLSLD.
        arm_st_tls = build_custom_obj(
            183,
            [{"name": ".text", "flags": SHF_ALLOC | SHF_EXECINSTR,
              "data": struct.pack(
                  "<7I",
                  0x90000000, 0xf9400000,
                  0x90000000, 0x91000000,
                  0x90000000, 0x91000000, 0x91000000),
              "align": 16},
             {"name": ".tdata",
              "flags": SHF_ALLOC | SHF_WRITE | SHF_TLS,
              "data": struct.pack("<I", 7), "align": 8},
             {"name": ".tbss", "type": 8,
              "flags": SHF_ALLOC | SHF_WRITE | SHF_TLS,
              "size": 4, "align": 8}],
            [{"name": "_start", "sec": ".text", "value": 0, "size": 28,
              "bind": "global", "type": "func"},
             {"name": "atls_a", "sec": ".tdata", "value": 0, "size": 4,
              "bind": "global", "type": "tls"},
             {"name": "atls_b", "sec": ".tbss", "value": 0, "size": 4,
              "bind": "global", "type": "tls"}],
            [{"target": ".text", "offset": 0, "sym": "atls_b", "type": 541},
             {"target": ".text", "offset": 4, "sym": "atls_b", "type": 542},
             {"target": ".text", "offset": 8, "sym": "atls_a", "type": 513},
             {"target": ".text", "offset": 12, "sym": "atls_a", "type": 514},
             {"target": ".text", "offset": 16, "sym": "atls_b", "type": 518},
             {"target": ".text", "offset": 20, "sym": "atls_b", "type": 519},
             {"target": ".text", "offset": 24, "sym": "atls_b", "type": 530}])
        arm_st_tls_o = tmp / "arm_st_tls.o"
        arm_st_tls_o.write_bytes(arm_st_tls)
        arm_st_tls_exe = tmp / "arm_st_tls.exe"
        run_cmd([LANG, "link", "-o", arm_st_tls_exe, arm_st_tls_o])
        print("PASS: AArch64 GD/LD/IE/TLSDESC TLS models (static + shared)")

        # ---- 17. Dynamic named versions, versioned .so inputs, static @@ ----
        # Shared library exporting foo@V1 (hidden) and foo@@V2 (default).
        mv_o = T.Obj()
        mv_o.text = (b"\xb8\x0b\x00\x00\x00\xc3" +  # foo@V1: return 11
                     b"\xb8\x1f\x00\x00\x00\xc3")   # foo@@V2: return 31
        mv_o.sym("foo@V1", "text", 0, 6, "global", "func")
        mv_o.sym("foo@@V2", "text", 6, 6, "global", "func")
        mv_path = tmp / "multiver.o"
        mv_path.write_bytes(mv_o.build())
        mv_so = tmp / "libmulti.so"
        run_cmd([LANG, "link", "--shared", "--soname", "libmulti.so",
                 "-o", mv_so, mv_path])
        mv_bytes = mv_so.read_bytes()
        mv_info, mv_tags = parse_dynamic_tags(mv_bytes)
        if mv_tags.get(0x6ffffffd) != 3:  # DT_VERDEFNUM: base + V1 + V2
            fail(f"libmulti.so DT_VERDEFNUM expected 3: {mv_tags}")
        mv_secs = {s["name"]: s for s in mv_info["sections"]}
        mv_ds = mv_secs[".dynsym"]
        mv_str = mv_secs[".dynstr"]
        mv_vs = mv_secs[".gnu.version"]
        foo_vers = []
        for si in range(mv_ds["size"] // 24):
            noff = struct.unpack_from("<I", mv_bytes,
                                      mv_ds["offset"] + si * 24)[0]
            nm = rd_str(mv_bytes, mv_str, noff)
            if nm == "foo":
                foo_vers.append(struct.unpack_from(
                    "<H", mv_bytes, mv_vs["offset"] + si * 2)[0])
        if sorted(foo_vers) != [3, 0x8002]:
            fail(f"libmulti.so foo versions expected [3, 0x8002], got "
                 f"{[hex(x) for x in foo_vers]}")

        # Second versioned .so exporting EXTRA_1.0.
        ex_o = T.Obj()
        ex_o.text = b"\xb8\x01\x00\x00\x00\xc3"
        ex_o.sym("baz@@EXTRA_1.0", "text", 0, 6, "global", "func")
        ex_path = tmp / "extra.o"
        ex_path.write_bytes(ex_o.build())
        ex_so = tmp / "libextra.so"
        run_cmd([LANG, "link", "--shared", "--soname", "libextra.so",
                 "-o", ex_so, ex_path])

        # Consumer dynamic executable binding foo@V1 -> libmulti.so and
        # baz@EXTRA_1.0 -> libextra.so via versioned .so inputs!
        cons_o = T.Obj()
        cons_o.text = (b"\xe8\x00\x00\x00\x00" +
                       b"\xe8\x00\x00\x00\x00\xc3")
        cons_o.sym("main", "text", 0, 11, "global", "func")
        cons_o.sym("foo@V1", "undef", 0, 0, "global", "func")
        cons_o.sym("baz@EXTRA_1.0", "undef", 0, 0, "global", "func")
        cons_o.reloc("text", 1, "foo@V1", T.R_X86_64_PLT32, -4)
        cons_o.reloc("text", 6, "baz@EXTRA_1.0", T.R_X86_64_PLT32, -4)
        cons_path = tmp / "cons.o"
        cons_path.write_bytes(cons_o.build())
        cons_exe = tmp / "cons.exe"
        run_cmd([LANG, "link", "--dynamic", "-o", cons_exe, cons_path,
                 mv_so, ex_so])
        cb = cons_exe.read_bytes()
        cinfo, ctags = parse_dynamic_tags(cb)
        if ctags.get(0x6fffffff) != 2:  # DT_VERNEEDNUM == 2
            fail(f"consumer DT_VERNEEDNUM expected 2: {ctags}")
        csecs = {s["name"]: s for s in cinfo["sections"]}
        cstr = csecs[".dynstr"]
        cvn = csecs[".gnu.version_r"]
        verneed_pairs = {}
        pos = cvn["offset"]
        for _ in range(ctags[0x6fffffff]):
            vn_ver, vn_cnt, vn_file, vn_aux, vn_next = struct.unpack_from(
                "<HHIII", cb, pos)
            fname = rd_str(cb, cstr, vn_file)
            apos = pos + vn_aux
            for _ in range(vn_cnt):
                _, vna_fl, vna_oth, vna_nm, vna_nx = struct.unpack_from(
                    "<IHHII", cb, apos)
                verneed_pairs[fname] = (rd_str(cb, cstr, vna_nm), vna_oth)
                apos += vna_nx
            pos += vn_next
        if verneed_pairs.get("libmulti.so", (None,))[0] != "V1" or \
                verneed_pairs.get("libextra.so", (None,))[0] != "EXTRA_1.0":
            fail(f"versioned .so DT_VERNEED bindings wrong: {verneed_pairs}")

        # Static link: unversioned `foo` resolves to `foo@@V2` (31), and
        # explicit `foo@V1` resolves to `foo@V1` (11) -> 31 + 11 = 42!
        st_call = T.Obj()
        # push rbx; call foo; mov ebx, eax; call foo@V1; add eax, ebx; pop rbx; ret
        st_call.text = (b"\x53"
                        b"\xe8\x00\x00\x00\x00"
                        b"\x89\xc3"
                        b"\xe8\x00\x00\x00\x00"
                        b"\x01\xd8"
                        b"\x5b\xc3")
        st_call.sym("main", "text", 0, len(st_call.text), "global", "func")
        st_call.sym("foo", "undef", 0, 0, "global", "func")
        st_call.sym("foo@V1", "undef", 0, 0, "global", "func")
        st_call.reloc("text", 2, "foo", T.R_X86_64_PLT32, -4)
        st_call.reloc("text", 9, "foo@V1", T.R_X86_64_PLT32, -4)
        st_call_path = tmp / "st_call.o"
        st_call_path.write_bytes(st_call.build())
        st_ver_exe = tmp / "st_ver.exe"
        run_cmd([LANG, "link", "-o", st_ver_exe, st_call_path, mv_path])
        run_prog(st_ver_exe, 42)
        print("PASS: named version bindings (@/@@), versioned .so inputs, "
              "static resolution")

        # ---- 18. Deterministic merging of multiple .gnu.version_d / _r ----
        SHT_GNU_VERDEF = 0x6ffffffd
        SHT_GNU_VERNEED = 0x6ffffffe
        SHT_STRTAB = 3

        def make_verdef_sec(entries):
            # entries: list of (ndx, flags, names_list)
            st = bytearray(b"\0")
            buf = bytearray()
            for idx_e, (ndx, flg, nms) in enumerate(entries):
                offs = []
                for nm in nms:
                    offs.append(len(st))
                    st.extend(nm.encode() + b"\0")
                ent_sz = 20 + len(nms) * 8
                vd_next = ent_sz if idx_e + 1 < len(entries) else 0
                buf.extend(struct.pack("<HHHHIII", 1, flg, ndx, len(nms),
                                       0, 20, vd_next))
                for j, o in enumerate(offs):
                    buf.extend(struct.pack("<II", o, 8 if j + 1 < len(offs) else 0))
            return bytes(buf), bytes(st)

        def make_verneed_sec(files):
            # files: list of (fname, [(vname, flags, other), ...])
            st = bytearray(b"\0")
            buf = bytearray()
            for idx_f, (fn, auxes) in enumerate(files):
                foff = len(st)
                st.extend(fn.encode() + b"\0")
                aoffs = []
                for vn, _, _ in auxes:
                    aoffs.append(len(st))
                    st.extend(vn.encode() + b"\0")
                ent_sz = 16 + len(auxes) * 16
                vn_next = ent_sz if idx_f + 1 < len(files) else 0
                buf.extend(struct.pack("<HHIII", 1, len(auxes), foff, 16, vn_next))
                for j, (vn, flg, oth) in enumerate(auxes):
                    buf.extend(struct.pack("<IHHII", 0, flg, oth, aoffs[j],
                                           16 if j + 1 < len(auxes) else 0))
            return bytes(buf), bytes(st)

        vd1, vds1 = make_verdef_sec([(2, 0, ["VER_1"]),
                                     (3, 0, ["VER_2", "VER_1"])])
        vn1, vns1 = make_verneed_sec([("libdep.so", [("DEP_1", 0, 4)])])
        mv1 = build_custom_obj(
            62,
            [{"name": ".text", "flags": SHF_ALLOC | SHF_EXECINSTR,
              "data": b"\xc3" * 4, "align": 16},
             {"name": ".gnu.version_d.str", "type": SHT_STRTAB, "data": vds1},
             {"name": ".gnu.version_d", "type": SHT_GNU_VERDEF,
              "flags": SHF_ALLOC, "data": vd1, "align": 4,
              "link": ".gnu.version_d.str", "info": 2},
             {"name": ".gnu.version_r.str", "type": SHT_STRTAB, "data": vns1},
             {"name": ".gnu.version_r", "type": SHT_GNU_VERNEED,
              "flags": SHF_ALLOC, "data": vn1, "align": 4,
              "link": ".gnu.version_r.str", "info": 1},
             {"name": ".gnu.version", "type": SHT_GNU_VERSYM,
              "flags": SHF_ALLOC, "data": struct.pack("<HHH", 0, 2, 4),
              "align": 2, "entsize": 2}],
            [{"name": "fn_a", "sec": ".text", "value": 0, "size": 1,
              "bind": "global", "type": "func"},
             {"name": "dep_a", "sec": "undef", "bind": "global",
              "type": "func"}],
            [])

        vd2, vds2 = make_verdef_sec([(2, 0, ["VER_2", "VER_1"]),
                                     (3, 0, ["VER_3", "VER_2"])])
        vn2, vns2 = make_verneed_sec([("libdep.so", [("DEP_2", 0, 4)]),
                                      ("libother.so", [("OTH_1", 0, 5)])])
        mv2 = build_custom_obj(
            62,
            [{"name": ".text", "flags": SHF_ALLOC | SHF_EXECINSTR,
              "data": b"\xc3" * 4, "align": 16},
             {"name": ".gnu.version_d.str", "type": SHT_STRTAB, "data": vds2},
             {"name": ".gnu.version_d", "type": SHT_GNU_VERDEF,
              "flags": SHF_ALLOC, "data": vd2, "align": 4,
              "link": ".gnu.version_d.str", "info": 2},
             {"name": ".gnu.version_r.str", "type": SHT_STRTAB, "data": vns2},
             {"name": ".gnu.version_r", "type": SHT_GNU_VERNEED,
              "flags": SHF_ALLOC, "data": vn2, "align": 4,
              "link": ".gnu.version_r.str", "info": 2},
             {"name": ".gnu.version", "type": SHT_GNU_VERSYM,
              "flags": SHF_ALLOC, "data": struct.pack("<HHH", 0, 3, 5),
              "align": 2, "entsize": 2}],
            [{"name": "fn_b", "sec": ".text", "value": 0, "size": 1,
              "bind": "global", "type": "func"},
             {"name": "oth_b", "sec": "undef", "bind": "global",
              "type": "func"}],
            [])

        mv1_p = tmp / "merge_v1.o"
        mv2_p = tmp / "merge_v2.o"
        mv1_p.write_bytes(mv1)
        mv2_p.write_bytes(mv2)
        # Relocatable merge of multiple .gnu.version_d and .gnu.version_r.
        mrel1 = tmp / "merged_v1.rel.o"
        mrel2 = tmp / "merged_v2.rel.o"
        run_cmd([LANG, "link", "--relocatable", "-o", mrel1, mv1_p, mv2_p])
        run_cmd([LANG, "link", "--relocatable", "-o", mrel2, mv1_p, mv2_p])
        if mrel1.read_bytes() != mrel2.read_bytes():
            fail("relocatable version merging not deterministic")
        mrinfo = T.parse_elf(mrel1.read_bytes())
        mrsecs = {s["name"]: s for s in mrinfo["sections"]}
        if mrsecs[".gnu.version_d"]["info"] != 3:  # VER_1, VER_2, VER_3
            fail(f"merged relocatable verdef count expected 3: "
                 f"{mrsecs['.gnu.version_d']}")
        if mrsecs[".gnu.version_r"]["info"] != 2:  # libdep.so, libother.so
            fail(f"merged relocatable verneed count expected 2: "
                 f"{mrsecs['.gnu.version_r']}")
        # Shared merge of multiple .gnu.version_d and .gnu.version_r.
        msh1 = tmp / "libmerged_v1.so"
        msh2 = tmp / "libmerged_v2.so"
        run_cmd([LANG, "link", "--shared", "-o", msh1, mv1_p, mv2_p])
        run_cmd([LANG, "link", "--shared", "-o", msh2, mv1_p, mv2_p])
        if msh1.read_bytes() != msh2.read_bytes():
            fail("shared version merging not deterministic")
        _, mshtags = parse_dynamic_tags(msh1.read_bytes())
        if mshtags.get(0x6ffffffd) != 4:  # base + VER_1 + VER_2 + VER_3
            fail(f"shared merged DT_VERDEFNUM expected 4: {mshtags}")
        if mshtags.get(0x6fffffff) != 2:  # libdep.so + libother.so
            fail(f"shared merged DT_VERNEEDNUM expected 2: {mshtags}")
        print("PASS: deterministic merging of multiple .gnu.version_d / _r "
              "(relocatable + shared)")

        # ---- 19. SHT_REL input relocations with implicit addends ----
        # x86-64 main loads a 32-bit value from .rodata with R_X86_64_PC32
        # whose addend -4 lives in the instruction displacement field.
        rel_text = b"\x8b\x05" + struct.pack("<i", -4) + b"\xc3"
        rel_o = build_custom_obj(
            62,
            [{"name": ".text", "flags": SHF_ALLOC | SHF_EXECINSTR,
              "data": rel_text, "align": 16},
             {"name": ".rodata", "flags": SHF_ALLOC,
              "data": struct.pack("<I", 42), "align": 8}],
            [{"name": "main", "sec": ".text", "value": 0,
              "size": len(rel_text), "bind": "global", "type": "func"},
             {"name": "val", "sec": ".rodata", "value": 0, "size": 4,
              "bind": "global", "type": "object"}],
            [{"target": ".text", "offset": 2, "sym": "val",
              "type": 2}],  # R_X86_64_PC32
            rel_format="rel")
        rel_path = tmp / "sht_rel.o"
        rel_path.write_bytes(rel_o)
        rel_exe = tmp / "sht_rel.exe"
        run_cmd([LANG, "link", "-o", rel_exe, rel_path])
        run_prog(rel_exe, 42)
        print("PASS: x86-64 SHT_REL PC32 implicit addend linking")

        # AArch64 SHT_REL with ABS64 implicit addend.
        arm_rel_o = build_custom_obj(
            183,
            [{"name": ".text", "flags": SHF_ALLOC | SHF_EXECINSTR,
              "data": b"\x1f\x20\x03\xd5" * 2, "align": 16},
             {"name": ".data", "flags": SHF_ALLOC | SHF_WRITE,
              "data": struct.pack("<QQ", 0, 0), "align": 8}],
            [{"name": "main", "sec": ".text", "value": 0, "size": 8,
              "bind": "global", "type": "func"},
             {"name": "target", "sec": ".data", "value": 0, "size": 8,
              "bind": "global", "type": "object"}],
            [{"target": ".data", "offset": 0, "sym": "target",
              "type": 257},  # R_AARCH64_ABS64
             {"target": ".data", "offset": 8, "sym": "target",
              "type": 257}],
            rel_format="rel")
        arm_rel_path = tmp / "arm_sht_rel.o"
        arm_rel_path.write_bytes(arm_rel_o)
        arm_rel_exe = tmp / "arm_sht_rel.exe"
        run_cmd([LANG, "link", "-o", arm_rel_exe, arm_rel_path])
        arm_rel_so = tmp / "arm_sht_rel.so"
        run_cmd([LANG, "link", "--shared", "-o", arm_rel_so, arm_rel_path])
        ar_data = [s for s in T.parse_elf(
            arm_rel_so.read_bytes())["sections"] if s["name"] == ".data"][0]
        raw = arm_rel_so.read_bytes()
        ptr = struct.unpack_from("<Q", raw, ar_data["offset"])[0]
        ptr2 = struct.unpack_from("<Q", raw, ar_data["offset"] + 8)[0]
        if ptr == 0 or ptr != ptr2:
            fail(f"AArch64 SHT_REL implicit addends wrong: {ptr:#x} {ptr2:#x}")
        print("PASS: AArch64 SHT_REL ABS64 implicit addend linking")

        # ---- 20. AArch64 R_AARCH64_LD64_GOTPAGE_LO15 ----
        R_AARCH64_LD64_GOTPAGE_LO15 = 313
        import test_arm64_link as A2  # noqa: E402
        gp = A2.Arm64Obj()
        # adrp x9, :got:dummy; ldr x10, [x9, #:gotpage_lo15:dummy]
        # ldr x10, [x9, #:gotpage_lo15:val]; ldr w0, [x10]; ret
        gp.text = struct.pack(
            "<IIIII",
            0x90000009,  # adrp x9, ...
            0xF940012A,  # ldr x10, [x9, ...] (first GOT slot)
            0xF940012A,  # ldr x10, [x9, ...] (second GOT slot)
            0xB9400140,  # ldr w0, [x10]
            0xD65F03C0)  # ret
        gp.rodata = struct.pack("<I", 0) + struct.pack("<I", 42)
        gp.sym("main", "text", 0, 20, "global", "func")
        gp.sym("dummy", "rodata", 0, 4, "global", "object")
        gp.sym("val", "rodata", 4, 4, "global", "object")
        gp.reloc("text", 0, "dummy", A2.R_AARCH64_ADR_GOT_PAGE)
        gp.reloc("text", 4, "dummy", R_AARCH64_LD64_GOTPAGE_LO15)
        gp.reloc("text", 8, "val", R_AARCH64_LD64_GOTPAGE_LO15)
        gp_o = tmp / "arm_gotpage.o"
        gp_o.write_bytes(gp.build())
        gp_exe = tmp / "arm_gotpage.exe"
        run_cmd([LANG, "link", "-o", gp_exe, gp_o])
        # QEMU execution check when available.
        qemu = shutil.which("qemu-aarch64-static") or shutil.which(
            "qemu-aarch64")
        if qemu is not None:
            qres = subprocess.run([qemu, str(gp_exe)], capture_output=True)
            if qres.returncode != 42:
                fail(f"LD64_GOTPAGE_LO15 qemu rc={qres.returncode} "
                     f"stderr={qres.stderr!r}")
        # Shared output carries section headers; verify the patched immediate
        # fields encode consecutive GOT slot offsets from the GOT page base.
        gp_so = tmp / "libarm_gotpage.so"
        run_cmd([LANG, "link", "--shared", "-o", gp_so, gp_o])
        gdata = gp_so.read_bytes()
        ginfo = T.parse_elf(gdata)
        gtext = [x for x in ginfo["sections"] if x["name"] == ".text"][0]
        w = [struct.unpack_from("<I", gdata, gtext["offset"] + i * 4)[0]
             for i in range(3)]
        imm0 = (w[1] >> 10) & 0xfff
        imm1 = (w[2] >> 10) & 0xfff
        if imm1 != imm0 + 1:
            fail(f"LD64_GOTPAGE_LO15 immediates not consecutive: "
                 f"{imm0:#x} {imm1:#x}")
        print("PASS: AArch64 R_AARCH64_LD64_GOTPAGE_LO15 static/shared")

        # ---- 21. TLSDESC -> TLSLE relaxation in static executables ----
        # x86-64: lea x@tlsdesc(%rip), %rax; call *x@tlscall(%rax); ret
        # relaxes to: mov $tpoff, %rax; data16 nop; ret
        tx = build_custom_obj(
            62,
            [{"name": ".text", "type": 1, "flags": 6, "align": 16,
              "data": b"\x48\x8d\x05\x00\x00\x00\x00\xff\x10\xc3"},
             {"name": ".tdata", "type": 1, "flags": 0x403, "align": 8,
              "data": struct.pack("<Q", 0x1122334455667788)}],
            [{"name": "main", "sec": ".text", "value": 0, "size": 10,
              "bind": "global", "type": "func"},
             {"name": "tvar", "sec": ".tdata", "value": 0, "size": 8,
              "bind": "global", "type": "tls"}],
            [{"target": ".text", "offset": 3, "sym": "tvar",
              "type": 34, "addend": -4},
             {"target": ".text", "offset": 7, "sym": "tvar",
              "type": 35, "addend": 0}])
        tx_o = tmp / "tlsdesc_relax_x64.o"
        tx_o.write_bytes(tx)
        tx_exe = tmp / "tlsdesc_relax_x64.exe"
        run_cmd([LANG, "link", "-o", tx_exe, tx_o])
        tx_data = tx_exe.read_bytes()
        tx_info = T.parse_elf(tx_data)
        tx_seg = [p for p in tx_info["phdrs"]
                  if p["type"] == 1 and (p["flags"] & 1)][0]
        tx_bytes = tx_data[tx_seg["offset"]:tx_seg["offset"] + tx_seg["filesz"]]
        # Startup stub precedes user .text; find the relaxed mov $tpoff, %rax; data16 nop; ret
        expected_x64 = b"\x48\xc7\xc0" + struct.pack("<i", -8) + b"\x66\x90\xc3"
        if expected_x64 not in tx_bytes:
            fail(f"x86-64 TLSDESC relaxation bytes {expected_x64.hex()} not found in RX segment")

        # AArch64: adrp/ldr/add/blr relaxes to nop/nop/movz/movk
        ta = build_custom_obj(
            183,
            [{"name": ".text", "type": 1, "flags": 6, "align": 16,
              "data": struct.pack(
                  "<IIIII",
                  0x90000000,  # adrp x0, ...
                  0xf9400001,  # ldr x1, [x0, ...]
                  0x91000000,  # add x0, x0, ...
                  0xd63f0020,  # blr x1
                  0xd65f03c0,  # ret
              )},
             {"name": ".tdata", "type": 1, "flags": 0x403, "align": 8,
              "data": struct.pack("<Q", 0x1122334455667788)}],
            [{"name": "main", "sec": ".text", "value": 0, "size": 20,
              "bind": "global", "type": "func"},
             {"name": "tvar", "sec": ".tdata", "value": 0, "size": 8,
              "bind": "global", "type": "tls"}],
            [{"target": ".text", "offset": 0, "sym": "tvar",
              "type": 562, "addend": 0},
             {"target": ".text", "offset": 4, "sym": "tvar",
              "type": 563, "addend": 0},
             {"target": ".text", "offset": 8, "sym": "tvar",
              "type": 564, "addend": 0},
             {"target": ".text", "offset": 12, "sym": "tvar",
              "type": 569, "addend": 0}])
        ta_o = tmp / "tlsdesc_relax_a64.o"
        ta_o.write_bytes(ta)
        ta_exe = tmp / "tlsdesc_relax_a64.exe"
        run_cmd([LANG, "link", "-o", ta_exe, ta_o])
        ta_data = ta_exe.read_bytes()
        ta_info = T.parse_elf(ta_data)
        ta_seg = [p for p in ta_info["phdrs"]
                  if p["type"] == 1 and (p["flags"] & 1)][0]
        ta_bytes = ta_data[ta_seg["offset"]:ta_seg["offset"] + ta_seg["filesz"]]
        expected_a64 = struct.pack(
            "<IIIII",
            0xd503201f,                 # nop
            0xd503201f,                 # nop
            0xd2a00000 | (0 << 5),      # movz x0, #0, lsl #16
            0xf2800000 | (0 << 5),      # movk x0, #0
            0xd65f03c0,                 # ret
        )
        if expected_a64 not in ta_bytes:
            fail(f"AArch64 TLSDESC relaxation sequence not found in RX segment")
        print("PASS: x86-64 and AArch64 TLSDESC -> TLSLE static relaxation")

        # ---- 22. DT_INIT_ARRAY / DT_FINI_ARRAY in shared/dynamic outputs ----
        cc = shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
        if cc is not None:
            init_c = tmp / "init_fini.c"
            init_c.write_text(
                "static int g_val = 0;\n"
                "__attribute__((constructor)) static void my_ctor(void) { g_val = 77; }\n"
                "__attribute__((destructor)) static void my_dtor(void) { g_val = 0; }\n"
                "int get_init_val(void) { return g_val; }\n"
            )
            init_o = tmp / "init_fini.o"
            run_cmd([cc, "-c", "-fPIC", "-O1", "-fno-stack-protector",
                     "-ffunction-sections", str(init_c), "-o", init_o])
            init_so = tmp / "libinit_fini.so"
            run_cmd([LANG, "link", "--shared", "--gc-sections",
                     "-o", init_so, init_o])
            idata = init_so.read_bytes()
            iinfo, idyn = parse_dynamic_tags(idata)
            inames = {s["name"] for s in iinfo["sections"]}
            if ".init_array" not in inames or ".fini_array" not in inames:
                fail(f"Missing .init_array/.fini_array in shared lib: {inames}")
            # DT_INIT_ARRAY=25, DT_FINI_ARRAY=26, DT_INIT_ARRAYSZ=27, DT_FINI_ARRAYSZ=28
            for tag in (25, 26, 27, 28):
                if tag not in idyn or idyn[tag] == 0:
                    fail(f"Missing dynamic tag {tag} in shared lib: {idyn}")
            # Actually dlopen() the shared library and verify constructor ran!
            import ctypes
            lib = ctypes.CDLL(str(init_so))
            lib.get_init_val.restype = ctypes.c_int
            got = lib.get_init_val()
            if got != 77:
                fail(f"Shared library constructor did not run: got {got}")
            print("PASS: DT_INIT_ARRAY / DT_FINI_ARRAY shared emission and execution")

            # ---- 23. --gc-sections and --icf on --shared + R_X86_64_PC64 ICF ----
            gc_c = tmp / "shared_gc_icf.c"
            gc_c.write_text(
                "static int dead_helper(int x) { return x * 13 + 7; }\n"
                "__attribute__((visibility(\"hidden\"))) int dead_hidden(int x) { return dead_helper(x) + 1; }\n"
                "int dup_a(int x) { return x + 42; }\n"
                "int dup_b(int x) { return x + 42; }\n"
                "int live_entry(int x) { return dup_a(x) + dup_b(x); }\n"
            )
            gc_o = tmp / "shared_gc_icf.o"
            run_cmd([cc, "-c", "-fPIC", "-O1", "-fno-stack-protector",
                     "-ffunction-sections", str(gc_c), "-o", gc_o])
            so_plain = tmp / "libplain.so"
            so_gc_icf = tmp / "libgc_icf.so"
            run_cmd([LANG, "link", "--shared", "-o", so_plain, gc_o])
            run_cmd([LANG, "link", "--shared", "--gc-sections", "--icf",
                     "-o", so_gc_icf, gc_o])
            p_info = T.parse_elf(so_plain.read_bytes())
            g_info = T.parse_elf(so_gc_icf.read_bytes())
            p_text = [s for s in p_info["sections"] if s["name"] == ".text"][0]
            g_text = [s for s in g_info["sections"] if s["name"] == ".text"][0]
            if g_text["size"] >= p_text["size"]:
                fail(f"Shared --gc-sections --icf did not shrink .text: "
                     f"{g_text['size']} vs {p_text['size']}")
            # Verify dup_a and dup_b folded to the same address and execute!
            lib2 = ctypes.CDLL(str(so_gc_icf))
            addr_a = ctypes.cast(lib2.dup_a, ctypes.c_void_p).value
            addr_b = ctypes.cast(lib2.dup_b, ctypes.c_void_p).value
            if addr_a != addr_b:
                fail(f"Shared --icf did not fold dup_a/dup_b: "
                     f"{addr_a:#x} vs {addr_b:#x}")
            lib2.live_entry.argtypes = [ctypes.c_int]
            lib2.live_entry.restype = ctypes.c_int
            if lib2.live_entry(5) != 94:
                fail(f"Shared GC+ICF lib returned wrong value: {lib2.live_entry(5)}")

            # Verify R_X86_64_PC64 (type 24) is accepted by ICF.
            pc64_o1 = T.Obj()
            pc64_o1.text = b"\x48\xb8" + b"\x00" * 8 + b"\xc3"
            pc64_o1.rodata = b"hello\0"
            pc64_o1.sym("main", "text", 0, 11, "global", "func")
            pc64_o1.sym("s0", "rodata", 0, 6, "global", "object")
            pc64_o1.reloc("text", 2, "s0", 24, 0)  # R_X86_64_PC64
            pc64_o2 = T.Obj()
            pc64_o2.text = b"\x48\xb8" + b"\x00" * 8 + b"\xc3"
            pc64_o2.sym("dup_pc64", "text", 0, 11, "global", "func")
            pc64_o2.sym("s0", "undef", 0, 0, "global", "object")
            pc64_o2.reloc("text", 2, "s0", 24, 0)  # R_X86_64_PC64
            p1 = tmp / "pc64_1.o"
            p2 = tmp / "pc64_2.o"
            p1.write_bytes(pc64_o1.build())
            p2.write_bytes(pc64_o2.build())
            e_no = tmp / "pc64_no.exe"
            e_icf = tmp / "pc64_icf.exe"
            run_cmd([LANG, "link", "-o", e_no, p1, p2])
            run_cmd([LANG, "link", "--icf", "-o", e_icf, p1, p2])
            t_no = [p for p in T.parse_elf(e_no.read_bytes())["phdrs"]
                    if p["type"] == 1 and (p["flags"] & 1)][0]["filesz"]
            t_icf = [p for p in T.parse_elf(e_icf.read_bytes())["phdrs"]
                     if p["type"] == 1 and (p["flags"] & 1)][0]["filesz"]
            if t_icf >= t_no:
                fail(f"ICF did not fold R_X86_64_PC64 sections: {t_icf} vs {t_no}")
            print("PASS: --gc-sections / --icf on --shared and R_X86_64_PC64 ICF")

        # ---- 23b. IFUNC and unsupported-relocation diagnostics on both arches ----
        for machine, label, badtype in (
            (62, "x86_64", 99),
            (183, "aarch64", 999),
        ):
            ifunc_obj = build_custom_obj(
                machine,
                [{"name": ".text", "flags": 0x6, "data": b"\xc3", "align": 16}],
                [{"name": "main", "sec": ".text", "value": 0, "size": 1,
                  "bind": "global", "type": "func"},
                 {"name": "resolver", "sec": ".text", "value": 0, "size": 1,
                  "bind": "global", "type": "ifunc"}],
                [])
            ip = tmp / f"{label}_ifunc.o"
            ip.write_bytes(ifunc_obj)
            res = run_cmd([LANG, "link", "--json", "-o", tmp / "ifunc_out",
                           ip], expect=None)
            if res.returncode == 0 or "STT_GNU_IFUNC" not in res.stdout:
                fail(f"{label} STT_GNU_IFUNC diagnostic wrong: rc="
                     f"{res.returncode} out={res.stdout!r} err={res.stderr!r}")
            if (tmp / "ifunc_out").exists():
                fail(f"{label} IFUNC link created output")
            badrel_obj = build_custom_obj(
                machine,
                [{"name": ".text", "flags": 0x6, "data": b"\x00" * 8,
                  "align": 16}],
                [{"name": "main", "sec": ".text", "value": 0, "size": 8,
                  "bind": "global", "type": "func"}],
                [{"target": ".text", "offset": 0, "sym": "main",
                  "type": badtype}])
            bp = tmp / f"{label}_badrel.o"
            bp.write_bytes(badrel_obj)
            res = run_cmd([LANG, "link", "--json", "-o",
                           tmp / f"{label}_badrel_out", bp], expect=None)
            if res.returncode == 0 or \
                    "unsupported relocation" not in res.stdout or \
                    f"type {badtype}" not in res.stdout:
                fail(f"{label} unsupported relocation diagnostic wrong: "
                     f"rc={res.returncode} out={res.stdout!r} "
                     f"err={res.stderr!r}")
            if (tmp / f"{label}_badrel_out").exists():
                fail(f"{label} unsupported relocation created output")
        print("PASS: IFUNC and unsupported relocation fail-loud diagnostics")

        # ---- 24. Debug/unwind metadata across backends/link modes ----
        hello_lore = ROOT / "tests" / "conformance" / "hello.lore"
        raw_backends = (
            ("direct", ["--backend=direct"], "x86_64"),
            ("fast", ["--backend=fast"], "x86_64"),
            ("arm64", ["--backend=arm64"], "aarch64"),
            ("fast-arm64", ["--backend=fast", "--target=aarch64"],
             "aarch64"),
        )
        # Minimal freestanding runtime stubs so LLVM clang objects can be
        # linked by the built-in linker for metadata-mode validation.
        stub_c = tmp / "llvm_rt_stub.c"
        stub_c.write_text(
            "#include <stddef.h>\n"
            "void *lang_rt_alloc(size_t n){(void)n;return 0;}\n"
            "void lang_rt_free(void *p){(void)p;}\n"
            "void lang_rt_trap(const char *c,const char *m){(void)c;"
            "(void)m;for(;;){}}\n"
            "void lang_rt_frame_push(const void *f){(void)f;}\n"
            "void lang_rt_frame_pop(void){}\n")
        clang = shutil.which("clang")
        if clang is None:
            fail("clang is required for LLVM backend metadata tests")
        stub_x86 = tmp / "llvm_rt_stub_x86.o"
        run_cmd([clang, "-c", "-ffreestanding", "-fno-pie",
                 "-fno-asynchronous-unwind-tables", "-fno-unwind-tables",
                 "-O0", str(stub_c), "-o", str(stub_x86)])
        stub_arm = tmp / "llvm_rt_stub_arm.o"
        run_cmd([clang, "--target=aarch64-linux-gnu", "-c",
                 "-ffreestanding", "-fno-pie",
                 "-fno-asynchronous-unwind-tables", "-fno-unwind-tables",
                 "-O0", str(stub_c), "-o", str(stub_arm)])
        libc_candidates = (
            "/usr/lib/libc.so.6", "/usr/lib64/libc.so.6",
            "/lib/x86_64-linux-gnu/libc.so.6", "/lib64/libc.so.6")
        libc_path = next((p for p in libc_candidates
                          if Path(p).exists()), None)
        if libc_path is None:
            fail("a system x86-64 libc.so.6 is required for dynamic "
                 "debug/unwind execution tests")
        all_backends = list(raw_backends) + [
            ("llvm", ["--backend=llvm"], "x86_64"),
            ("llvm-arm64", ["--backend=llvm", "--target=aarch64"],
             "aarch64"),
        ]
        for name, args, arch in all_backends:
            dobj = tmp / f"dbg_{name}.o"
            run_cmd([LANG, "build", *args, "--emit=obj", hello_lore,
                     "-o", dobj])
            obj_bytes = dobj.read_bytes()
            oinfo = check_eh_hdr_sections(obj_bytes, f"{name}/object", False)
            onames = {sec["name"] for sec in oinfo["sections"]}
            for need in (".debug_line", ".debug_info", ".debug_abbrev",
                         ".debug_str", ".eh_frame", ".rela.debug_line",
                         ".rela.debug_info", ".rela.eh_frame"):
                if need not in onames:
                    fail(f"{name} ET_REL missing {need}: {sorted(onames)}")
            check_eh_tools(dobj, f"{name}/object", False)
            link_inputs = [str(dobj)]
            if name.startswith("llvm"):
                link_inputs.append(str(stub_x86 if arch == "x86_64"
                                       else stub_arm))
            # static linked executable
            dstatic = tmp / f"dbg_{name}.static"
            run_cmd([LANG, "link", "-o", dstatic, *link_inputs])
            dstatic.chmod(0o755)
            check_eh_hdr_sections(dstatic.read_bytes(),
                                  f"{name}/static", True)
            check_eh_tools(dstatic, f"{name}/static", True)
            if arch == "x86_64":
                run_prog(dstatic, 0)
            else:
                run_cmd([QEMU_AARCH64, str(dstatic)])
            # PIE linked executable
            dpie = tmp / f"dbg_{name}.pie"
            run_cmd([LANG, "link", "--pie", "-o", dpie, *link_inputs])
            dpie.chmod(0o755)
            check_eh_hdr_sections(dpie.read_bytes(), f"{name}/pie", True)
            check_eh_tools(dpie, f"{name}/pie", True)
            if arch == "x86_64":
                run_prog(dpie, 0)
            else:
                run_cmd([QEMU_AARCH64, str(dpie)])
            # shared object
            dso = tmp / f"dbg_{name}.so"
            run_cmd([LANG, "link", "--shared", "-o", dso, *link_inputs])
            check_eh_hdr_sections(dso.read_bytes(), f"{name}/shared", True)
            check_eh_tools(dso, f"{name}/shared", True)
            if arch == "x86_64":
                import ctypes
                lib = ctypes.CDLL(str(dso))
                if lib.main() != 0:
                    fail(f"{name}/shared: loaded main returned nonzero")
            # dynamic executable and dynamic PIE
            dyn_inputs = list(link_inputs)
            if arch == "x86_64":
                dyn_inputs.append(libc_path)
                dyn_needed = []
            else:
                dyn_needed = ["--needed", "libc.so.6"]
            ddy = tmp / f"dbg_{name}.dyn"
            run_cmd([LANG, "link", "--dynamic", *dyn_needed, "-o", ddy,
                     *dyn_inputs])
            ddy.chmod(0o755)
            check_eh_hdr_sections(ddy.read_bytes(), f"{name}/dynamic", True)
            check_eh_tools(ddy, f"{name}/dynamic", True)
            if arch == "x86_64":
                run_prog(ddy, 0)
            ddyp = tmp / f"dbg_{name}.dynpie"
            run_cmd([LANG, "link", "--dynamic-pie", *dyn_needed, "-o",
                     ddyp, *dyn_inputs])
            ddyp.chmod(0o755)
            check_eh_hdr_sections(ddyp.read_bytes(),
                                  f"{name}/dynamic-pie", True)
            check_eh_tools(ddyp, f"{name}/dynamic-pie", True)
            if arch == "x86_64":
                run_prog(ddyp, 0)
            # relocatable output and round-trip
            drel = tmp / f"dbg_{name}.rel.o"
            run_cmd([LANG, "link", "--relocatable", "-o", drel, *link_inputs])
            rinfo = check_eh_hdr_sections(drel.read_bytes(),
                                          f"{name}/relocatable", False)
            if rinfo["type"] != 1:
                fail(f"{name} relocatable debug output is not ET_REL")
            rnames = {sec["name"] for sec in rinfo["sections"]}
            for need in (".debug_line", ".debug_info", ".debug_abbrev",
                         ".debug_str", ".eh_frame", ".rela.debug_line",
                         ".rela.debug_info", ".rela.eh_frame"):
                if need not in rnames:
                    fail(f"{name} relocatable debug output missing {need}: "
                         f"{sorted(rnames)}")
            for sec in rinfo["sections"]:
                if (sec["name"].startswith(".debug_") or
                        sec["name"] in (".eh_frame",)):
                    if sec["flags"] & 2:
                        fail(f"{name} debug section {sec['name']} unexpectedly "
                             f"allocated")
            check_eh_tools(drel, f"{name}/relocatable", False)
            drel_exe = tmp / f"dbg_{name}_rel.exe"
            run_cmd([LANG, "link", "-o", drel_exe, str(drel)])
            drel_exe.chmod(0o755)
            check_eh_hdr_sections(drel_exe.read_bytes(),
                                  f"{name}/relocatable-relink", True)
            check_eh_tools(drel_exe, f"{name}/relocatable-relink", True)
            if arch == "x86_64":
                run_prog(drel_exe, 0)
            else:
                run_cmd([QEMU_AARCH64, str(drel_exe)])
            # fast x86-64 also emits non-empty .debug_loc for pinned locals
            if name == "fast":
                loc_src = tmp / "dbg_fast_loc.lore"
                loc_src.write_text("""fn add(a: i32, b: i32) -> i32 {
  return a + b;
}
fn main() -> i32 {
  i32 a = 1;
  i32 b = 2;
  i32 c = 3;
  i32 d = 4;
  i32 e = 5;
  i32 f = 6;
  while a < 10 {
    a = add(a, 1);
    b = add(b, 2);
    c = add(c, 3);
    d = add(d, 4);
    e = add(e, 5);
    f = add(f, 6);
  }
  return a + b + c + d + e + f - 210;
}
""")
                floc = tmp / "dbg_fast_loc.o"
                run_cmd([LANG, "build", "--backend=fast", "--emit=obj",
                         loc_src, "-o", floc])
                fl_info = T.parse_elf(floc.read_bytes())
                fl_by = {sec["name"]: sec for sec in fl_info["sections"]}
                if fl_by.get(".debug_loc", {}).get("size", 0) <= 0 or \
                        ".rela.debug_loc" not in fl_by:
                    fail("fast object missing non-empty .debug_loc/"
                         ".rela.debug_loc")
                for mode, link_flags in (
                        ("static", []), ("pie", ["--pie"]),
                        ("shared", ["--shared"]),
                        ("dynamic", ["--dynamic"]),
                        ("dynamic-pie", ["--dynamic-pie"]),
                        ("relocatable", ["--relocatable"])):
                    out = tmp / f"dbg_fast_loc.{mode}"
                    extra = [libc_path] if mode in ("dynamic",
                                                    "dynamic-pie") else []
                    run_cmd([LANG, "link", *link_flags, "-o", out, floc,
                             *extra])
                    loc_expected = mode != "relocatable"
                    check_eh_hdr_sections(out.read_bytes(),
                                          f"fast-loc/{mode}", loc_expected)
                    linfo = T.parse_elf(out.read_bytes())
                    lby = {sec["name"]: sec for sec in linfo["sections"]}
                    if lby.get(".debug_loc", {}).get("size", 0) <= 0:
                        fail(f"fast-loc/{mode}: missing merged .debug_loc")
                floc_dump = run_cmd(["readelf", "--debug-dump=loc", str(floc)])
                for marker in ("DW_OP_reg10", "DW_OP_reg11", "DW_OP_fbreg"):
                    if marker not in floc_dump.stdout:
                        fail(f"fast .debug_loc missing {marker}")
        print("PASS: DWARF/unwind metadata across backends "
              "(static/PIE/shared/dynamic/dynamic-pie/relocatable + tools)")

        # Fail-closed diagnostics for unsupported/unresolved debug relocations.
        bad_debug = build_custom_obj(
            62,
            [{"name": ".text", "flags": 0x6, "data": b"\x31\xc0\xc3",
              "align": 16},
             {"name": ".debug_info", "flags": 0, "data": b"\0" * 8,
              "align": 1}],
            [{"name": "main", "sec": ".text", "value": 0, "size": 3,
              "bind": "global", "type": "func"}],
            [{"target": ".debug_info", "offset": 0, "sym": "main",
              "type": 99}])
        badp = tmp / "bad_debug_reloc.o"
        badp.write_bytes(bad_debug)
        res = run_cmd([LANG, "link", "--json", "-o", tmp / "bad_debug_out",
                       badp], expect=None)
        if res.returncode == 0 or '"code":-5' not in res.stdout or \
                "unsupported relocation type in debug/unwind section" \
                not in res.stdout:
            fail(f"unsupported debug reloc diagnostic wrong: rc="
                 f"{res.returncode} out={res.stdout!r} err={res.stderr!r}")
        if (tmp / "bad_debug_out").exists():
            fail("unsupported debug relocation created output")
        undef_debug = build_custom_obj(
            62,
            [{"name": ".text", "flags": 0x6, "data": b"\x31\xc0\xc3",
              "align": 16},
             {"name": ".debug_info", "flags": 0, "data": b"\0" * 8,
              "align": 1}],
            [{"name": "main", "sec": ".text", "value": 0, "size": 3,
              "bind": "global", "type": "func"},
             {"name": "ghost_debug", "sec": "undef", "value": 0, "size": 0,
              "bind": "global", "type": "object"}],
            [{"target": ".debug_info", "offset": 0, "sym": "ghost_debug",
              "type": 1}])
        undefp = tmp / "undef_debug_reloc.o"
        undefp.write_bytes(undef_debug)
        res = run_cmd([LANG, "link", "--json", "-o",
                       tmp / "undef_debug_out", undefp], expect=None)
        if res.returncode == 0 or '"code":-6' not in res.stdout or \
                "ghost_debug" not in res.stdout:
            fail(f"unresolved debug reloc diagnostic wrong: rc="
                 f"{res.returncode} out={res.stdout!r} err={res.stderr!r}")
        if (tmp / "undef_debug_out").exists():
            fail("unresolved debug relocation created output")
        print("PASS: fail-closed unsupported/unresolved debug reloc "
              "diagnostics")

        print("ALL LINKER GAP TESTS PASSED")
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    main()
