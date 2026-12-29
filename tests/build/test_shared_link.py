#!/usr/bin/env python3
"""Tests for shared-object (`--shared`) linking in elf_exec/link_pipeline.

Covers:
  * deterministic ET_DYN shared-object output with PT_DYNAMIC,
    .dynsym/.dynstr/.hash, .rela.dyn/.rela.plt, .plt, .got/.got.plt;
  * exported global symbols, R_X86_64_RELATIVE/GLOB_DAT/JUMP_SLOT and
    dynamic R_X86_64_64 relocations;
  * internal GOTPCREL/forced-PLT handling;
  * .so input linking with DT_NEEDED and PLT/GOT symbol resolution;
  * readelf parsing and dlopen/ctypes smoke tests when tools are available;
  * structured diagnostics for non-PIC relocations and shared-input errors.

Standard library only; uses the C compiler and system readelf when present.
"""
import ctypes
import os
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SRC = ROOT / "src"
sys.path.insert(0, str(Path(__file__).resolve().parent))
import test_link_pipeline as T  # noqa: E402

PIPELINE = SRC / "build" / "link_pipeline.c"
ELF_EXEC = SRC / "backend" / "elf_exec.c"
SIZE_PASS = SRC / "backend" / "size_pass.c"
HARNESS = ROOT / "tests" / "build" / "shared_link_harness.c"
LANG = ROOT / "build" / "lang"

ET_DYN = 3
EM_X86_64 = 62
PT_LOAD = 1
PT_DYNAMIC = 2
PT_INTERP = 3
PT_GNU_STACK = 0x6474e551
PF_X = 1
PF_W = 2
PF_R = 4

SHT_HASH = 5
SHT_DYNAMIC = 6
SHT_DYNSYM = 11

DT_NULL = 0
DT_NEEDED = 1
DT_PLTRELSZ = 2
DT_PLTGOT = 3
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
DT_BIND_NOW = 24
DT_FLAGS = 30
DT_FLAGS_1 = 0x6ffffffb
DT_RELACOUNT = 0x6ffffff9

R_X86_64_64 = 1
R_X86_64_RELATIVE = 8
R_X86_64_GLOB_DAT = 6
R_X86_64_JUMP_SLOT = 7


def fail(msg):
    raise AssertionError(msg)


def run_cmd(cmd, expect=0, env=None):
    res = subprocess.run([str(c) for c in cmd], capture_output=True,
                         text=True, env=env)
    if expect is not None and res.returncode != expect:
        fail(f"command {' '.join(str(c) for c in cmd)} exited "
             f"{res.returncode} (expected {expect})\nstdout:\n{res.stdout}\n"
             f"stderr:\n{res.stderr}")
    return res


def compile_harness(tmp: Path) -> Path:
    cc = os.environ.get("CC", "cc")
    out = tmp / "shared_link_harness"
    cmd = [cc, *T.CFLAGS, str(PIPELINE), str(ELF_EXEC), str(SIZE_PASS),
           str(HARNESS), "-o", str(out)]
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        print(res.stdout)
        print(res.stderr)
        fail("shared link harness compilation failed")
    if res.stderr.strip():
        fail(f"compiler emitted warnings:\n{res.stderr}")
    return out


def elf_hash(name: str) -> int:
    h = 0
    for b in name.encode("latin1"):
        h = ((h << 4) + b) & 0xffffffff
        g = h & 0xf0000000
        if g:
            h ^= g >> 24
        h &= ~g & 0xffffffff
    return h


def parse_shared(data: bytes):
    info = T.parse_elf(data)
    sections = info["sections"]

    def find_sec(name):
        for idx, s in enumerate(sections):
            if s["name"] == name:
                return idx, s
        fail(f"missing section {name}")

    dynsym_entries = []
    dynsym_by_name = {}
    has_dynstr = False
    for s in sections:
        if s["type"] != SHT_DYNSYM:
            continue
        if s["link"] >= len(sections):
            fail(".dynsym has invalid string table link")
        strsec = sections[s["link"]]
        strtab = data[strsec["offset"]:strsec["offset"] + strsec["size"]]
        has_dynstr = strsec["name"] == ".dynstr"
        if s["entsize"] != 24 or s["size"] % 24 != 0:
            fail("malformed .dynsym entry size")
        for i in range(s["size"] // 24):
            off = s["offset"] + i * 24
            st_name, st_info, st_other, st_shndx, st_value, st_size = \
                struct.unpack_from("<IBBHQQ", data, off)
            nm = ""
            if st_name < len(strtab):
                end = strtab.find(b"\0", st_name)
                if end < 0:
                    end = len(strtab)
                nm = strtab[st_name:end].decode("latin1")
            e = dict(name=nm, bind=st_info >> 4, type=st_info & 0xf,
                     other=st_other, shndx=st_shndx, value=st_value,
                     size=st_size, index=i)
            dynsym_entries.append(e)
            if nm:
                dynsym_by_name[nm] = e
    if not dynsym_entries:
        fail("missing .dynsym")
    if not has_dynstr:
        fail(".dynsym does not link .dynstr")
    if dynsym_entries[0]["name"] != "" or any(
            e["name"] != "" for e in dynsym_entries[:1]):
        fail("invalid null dynsym entry")

    hash_info = None
    for s in sections:
        if s["type"] != SHT_HASH:
            continue
        vals = struct.unpack_from(f"<{s['size'] // 4}I", data, s["offset"])
        nbucket, nchain = vals[0], vals[1]
        if 2 + nbucket + nchain != len(vals):
            fail(".hash size mismatch")
        if nchain != len(dynsym_entries):
            fail(".hash nchain does not match .dynsym")
        buckets = list(vals[2:2 + nbucket])
        chains = list(vals[2 + nbucket:])
        hash_info = dict(nbucket=nbucket, nchain=nchain,
                         buckets=buckets, chains=chains)
        for i in range(1, len(dynsym_entries)):
            nm = dynsym_entries[i]["name"]
            if not nm:
                continue
            h = elf_hash(nm)
            cur = buckets[h % nbucket]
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
                fail(f"symbol {nm} not reachable via .hash")
    if hash_info is None:
        fail("missing .hash")

    dynamic = []
    dynamic_tags = {}
    for s in sections:
        if s["type"] != SHT_DYNAMIC:
            continue
        if s["entsize"] != 16 or s["size"] % 16 != 0:
            fail("malformed .dynamic entry size")
        for i in range(s["size"] // 16):
            off = s["offset"] + i * 16
            tag, val = struct.unpack_from("<QQ", data, off)
            dynamic.append((tag, val))
            if tag not in dynamic_tags:
                dynamic_tags[tag] = val
            if tag == DT_NULL:
                break
    if not dynamic:
        fail("missing .dynamic")
    return dict(info=info, sections=sections,
                section_index=find_sec, dynsym=dynsym_entries,
                dynsym_by_name=dynsym_by_name, hash=hash_info,
                dynamic=dynamic, dynamic_tags=dynamic_tags)


def check_shared_invariants(parsed):
    info = parsed["info"]
    if info["type"] != ET_DYN or info["machine"] != EM_X86_64:
        fail("shared object is not ET_DYN x86-64")
    if info["entry"] != 0:
        fail("shared object entry should be 0")
    phdrs = info["phdrs"]
    if any(p["type"] == PT_INTERP for p in phdrs):
        fail("shared object must not have PT_INTERP")
    loads = [p for p in phdrs if p["type"] == PT_LOAD]
    if len(loads) < 2:
        fail("shared object needs separate RX and RW PT_LOAD segments")
    for p in loads:
        if (p["flags"] & PF_W) and (p["flags"] & PF_X):
            fail("shared object has an RWX segment")
    if not any(p["type"] == PT_DYNAMIC for p in phdrs):
        fail("shared object missing PT_DYNAMIC")
    if not any(p["type"] == PT_GNU_STACK and not (p["flags"] & PF_X)
               for p in phdrs):
        fail("shared object missing non-executable PT_GNU_STACK")
    for sec in (".text", ".plt", ".rodata", ".dynsym", ".dynstr", ".hash",
                ".rela.dyn", ".rela.plt", ".data", ".got", ".got.plt",
                ".dynamic", ".bss"):
        _, sh = parsed["section_index"](sec)
        if sh["align"] == 0:
            fail(f"section {sec} has zero alignment")
    # Dynamic table consistency.
    tags = parsed["dynamic_tags"]
    for tag in (DT_HASH, DT_STRTAB, DT_SYMTAB, DT_STRSZ, DT_SYMENT,
                DT_BIND_NOW, DT_FLAGS, DT_FLAGS_1):
        if tag not in tags:
            fail(f"missing dynamic tag {tag}")
    _, hash_sec = parsed["section_index"](".hash")
    _, dynstr_sec = parsed["section_index"](".dynstr")
    _, dynsym_sec = parsed["section_index"](".dynsym")
    if tags[DT_HASH] != hash_sec["addr"]:
        fail("DT_HASH does not point at .hash")
    if tags[DT_STRTAB] != dynstr_sec["addr"]:
        fail("DT_STRTAB does not point at .dynstr")
    if tags[DT_SYMTAB] != dynsym_sec["addr"]:
        fail("DT_SYMTAB does not point at .dynsym")
    if tags[DT_STRSZ] != dynstr_sec["size"]:
        fail("DT_STRSZ does not match .dynstr size")
    if tags[DT_SYMENT] != 24:
        fail("DT_SYMENT is not 24")
    if tags[DT_FLAGS] & 0x8 == 0:
        fail("DT_FLAGS missing DF_BIND_NOW")
    if tags[DT_FLAGS_1] & 0x1 == 0:
        fail("DT_FLAGS_1 missing DF_1_NOW")


def check_readelf(path: Path, needles):
    if not shutil.which("readelf"):
        return
    res = run_cmd(["readelf", "-h", "-l", "-S", "-d", "-r", "-s", path])
    for needle in needles:
        if needle not in res.stdout:
            fail(f"readelf output missing {needle!r} for {path.name}")


def run_ctypes(path: Path, script: str, env=None):
    full_env = os.environ.copy()
    if env:
        full_env.update(env)
    res = subprocess.run([sys.executable, "-c", script, str(path)],
                         capture_output=True, text=True, env=full_env)
    if res.returncode != 0:
        fail(f"ctypes smoke failed for {path.name}: {res.stderr}\n"
             f"{res.stdout}")
    return res.stdout


def link_api(harness, mode, out, objs, expect=0):
    res = run_cmd([harness, mode, out, *objs], expect=expect)
    return res


def link_cli(args, expect=0):
    return run_cmd([LANG, "link", *args], expect=expect)


def main():
    tmp = Path(tempfile.mkdtemp(prefix="lang-shared-link-"))
    try:
        harness = compile_harness(tmp)

        # ---- Basic shared object: exports, hash, determinism, readelf ----
        lib_obj = T.Obj()
        lib_obj.text = b"\xb8\x2a\x00\x00\x00\xc3"  # mov eax,42; ret
        lib_obj.sym("foo", "text", 0, 6, "global", "func")
        lib_obj.data = struct.pack("<Q", 0x1122334455667788)
        lib_obj.sym("value", "data", 0, 8, "global", "object")
        lib_obj.rodata = b"hello-shared"
        lib_obj.sym("message", "rodata", 0, 12, "global", "object")
        obj_a = tmp / "libbasic.o"
        obj_a.write_bytes(lib_obj.build())
        so_a = tmp / "libbasic.so"
        link_api(harness, "elf-shared", so_a, [obj_a])
        data_a = so_a.read_bytes()
        parsed = parse_shared(data_a)
        check_shared_invariants(parsed)
        for name in ("foo", "value", "message"):
            if name not in parsed["dynsym_by_name"]:
                fail(f"missing exported dynsym {name}")
        if parsed["dynsym_by_name"]["foo"]["type"] != 2:
            fail("foo dynsym type is not FUNC")
        if parsed["dynsym_by_name"]["value"]["size"] != 8:
            fail("value dynsym size wrong")
        # No entry symbol required for shared output (no main/_start here).
        # Determinism across API and CLI.
        so_a2 = tmp / "libbasic2.so"
        link_api(harness, "elf-shared", so_a2, [obj_a])
        if so_a2.read_bytes() != data_a:
            fail("shared output is not deterministic (API)")
        so_a3 = tmp / "libbasic3.so"
        link_cli(["--shared", "-o", so_a3, obj_a])
        if so_a3.read_bytes() != data_a:
            fail("CLI --shared output differs from API output")
        check_readelf(so_a, ["DYN (Shared object file)", ".dynsym",
                             ".dynstr", ".hash", "foo", "value",
                             "HASH", "BIND_NOW"])
        out = run_ctypes(so_a, (
            "import ctypes,sys\n"
            "lib=ctypes.CDLL(sys.argv[1])\n"
            "lib.foo.restype=ctypes.c_int\n"
            "assert lib.foo()==42, lib.foo()\n"
            "v=ctypes.c_uint64.in_dll(lib,'value').value\n"
            "assert v==0x1122334455667788, hex(v)\n"
            "print('ok')\n"))
        if out.strip() != "ok":
            fail("basic ctypes smoke did not run")
        print("PASS: shared object exports, hash/dynamic tables, determinism")

        # ---- Direct-backend object -> shared object smoke test ----
        if LANG.exists():
            src = tmp / "direct_shared.lore"
            src.write_text("pub fn main() -> i32 { return 19; }\n")
            dobj = tmp / "direct_shared.o"
            run_cmd([LANG, "build", "--emit=obj", "-o", dobj, src])
            dso = tmp / "direct_shared.so"
            link_cli(["--shared", "-o", dso, dobj])
            pd = parse_shared(dso.read_bytes())
            check_shared_invariants(pd)
            if "main" not in pd["dynsym_by_name"]:
                fail("direct-backend main not exported in shared object")
            out = run_ctypes(dso, (
                "import ctypes,sys\n"
                "lib=ctypes.CDLL(sys.argv[1])\n"
                "lib.main.restype=ctypes.c_int\n"
                "assert lib.main()==19, lib.main()\n"
                "print('ok')\n"))
            if out.strip() != "ok":
                fail("direct-backend shared ctypes smoke failed")
        print("PASS: direct-backend object linked with --shared")

        # ---- Relocations, PLT/GOT, undefined symbols, .so input NEEDED ----
        liba = T.Obj()
        liba.text = b"\xb8\x07\x00\x00\x00\xc3"  # mov eax,7; ret
        liba.sym("ext", "text", 0, 6, "global", "func")
        liba.data = struct.pack("<Q", 1234)
        liba.sym("value", "data", 0, 8, "global", "object")
        liba_o = tmp / "liba.o"
        liba_o.write_bytes(liba.build())
        liba_so = tmp / "liba.so"
        link_api(harness, "elf-shared", liba_so, [liba_o])

        libb = T.Obj()
        # foo at 0 (6 bytes), nops to 8, call_ext at 8 (6 bytes),
        # get_value at 14 (10 bytes).
        libb.text = (b"\xb8\x2a\x00\x00\x00\xc3" + b"\x90\x90" +
                     b"\xe8\x00\x00\x00\x00\xc3" +
                     b"\x48\x8b\x05\x00\x00\x00\x00\x8b\x00\xc3")
        libb.sym("foo", "text", 0, 6, "global", "func")
        libb.sym("call_ext", "text", 8, 6, "global", "func")
        libb.sym("get_value", "text", 14, 10, "global", "func")
        libb.sym("ext", "undef", 0, 0, "global", "func")
        libb.sym("value", "undef", 0, 0, "global", "object")
        libb.reloc("text", 9, "ext", T.R_X86_64_PLT32, -4)
        libb.reloc("text", 17, "value", T.R_X86_64_REX_GOTPCRELX, -4)
        libb.data = struct.pack("<QQ", 0, 0)
        libb.sym("handler", "data", 0, 8, "global", "object")
        libb.sym("ext_ptr", "data", 8, 8, "global", "object")
        libb.reloc("data", 0, "foo", R_X86_64_64, 0)
        libb.reloc("data", 8, "ext", R_X86_64_64, 0)
        libb_o = tmp / "libb.o"
        libb_o.write_bytes(libb.build())

        libb_so = tmp / "libb.so"
        link_cli(["--shared", "-o", libb_so, libb_o, liba_so])
        libb_data = libb_so.read_bytes()
        pb = parse_shared(libb_data)
        check_shared_invariants(pb)
        if pb["dynamic_tags"].get(DT_NEEDED) is None:
            fail("linking .so input did not emit DT_NEEDED")
        _, dynstr = pb["section_index"](".dynstr")
        dynstr_data = libb_data[dynstr["offset"]:
                                dynstr["offset"] + dynstr["size"]]
        needed_off = pb["dynamic_tags"][DT_NEEDED]
        if dynstr_data[needed_off:].split(b"\0", 1)[0] != b"liba.so":
            fail("DT_NEEDED is not liba.so")
        # undefined dynsym entries
        for name in ("ext", "value"):
            e = pb["dynsym_by_name"].get(name)
            if e is None or e["shndx"] != 0:
                fail(f"missing undefined dynsym {name}")
        rdyn = pb["info"]["relas"].get(".rela.dyn", [])
        rplt = pb["info"]["relas"].get(".rela.plt", [])
        rel_types = [r["type"] for r in rdyn]
        if rel_types.count(R_X86_64_RELATIVE) != 1:
            fail(f"expected one internal RELATIVE reloc, got {rdyn}")
        if rel_types.count(R_X86_64_GLOB_DAT) != 1:
            fail(f"expected one GLOB_DAT reloc, got {rdyn}")
        if rel_types.count(R_X86_64_64) != 1:
            fail(f"expected one dynamic R_X86_64_64 reloc, got {rdyn}")
        if len(rplt) != 1 or rplt[0]["type"] != R_X86_64_JUMP_SLOT:
            fail(f"expected one JUMP_SLOT reloc, got {rplt}")
        if pb["dynsym"][rplt[0]["sym"]]["name"] != "ext":
            fail("JUMP_SLOT symbol is not ext")
        # Check GLOB_DAT/R_X86_64_64 target symbol names.
        for rel in rdyn:
            if rel["type"] == R_X86_64_GLOB_DAT:
                if pb["dynsym"][rel["sym"]]["name"] != "value":
                    fail("GLOB_DAT symbol is not value")
            if rel["type"] == R_X86_64_64:
                if pb["dynsym"][rel["sym"]]["name"] != "ext":
                    fail("R_X86_64_64 symbol is not ext")
        for tag in (DT_PLTGOT, DT_PLTRELSZ, DT_PLTREL, DT_JMPREL,
                    DT_RELA, DT_RELASZ, DT_RELAENT, DT_RELACOUNT):
            if tag not in pb["dynamic_tags"]:
                fail(f"missing dynamic tag {tag}")
        _, rela_dyn_sec = pb["section_index"](".rela.dyn")
        _, rela_plt_sec = pb["section_index"](".rela.plt")
        if pb["dynamic_tags"][DT_RELA] != rela_dyn_sec["addr"]:
            fail("DT_RELA mismatch")
        if pb["dynamic_tags"][DT_JMPREL] != rela_plt_sec["addr"]:
            fail("DT_JMPREL mismatch")
        check_readelf(libb_so, [
            "NEEDED", "liba.so", ".rela.dyn", ".rela.plt",
            "R_X86_64_RELATIVE", "R_X86_64_GLOB_DAT",
            "R_X86_64_JUMP_SLO", "R_X86_64_64", "call_ext", "get_value"])
        # Determinism with .so input.
        libb_so2 = tmp / "libb2.so"
        link_cli(["--shared", "-o", libb_so2, libb_o, liba_so])
        if libb_so2.read_bytes() != libb_data:
            fail("shared output with .so input is not deterministic")
        # dlopen smoke: loader resolves PLT/GOT/64-bit relocations from liba.
        out = run_ctypes(libb_so, (
            "import ctypes,sys\n"
            "lib=ctypes.CDLL(sys.argv[1])\n"
            "for f in ('foo','call_ext','get_value'):\n"
            "    getattr(lib,f).restype=ctypes.c_int\n"
            "assert lib.foo()==42\n"
            "assert lib.call_ext()==7\n"
            "assert lib.get_value()==1234\n"
            "h=ctypes.c_uint64.in_dll(lib,'handler').value\n"
            "fp=ctypes.cast(lib.foo,ctypes.c_void_p).value\n"
            "assert h==fp, (hex(h),hex(fp))\n"
            "p=ctypes.c_uint64.in_dll(lib,'ext_ptr').value\n"
            "ep=ctypes.cast(lib.ext,ctypes.c_void_p).value\n"
            "assert p==ep, (hex(p),hex(ep))\n"
            "print('ok')\n"), env={"LD_LIBRARY_PATH": str(tmp)})
        if out.strip() != "ok":
            fail("relocation ctypes smoke did not run")
        # .so input rejected for executable output.
        res = link_cli(["-o", tmp / "notexec", libb_o, liba_so], expect=1)
        if "shared object input is only supported" not in res.stderr:
            fail(f"unexpected executable/.so diagnostic: {res.stderr}")
        print("PASS: RELATIVE/GLOB_DAT/JUMP_SLOT/R64, PLT/GOT, .so input")

        # ---- Internal GOTPCREL and forced PLT, plus API symbol table ----
        got_obj = T.Obj()
        # foo at 0 returns 5; get_foo at 6 uses GOTPCREL to foo:
        # mov rax,[rip+disp32] (48 8b 05 ...); mov eax,[rax]? no, jmp/call?
        # Use mov rax, [got]; call rax? easier: mov rax,[got]; jmp rax (ff e0)
        got_obj.text = (b"\xb8\x05\x00\x00\x00\xc3" +
                        b"\x48\x8b\x05\x00\x00\x00\x00\xff\xe0" +
                        b"\xe8\x00\x00\x00\x00\xc3")
        got_obj.sym("foo", "text", 0, 6, "global", "func")
        got_obj.sym("goto_foo", "text", 6, 10, "global", "func")
        got_obj.sym("call_foo", "text", 15, 6, "global", "func")
        got_obj.reloc("text", 9, "foo", T.R_X86_64_GOTPCREL, -4)
        got_obj.reloc("text", 16, "foo", T.R_X86_64_PLT32, -4)
        got_o = tmp / "got_plt.o"
        got_o.write_bytes(got_obj.build())
        got_so = tmp / "got_plt.so"
        link_api(harness, "elf-shared", got_so, [got_o])
        pg = parse_shared(got_so.read_bytes())
        check_shared_invariants(pg)
        # Without --force-plt the internal call is direct; GOT still needs a
        # RELATIVE relocation.
        if pg["info"]["relas"].get(".rela.plt"):
            fail("unexpected .rela.plt without external/forced PLT")
        rels = pg["info"]["relas"].get(".rela.dyn", [])
        if len(rels) != 1 or rels[0]["type"] != R_X86_64_RELATIVE:
            fail(f"expected GOT RELATIVE relocation, got {rels}")
        out = run_ctypes(got_so, (
            "import ctypes,sys\n"
            "lib=ctypes.CDLL(sys.argv[1])\n"
            "lib.goto_foo.restype=ctypes.c_int\n"
            "lib.call_foo.restype=ctypes.c_int\n"
            "assert lib.goto_foo()==5\n"
            "assert lib.call_foo()==5\n"
            "print('ok')\n"))
        if out.strip() != "ok":
            fail("internal GOT/PLT ctypes smoke failed")
        got_so_plt = tmp / "got_plt_forced.so"
        link_cli(["--shared", "--force-plt", "-o", got_so_plt, got_o])
        pg2 = parse_shared(got_so_plt.read_bytes())
        check_shared_invariants(pg2)
        _, plt_sec = pg2["section_index"](".plt")
        if plt_sec["size"] < 16:
            fail("--force-plt did not emit a PLT stub")
        rels2 = pg2["info"]["relas"].get(".rela.dyn", [])
        if len(rels2) != 2 or any(r["type"] != R_X86_64_RELATIVE
                                    for r in rels2):
            fail(f"expected got+plt RELATIVE relocations, got {rels2}")
        if pg2["info"]["relas"].get(".rela.plt"):
            fail("internal forced PLT should not need JUMP_SLOT")
        out = run_ctypes(got_so_plt, (
            "import ctypes,sys\n"
            "lib=ctypes.CDLL(sys.argv[1])\n"
            "lib.goto_foo.restype=ctypes.c_int\n"
            "lib.call_foo.restype=ctypes.c_int\n"
            "assert lib.goto_foo()==5\n"
            "assert lib.call_foo()==5\n"
            "print('ok')\n"))
        if out.strip() != "ok":
            fail("forced PLT ctypes smoke failed")
        # API symbol table + readelf checks.
        sym_so = tmp / "with_symtab.so"
        link_api(harness, "elf-shared-sym", sym_so, [got_o])
        ps = parse_shared(sym_so.read_bytes())
        check_shared_invariants(ps)
        symtab = [s for s in ps["sections"] if s["type"] == 2]
        if not symtab:
            fail("elf-shared-sym missing .symtab")
        check_readelf(sym_so, ["Symbol table '.symtab'", "Symbol table "
                               "'.dynsym'", "goto_foo", "call_foo"])
        print("PASS: internal GOTPCREL, forced PLT, symbol table emission")

        # ---- Error diagnostics and CLI flag checks ----
        ro64 = T.Obj()
        ro64.text = b"\xc3"
        ro64.sym("target", "text", 0, 1, "global", "func")
        ro64.rodata = struct.pack("<Q", 0)
        ro64.reloc("rodata", 0, "target", R_X86_64_64, 0)
        ro64_o = tmp / "r64_ro.o"
        ro64_o.write_bytes(ro64.build())
        res = link_api(harness, "elf-shared", tmp / "bad1.so", [ro64_o],
                       expect=1)
        if "shared absolute relocation must target writable data" not in \
                res.stderr:
            fail(f"missing rodata relocation detail: {res.stderr}")
        res = link_cli(["--shared", "-o", tmp / "bad1.so", ro64_o], expect=1)
        if "shared absolute relocation must target writable data" not in \
                res.stderr or "r64_ro.o" not in res.stderr:
            fail(f"bad CLI diagnostic for rodata relocation: {res.stderr}")

        abs32 = T.Obj()
        abs32.text = b"\x00\x00\x00\x00"
        abs32.data = b"12345678"
        abs32.sym("target", "data", 0, 8, "global", "object")
        abs32.reloc("text", 0, "target", T.R_X86_64_32, 0)
        abs32_o = tmp / "abs32.o"
        abs32_o.write_bytes(abs32.build())
        res = link_cli(["--shared", "-o", tmp / "bad2.so", abs32_o], expect=1)
        if "32-bit absolute relocation is not shared-compatible" not in \
                res.stderr:
            fail(f"missing 32-bit relocation diagnostic: {res.stderr}")

        pcundef = T.Obj()
        pcundef.text = b"\x00\x00\x00\x00\xc3"
        pcundef.sym("missing", "undef", 0, 0, "global", "func")
        pcundef.reloc("text", 0, "missing", T.R_X86_64_PC32, -4)
        pcundef_o = tmp / "pcundef.o"
        pcundef_o.write_bytes(pcundef.build())
        res = link_cli(["--shared", "-o", tmp / "bad3.so", pcundef_o],
                       expect=1)
        if "PC-relative relocation against absolute or undefined" not in \
                res.stderr:
            fail(f"missing PC32 undefined diagnostic: {res.stderr}")

        # Malformed ET_DYN input (missing PT_DYNAMIC) is rejected cleanly.
        bad_so = tmp / "bad_missing_dyn.so"
        # ELF64 header + two PT_LOAD phdrs, ET_DYN/x86-64, no PT_DYNAMIC.
        hdr = bytearray(64)
        hdr[0:4] = b"\x7fELF"
        hdr[4:7] = bytes([2, 1, 1])
        struct.pack_into("<HHIQQQIHHHHHH", hdr, 16, ET_DYN, EM_X86_64, 1, 0,
                         64, 0, 0, 64, 56, 2, 64, 0, 0)
        ph0 = struct.pack("<IIQQQQQQ", PT_LOAD, PF_R, 0, 0, 0, 64, 64, 0x1000)
        ph1 = struct.pack("<IIQQQQQQ", PT_LOAD, PF_R | PF_W, 0, 0, 0, 0, 0,
                          0x1000)
        bad_so.write_bytes(bytes(hdr) + ph0 + ph1)
        res = link_cli(["--shared", "-o", tmp / "bad4.so", liba_o, bad_so],
                       expect=1)
        if "no PT_DYNAMIC" not in res.stderr:
            fail(f"missing bad .so diagnostic: {res.stderr}")

        # CLI flag validation and help.
        res = link_cli(["--shared", "--pie", "-o", tmp / "bad5.so", liba_o],
                       expect=2)
        if "cannot be combined" not in res.stderr:
            fail(f"missing --shared/--pie conflict message: {res.stderr}")
        help_res = run_cmd([LANG, "help"])
        if "--shared" not in help_res.stdout:
            fail("lang help does not document --shared")
        print("PASS: shared diagnostics, malformed .so input, CLI flags")
        print("ALL SHARED LINK TESTS PASSED")
        return 0
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    try:
        sys.exit(main())
    except AssertionError as exc:
        print(f"FAIL: {exc}", file=sys.stderr)
        sys.exit(1)
