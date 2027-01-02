#!/usr/bin/env python3
"""Focused tests for rich DWARF type DIEs, nested lexical blocks, CFI and
.eh_frame_hdr in the direct x86-64 and ARM64 backends.

Run: python3 tests/backend/test_dwarf_info.py
"""
from __future__ import annotations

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
LANG = ROOT / "build" / "lang"
HARNESS = ROOT / "tests" / "backend" / "dwarf_info_harness.c"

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

AGG_SRC = """struct Point { x: i32, y: i64 }
enum Shape { Empty, Circle(i32), Rect(i32, i32) }

fn adjust(p: Point, a: i32[3], s: Shape, label: str) -> Point {
    i64 total = p.y;
    total = total + (a[0] as i64) + (a[1] as i64) + (a[2] as i64);
    i32 extra = 0;
    if total > 0 {
        i32 step = 1;
        while step < 3 {
            extra = extra + step;
            step = step + 1;
        }
    }
    return Point(p.x + extra, total);
}

fn main() -> i32 {
    Point p = Point(2, 5);
    i32 a = 1;
    i32 b = 2;
    i32 c = 3;
    i32[3] xs = [a, b, c];
    Shape s = Shape::Circle(7);
    str label = "agg";
    Point r = adjust(p, xs, s, label);
    print_i64(r.y);
    print_nl();
    return 0;
}
"""


def fail(msg: str) -> None:
    raise AssertionError(msg)


def check(cond: bool, msg: str) -> None:
    if not cond:
        raise AssertionError(msg)


def run(cmd, **kw):
    return subprocess.run(cmd, text=True, stdout=subprocess.PIPE,
                          stderr=subprocess.PIPE, **kw)


def compile_harness(tmp: Path) -> Path:
    cc = os.environ.get("CC", "cc")
    out = tmp / "dwarf_info_harness"
    cmd = [cc, *CFLAGS, str(HARNESS), str(SRC / "backend" / "dwarf_info.c"),
           "-o", str(out)]
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        fail(f"harness compile failed:\n{res.stdout}\n{res.stderr}")
    if res.stderr.strip():
        fail(f"harness compiler emitted warnings:\n{res.stderr}")
    return out


BACKEND_ARGS = {
    "direct": [],
    "fast": ["--backend=fast"],
    "arm64": ["--backend=arm64"],
    "fast-arm64": ["--backend=fast", "--target=aarch64"],
}


def build_emit(src: Path, out: Path, emit: str, backend: str):
    cmd = [str(LANG), "build", "-O0", f"--emit={emit}"]
    cmd.extend(BACKEND_ARGS[backend])
    cmd.append(str(src))
    res = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    check(res.returncode == 0,
          f"{backend}/{emit} build failed: {res.stderr!r}")
    out.write_bytes(res.stdout)
    return res.stdout


def parse_info(text: str):
    dies = []
    cur = None
    for line in text.splitlines():
        m = re.match(r"^\s*<(\d+)><([0-9a-fA-F]+)>:.*?(DW_TAG_\w+)", line)
        if m:
            cur = {
                "depth": int(m.group(1)),
                "off": int(m.group(2), 16),
                "tag": m.group(3),
                "attrs": {},
                "children": [],
            }
            dies.append(cur)
            continue
        if cur is None:
            continue
        a = re.match(r"^\s*<[0-9a-fA-F]+>\s+(DW_AT_\w+)\s*:\s*(.*)$", line)
        if a:
            val = a.group(2).strip()
            # Strip readelf's "(indirect string, offset: 0x..): " prefix.
            nm = re.search(r"\):\s*(.*)$", val)
            if nm:
                val = nm.group(1).strip()
            cur["attrs"][a.group(1)] = val
    # Build parent/child relationships from indentation depth.
    stack = []
    for d in dies:
        while stack and stack[-1]["depth"] >= d["depth"]:
            stack.pop()
        if stack:
            stack[-1]["children"].append(d)
        stack.append(d)
    return dies


def attr_int(d, name):
    v = d["attrs"].get(name)
    if v is None:
        return None
    m = re.search(r"0x[0-9a-fA-F]+", v)
    if m:
        return int(m.group(0), 16)
    m = re.match(r"-?\d+", v)
    return int(m.group(0)) if m else None


def attr_ref(d, name):
    v = d["attrs"].get(name)
    if v is None:
        return None
    m = re.search(r"<0x([0-9a-fA-F]+)>", v)
    return int(m.group(1), 16) if m else None


def attr_name(d):
    return d["attrs"].get("DW_AT_name", "")


def parse_elf_sections(path: Path):
    data = path.read_bytes()
    if data[:4] != b"\x7fELF":
        fail(f"not ELF: {path}")
    fields = struct.unpack_from("<HHIQQQIHHHHHH", data, 16)
    (e_type, e_machine, e_version, e_entry, e_phoff, e_shoff, e_flags,
     e_ehsize, e_phentsize, e_phnum, e_shentsize, e_shnum,
     e_shstrndx) = fields
    secs = []
    for i in range(e_shnum):
        off = e_shoff + i * e_shentsize
        vals = struct.unpack_from("<IIQQQQIIQQ", data, off)
        secs.append({
            "name_off": vals[0], "type": vals[1], "flags": vals[2],
            "addr": vals[3], "offset": vals[4], "size": vals[5],
            "align": vals[8],
        })
    shstr = secs[e_shstrndx]
    blob = data[shstr["offset"]:shstr["offset"] + shstr["size"]]
    for s in secs:
        end = blob.find(b"\x00", s["name_off"])
        s["name"] = blob[s["name_off"]:end].decode("utf-8", "replace")
    phdrs = []
    for i in range(e_phnum):
        off = e_phoff + i * e_phentsize
        p_type, p_flags, p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, \
            p_align = struct.unpack_from("<IIQQQQQQ", data, off)
        phdrs.append({"type": p_type, "flags": p_flags})
    return data, secs, phdrs


def parse_eh_frame_fdes(eh: bytes):
    fdes = []
    off = 0
    while off + 4 <= len(eh):
        length = struct.unpack_from("<I", eh, off)[0]
        if length == 0:
            break
        if length < 4 or off + 4 + length > len(eh):
            fail(f"malformed .eh_frame record at {off:#x}")
        cie_id = struct.unpack_from("<I", eh, off + 4)[0]
        if cie_id != 0:
            if length < 20:
                fail(f"short FDE at {off:#x}")
            low, rng = struct.unpack_from("<QQ", eh, off + 8)
            if rng > 0:
                fdes.append((low, off))
        off += 4 + length
    return fdes


def check_hdr_and_sections(path: Path, executable: bool, backend: str):
    data, secs, phdrs = parse_elf_sections(path)
    by_name = {s["name"]: s for s in secs}
    for need in (".debug_line", ".debug_info", ".debug_abbrev", ".debug_str",
                 ".eh_frame"):
        check(need in by_name, f"{path.name}: missing {need}")
    if executable:
        check(".eh_frame_hdr" in by_name,
              f"{path.name}: executable missing .eh_frame_hdr")
    else:
        check(".eh_frame_hdr" not in by_name,
              f"{path.name}: object should not have .eh_frame_hdr")
    for s in secs:
        if s["name"].startswith(".debug_") or s["name"] in (
                ".eh_frame", ".eh_frame_hdr"):
            # Non-alloc metadata: no SHF_ALLOC (2), SHF_WRITE (1), SHF_EXEC (4).
            if backend == "direct" and s["flags"] & 0x7:
                fail(f"{path.name}: metadata section {s['name']} flags "
                     f"{s['flags']:#x}")
    for p in phdrs:
        if p["type"] == 1 and (p["flags"] & 0x3) == 0x3:
            fail(f"{path.name}: W+X LOAD segment present: {p}")
    if executable:
        eh = by_name[".eh_frame"]
        hdr = by_name[".eh_frame_hdr"]
        check(eh["addr"] != 0 and hdr["addr"] != 0,
              f"{path.name}: unwind metadata lacks addresses")
        for s in (eh, hdr):
            if s["addr"] != 0x400000 + s["offset"]:
                fail(f"{path.name}: {s['name']} addr/offset mismatch: {s}")
        hb = data[hdr["offset"]:hdr["offset"] + hdr["size"]]
        check(len(hb) >= 12 and hb[0] == 1 and hb[1] == 0x1b and
              hb[2] == 0x03 and hb[3] == 0x3b,
              f"{path.name}: bad .eh_frame_hdr header {list(hb[:4])}")
        rel = struct.unpack_from("<i", hb, 4)[0]
        check(hdr["addr"] + 4 + rel == eh["addr"],
              f"{path.name}: eh_frame_ptr mismatch")
        count = struct.unpack_from("<I", hb, 8)[0]
        ehb = data[eh["offset"]:eh["offset"] + eh["size"]]
        fdes = parse_eh_frame_fdes(ehb)
        check(len(hb) == 12 + 8 * count and count == len(fdes),
              f"{path.name}: .eh_frame_hdr count/size mismatch")
        entries = []
        for i in range(count):
            low_rel, fde_rel = struct.unpack_from("<ii", hb, 12 + 8 * i)
            entries.append((hdr["addr"] + low_rel, hdr["addr"] + fde_rel))
        check([e[0] for e in entries] == sorted(e[0] for e in entries),
              f"{path.name}: hdr table not sorted")
        want = sorted((low, eh["addr"] + off) for low, off in fdes)
        check(entries == want,
              f"{path.name}: hdr table mismatch {entries} != {want}")


def check_types(info_text: str, dies, label: str):
    by_off = {d["off"]: d for d in dies}
    by_tag_name = {(d["tag"], attr_name(d)): d for d in dies if attr_name(d)}

    def follow_type(d, idx=0):
        ref = attr_ref(d, "DW_AT_type")
        check(ref is not None and ref in by_off,
              f"{label}: missing type ref on {d['tag']} {attr_name(d)}")
        out = []
        cur = by_off[ref]
        out.append(cur)
        while cur["tag"] == "DW_TAG_pointer_type" and idx < 4:
            ref2 = attr_ref(cur, "DW_AT_type")
            if ref2 is None or ref2 not in by_off:
                break
            cur = by_off[ref2]
            out.append(cur)
        return out

    # struct Point with member types/offsets.
    pt = by_tag_name.get(("DW_TAG_structure_type", "Point"))
    check(pt is not None, f"{label}: missing Point structure DIE")
    check(attr_int(pt, "DW_AT_byte_size") == 16,
          f"{label}: Point byte_size wrong")
    members = {attr_name(m): m for m in pt["children"]
               if m["tag"] == "DW_TAG_member"}
    check(set(members) == {"x", "y"},
          f"{label}: Point members wrong: {sorted(members)}")
    check(attr_int(members["x"], "DW_AT_data_member_location") == 0,
          f"{label}: Point.x offset")
    check(attr_int(members["y"], "DW_AT_data_member_location") == 8,
          f"{label}: Point.y offset")
    check(follow_type(members["x"])[-1]["tag"] == "DW_TAG_base_type" and
          attr_name(follow_type(members["x"])[-1]) == "i32",
          f"{label}: Point.x type")
    check(follow_type(members["y"])[-1]["tag"] == "DW_TAG_base_type" and
          attr_name(follow_type(members["y"])[-1]) == "i64",
          f"{label}: Point.y type")

    # array [i32; 3].
    arr = next((d for d in dies if d["tag"] == "DW_TAG_array_type"), None)
    check(arr is not None, f"{label}: missing array_type DIE")
    elem = follow_type(arr)[-1]
    check(elem["tag"] == "DW_TAG_base_type" and attr_name(elem) == "i32",
          f"{label}: array element type {elem['tag']}")
    check(attr_int(arr, "DW_AT_byte_size") == 24 and
          attr_int(arr, "DW_AT_byte_stride") == 8,
          f"{label}: array byte size/stride wrong")
    sub = next((c for c in arr["children"]
                if c["tag"] == "DW_TAG_subrange_type"), None)
    check(sub is not None and attr_int(sub, "DW_AT_count") == 3,
          f"{label}: array subrange count wrong")

    # enum Shape with underlying type and enumerators.
    en = by_tag_name.get(("DW_TAG_enumeration_type", "Shape"))
    check(en is not None, f"{label}: missing Shape enumeration_type")
    check(attr_int(en, "DW_AT_byte_size") == 8,
          f"{label}: enum byte_size")
    und = follow_type(en)[-1]
    check(und["tag"] == "DW_TAG_base_type" and attr_name(und) == "i64",
          f"{label}: enum underlying type")
    evs = {attr_name(c): attr_int(c, "DW_AT_const_value")
           for c in en["children"] if c["tag"] == "DW_TAG_enumerator"}
    check(evs == {"Empty": 0, "Circle": 1, "Rect": 2},
          f"{label}: enumerators wrong: {evs}")

    # str { data: char*, len: u64 } and char base type.
    st = by_tag_name.get(("DW_TAG_structure_type", "str"))
    check(st is not None, f"{label}: missing str structure DIE")
    check(attr_int(st, "DW_AT_byte_size") == 16,
          f"{label}: str byte_size")
    sm = {attr_name(c): c for c in st["children"]
          if c["tag"] == "DW_TAG_member"}
    check(set(sm) == {"data", "len"}, f"{label}: str members wrong")
    data_chain = follow_type(sm["data"])
    check(len(data_chain) >= 2 and
          data_chain[0]["tag"] == "DW_TAG_pointer_type" and
          data_chain[-1]["tag"] == "DW_TAG_base_type" and
          attr_name(data_chain[-1]) == "char",
          f"{label}: str.data pointer-to-char chain wrong")
    check(follow_type(sm["len"])[-1]["tag"] == "DW_TAG_base_type" and
          attr_name(follow_type(sm["len"])[-1]) == "u64",
          f"{label}: str.len type")

    # Function parameter/return types resolve to pointer -> aggregate.
    adjust = by_tag_name.get(("DW_TAG_subprogram", "adjust"))
    check(adjust is not None, f"{label}: missing subprogram adjust")
    ret_chain = follow_type(adjust)
    check(ret_chain[-1]["tag"] == "DW_TAG_structure_type" and
          attr_name(ret_chain[-1]) == "Point",
          f"{label}: adjust return type chain wrong: "
          f"{[d['tag'] for d in ret_chain]}")
    # Adjust's params and locals live inside lexical blocks (not implicit).
    all_vars = {}
    def collect_vars(node):
        for c in node["children"]:
            if c["tag"] in ("DW_TAG_formal_parameter", "DW_TAG_variable"):
                all_vars[(c["tag"], attr_name(c))] = c
            collect_vars(c)
    collect_vars(adjust)
    for pname in ("p", "a", "s", "label"):
        v = all_vars.get(("DW_TAG_formal_parameter", pname))
        check(v is not None, f"{label}: missing param {pname}")
        chain = follow_type(v)
        check(chain[0]["tag"] == "DW_TAG_pointer_type",
              f"{label}: param {pname} not pointer value type")
    chain = follow_type(all_vars[("DW_TAG_formal_parameter", "p")])
    check(chain[-1]["tag"] == "DW_TAG_structure_type" and
          attr_name(chain[-1]) == "Point", f"{label}: p->Point chain")
    chain = follow_type(all_vars[("DW_TAG_formal_parameter", "a")])
    check(chain[-1]["tag"] == "DW_TAG_array_type",
          f"{label}: a->array chain")
    chain = follow_type(all_vars[("DW_TAG_formal_parameter", "s")])
    check(chain[-1]["tag"] == "DW_TAG_enumeration_type" and
          attr_name(chain[-1]) == "Shape", f"{label}: s->Shape chain")
    chain = follow_type(all_vars[("DW_TAG_formal_parameter", "label")])
    check(chain[-1]["tag"] == "DW_TAG_structure_type" and
          attr_name(chain[-1]) == "str", f"{label}: label->str chain")


def check_lexical_blocks(info_text: str, dies, label: str,
                         require_nested: bool = True):
    by_sub = [d for d in dies if d["tag"] == "DW_TAG_subprogram"]
    check(by_sub, f"{label}: no subprograms")
    for sub in by_sub:
        fn_lo = attr_int(sub, "DW_AT_low_pc")
        fn_hi_len = attr_int(sub, "DW_AT_high_pc")
        if fn_lo is None or fn_hi_len is None:
            fail(f"{label}: subprogram {attr_name(sub)} missing range")
        fn_hi = fn_lo + fn_hi_len
        blocks = []

        def walk(node, depth):
            for c in node["children"]:
                if c["tag"] == "DW_TAG_lexical_block":
                    blocks.append((c, depth + 1))
                walk(c, depth + 1)
        walk(sub, 0)
        check(blocks, f"{label}: {attr_name(sub)} has no lexical blocks")
        max_rel = 0
        for b, rel in blocks:
            max_rel = max(max_rel, rel)
            lo = attr_int(b, "DW_AT_low_pc")
            hi = attr_int(b, "DW_AT_high_pc")
            check(lo is not None and hi is not None, f"{label}: block range")
            check(hi > 0 and lo >= fn_lo and lo + hi <= fn_hi,
                  f"{label}: block range {lo:#x}+{hi:#x} outside function "
                  f"{fn_lo:#x}..{fn_hi:#x}")
            check(any(c["tag"] == "DW_TAG_variable" for c in b["children"]),
                  f"{label}: lexical block has no local variable")
        if require_nested and attr_name(sub) == "main":
            check(max_rel >= 3,
                  f"{label}: main lexical blocks are not nested (max depth "
                  f"{max_rel})")
            narrower = 0
            for b, _ in blocks:
                lo = attr_int(b, "DW_AT_low_pc")
                hi = attr_int(b, "DW_AT_high_pc")
                if hi < fn_hi - fn_lo:
                    narrower += 1
            check(narrower > 0,
                  f"{label}: main lexical blocks have no narrower live range")
    # Every variable name still present.
    for name in ("p", "a", "s", "label", "total", "extra", "step", "xs"):
        check(re.search(rf"DW_AT_name\s*:.*: {re.escape(name)}\b",
                        info_text) is not None,
              f"{label}: missing variable/param {name}")


def check_dwarf(path: Path, executable: bool, backend: str):
    label = f"{backend}/{'exe' if executable else 'obj'}/{path.name}"
    res = run(["readelf", "--debug-dump=info", str(path)])
    check(res.returncode == 0, f"{label}: readelf info failed: {res.stderr}")
    info = res.stdout
    for marker in ("Version:       4", "DW_TAG_compile_unit",
                   "DW_TAG_base_type", "DW_TAG_structure_type",
                   "DW_TAG_member", "DW_TAG_array_type",
                   "DW_TAG_subrange_type", "DW_TAG_enumeration_type",
                   "DW_TAG_enumerator", "DW_TAG_pointer_type",
                   "DW_TAG_subprogram", "DW_TAG_formal_parameter",
                   "DW_TAG_variable", "DW_TAG_lexical_block",
                   "DW_AT_data_member_location", "DW_AT_count",
                   "DW_AT_const_value", "DW_AT_byte_stride",
                   "DW_AT_frame_base", "DW_OP_call_frame_cfa",
                   "DW_AT_location", "DW_OP_fbreg"):
        check(marker in info, f"{label}: .debug_info missing {marker!r}")
    dies = parse_info(info)
    check_types(info, dies, label)
    check_lexical_blocks(info, dies, label,
                         require_nested=backend != "fast")

    # Frames and unwind records.
    fr = run(["readelf", "--debug-dump=frames", str(path)])
    check(fr.returncode == 0, f"{label}: readelf frames failed: {fr.stderr}")
    frames = fr.stdout
    for marker in ("CIE", "FDE", "Version:               1",
                   "DW_CFA_def_cfa", "DW_CFA_offset"):
        check(marker in frames, f"{label}: .eh_frame missing {marker!r}")
    is_x64 = backend in ("direct", "fast")
    ra = 16 if is_x64 else 30
    check(f"Return address column: {ra}" in frames,
          f"{label}: wrong return address column")
    if is_x64:
        check("DW_CFA_def_cfa_register" in frames,
              f"{label}: missing CFA register rule")
        check("r6 (rbp)" in frames and "r7 (rsp)" in frames,
              f"{label}: missing rbp/rsp CFI rules")
        if backend == "direct":
            check("DW_CFA_offset: r3 (rbx)" in frames or
                  "DW_CFA_offset: r12 (r12)" in frames,
                  f"{label}: missing callee-saved register unwind rules")
    else:
        check("DW_CFA_def_cfa_offset" in frames,
              f"{label}: missing post-prologue CFA offset")
        check("r29 (x29)" in frames and "r30 (x30)" in frames,
              f"{label}: missing x29/x30 unwind rules")
        check("r31 (sp)" in frames, f"{label}: missing sp unwind rule")
    pcs = re.findall(r"pc=([0-9a-fA-F]+)\.\.([0-9a-fA-F]+)", frames)
    check(len(pcs) >= 2, f"{label}: expected >=2 FDEs, got {len(pcs)}")
    for lo_s, hi_s in pcs:
        lo, hi = int(lo_s, 16), int(hi_s, 16)
        check(hi > lo, f"{label}: empty FDE range")
        if executable:
            check(lo >= 0x400000, f"{label}: exe FDE pc not virtual")
    unw = run(["readelf", "--unwind", str(path)])
    check(unw.returncode == 0, f"{label}: readelf --unwind failed: {unw.stderr}")

    llvm_readelf = shutil.which("llvm-readelf")
    if llvm_readelf:
        lr = run([llvm_readelf, "--unwind", str(path)])
        check(lr.returncode == 0, f"{label}: llvm-readelf --unwind failed")
        check("return_address_register" in lr.stdout,
              f"{label}: llvm-readelf unwind missing RA column")
    llvm_dwarf = shutil.which("llvm-dwarfdump")
    if llvm_dwarf:
        vr = run([llvm_dwarf, "--verify", str(path)])
        check(vr.returncode == 0,
              f"{label}: llvm-dwarfdump --verify failed:\n"
              f"{vr.stdout}{vr.stderr}")
    dd = shutil.which("dwarfdump")
    if dd:
        dr = run([dd, "-i", "-l", "-F", str(path)])
        check(dr.returncode == 0, f"{label}: dwarfdump failed: {dr.stderr}")
        for marker in ("DW_TAG_structure_type", "DW_TAG_member",
                       "DW_TAG_array_type", "DW_TAG_enumeration_type",
                       "DW_TAG_pointer_type", "DW_TAG_lexical_block",
                       "DW_OP_fbreg", "fde:"):
            check(marker in dr.stdout,
                  f"{label}: dwarfdump missing {marker!r}")
    check_hdr_and_sections(path, executable, backend)


def main() -> int:
    check(LANG.exists(), f"missing compiler binary: {LANG}")
    with tempfile.TemporaryDirectory(prefix="lang-dwarf-info-") as td:
        tmp = Path(td)
        harness = compile_harness(tmp)
        hr = run([str(harness)])
        check(hr.returncode == 0,
              f"dwarf_info self-check failed:\n{hr.stdout}\n{hr.stderr}")
        print(hr.stdout.strip())

        src = tmp / "agg.lore"
        src.write_text(AGG_SRC, encoding="utf-8")
        for backend in ("direct", "fast", "arm64", "fast-arm64"):
            obj = tmp / f"agg_{backend}.o"
            obj2 = tmp / f"agg2_{backend}.o"
            b1 = build_emit(src, obj, "obj", backend)
            b2 = build_emit(src, obj2, "obj", backend)
            check(b1 == b2, f"{backend}: object bytes not deterministic")
            check_dwarf(obj, False, backend)

            exe = tmp / f"agg_{backend}.elf"
            exe2 = tmp / f"agg2_{backend}.elf"
            e1 = build_emit(src, exe, "elf", backend)
            e2 = build_emit(src, exe2, "elf", backend)
            check(e1 == e2, f"{backend}: executable bytes not deterministic")
            os.chmod(exe, 0o755)
            check_dwarf(exe, True, backend)
            if backend in ("direct", "fast"):
                rr = run([str(exe)])
                check(rr.returncode == 0 and rr.stdout == "11\n",
                      f"{backend} executable output wrong: "
                      f"rc={rr.returncode} out={rr.stdout!r}")
            linked = tmp / f"agg_linked_{backend}"
            lr = run([str(LANG), "link", "-o", str(linked), str(obj)])
            check(lr.returncode == 0,
                  f"link of {backend} debug object failed: {lr.stderr}")
            check_dwarf(linked, True, backend)
            if backend in ("direct", "fast"):
                lrun = run([str(linked)])
                check(lrun.returncode == 0 and lrun.stdout == "11\n",
                      f"linked {backend} object output wrong: "
                      f"{lrun.stdout!r}")
        # Fast x86-64 CFI records callee-saved spill slots with explicit
        # factored CFA offsets after the post-prologue insert point.
        cs_src = tmp / "callee_saved.lore"
        cs_src.write_text("""fn add(a: i32, b: i32) -> i32 { return a + b; }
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
    print_i32(a + b + c + d + e + f);
    print_nl();
    return 0;
}
""", encoding="utf-8")
        cs_exe = tmp / "callee_saved_fast.elf"
        build_emit(cs_src, cs_exe, "elf", "fast")
        cs_frames = run(["readelf", "--debug-dump=frames", str(cs_exe)]).stdout
        for reg in ("rbx", "r12"):
            m = re.search(rf"DW_CFA_offset: r\d+ \({reg}\) at cfa-(\d+)",
                          cs_frames)
            check(m is not None,
                  f"fast callee-saved CFI missing {reg} rule:\n{cs_frames}")
            check(int(m.group(1)) >= 24,
                  f"fast callee-saved CFI {reg} offset too small: "
                  f"{m.group(1)}")
        vr = run(["llvm-dwarfdump", "--verify", str(cs_exe)])
        check(vr.returncode == 0,
              f"fast callee-saved .eh_frame verify failed: {vr.stdout}")
        print("DWARF info/type/lexical-block/eh_frame tests: OK")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except AssertionError as exc:
        print(f"FAIL: {exc}", file=sys.stderr)
        sys.exit(1)
