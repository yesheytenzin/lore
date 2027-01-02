#!/usr/bin/env python3
"""Focused tests for direct x64 SSA register allocation and .debug_line."""
from __future__ import annotations

import os
import re
import resource
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SRC = ROOT / "src"
LANG = ROOT / "build" / "lang"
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

SAMPLE = """fn mix(a: i32, b: i32) -> i32 {
    i32 x = a + b;
    i32 y = x * 2;
    i32 z = y - a;
    return z + 7;
}

fn main() -> i32 {
    i32 s = 0;
    i32 i = 0;
    while i < 5 {
        s = s + mix(i, s);
        i = i + 1;
    }
    print_i32(s);
    print_nl();
    return 0;
}
"""

SPILL_SRC = """fn sum8(a: i64, b: i64, c: i64, d: i64, e: i64, f: i64, g: i64, h: i64) -> i64 {
    return a + b * 2 + c * 3 + d * 4 + e * 5 + f * 6 + g * 7 + h * 8;
}

fn main() -> i32 {
    i64 a = 1;
    i64 b = 2;
    i64 c = 3;
    i64 d = 4;
    i64 e = 5;
    i64 f = 6;
    i64 g = 7;
    i64 h = 8;
    i64 sum = 0;
    i64 i = 0;
    while i < 10 {
        sum = sum + a + b + c + d + e + f + g + h + i;
        a = a + 1;
        b = b + 2;
        c = c + 3;
        d = d + 4;
        e = e + 5;
        f = f + 6;
        g = g + 7;
        h = h + 8;
        i = i + 1;
    }
    print_i64(sum);
    print_nl();
    print_i64(sum8(a, b, c, d, e, f, g, h));
    print_nl();
    return 0;
}
"""


def run(cmd, **kw):
    return subprocess.run(cmd, text=True, stdout=subprocess.PIPE,
                          stderr=subprocess.PIPE, **kw)


def check(cond, msg):
    if not cond:
        raise AssertionError(msg)


def compile_direct_harness(tmp: Path) -> Path:
    cc = os.environ.get("CC", "cc")
    out = tmp / "direct_harness"
    sources = [DIRECT_HARNESS, SRC / "backend" / "direct_x64.c",
               SRC / "backend" / "vector_loop.c",
               SRC / "backend" / "dwarf_line.c",
               SRC / "backend" / "dwarf_info.c",
               SRC / "backend" / "size_pass.c"]
    sources += sorted((SRC / "frontend").glob("*.c"))
    sources += sorted((SRC / "ir").glob("*.c"))
    cmd = [cc, *CFLAGS, *[str(p) for p in sources], "-o", str(out)]
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        print(res.stdout)
        print(res.stderr)
        raise AssertionError("direct harness compilation failed")
    if res.stderr.strip():
        raise AssertionError(f"compiler emitted warnings:\n{res.stderr}")
    return out


def parse_text_section(path: Path):
    res = run(["readelf", "-SW", str(path)])
    check(res.returncode == 0, f"readelf -SW failed: {res.stderr}")
    addr = None
    off = None
    size = 0
    for line in res.stdout.splitlines():
        m = re.search(
            r"\[\s*\d+\]\s+(\.text(?:\.\S+)?)\s+\S+\s+"
            r"([0-9a-fA-F]+)\s+([0-9a-fA-F]+)\s+([0-9a-fA-F]+)", line)
        if m:
            if addr is None:
                addr = int(m.group(2), 16)
                off = int(m.group(3), 16)
            size += int(m.group(4), 16)
    if addr is not None:
        return addr, off, size
    raise AssertionError(f"missing .text section in {path}:\n{res.stdout}")


def parse_decoded_rows(path: Path):
    res = run(["readelf", "--debug-dump=decodedline", str(path)])
    check(res.returncode == 0, f"readelf decodedline failed: {res.stderr}")
    rows = []
    for line in res.stdout.splitlines():
        m = re.match(r"^\s*\S+\s+(\d+|-)\s+(0x[0-9a-fA-F]+)\b", line)
        if m:
            rows.append((m.group(1), int(m.group(2), 16)))
    return res.stdout, rows


def parse_elf_sections(path: Path):
    data = path.read_bytes()
    if len(data) < 64 or data[:4] != b"\x7fELF":
        raise AssertionError(f"not an ELF file: {path}")
    fields = struct.unpack_from("<HHIQQQIHHHHHH", data, 16)
    (e_type, e_machine, e_version, e_entry, e_phoff, e_shoff, e_flags,
     e_ehsize, e_phentsize, e_phnum, e_shentsize, e_shnum,
     e_shstrndx) = fields
    sections = []
    for i in range(e_shnum):
        off = e_shoff + i * e_shentsize
        vals = struct.unpack_from("<IIQQQQIIQQ", data, off)
        (sh_name, sh_type, sh_flags, sh_addr, sh_offset, sh_size,
         sh_link, sh_info, sh_align, sh_entsize) = vals
        sections.append({
            "name_off": sh_name, "type": sh_type, "flags": sh_flags,
            "addr": sh_addr, "offset": sh_offset, "size": sh_size,
            "align": sh_align, "entsize": sh_entsize,
        })
    shstr = sections[e_shstrndx]
    blob = data[shstr["offset"]:shstr["offset"] + shstr["size"]]
    for sec in sections:
        end = blob.find(b"\x00", sec["name_off"])
        if end < 0:
            raise AssertionError(f"unterminated section name in {path}")
        sec["name"] = blob[sec["name_off"]:end].decode("utf-8", "replace")
    return data, sections


def parse_eh_frame_fdes(eh: bytes):
    fdes = []
    off = 0
    while off + 4 <= len(eh):
        length = struct.unpack_from("<I", eh, off)[0]
        if length == 0:
            break
        if length < 4 or off + 4 + length > len(eh):
            raise AssertionError(f"malformed .eh_frame record at {off:#x}")
        cie_id = struct.unpack_from("<I", eh, off + 4)[0]
        if cie_id != 0:
            if length < 20:
                raise AssertionError(f"short FDE at {off:#x}")
            low, rng = struct.unpack_from("<QQ", eh, off + 8)
            if rng > 0:
                fdes.append((low, off))
        off += 4 + length
    return fdes


def check_eh_frame_hdr(path: Path, label: str):
    data, sections = parse_elf_sections(path)
    by_name = {sec["name"]: sec for sec in sections}
    for need in (".eh_frame", ".eh_frame_hdr"):
        if need not in by_name:
            raise AssertionError(f"{label}: missing {need} section")
    eh = by_name[".eh_frame"]
    hdr = by_name[".eh_frame_hdr"]
    if hdr["type"] != 1 or hdr["flags"] != 0 or hdr["align"] != 8:
        raise AssertionError(f"{label}: bad .eh_frame_hdr metadata: {hdr}")
    if hdr["addr"] == 0 or eh["addr"] == 0:
        raise AssertionError(f"{label}: unwind sections lack addresses")
    if hdr["addr"] != 0x400000 + hdr["offset"]:
        raise AssertionError(f"{label}: .eh_frame_hdr addr/offset mismatch: "
                             f"{hdr}")
    if eh["addr"] != 0x400000 + eh["offset"]:
        raise AssertionError(f"{label}: .eh_frame addr/offset mismatch: {eh}")
    b = data[hdr["offset"]:hdr["offset"] + hdr["size"]]
    if len(b) < 12:
        raise AssertionError(f"{label}: short .eh_frame_hdr")
    if b[0] != 1 or b[1] != 0x1b or b[2] != 0x03 or b[3] != 0x3b:
        raise AssertionError(f"{label}: unexpected .eh_frame_hdr encoding "
                             f"{list(b[:4])}")
    rel_ptr = struct.unpack_from("<i", b, 4)[0]
    if hdr["addr"] + 4 + rel_ptr != eh["addr"]:
        raise AssertionError(
            f"{label}: eh_frame_ptr {rel_ptr} -> {hdr['addr'] + 4 + rel_ptr:#x}"
            f" does not match .eh_frame {eh['addr']:#x}")
    count = struct.unpack_from("<I", b, 8)[0]
    eh_bytes = data[eh["offset"]:eh["offset"] + eh["size"]]
    fdes = parse_eh_frame_fdes(eh_bytes)
    if count != len(fdes):
        raise AssertionError(f"{label}: .eh_frame_hdr count {count} != "
                             f"{len(fdes)} FDEs")
    if len(b) != 12 + 8 * count:
        raise AssertionError(f"{label}: .eh_frame_hdr size {len(b)} != "
                             f"{12 + 8 * count}")
    entries = []
    for i in range(count):
        low_rel, fde_rel = struct.unpack_from("<ii", b, 12 + 8 * i)
        entries.append((hdr["addr"] + low_rel, hdr["addr"] + fde_rel))
    if [e[0] for e in entries] != sorted(e[0] for e in entries):
        raise AssertionError(f"{label}: .eh_frame_hdr table not sorted by PC")
    want = sorted((low, eh["addr"] + off) for low, off in fdes)
    if entries != want:
        raise AssertionError(f"{label}: .eh_frame_hdr table {entries} != "
                             f"expected {want}")


def build_emit(src: Path, out: Path, emit: str):
    res = subprocess.run([str(LANG), "build", "-O0", f"--emit={emit}",
                          str(src)], stdout=subprocess.PIPE,
                         stderr=subprocess.PIPE)
    check(res.returncode == 0, f"{emit} build failed: {res.stderr!r}")
    out.write_bytes(res.stdout)
    return res.stdout


def decoded_lines(path: Path) -> str:
    res = run(["readelf", "--debug-dump=decodedline", str(path)])
    check(res.returncode == 0, f"readelf decodedline failed: {res.stderr}")
    return res.stdout


def check_debug_info_and_unwind(path: Path, executable: bool, label: str):
    res = run(["readelf", "--debug-dump=info", str(path)])
    check(res.returncode == 0, f"{label}: readelf info failed: {res.stderr}")
    info = res.stdout
    for marker in ("Version:       4",
                   "DW_TAG_compile_unit", "DW_TAG_subprogram",
                   "DW_TAG_base_type", "DW_TAG_formal_parameter",
                   "DW_TAG_variable", "DW_TAG_lexical_block",
                   "DW_AT_name", "DW_AT_low_pc", "DW_AT_high_pc",
                   "DW_AT_decl_file", "DW_AT_decl_line", "DW_AT_type",
                   "DW_AT_location", "DW_OP_fbreg",
                   "DW_AT_frame_base", "DW_OP_call_frame_cfa"):
        check(marker in info,
              f"{label}: .debug_info missing {marker!r}:\n{info[:2000]}")
    for fn in ("mix", "main"):
        check(f": {fn}" in info or f" {fn}\n" in info,
              f"{label}: .debug_info missing subprogram {fn!r}:\n{info}")
    for var in ("a", "b", "x", "y", "z", "s", "i"):
        check(f": {var}\n" in info,
              f"{label}: .debug_info missing variable/parameter {var!r}:\n"
              f"{info[:2000]}")
    check(": i32\n" in info, f"{label}: missing i32 return/type DIE")
    # mix is declared on line 1, main on line 8 of SAMPLE.
    check("DW_AT_decl_line   : 1" in info and
          "DW_AT_decl_line   : 8" in info,
          f"{label}: function declaration lines missing:\n{info[:2000]}")
    check("sample.lore" in info,
          f"{label}: .debug_info missing source file name:\n{info}")
    check("/" not in info.split("DW_AT_name")[1].splitlines()[0],
          f"{label}: host directory leaked into DW_AT_name:\n{info}")
    if executable:
        addrs = [int(a, 16) for a in
                 re.findall(r"DW_AT_low_pc\s*:\s*(0x[0-9a-fA-F]+)", info)]
        check(addrs and all(a >= 0x400000 for a in addrs),
              f"{label}: executable .debug_info low_pc not virtual: {addrs[:4]}")

    # Combined info + decodedline dump must contain both tables.
    comb = run(["readelf", "--debug-dump=info,decodedline", str(path)])
    check(comb.returncode == 0,
          f"{label}: combined info,decodedline failed: {comb.stderr}")
    check("DW_TAG_subprogram" in comb.stdout and
          "sample.lore" in comb.stdout and "Line number" in comb.stdout,
          f"{label}: combined debug dump missing tables")

    res = run(["readelf", "--debug-dump=frames", str(path)])
    check(res.returncode == 0, f"{label}: readelf frames failed: {res.stderr}")
    frames = res.stdout
    for marker in ("CIE", "FDE", "Version:               1",
                   "Return address column: 16", "DW_CFA_def_cfa",
                   "DW_CFA_def_cfa_register", "DW_CFA_offset"):
        check(marker in frames,
              f"{label}: .eh_frame missing {marker!r}:\n{frames[:2000]}")
    check("r7 (rsp)" in frames and "r6 (rbp)" in frames,
          f"{label}: .eh_frame missing rsp/rbp rules:\n{frames}")
    pcs = re.findall(r"pc=([0-9a-fA-F]+)\.\.([0-9a-fA-F]+)", frames)
    check(len(pcs) >= 2, f"{label}: expected >=2 FDEs, got {pcs}")
    for lo_s, hi_s in pcs:
        lo, hi = int(lo_s, 16), int(hi_s, 16)
        check(hi > lo, f"{label}: empty FDE range {lo:#x}..{hi:#x}")
        if executable:
            check(lo >= 0x400000,
                  f"{label}: executable FDE pc not virtual: {lo:#x}")

    # GNU readelf --unwind and llvm-readelf --unwind (when present).
    unw = run(["readelf", "--unwind", str(path)])
    check(unw.returncode == 0, f"{label}: readelf --unwind failed: {unw.stderr}")
    llvm_readelf = shutil.which("llvm-readelf")
    if llvm_readelf:
        lres = run([llvm_readelf, "--unwind", str(path)])
        check(lres.returncode == 0,
              f"{label}: llvm-readelf --unwind failed: {lres.stderr}")
        for marker in (".eh_frame", "CIE", "FDE", "DW_CFA_def_cfa",
                       "return_address_register: 16"):
            check(marker in lres.stdout,
                  f"{label}: llvm-readelf unwind missing {marker!r}:\n"
                  f"{lres.stdout[:2000]}")
    llvm_dwarf = shutil.which("llvm-dwarfdump")
    if llvm_dwarf:
        vres = run([llvm_dwarf, "--verify", str(path)])
        check(vres.returncode == 0,
              f"{label}: llvm-dwarfdump --verify failed: {vres.stdout}"
              f"{vres.stderr}")
    dd = shutil.which("dwarfdump")
    if dd:
        dres = run([dd, "-i", "-l", "-F", str(path)])
        check(dres.returncode == 0,
              f"{label}: dwarfdump failed: {dres.stderr}")
        for marker in ("DW_TAG_formal_parameter", "DW_TAG_variable",
                       "DW_TAG_lexical_block", "DW_OP_fbreg", "fde:"):
            check(marker in dres.stdout,
                  f"{label}: dwarfdump missing {marker!r}:\n"
                  f"{dres.stdout[:2000]}")
    if executable:
        check_eh_frame_hdr(path, label)
        frames = run(["readelf", "--debug-dump=frames", str(path)]).stdout
        if "Contents of the .eh_frame_hdr section:" in frames:
            check("Entries in search table:" in frames and
                  "sdata4, datarel" in frames,
                  f"{label}: readelf did not decode .eh_frame_hdr:\n"
                  f"{frames[-2000:]}")


def main() -> int:
    check(LANG.exists(), f"missing compiler binary: {LANG}")
    with tempfile.TemporaryDirectory(prefix="lang-direct-ssa-dwarf-") as tmp:
        tmpd = Path(tmp)
        src = tmpd / "sample.lore"
        src.write_text(SAMPLE, encoding="utf-8")

        # 1. SSA linear-scan allocation assigns callee-saved registers and
        #    preserves them across calls; asm remains deterministic.
        asm1 = tmpd / "sample1.s"
        asm2 = tmpd / "sample2.s"
        build_emit(src, asm1, "asm")
        build_emit(src, asm2, "asm")
        check(asm1.read_bytes() == asm2.read_bytes(), "asm not deterministic")
        text = asm1.read_text(encoding="utf-8")
        used = sorted(set(re.findall(r"%(?:rbx|r12|r13|r14|r15)\b", text)))
        check(len(used) >= 3,
              f"expected SSA allocation to use callee-saved regs, got {used}")
        for reg in used:
            saved_rbp = (re.search(rf"movq\s+{reg},\s*-?\d+\(%rbp\)", text)
                         and re.search(rf"movq\s+-?\d+\(%rbp\),\s*{reg}",
                                       text))
            saved_stack = (re.search(rf"pushq\s+{reg}\b", text) and
                           re.search(rf"popq\s+{reg}\b", text))
            check(saved_rbp or saved_stack,
                  f"{reg} not saved/restored in prologue/epilogue")
        check("movq %rdi, %rax" in text or "movq %rax, %rbx" in text,
              "parameter initialization missing")

        # 2. ET_REL object carries a deterministic .debug_line built from
        #    LangIrInstr line metadata (text-relative addresses).
        obj = tmpd / "sample.o"
        build_emit(src, obj, "obj")
        hdr = run(["readelf", "-h", str(obj)]).stdout
        check("REL (Relocatable file)" in hdr, hdr)
        secs = run(["readelf", "-S", str(obj)]).stdout
        check(".debug_line" in secs and "PROGBITS" in secs, secs)
        for sec in (".debug_line", ".debug_info", ".debug_abbrev",
                    ".debug_str", ".eh_frame"):
            check(sec in secs, f"object missing {sec}:\n{secs}")
        check(".eh_frame_hdr" not in secs,
              f"relocatable object should not have .eh_frame_hdr:\n{secs}")
        info = run(["readelf", "--debug-dump=info", str(obj)])
        check(info.returncode == 0, info.stderr)
        dec = decoded_lines(obj)
        check("sample.lore" in dec, f"missing source file name:\n{dec}")
        present = set(int(m) for m in re.findall(r"sample\.lore\s+(\d+)", dec))
        for line in (2, 3, 4, 5, 9, 10, 11, 12, 13, 15, 16):
            check(line in present,
                  f"object .debug_line missing source line {line}: {sorted(present)}")
        check("/" not in dec.splitlines()[2],
              "absolute host path leaked into object .debug_line")

        check_debug_info_and_unwind(obj, False, "object")
        obj2 = tmpd / "sample2.o"
        build_emit(src, obj2, "obj")
        check(obj.read_bytes() == obj2.read_bytes(),
              "object with DWARF info/.eh_frame is not deterministic")

        # Object still links and runs after adding the debug sections.
        linked = tmpd / "sample_linked"
        ldres = run([str(LANG), "link", "-o", str(linked), str(obj)])
        check(ldres.returncode == 0, f"lang link failed: {ldres.stderr}")
        lrun = run([str(linked)])
        check(lrun.returncode == 0, f"linked object run failed: {lrun.stderr}")

        # 3. ET_EXEC also exposes .debug_line (final virtual addresses) while
        #    staying W^X and runnable.
        exe = tmpd / "sample.elf"
        build_emit(src, exe, "elf")
        os.chmod(exe, 0o755)
        eh = run(["readelf", "-S", str(exe)]).stdout
        for sec in (".debug_line", ".debug_info", ".debug_abbrev",
                    ".debug_str", ".eh_frame", ".eh_frame_hdr"):
            check(sec in eh, f"executable missing {sec}:\n{eh}")
        edec = decoded_lines(exe)
        addrs = [int(a, 16) for a in re.findall(r"\s(0x[0-9a-fA-F]+)\s", edec)]
        check(addrs and all(a >= 0x400000 for a in addrs),
              f"executable debug addresses not virtual: {addrs[:4]}")
        check("sample.lore" in edec, f"missing file in executable debug:\n{edec}")
        check_debug_info_and_unwind(exe, True, "executable")
        exe2 = tmpd / "sample2.elf"
        build_emit(src, exe2, "elf")
        check(exe.read_bytes() == exe2.read_bytes(),
              "executable with DWARF info/.eh_frame is not deterministic")
        ph = run(["readelf", "-l", str(exe)]).stdout
        check("RWE" not in ph, f"W+X segment present:\n{ph}")
        erun = run([str(exe)])
        check(erun.returncode == 0 and erun.stdout.strip().isdigit(),
              f"executable run failed: rc={erun.returncode} out={erun.stdout!r}")

        # 4. Spill-heavy loop/phi/8-argument-call program matches semantics.
        spill_src = tmpd / "spill.lore"
        spill_src.write_text(SPILL_SRC, encoding="utf-8")
        spill_exe = tmpd / "spill"
        res = run([str(LANG), "build", "-O0", str(spill_src), "-o",
                   str(spill_exe)])
        check(res.returncode == 0, f"spill build failed: {res.stderr}")
        srun = run([str(spill_exe)])
        # sum over i=0..9 of sum(a..h)+i with a..h incrementing each iter.
        # First iteration sum=1..8 sum=36 plus i=0; etc.  Compute expected.
        vals = [1, 2, 3, 4, 5, 6, 7, 8]
        total = 0
        for i in range(10):
            total += sum(vals) + i
            vals = [vals[k] + (k + 1) for k in range(8)]
        line_sum, line_call = srun.stdout.strip().splitlines()
        check(srun.returncode == 0 and int(line_sum) == total,
              f"spill loop mismatch: rc={srun.returncode} out={srun.stdout!r}")
        check(int(line_call) == sum(vals[k] * (k + 1) for k in range(8)),
              f"8-arg call mismatch: {line_call!r}")

        # 5. XMM8..XMM15 encoding execution regression: the probe mixes high
        #    XMM registers with low sentinels so missing REX.R/REX.B bits
        #    produce a different value.
        harness = compile_direct_harness(tmpd)
        probe = run([str(harness), "xmm-high-probe"])
        check(probe.returncode == 0,
              f"xmm probe failed: rc={probe.returncode} "
              f"stderr={probe.stderr!r}")
        check(probe.stdout.strip() == "3f9b",
              f"unexpected XMM8-XMM15 probe result: {probe.stdout!r}")

        # 6. Malformed-IR diagnostics from the direct stack analyzer and the
        #    public emit path (diagnostics, never silent fallback).
        malformed = [
            ("underflow", "stack underflow", "stack underflow"),
            ("type-mismatch", "type mismatch", "type mismatch"),
            ("bad-call", "call target", "call target"),
            ("bad-builtin", "invalid builtin call", "builtin"),
            ("bad-label", "jump target label", "jump target label"),
            ("unresolved-label", "jump target label", "never defined"),
            ("duplicate-label", "duplicate definition of label",
             "duplicate definition of label"),
        ]
        for case, analyze_needle, emit_needle in malformed:
            ar = run([str(harness), "analyze", case])
            check(ar.returncode == 1,
                  f"analyze {case}: expected rc=1, got {ar.returncode} "
                  f"out={ar.stdout!r} err={ar.stderr!r}")
            check("E0000" in ar.stderr and analyze_needle in ar.stderr,
                  f"analyze {case}: missing diagnostic {analyze_needle!r}: "
                  f"{ar.stderr!r}")
            m = re.search(r"rc=1 issues=(\d+)", ar.stdout)
            check(m and int(m.group(1)) >= 1,
                  f"analyze {case}: issue count missing: {ar.stdout!r}")
            mr = run([str(harness), "malformed", case])
            check(mr.returncode == 1,
                  f"malformed {case}: expected clean rejection rc=1, got "
                  f"{mr.returncode} err={mr.stderr!r}")
            check("E0000" in mr.stderr and emit_needle in mr.stderr,
                  f"malformed {case}: missing diagnostic {emit_needle!r}: "
                  f"{mr.stderr!r}")
        print("malformed IR diagnostics: OK")

        # 7. Debug-line zeros/NOP/POP/labels and function-end clamping: the
        #    synthetic function has zero-code trailing rows with line numbers
        #    11..13/90..92 that must not appear, unique increasing addresses,
        #    and a sequence end no larger than the .text end.
        for mode in ("obj", "exe"):
            out = tmpd / f"edge.{mode}"
            er = run([str(harness), f"debug-edge-{mode}", str(out)])
            check(er.returncode == 0,
                  f"debug-edge-{mode} failed: {er.stderr!r}")
            addr, _off, size = parse_text_section(out)
            check(size > 0, f"{mode}: empty .text")
            dec, rows = parse_decoded_rows(out)
            info = run(["readelf", "--debug-dump=info", str(out)]).stdout
            check("input.lore" in info,
                  f"{mode}: fallback input.lore missing from .debug_info:\n"
                  f"{info}")
            lines = {tok for tok, _a in rows}
            for present in ("10", "14"):
                check(present in lines,
                      f"{mode}: missing expected line {present}:\n{dec}")
            for absent in ("11", "12", "13", "90", "91", "92"):
                check(absent not in lines,
                      f"{mode}: zero-code/unreachable line {absent} got a "
                      f"row:\n{dec}")
            check(rows, f"{mode}: no decoded rows")
            prev = None
            end_rows = []
            for tok, a in rows:
                if prev is not None:
                    check(a > prev, f"{mode}: duplicate/non-increasing row "
                                    f"address {a:#x} after {prev:#x}:\n{dec}")
                prev = a
                if tok == "-":
                    end_rows.append(a)
                else:
                    check(addr <= a < addr + size,
                          f"{mode}: row {a:#x} outside .text "
                          f"[{addr:#x},{addr + size:#x})")
            check(len(end_rows) == 1,
                  f"{mode}: expected one sequence end, got {end_rows}")
            end_a = end_rows[0]
            check(end_a <= addr + size,
                  f"{mode}: end sequence {end_a:#x} exceeds .text end "
                  f"{addr + size:#x}")
            check(end_a > max(a for t, a in rows if t != "-"),
                  f"{mode}: end sequence not after last code row")
            if mode == "exe":
                os.chmod(out, 0o755)
                rr = run([str(out)])
                check(rr.returncode == 0 and rr.stdout == "",
                      f"debug-edge exe run failed: rc={rr.returncode} "
                      f"out={rr.stdout!r} err={rr.stderr!r}")
        print("debug-line zero-code/end clamping: OK")

        # 7b. Section-level size-pass direct min-size path: synthetic module
        #     with a dead function plus two identical functions folds/GCs
        #     and reports deterministic stats; runtime parity is preserved.
        def parse_kv(text: str):
            return {k: int(v) for k, v in re.findall(r"([a-z_]+)=(\d+)", text)}

        sec_min = tmpd / "section_min"
        sm1 = run([str(harness), "emit-sections-exe-min", str(sec_min)])
        check(sm1.returncode == 0, f"section min-size emit failed: {sm1.stderr!r}")
        sst = parse_kv(sm1.stdout)
        check(sst.get("folded_functions", 0) >= 1,
              f"section min-size did not fold duplicate functions: {sst}")
        check(sst.get("dead_functions", 0) >= 1,
              f"section min-size did not GC dead functions: {sst}")
        check(0 < sst.get("output_functions", 0) <
              sst.get("input_functions", 0),
              f"section min-size function counts inconsistent: {sst}")
        check(sst.get("output_image_bytes", 0) > 0 and
              sst.get("gross_saved_bytes", 0) > 0,
              f"section min-size report missing savings: {sst}")
        os.chmod(sec_min, 0o755)
        rr = run([str(sec_min)])
        check(rr.returncode == 14 and rr.stdout == "",
              f"section min-size executable wrong: rc={rr.returncode} "
              f"out={rr.stdout!r} err={rr.stderr!r}")
        sec_min2 = tmpd / "section_min2"
        sm2 = run([str(harness), "emit-sections-exe-min", str(sec_min2)])
        check(sm2.returncode == 0 and sm2.stdout == sm1.stdout and
              sec_min2.read_bytes() == sec_min.read_bytes(),
              "section min-size output or stats not deterministic")
        sec_plain = tmpd / "section_plain"
        sp = run([str(harness), "emit-sections-exe", str(sec_plain)])
        check(sp.returncode == 0, f"section plain emit failed: {sp.stderr!r}")
        os.chmod(sec_plain, 0o755)
        pr = run([str(sec_plain)])
        check(pr.returncode == 14 and pr.stdout == rr.stdout,
              f"section plain executable wrong: rc={pr.returncode}")
        check(len(sec_min.read_bytes()) < len(sec_plain.read_bytes()),
              "section min-size executable not smaller than plain direct")

        # 7c. Direct min-size source emission (no IR min-size pre-pass):
        #     duplicate functions fold at the section level and the binary
        #     executes with the same exit status/output as the plain path.
        dup_src = tmpd / "dup_min.lore"
        dup_src.write_text(
            "fn dup_a() -> i32 { return 7; }\n"
            "fn dup_b() -> i32 { return 7; }\n"
            "fn main() -> i32 { return dup_a() + dup_b(); }\n",
            encoding="utf-8")
        dup_plain = tmpd / "dup_plain"
        dup_min = tmpd / "dup_min"
        rp = run([str(harness), "emit-exe", str(dup_src), str(dup_plain), "0"])
        check(rp.returncode == 0, f"dup plain emit failed: {rp.stderr!r}")
        env = dict(os.environ)
        env["DIRECT_MINSIZE_STATS"] = "1"
        rm = run([str(harness), "emit-exe-min", str(dup_src), str(dup_min),
                  "0"], env=env)
        check(rm.returncode == 0, f"dup min emit failed: {rm.stderr!r}")
        DST = parse_kv(rm.stdout)
        check(DST.get("folded_functions", 0) >= 1,
              f"dup min did not fold section-level clone: {DST}")
        for p in (dup_plain, dup_min):
            os.chmod(p, 0o755)
        p1 = run([str(dup_plain)])
        p2 = run([str(dup_min)])
        check((p1.returncode, p1.stdout) == (14, "") and
              (p2.returncode, p2.stdout) == (p1.returncode, p1.stdout),
              f"dup min parity mismatch: {p1!r} vs {p2!r}")

        # 7d. Proof-backed backend check elision and outlined cold trap
        #     receipt: constant array/string indices, constant-true assert,
        #     constant nonzero divisor and x+0 elide checks while dynamic
        #     traps stay live and execute with exact parity.
        proof_src = tmpd / "proof_min.lore"
        proof_src.write_text(
            "fn keep(v: i32) -> i32\n"
            "  requires v > 0\n"
            "{\n"
            "  if v < 0 { assert(false); }\n"
            "  return 100 / v;\n"
            "}\n"
            "fn dyn(v: i32) -> i32 {\n"
            "  i32[2] b = [7, 8];\n"
            "  return b[v];\n"
            "}\n"
            "fn main() -> i32 {\n"
            "  i32[4] a = [1, 2, 3, 4];\n"
            "  i32 i = a[2];\n"
            "  str s = \"abc\";\n"
            "  u32 c = s[1] as u32;\n"
            "  assert(true);\n"
            "  i32 d = i / 2;\n"
            "  i32 z = i + 0;\n"
            "  print_i32(i + (c as i32) + d + z);\n"
            "  print_nl();\n"
            "  print_i32(keep(5));\n"
            "  print_nl();\n"
            "  print_i32(dyn(1));\n"
            "  print_nl();\n"
            "  return 0;\n"
            "}\n",
            encoding="utf-8",
        )
        proof_min1 = tmpd / "proof_min1"
        proof_min2 = tmpd / "proof_min2"
        envp = dict(os.environ)
        envp["DIRECT_MINSIZE_STATS"] = "1"
        pr1 = run([str(harness), "emit-exe-min", str(proof_src),
                   str(proof_min1), "0"], env=envp)
        check(pr1.returncode == 0, f"proof min emit failed: {pr1.stderr!r}")
        pr2 = run([str(harness), "emit-exe-min", str(proof_src),
                   str(proof_min2), "0"], env=envp)
        check(pr2.returncode == 0 and pr2.stdout == pr1.stdout and
              proof_min2.read_bytes() == proof_min1.read_bytes(),
              "proof min output/stats not deterministic")
        PST = parse_kv(pr1.stdout)
        check(PST.get("proof_checks_elided", 0) >= 4,
              f"expected proof checks elided: {PST}")
        check(PST.get("outlined_trap_functions", 0) >= 4,
              f"expected outlined trap stubs: {PST}")
        check(PST.get("outlined_trap_bytes", 0) > 0,
              f"expected outlined trap byte receipt: {PST}")
        for p in (proof_min1,):
            os.chmod(p, 0o755)
        ppr = run([str(proof_min1)])
        check(ppr.returncode == 0 and ppr.stdout == "105\n20\n8\n",
              f"proof min run mismatch: rc={ppr.returncode} "
              f"out={ppr.stdout!r} err={ppr.stderr!r}")

        # 7d2. -Oz identity IR peepholes: +0/-0/|0/^0/*1/shift-0 fold to the
        # kept operand with receipts and exact O0 min-size execution parity.
        ident_on = tmpd / "ident_on.lore"
        ident_off = tmpd / "ident_off.lore"
        ident_on.write_text(
            "fn f(n: i32) -> i32 {\n"
            "  i32 a = n + 0;\n"
            "  i32 b = n * 1;\n"
            "  i32 c = n << 0;\n"
            "  i32 d = n | 0;\n"
            "  i32 e = n ^ 0;\n"
            "  i32 g = n - 0;\n"
            "  return a + b + c + d + e + g;\n"
            "}\n"
            "fn main() -> i32 { print_i32(f(7)); print_nl(); return 0; }\n",
            encoding="utf-8")
        ident_off.write_text(
            "fn f(n: i32) -> i32 {\n"
            "  i32 a = n;\n"
            "  i32 b = n;\n"
            "  i32 c = n;\n"
            "  i32 d = n;\n"
            "  i32 e = n;\n"
            "  i32 g = n;\n"
            "  return a + b + c + d + e + g;\n"
            "}\n"
            "fn main() -> i32 { print_i32(f(7)); print_nl(); return 0; }\n",
            encoding="utf-8")
        env_i = dict(os.environ)
        env_i["DIRECT_MINSIZE_STATS"] = "1"
        ion = tmpd / "ident_on"
        ioff = tmpd / "ident_off"
        ron = run([str(harness), "emit-exe-min", str(ident_on), str(ion),
                   "0"], env=env_i)
        roff = run([str(harness), "emit-exe-min", str(ident_off), str(ioff),
                    "0"], env=env_i)
        check(ron.returncode == 0 and roff.returncode == 0,
              f"identity min emit failed: {ron.stderr!r} {roff.stderr!r}")
        onst = parse_kv(ron.stdout)
        offst = parse_kv(roff.stdout)
        check(onst.get("isel_peepholes", 0) >=
              offst.get("isel_peepholes", 0) + 6,
              f"identity peepholes not counted: on={onst} off={offst}")
        check(onst.get("isel_peephole_saved_bytes", 0) >
              offst.get("isel_peephole_saved_bytes", 0),
              f"identity peephole bytes not counted: on={onst} off={offst}")
        for pth in (ion, ioff):
            os.chmod(pth, 0o755)
        r1 = run([str(ion)])
        r2 = run([str(ioff)])
        check((r1.returncode, r1.stdout) == (0, "42\n") and
              (r2.returncode, r2.stdout) == (r1.returncode, r1.stdout),
              f"identity min parity mismatch: {r1!r} vs {r2!r}")

        # 7d3. -Oz same-operand SSA identity folds (x&x, x|x, x^x, x-x)
        # receive separate receipts and preserve exact values (including
        # zero results for xor/sub) and min-size execution parity.
        alias_src = tmpd / "alias_on.lore"
        alias_base = tmpd / "alias_base.lore"
        alias_src.write_text(
            "fn g(n: i32) -> i32 {\n"
            "  i32 a = n & n;\n"
            "  i32 b = n | n;\n"
            "  i32 c = n ^ n;\n"
            "  i32 d = n - n;\n"
            "  return a + b + c + d;\n"
            "}\n"
            "fn main() -> i32 { print_i32(g(7)); print_nl(); return 0; }\n",
            encoding="utf-8")
        alias_base.write_text(
            "fn g(n: i32) -> i32 {\n"
            "  return n + n;\n"
            "}\n"
            "fn main() -> i32 { print_i32(g(7)); print_nl(); return 0; }\n",
            encoding="utf-8")
        aon = tmpd / "alias_on.exe"
        aoff = tmpd / "alias_off.exe"
        raon = run([str(harness), "emit-exe-min", str(alias_src), str(aon),
                    "0"], env=env_i)
        raoff = run([str(harness), "emit-exe-min", str(alias_base), str(aoff),
                     "0"], env=env_i)
        check(raon.returncode == 0 and raoff.returncode == 0,
              f"alias min emit failed: {raon.stderr!r} {raoff.stderr!r}")
        aonst = parse_kv(raon.stdout)
        aoffst = parse_kv(raoff.stdout)
        check(aonst.get("isel_peepholes", 0) >=
              aoffst.get("isel_peepholes", 0) + 4,
              f"same-operand identity folds not counted: "
              f"on={aonst} off={aoffst}")
        for pth in (aon, aoff):
            os.chmod(pth, 0o755)
        ar1 = run([str(aon)])
        ar2 = run([str(aoff)])
        check((ar1.returncode, ar1.stdout) == (0, "14\n") and
              (ar2.returncode, ar2.stdout) == (0, "14\n"),
              f"same-operand identity parity mismatch: {ar1!r} vs {ar2!r}")

        # 7d4. -Oz all-ones masks and divide/modulo-by-one identities:
        # x & -1 -> x, x | -1 -> canonical all-ones, x / 1 -> x, x % 1 -> 0,
        # each folding with a receipt and exact O0 min-size parity.
        mask_on = tmpd / "mask_on.lore"
        mask_off = tmpd / "mask_off.lore"
        mask_on.write_text(
            "fn h(n: i32) -> u32 {\n"
            "  u32 u = n as u32;\n"
            "  u32 a = u & 4294967295;\n"
            "  u32 b = u | 4294967295;\n"
            "  u32 c = (n / 1) as u32;\n"
            "  u32 d = (n % 1) as u32;\n"
            "  return (b ^ 4294967295) + a + c + d;\n"
            "}\n"
            "fn main() -> i32 { print_u32(h(7)); print_nl(); return 0; }\n",
            encoding="utf-8")
        mask_off.write_text(
            "fn h(n: i32) -> u32 {\n"
            "  u32 u = n as u32;\n"
            "  u32 a = u;\n"
            "  u32 b = 4294967295;\n"
            "  u32 c = u;\n"
            "  u32 d = 0;\n"
            "  return (b ^ 4294967295) + a + c + d;\n"
            "}\n"
            "fn main() -> i32 { print_u32(h(7)); print_nl(); return 0; }\n",
            encoding="utf-8")
        mon = tmpd / "mask_on.exe"
        moff = tmpd / "mask_off.exe"
        rmon = run([str(harness), "emit-exe-min", str(mask_on), str(mon),
                    "0"], env=env_i)
        rmoff = run([str(harness), "emit-exe-min", str(mask_off), str(moff),
                     "0"], env=env_i)
        check(rmon.returncode == 0 and rmoff.returncode == 0,
              f"mask identity min emit failed: {rmon.stderr!r} "
              f"{rmoff.stderr!r}")
        monst = parse_kv(rmon.stdout)
        moffst = parse_kv(rmoff.stdout)
        check(monst.get("isel_peepholes", 0) >=
              moffst.get("isel_peepholes", 0) + 4,
              f"all-ones/divmod identity folds not counted: "
              f"on={monst} off={moffst}")
        for pth in (mon, moff):
            os.chmod(pth, 0o755)
        mr1 = run([str(mon)])
        mr2 = run([str(moff)])
        check((mr1.returncode, mr1.stdout) == (0, "14\n") and
              (mr2.returncode, mr2.stdout) == (0, "14\n"),
              f"all-ones/divmod identity parity mismatch: {mr1!r} vs {mr2!r}")

        # 7e. Range-fact proofs: masked/narrowed indices and bounded
        #     divisors elide bounds/overflow/div checks, -Oz ISel peepholes
        #     report a byte receipt, and execution matches the VM/plain path.
        proof_range_src = tmpd / "proof_range.lore"
        proof_range_src.write_text(
            "fn masked_index(v: i32) -> i32 {\n"
            "  i32[5] a = [10, 20, 30, 40, 50];\n"
            "  i32 idx = v & 3;\n"
            "  i32 idx2 = idx + 1;\n"
            "  return a[idx2];\n"
            "}\n"
            "fn safe_arith(v: i32) -> i32 {\n"
            "  i32 d = (v & 7) + 1;\n"
            "  i32 q = v / d;\n"
            "  i32 r = v % d;\n"
            "  return q + r + d;\n"
            "}\n"
            "fn main() -> i32 {\n"
            "  print_i32(masked_index(7)); print_nl();\n"
            "  print_i32(masked_index(-1)); print_nl();\n"
            "  print_i32(safe_arith(100)); print_nl();\n"
            "  print_i32(safe_arith(-100)); print_nl();\n"
            "  return 0;\n"
            "}\n",
            encoding="utf-8",
        )
        pr1 = tmpd / "proof_range1"
        pr2 = tmpd / "proof_range2"
        envr = dict(os.environ)
        envr["DIRECT_MINSIZE_STATS"] = "1"
        rr1 = run([str(harness), "emit-exe-min", str(proof_range_src),
                   str(pr1), "0"], env=envr)
        check(rr1.returncode == 0,
              f"range proof min emit failed: {rr1.stderr!r}")
        rr2 = run([str(harness), "emit-exe-min", str(proof_range_src),
                   str(pr2), "0"], env=envr)
        check(rr2.returncode == 0 and rr2.stdout == rr1.stdout and
              pr2.read_bytes() == pr1.read_bytes(),
              "range proof output/stats not deterministic")
        RST = parse_kv(rr1.stdout)
        check(RST.get("proof_checks_elided", 0) >= 7,
              f"expected range-based proof checks elided: {RST}")
        check(RST.get("isel_peepholes", 0) > 0,
              f"expected -Oz ISel peepholes: {RST}")
        check(RST.get("isel_peephole_saved_bytes", 0) > 0,
              f"expected -Oz ISel byte receipt: {RST}")
        os.chmod(pr1, 0o755)
        rpr = run([str(pr1)])
        check(rpr.returncode == 0 and
              rpr.stdout == "50\n50\n25\n-15\n",
              f"range proof run mismatch: rc={rpr.returncode} "
              f"out={rpr.stdout!r} err={rpr.stderr!r}")
        # Dynamic (unprovable) bounds/division still trap with exact parity.
        dyn_trap_src = tmpd / "range_dyn_trap.lore"
        dyn_trap_src.write_text(
            "fn idx(v: i32) -> i32 {\n"
            "  i32[3] a = [1, 2, 3];\n"
            "  return a[v & 7];\n"
            "}\n"
            "fn main() -> i32 {\n"
            "  i32[3] a = [1, 2, 3];\n"
            "  print_i32(a[1]); print_nl();\n"
            "  print_i32(idx(7)); print_nl();\n"
            "  return 0;\n"
            "}\n",
            encoding="utf-8",
        )
        dyn_exe = tmpd / "range_dyn_trap"
        dr = run([str(harness), "emit-exe-min", str(dyn_trap_src),
                  str(dyn_exe), "0"])
        check(dr.returncode == 0, f"dyn trap emit failed: {dr.stderr!r}")
        os.chmod(dyn_exe, 0o755)
        dpr = run([str(dyn_exe)])
        check(dpr.returncode == 101 and dpr.stdout == "2\n",
              f"dynamic bounds trap regressed: rc={dpr.returncode} "
              f"out={dpr.stdout!r} err={dpr.stderr!r}")

        # 7f. Direct x86-64 consumes the shared range-proof flags at -O0 in
        #     both SSA and stack/vector lowering: branch-refined loop
        #     assertions/contracts, induction-array bounds, signed
        #     power-of-two multiply strength reduction, deterministic
        #     receipts, and fail-closed dynamic traps with backtrace parity.
        direct_proof_src = tmpd / "direct_proof.lore"
        direct_proof_src.write_text(
            "fn work() -> i32 {\n"
            "  i32 s = 0;\n"
            "  i32 i = 0;\n"
            "  while i < 4 {\n"
            "    s = s + i;\n"
            "    i = i + 1;\n"
            "  }\n"
            "  assert(i == 4);\n"
            "  unchecked \"loop\" requires i == 4 { i32 z = i; }\n"
            "  i32[4] a = [1, 2, 3, 4];\n"
            "  i32 t = 0;\n"
            "  i32 j = 0;\n"
            "  while j < 4 {\n"
            "    t = t + a[j];\n"
            "    j = j + 1;\n"
            "  }\n"
            "  assert(i == 4);\n"
            "  return s + t;\n"
            "}\n"
            "fn main() -> i32 {\n"
            "  print_i32(work()); print_nl();\n"
            "  return 0;\n"
            "}\n",
            encoding="utf-8",
        )
        dp1 = tmpd / "direct_proof1"
        dp2 = tmpd / "direct_proof2"
        dpr1 = run([str(harness), "emit-exe-stats", str(direct_proof_src),
                    str(dp1), "0"])
        dpr2 = run([str(harness), "emit-exe-stats", str(direct_proof_src),
                    str(dp2), "0"])
        check(dpr1.returncode == 0, f"direct proof emit failed: {dpr1.stderr!r}")
        check(dpr2.returncode == 0 and dpr1.stdout == dpr2.stdout and
              dp1.read_bytes() == dp2.read_bytes(),
              "direct proof output/stats not deterministic")
        dstat = parse_kv(dpr1.stdout)
        check(dstat.get("proof_checks_elided", 0) >= 6,
              f"direct x64 shared proof receipts too low: {dstat}")
        os.chmod(dp1, 0o755)
        dppr = run([str(dp1)])
        check(dppr.returncode == 0 and dppr.stdout == "16\n",
              f"direct proof run mismatch: rc={dppr.returncode} "
              f"out={dppr.stdout!r} err={dppr.stderr!r}")

        vec_proof_src = tmpd / "direct_vec_proof.lore"
        vec_proof_src.write_text(
            "fn vf() -> i32 {\n"
            "  i32[4] a = [0, 0, 0, 0];\n"
            "  i32[4] b = [1, 2, 3, 4];\n"
            "  i32 i = 0;\n"
            "  while i < 4 { a[i] = b[i]; i = i + 1; }\n"
            "  assert(i == 4);\n"
            "  unchecked \"loop\" requires i == 4 { i32 z = i; }\n"
            "  return a[2];\n"
            "}\n"
            "fn main() -> i32 {\n"
            "  print_i32(vf()); print_nl();\n"
            "  return 0;\n"
            "}\n",
            encoding="utf-8",
        )
        vp = tmpd / "direct_vec_proof"
        vrp = run([str(harness), "emit-exe-stats", str(vec_proof_src),
                   str(vp), "0"])
        check(vrp.returncode == 0, f"vector proof emit failed: {vrp.stderr!r}")
        vstat = parse_kv(vrp.stdout)
        check(vstat.get("loops_vectorized", 0) >= 1 and
              vstat.get("proof_checks_elided", 0) >= 3,
              f"stack/vector shared proof receipts too low: {vstat}")
        os.chmod(vp, 0o755)
        vpr = run([str(vp)])
        check(vpr.returncode == 0 and vpr.stdout == "3\n",
              f"vector proof run mismatch: rc={vpr.returncode} "
              f"out={vpr.stdout!r} err={vpr.stderr!r}")

        mul_proof_src = tmpd / "direct_mul_proof.lore"
        mul_proof_src.write_text(
            "fn mul_loop() -> i32 {\n"
            "  i32 s = 0;\n"
            "  i32 i = 0;\n"
            "  while i < 4 {\n"
            "    s = s + i * 2;\n"
            "    i = i + 1;\n"
            "  }\n"
            "  return s;\n"
            "}\n"
            "fn main() -> i32 {\n"
            "  print_i32(mul_loop()); print_nl();\n"
            "  return 0;\n"
            "}\n",
            encoding="utf-8",
        )
        mp = tmpd / "direct_mul_proof"
        mrp = run([str(harness), "emit-exe-stats", str(mul_proof_src),
                   str(mp), "0"])
        check(mrp.returncode == 0, f"mul proof emit failed: {mrp.stderr!r}")
        mstat = parse_kv(mrp.stdout)
        check(mstat.get("proof_checks_elided", 0) >= 2,
              f"shared induction multiply proof receipt missing: {mstat}")
        masm = run([str(harness), "emit-asm", str(mul_proof_src), "0"])
        check(masm.returncode == 0 and "imul" not in masm.stdout and
              "shll $1" in masm.stdout,
              "shared range proof did not strength-reduce signed multiply")
        os.chmod(mp, 0o755)
        mpr = run([str(mp)])
        check(mpr.returncode == 0 and mpr.stdout == "12\n",
              f"mul proof run mismatch: rc={mpr.returncode} "
              f"out={mpr.stdout!r} err={mpr.stderr!r}")

        trap_cases = [
            ("contract_fail",
             "fn contract_fail(x: i32) -> i32\n  requires x > 0\n"
             "{ return x; }\n",
             "contract_fail(0)", 101, "R0004", "at contract_fail"),
            ("assert_fail",
             "fn assert_fail(x: i32) -> i32 { assert(x > 0); return x; }\n",
             "assert_fail(0)", 1, "assertion failed", "at assert_fail"),
            ("bounds_fail",
             "fn bounds_fail(i: i32) -> i32 {\n"
             "  i32[3] a = [1, 2, 3];\n  return a[i];\n}\n",
             "bounds_fail(5)", 101, "R0001", "at bounds_fail"),
            ("mul_fail",
             "fn mul_fail(x: i32) -> i32 { return x * 2; }\n",
             "mul_fail(2147483647)", 101, "R0002", "at mul_fail"),
        ]
        for name, decl, call, want_rc, needle, frame in trap_cases:
            tsrc = tmpd / f"{name}.lore"
            tsrc.write_text(
                decl +
                "fn main() -> i32 {\n"
                f"  if {call} == 0 {{ return 1; }}\n"
                "  return 0;\n"
                "}\n",
                encoding="utf-8",
            )
            t0 = tmpd / f"{name}_o0"
            t1 = tmpd / f"{name}_o1"
            r0 = run([str(LANG), "build", "-O0", str(tsrc), "-o", str(t0)])
            check(r0.returncode == 0, f"{name} -O0 build failed: {r0.stderr!r}")
            r1 = run([str(LANG), "build", "-O1", str(tsrc), "-o", str(t1)])
            check(r1.returncode == 0, f"{name} -O1 build failed: {r1.stderr!r}")
            os.chmod(t0, 0o755)
            os.chmod(t1, 0o755)
            p0 = run([str(t0)])
            p1 = run([str(t1)])
            for label, pr in (("-O0", p0), ("-O1", p1)):
                check(pr.returncode == want_rc and pr.stdout == "" and
                      needle in pr.stderr and frame in pr.stderr,
                      f"{name} {label} trap/backtrace mismatch: "
                      f"rc={pr.returncode} out={pr.stdout!r} "
                      f"err={pr.stderr!r}")
            check(p0.stderr == p1.stderr,
                  f"{name} trap/backtrace not preserved across -O0/-O1: "
                  f"{p0.stderr!r} vs {p1.stderr!r}")

        # 8. Runtime allocator hardening: a synthetic executable calls
        #    __lang_rt_alloc with a size that wraps the +7/-8 alignment
        #    ("wrap") or cannot be mapped ("mmap"); both must trap with the
        #    out-of-memory diagnostic and exit 1.
        for kind in ("wrap", "mmap"):
            ov = tmpd / f"alloc_{kind}"
            orr = run([str(harness), "alloc-overflow", kind, str(ov)])
            check(orr.returncode == 0,
                  f"alloc-overflow {kind} emit failed: {orr.stderr!r}")
            os.chmod(ov, 0o755)
            orun = run([str(ov)], timeout=10)
            check(orun.returncode == 1 and "out of memory" in orun.stderr,
                  f"alloc-overflow {kind}: expected OOM trap, got "
                  f"rc={orun.returncode} out={orun.stdout!r} "
                  f"err={orun.stderr!r}")
        print("runtime allocator overflow/mmap traps: OK")

        # 9. Runtime mmap failure trap path under RLIMIT_AS: force the bump
        #    allocator's mmap to fail and verify the out-of-memory trap.
        oom_src = tmpd / "oom.lore"
        oom_src.write_text("""fn main() -> i32 {
  i32[32] a = [0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0];
  i32 i = 0;
  while i < 200000 {
    a[0] = a[0] + 1;
    a = a;
    i = i + 1;
  }
  print_i32(a[0]);
  print_nl();
  return 0;
}
""", encoding="utf-8")
        oom_exe = tmpd / "oom"
        brs = run([str(LANG), "build", "-O0", str(oom_src), "-o",
                   str(oom_exe)])
        check(brs.returncode == 0, f"oom program build failed: {brs.stderr}")
        ok = run([str(oom_exe)])
        check(ok.returncode == 0 and ok.stdout == "200000\n",
              f"oom program normal run: rc={ok.returncode} out={ok.stdout!r}")
        if hasattr(resource, "RLIMIT_AS"):
            def _limit():
                lim = 2 * 1024 * 1024
                resource.setrlimit(resource.RLIMIT_AS, (lim, lim))
            oom = run([str(oom_exe)], preexec_fn=_limit, timeout=10)
            check(oom.returncode == 1 and oom.stdout == "",
                  f"oom trap: rc={oom.returncode} out={oom.stdout!r} "
                  f"err={oom.stderr!r}")
            check("out of memory" in oom.stderr,
                  f"oom trap missing diagnostic: {oom.stderr!r}")
            print("runtime mmap OOM trap: OK")
        else:
            print("runtime mmap OOM trap: skipped (no RLIMIT_AS)")

    print("direct SSA + DWARF line tests: OK")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
