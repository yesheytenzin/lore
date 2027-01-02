#!/usr/bin/env python3
"""TLS ABI and linker/runtime parity tests across x86-64 and AArch64.

Exercises the built-in linker's TLS models with handcrafted ELF64 ET_REL
inputs and validates both ELF structure (via readelf and llvm-readelf) and
actual execution:

  * x86-64 local-exec TPOFF32 + PT_TLS merging across multiple objects,
    static executable, static PIE, and relocatable output;
  * x86-64 initial-exec GOTTPOFF static executable and shared library;
  * x86-64 shared-library general-dynamic (TLSGD), local-dynamic (TLSLD +
    DTPOFF32), TLSDESC and initial-exec runtime access, including per-thread
    isolation across Python threads;
  * x86-64 dynamic executable and dynamic PIE with TLSGD against libc;
  * AArch64 TLSLE and TLSIE static executable/static PIE runtime under QEMU,
    plus AArch64 shared TLS dynamic-relocation structure.

No test silently skips: readelf, llvm-readelf, and qemu-aarch64 are required.
"""
from __future__ import annotations

import ctypes
import shutil
import struct
import subprocess
import sys
import tempfile
import threading
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
LANG = ROOT / "build" / "lang"
sys.path.insert(0, str(Path(__file__).resolve().parent))
import test_linker_gaps as G  # noqa: E402
import test_link_pipeline as T  # noqa: E402

SHF_ALLOC = 2
SHF_WRITE = 1
SHF_EXECINSTR = 4
SHF_TLS = 0x400

R_X86_64_PC32 = 2
R_X86_64_PLT32 = 4
R_X86_64_TLSGD = 19
R_X86_64_TLSLD = 20
R_X86_64_DTPOFF32 = 21
R_X86_64_GOTTPOFF = 22
R_X86_64_TPOFF32 = 23
R_X86_64_GOTPC32_TLSDESC = 34
R_X86_64_TLSDESC_CALL = 35

R_AARCH64_ADR_PREL_PG_HI21 = 275
R_AARCH64_ADD_ABS_LO12_NC = 277
R_AARCH64_TLSGD_ADR_PAGE21 = 513
R_AARCH64_TLSGD_ADD_LO12_NC = 514
R_AARCH64_TLSLD_ADR_PAGE21 = 518
R_AARCH64_TLSLD_ADD_LO12_NC = 519
R_AARCH64_TLSLD_ADD_DTPREL_LO12_NC = 530
R_AARCH64_TLSIE_ADR_GOTTPREL_PAGE21 = 541
R_AARCH64_TLSIE_LD64_GOTTPREL_LO12_NC = 542
R_AARCH64_TLSLE_ADD_TPREL_LO12_NC = 551
R_AARCH64_TLSDESC_ADR_PAGE21 = 562
R_AARCH64_TLSDESC_LD64_LO12 = 563
R_AARCH64_TLSDESC_ADD_LO12 = 564
R_AARCH64_TLSDESC_CALL = 569


def fail(msg):
    raise AssertionError(msg)


def run_cmd(cmd, expect=0):
    res = subprocess.run([str(c) for c in cmd], capture_output=True,
                         text=True)
    if expect is not None and res.returncode != expect:
        fail(f"command {' '.join(str(c) for c in cmd)} exited "
             f"{res.returncode} (expected {expect})\nstdout:\n{res.stdout}\n"
             f"stderr:\n{res.stderr}")
    return res


def run_exe(path: Path, runner=()):
    res = subprocess.run([*[str(x) for x in runner], str(path)],
                         capture_output=True)
    return res


def readelf(path: Path, *args):
    return run_cmd(["readelf", *args, str(path)]).stdout


def llvm_readelf(path: Path, *args):
    return run_cmd(["llvm-readelf", *args, str(path)]).stdout


def section(info, name):
    for sec in info["sections"]:
        if sec["name"] == name:
            return sec
    fail(f"missing section {name}")


def tls_phdr(info):
    phdrs = [p for p in info["phdrs"] if p["type"] == 7]
    if len(phdrs) != 1:
        fail(f"expected exactly one PT_TLS, got {phdrs}")
    return phdrs[0]


def check_tls_sections(info, tdata_size, tbss_size, label):
    tdata = section(info, ".tdata")
    tbss = section(info, ".tbss")
    if tdata["size"] != tdata_size or tbss["size"] != tbss_size:
        fail(f"{label}: TLS section sizes tdata={tdata['size']} "
             f"tbss={tbss['size']}, expected {tdata_size}/{tbss_size}")
    if (tdata["flags"] & SHF_TLS) == 0 or (tbss["flags"] & SHF_TLS) == 0:
        fail(f"{label}: TLS sections lack SHF_TLS")


class X64Asm:
    def __init__(self):
        self.b = bytearray()
        self.relocs = []

    def add(self, hexstr):
        self.b.extend(bytes.fromhex(hexstr.replace(" ", "")))

    def reloc(self, sym, typ, addend, offset):
        self.relocs.append((offset, sym, typ, addend))

    def lea_rdi_rip(self, sym):
        self.add("48 8d 3d")
        at = len(self.b)
        self.b.extend(b"\0" * 4)
        self.reloc(sym, R_X86_64_PC32, -4, at)

    def lea_rax_rip(self, sym):
        self.add("48 8d 05")
        at = len(self.b)
        self.b.extend(b"\0" * 4)
        self.reloc(sym, R_X86_64_PC32, -4, at)

    def gd_lea_rdi(self, sym):
        self.add("48 8d 3d")
        at = len(self.b)
        self.b.extend(b"\0" * 4)
        self.reloc(sym, R_X86_64_TLSGD, -4, at)

    def ld_lea_rdi(self, sym):
        self.add("48 8d 3d")
        at = len(self.b)
        self.b.extend(b"\0" * 4)
        self.reloc(sym, R_X86_64_TLSLD, -4, at)

    def gottpoff_load_rax(self, sym):
        self.add("48 8b 05")
        at = len(self.b)
        self.b.extend(b"\0" * 4)
        self.reloc(sym, R_X86_64_GOTTPOFF, -4, at)

    def tlsdesc_lea_rax(self, sym):
        self.add("48 8d 05")
        at = len(self.b)
        self.b.extend(b"\0" * 4)
        self.reloc(sym, R_X86_64_GOTPC32_TLSDESC, -4, at)

    def tlsdesc_call(self, sym):
        at = len(self.b)
        self.add("ff 10")
        self.reloc(sym, R_X86_64_TLSDESC_CALL, 0, at)

    def call_plt(self, sym):
        self.add("e8")
        at = len(self.b)
        self.b.extend(b"\0" * 4)
        self.reloc(sym, R_X86_64_PLT32, -4, at)

    def fs_load_eax_abs(self, sym):
        self.add("64 8b 04 25")
        at = len(self.b)
        self.b.extend(b"\0" * 4)
        self.reloc(sym, R_X86_64_TPOFF32, 0, at)

    def fs_load_eax_rax(self):
        self.add("64 8b 00")

    def fs_store_edi_rax(self):
        self.add("64 89 38")

    def cmp_eax_const(self, value):
        self.add("3d")
        self.b.extend(struct.pack("<I", value))

    def exit_zero_if_equal(self):
        # cmp eax, value was emitted by caller; al = (eax != value).
        self.add("0f 95 c0")  # setne al
        self.add("0f b6 c0")  # movzx eax, al
        self.add("89 c7")     # mov edi, eax
        self.add("b8 3c 00 00 00")
        self.add("0f 05")


def x64_set_fs_from_lea_fake(as_: X64Asm, fake_sym: str, total_memsz: int):
    as_.lea_rdi_rip(fake_sym)
    as_.add("48 83 c7 %02x" % total_memsz)  # add rdi, imm8
    as_.add("48 89 fe")                    # mov rsi, rdi
    as_.add("bf 02 10 00 00")              # mov edi, ARCH_SET_FS
    as_.add("b8 9e 00 00 00")              # mov eax, arch_prctl
    as_.add("0f 05")


def x64_obj(sections, symbols, as_: X64Asm):
    relocs = [{"target": ".text", "offset": off, "sym": sym,
               "type": typ, "addend": addend}
              for (off, sym, typ, addend) in as_.relocs]
    return G.build_custom_obj(62, sections, symbols, relocs)


def a64_write_insns(insns):
    return struct.pack("<%dI" % len(insns), *insns)


def check_readelf_common(path: Path, needle_list):
    for flag in ("-h", "-l", "-S", "-r", "-d", "-s"):
        readelf(path, flag)
    txt = readelf(path, "-h", "-l", "-S", "-r", "-d", "-s")
    llvm_txt = llvm_readelf(path, "-h", "-l", "-S", "-r", "-d", "-s")
    for needle in needle_list:
        if needle not in txt:
            fail(f"{path.name}: readelf output missing {needle!r}\n{txt}")
        if needle not in llvm_txt:
            fail(f"{path.name}: llvm-readelf output missing {needle!r}\n"
                 f"{llvm_txt}")


def test_x86_local_exec_modes(tmp: Path):
    # Two input objects so TLS tdata/tbss merging and alignment offsets are
    # exercised: objA .tdata (4 bytes, align 4) then objB .tdata (8 bytes,
    # align 8) -> tdata size 16 with objB at offset 8; tbss total 8.
    # total TLS memsz = 24.  x86-64 Variant II TPOFF(tls_b) = 8 - 24 = -16.
    a = X64Asm()
    x64_set_fs_from_lea_fake(a, "fake_tls", 24)
    a.fs_load_eax_abs("tls_b")
    a.cmp_eax_const(0x22222222)
    a.exit_zero_if_equal()
    obj_a = x64_obj(
        [
            {"name": ".text", "flags": SHF_ALLOC | SHF_EXECINSTR,
             "data": bytes(a.b), "align": 16},
            {"name": ".tdata",
             "flags": SHF_ALLOC | SHF_WRITE | SHF_TLS,
             "data": struct.pack("<I", 0x11111111), "align": 4},
            {"name": ".tbss", "type": 8,
             "flags": SHF_ALLOC | SHF_WRITE | SHF_TLS,
             "size": 4, "align": 4},
            {"name": ".data",
             "flags": SHF_ALLOC | SHF_WRITE,
             "data": b"\0" * 8 + struct.pack("<I", 0x22222222) +
                     b"\0" * 12, "align": 16},
        ],
        [
            {"name": "_start", "sec": ".text", "value": 0,
             "size": len(a.b), "bind": "global", "type": "func"},
            {"name": "tls_a", "sec": ".tdata", "value": 0, "size": 4,
             "bind": "global", "type": "tls"},
            {"name": "tls_ab", "sec": ".tbss", "value": 0, "size": 4,
             "bind": "global", "type": "tls"},
            {"name": "tls_b", "sec": "undef", "bind": "global",
             "type": "tls"},
            {"name": "fake_tls", "sec": ".data", "value": 0, "size": 24,
             "bind": "global", "type": "object"},
        ],
        a)
    obj_b = G.build_custom_obj(
        62,
        [
            {"name": ".text", "flags": SHF_ALLOC | SHF_EXECINSTR,
             "data": b"\x90" * 8, "align": 16},
            {"name": ".tdata",
             "flags": SHF_ALLOC | SHF_WRITE | SHF_TLS,
             "data": struct.pack("<II", 0x22222222, 0x33333333),
             "align": 8},
            {"name": ".tbss", "type": 8,
             "flags": SHF_ALLOC | SHF_WRITE | SHF_TLS,
             "size": 4, "align": 4},
        ],
        [
            {"name": "tls_b", "sec": ".tdata", "value": 0, "size": 4,
             "bind": "global", "type": "tls"},
            {"name": "tls_c", "sec": ".tdata", "value": 4, "size": 4,
             "bind": "global", "type": "tls"},
            {"name": "tls_bb", "sec": ".tbss", "value": 0, "size": 4,
             "bind": "global", "type": "tls"},
        ], [])
    a_path = tmp / "x64_le_a.o"
    b_path = tmp / "x64_le_b.o"
    a_path.write_bytes(obj_a)
    b_path.write_bytes(obj_b)

    for label, args, etype in (
            ("exe", [], 2),
            ("pie", ["--pie"], 3)):
        out = tmp / f"x64_le_{label}.elf"
        run_cmd([LANG, "link", *args, "-o", out, a_path, b_path])
        data = out.read_bytes()
        info = T.parse_elf(data)
        if info["type"] != etype:
            fail(f"x64_le_{label}: wrong e_type {info['type']}")
        pt = tls_phdr(info)
        if (pt["filesz"], pt["memsz"], pt["align"]) != (16, 24, 8):
            fail(f"x64_le_{label}: PT_TLS geometry {pt}")
        if (pt["vaddr"] - pt["offset"]) % 8:
            fail(f"x64_le_{label}: PT_TLS vaddr/offset misaligned")
        tpl = data[pt["offset"]:pt["offset"] + 16]
        if tpl[:4] != struct.pack("<I", 0x11111111) or \
                tpl[8:12] != struct.pack("<I", 0x22222222) or \
                tpl[12:16] != struct.pack("<I", 0x33333333):
            fail(f"x64_le_{label}: merged TLS template bytes wrong: "
                 f"{tpl.hex()}")
        check_readelf_common(out, ["TLS"])
        res = run_exe(out)
        if res.returncode != 0:
            fail(f"x64_le_{label}: runtime expected exit 0, got "
                 f"{res.returncode} stderr={res.stderr!r}")

    rel = tmp / "x64_le_merged.rel.o"
    run_cmd([LANG, "link", "--relocatable", "-o", rel, a_path, b_path])
    rinfo = T.parse_elf(rel.read_bytes())
    if rinfo["type"] != 1:
        fail("relocatable TLS output is not ET_REL")
    check_tls_sections(rinfo, 16, 8, "x64_le_relocatable")
    rtypes = [r["type"] for r in rinfo["relas"].get(".rela.text", [])]
    if rtypes != [R_X86_64_PC32, R_X86_64_TPOFF32]:
        fail(f"relocatable TLS relocations wrong: {rtypes}")
    check_readelf_common(rel, [".tdata", ".tbss", "TLS",
                               "R_X86_64_TPOFF32"])
    print("PASS: x86-64 local-exec multi-object TLS exe/PIE/relocatable")


def test_x86_initial_exec(tmp: Path):
    # Static executable: GOTTPOFF slot holds TPOFF and fs:[slot] reads tls_a.
    a = X64Asm()
    x64_set_fs_from_lea_fake(a, "fake_tls", 16)
    a.gottpoff_load_rax("tls_a")
    a.fs_load_eax_rax()
    a.cmp_eax_const(0x12345678)
    a.exit_zero_if_equal()
    obj = x64_obj(
        [
            {"name": ".text", "flags": SHF_ALLOC | SHF_EXECINSTR,
             "data": bytes(a.b), "align": 16},
            {"name": ".tdata",
             "flags": SHF_ALLOC | SHF_WRITE | SHF_TLS,
             "data": struct.pack("<I", 0x12345678), "align": 8},
            {"name": ".tbss", "type": 8,
             "flags": SHF_ALLOC | SHF_WRITE | SHF_TLS,
             "size": 4, "align": 8},
            {"name": ".data",
             "flags": SHF_ALLOC | SHF_WRITE,
             "data": struct.pack("<I", 0x12345678) + b"\0" * 12,
             "align": 16},
        ],
        [
            {"name": "_start", "sec": ".text", "value": 0,
             "size": len(a.b), "bind": "global", "type": "func"},
            {"name": "tls_a", "sec": ".tdata", "value": 0, "size": 4,
             "bind": "global", "type": "tls"},
            {"name": "tls_b", "sec": ".tbss", "value": 0, "size": 4,
             "bind": "global", "type": "tls"},
            {"name": "fake_tls", "sec": ".data", "value": 0, "size": 16,
             "bind": "global", "type": "object"},
        ], a)
    exe_path = tmp / "x64_ie.o"
    exe_path.write_bytes(obj)
    exe = tmp / "x64_ie.elf"
    run_cmd([LANG, "link", "-o", exe, exe_path])
    info = T.parse_elf(exe.read_bytes())
    pt = tls_phdr(info)
    if (pt["filesz"], pt["memsz"], pt["align"]) != (4, 16, 8):
        fail(f"x64 IE static PT_TLS wrong: {pt}")
    check_readelf_common(exe, ["TLS"])
    res = run_exe(exe)
    if res.returncode != 0:
        fail(f"x64 IE static runtime failed: rc={res.returncode}")

    # Shared library: get/set through GOTTPOFF and verify STATIC_TLS.
    sh = X64Asm()
    # get_tls_ie: mov rax,[rip+gottpoff]; mov eax, fs:[rax]; ret
    sh.gottpoff_load_rax("tls_a")
    sh.fs_load_eax_rax()
    sh.add("c3")
    get_off = 0
    get_len = len(sh.b)
    # set_tls_ie: mov rax,[rip+gottpoff]; mov fs:[rax], edi; ret
    set_off = len(sh.b)
    sh.gottpoff_load_rax("tls_a")
    sh.fs_store_edi_rax()
    sh.add("c3")
    set_len = len(sh.b) - set_off
    sh_obj = x64_obj(
        [
            {"name": ".text", "flags": SHF_ALLOC | SHF_EXECINSTR,
             "data": bytes(sh.b), "align": 16},
            {"name": ".tdata",
             "flags": SHF_ALLOC | SHF_WRITE | SHF_TLS,
             "data": struct.pack("<I", 0x12345678), "align": 8},
        ],
        [
            {"name": "get_tls_ie", "sec": ".text", "value": get_off,
             "size": get_len, "bind": "global", "type": "func"},
            {"name": "set_tls_ie", "sec": ".text", "value": set_off,
             "size": set_len, "bind": "global", "type": "func"},
            {"name": "tls_a", "sec": ".tdata", "value": 0, "size": 4,
             "bind": "global", "type": "tls"},
        ], sh)
    so_obj = tmp / "x64_ie_shared.o"
    so_obj.write_bytes(sh_obj)
    so = tmp / "libx64_ie.so"
    run_cmd([LANG, "link", "--shared", "-o", so, so_obj])
    sinfo = T.parse_elf(so.read_bytes())
    tls_phdr(sinfo)
    if "STATIC_TLS" not in readelf(so, "-dW"):
        fail("x64 IE shared missing STATIC_TLS")
    if "R_X86_64_TPOFF64" not in readelf(so, "-rW"):
        fail("x64 IE shared missing R_X86_64_TPOFF64")
    check_readelf_common(so, ["TLS", "STATIC_TLS",
                              "R_X86_64_TPOFF64", "tls_a"])
    lib = ctypes.CDLL(str(so))
    lib.get_tls_ie.restype = ctypes.c_uint32
    lib.set_tls_ie.argtypes = [ctypes.c_uint32]
    if lib.get_tls_ie() != 0x12345678:
        fail("x64 IE shared initial TLS value wrong")
    lib.set_tls_ie(0xCAFEBABE)
    if lib.get_tls_ie() != 0xCAFEBABE:
        fail("x64 IE shared set/get TLS mismatch")
    print("PASS: x86-64 initial-exec static + shared runtime")


def test_x86_shared_gd_ld_tlsdesc_threads(tmp: Path):
    # One shared module exporting get/set for GD, LD, TLSDESC and IE over
    # tls_d at tdata offset 8, with a trailing .tbss.
    data = b"\0" * 8 + struct.pack("<I", 0x55667788)
    expected = 0x55667788
    syms = [
        {"name": "tls_d", "sec": ".tdata", "value": 8, "size": 4,
         "bind": "global", "type": "tls"},
        {"name": "tls_b", "sec": ".tbss", "value": 0, "size": 4,
         "bind": "global", "type": "tls"},
        {"name": "__tls_get_addr", "sec": "undef", "bind": "global",
         "type": "func"},
    ]
    a = X64Asm()

    def add_fn(name, builder):
        off = len(a.b)
        builder()
        syms.append({"name": name, "sec": ".text", "value": off,
                     "size": len(a.b) - off, "bind": "global",
                     "type": "func"})

    def build_get_gd():
        a.add("48 83 ec 08")        # sub rsp,8 (align stack for call)
        a.gd_lea_rdi("tls_d")
        a.call_plt("__tls_get_addr")
        a.add("48 83 c4 08")        # add rsp,8
        a.add("8b 00 c3")           # mov eax,[rax]; ret

    def build_set_gd():
        a.add("57")                 # push rdi (save value, align stack)
        a.gd_lea_rdi("tls_d")
        a.call_plt("__tls_get_addr")
        a.add("5a")                 # pop rdx
        a.add("89 10 c3")           # mov [rax],edx; ret

    def build_get_ld():
        a.add("48 83 ec 08")
        a.ld_lea_rdi("tls_d")
        a.call_plt("__tls_get_addr")
        a.add("48 83 c4 08")
        a.add("8b 80")              # mov eax,[rax+disp32]
        at = len(a.b)
        a.b.extend(b"\0" * 4)
        a.reloc("tls_d", R_X86_64_DTPOFF32, 0, at)
        a.add("c3")

    def build_get_ie():
        a.gottpoff_load_rax("tls_d")
        a.fs_load_eax_rax()
        a.add("c3")

    def build_set_ie():
        a.gottpoff_load_rax("tls_d")
        a.fs_store_edi_rax()
        a.add("c3")

    def build_get_desc():
        a.add("48 83 ec 08")
        a.tlsdesc_lea_rax("tls_d")
        a.tlsdesc_call("tls_d")
        a.add("48 83 c4 08")
        a.add("64 48 8b 14 25 00 00 00 00")  # mov rdx, fs:[0]
        a.add("48 01 d0")                    # add rax, rdx
        a.add("8b 00 c3")                    # mov eax,[rax]; ret

    add_fn("get_tls_gd", build_get_gd)
    add_fn("set_tls_gd", build_set_gd)
    add_fn("get_tls_ld", build_get_ld)
    add_fn("get_tls_ie", build_get_ie)
    add_fn("set_tls_ie", build_set_ie)
    add_fn("get_tls_desc", build_get_desc)
    obj = x64_obj(
        [
            {"name": ".text", "flags": SHF_ALLOC | SHF_EXECINSTR,
             "data": bytes(a.b), "align": 16},
            {"name": ".tdata",
             "flags": SHF_ALLOC | SHF_WRITE | SHF_TLS,
             "data": data, "align": 8},
            {"name": ".tbss", "type": 8,
             "flags": SHF_ALLOC | SHF_WRITE | SHF_TLS,
             "size": 4, "align": 4},
        ], syms, a)
    opath = tmp / "x64_shared_models.o"
    opath.write_bytes(obj)
    so = tmp / "libx64_tls_models.so"
    run_cmd([LANG, "link", "--shared", "-o", so, opath])
    sinfo = T.parse_elf(so.read_bytes())
    pt = tls_phdr(sinfo)
    if (pt["filesz"], pt["memsz"], pt["align"]) != (12, 24, 8):
        fail(f"x64 shared models PT_TLS wrong: {pt}")
    check_tls_sections(sinfo, 12, 4, "x64 shared models")
    rela = {r["type"] for r in sinfo["relas"].get(".rela.dyn", [])}
    for typ in (16, 17, 18, 36):
        if typ not in rela:
            fail(f"x64 shared models missing dynamic reloc {typ}: {rela}")
    reltxt = readelf(so, "-rW")
    for name in ("R_X86_64_DTPMOD64", "R_X86_64_DTPOFF64",
                 "R_X86_64_TPOFF64", "R_X86_64_TLSDESC"):
        if name not in reltxt:
            fail(f"x64 shared models readelf missing {name}:\n{reltxt}")
    check_readelf_common(so, ["TLS", "STATIC_TLS", "R_X86_64_DTPMOD64",
                              "R_X86_64_DTPOFF64", "R_X86_64_TPOFF64",
                              "R_X86_64_TLSDESC"])

    lib = ctypes.CDLL(str(so))
    for nm in ("get_tls_gd", "get_tls_ld", "get_tls_ie", "get_tls_desc"):
        getattr(lib, nm).restype = ctypes.c_uint32
    for nm in ("set_tls_gd", "set_tls_ie"):
        getattr(lib, nm).argtypes = [ctypes.c_uint32]
    for nm in ("get_tls_gd", "get_tls_ld", "get_tls_ie",
               "get_tls_desc"):
        got = getattr(lib, nm)()
        if got != expected:
            fail(f"{nm} initial value {got:#x} != {expected:#x}")
    lib.set_tls_gd(0x10203040)
    for nm in ("get_tls_gd", "get_tls_ld", "get_tls_ie",
               "get_tls_desc"):
        got = getattr(lib, nm)()
        if got != 0x10203040:
            fail(f"{nm} after GD set {got:#x} != 0x10203040")
    lib.set_tls_ie(0x0BADF00D)
    for nm in ("get_tls_gd", "get_tls_ld", "get_tls_ie",
               "get_tls_desc"):
        got = getattr(lib, nm)()
        if got != 0x0BADF00D:
            fail(f"{nm} after IE set {got:#x} != 0x0BADF00D")

    # Per-thread isolation: each thread sets its own TLS value and all four
    # access models must observe only that thread's value.
    barrier = threading.Barrier(2)
    errors = []

    def worker(tag: int):
        try:
            value = 0x20000000 + tag
            lib.set_tls_gd(value)
            barrier.wait(timeout=10)
            for nm in ("get_tls_gd", "get_tls_ld", "get_tls_ie",
                       "get_tls_desc"):
                got = getattr(lib, nm)()
                if got != value:
                    errors.append(f"thread {tag} {nm}: {got:#x} != "
                                  f"{value:#x}")
            barrier.wait(timeout=10)
        except Exception as exc:  # propagates assertion details
            errors.append(f"thread {tag} exception: {exc}")

    threads = [threading.Thread(target=worker, args=(i,)) for i in (1, 2)]
    for t in threads:
        t.start()
    for t in threads:
        t.join(timeout=20)
        if t.is_alive():
            fail("TLS worker thread did not finish")
    if errors:
        fail("TLS thread isolation failures: " + "; ".join(errors))
    # Main thread TLS must be unaffected by worker threads.
    if lib.get_tls_gd() != 0x0BADF00D:
        fail("main thread TLS changed after worker threads")
    print("PASS: x86-64 shared GD/LD/IE/TLSDESC runtime and thread isolation")


def test_x86_dynamic_modes(tmp: Path):
    a = X64Asm()
    a.add("48 83 ec 08")
    a.gd_lea_rdi("tls_d")
    a.call_plt("__tls_get_addr")
    a.add("48 83 c4 08")
    a.add("8b 00")
    a.cmp_eax_const(0x12345678)
    # main returns 0 on match, 1 otherwise.
    a.add("0f 95 c0")
    a.add("0f b6 c0")
    a.add("c3")
    obj = x64_obj(
        [
            {"name": ".text", "flags": SHF_ALLOC | SHF_EXECINSTR,
             "data": bytes(a.b), "align": 16},
            {"name": ".tdata",
             "flags": SHF_ALLOC | SHF_WRITE | SHF_TLS,
             "data": struct.pack("<I", 0x12345678), "align": 8},
        ],
        [
            {"name": "main", "sec": ".text", "value": 0,
             "size": len(a.b), "bind": "global", "type": "func"},
            {"name": "tls_d", "sec": ".tdata", "value": 0, "size": 4,
             "bind": "global", "type": "tls"},
            {"name": "__tls_get_addr", "sec": "undef", "bind": "global",
             "type": "func"},
        ], a)
    opath = tmp / "x64_dyn_tls.o"
    opath.write_bytes(obj)
    for label, args, etype in (
            ("dynamic", ["--dynamic"], 2),
            ("dynamic-pie", ["--dynamic-pie"], 3)):
        out = tmp / f"x64_{label}.elf"
        run_cmd([LANG, "link", *args, "--needed", "libc.so.6",
                 "-o", out, opath])
        info = T.parse_elf(out.read_bytes())
        if info["type"] != etype:
            fail(f"x64 {label}: wrong e_type {info['type']}")
        tls_phdr(info)
        check_readelf_common(out, ["libc.so.6", "R_X86_64_DTPMOD64",
                                   "R_X86_64_DTPOFF64", "TLS"])
        res = run_exe(out)
        if res.returncode != 0:
            fail(f"x64 {label}: runtime failed rc={res.returncode} "
                 f"stderr={res.stderr!r}")
    print("PASS: x86-64 dynamic executable and dynamic PIE TLSGD runtime")


def a64_tls_obj(tmp: Path, prefix: str, mode: str):
    if mode == "le":
        # adrp/add fake_tls; msr tpidr_el0, x1; mrs x0, tpidr_el0;
        # add x0, x0, :tprel_lo12_nc:tls_a; ldr w0,[x0]; compare/exit.
        insns = [0x90000001, 0x91000021, 0xd51bd041, 0xd53bd040,
                 0x91000000, 0xb9400000, 0x528acf01, 0x72a24681,
                 0x6b01001f, 0x1a9f07e0, 0xd2800ba8, 0xd4000001]
        relocs = [
            {"target": ".text", "offset": 0, "sym": "fake_tls",
             "type": R_AARCH64_ADR_PREL_PG_HI21, "addend": 0},
            {"target": ".text", "offset": 4, "sym": "fake_tls",
             "type": R_AARCH64_ADD_ABS_LO12_NC, "addend": 0},
            {"target": ".text", "offset": 16, "sym": "tls_a",
             "type": R_AARCH64_TLSLE_ADD_TPREL_LO12_NC, "addend": 0},
        ]
    elif mode == "ie":
        # adrp/add fake_tls; msr tpidr_el0,x1; mrs x1,tpidr_el0;
        # adrp x0,:gottprel; ldr x0,[x0,:gottprel_lo12]; add x0,x0,x1;
        # ldr w0,[x0]; compare/exit.
        insns = [0x90000001, 0x91000021, 0xd51bd041, 0xd53bd041,
                 0x90000000, 0xf9400000, 0x8b010000, 0xb9400000,
                 0x528acf01, 0x72a24681, 0x6b01001f, 0x1a9f07e0,
                 0xd2800ba8, 0xd4000001]
        relocs = [
            {"target": ".text", "offset": 0, "sym": "fake_tls",
             "type": R_AARCH64_ADR_PREL_PG_HI21, "addend": 0},
            {"target": ".text", "offset": 4, "sym": "fake_tls",
             "type": R_AARCH64_ADD_ABS_LO12_NC, "addend": 0},
            {"target": ".text", "offset": 16, "sym": "tls_a",
             "type": R_AARCH64_TLSIE_ADR_GOTTPREL_PAGE21, "addend": 0},
            {"target": ".text", "offset": 20, "sym": "tls_a",
             "type": R_AARCH64_TLSIE_LD64_GOTTPREL_LO12_NC, "addend": 0},
        ]
    else:
        fail(f"unknown AArch64 TLS mode {mode}")
    text = a64_write_insns(insns)
    tdata = b"\0" * 8 + struct.pack("<I", 0x12345678)
    fake = b"\0" * 8 + struct.pack("<I", 0x12345678) + b"\0" * 12
    obj = G.build_custom_obj(
        183,
        [
            {"name": ".text", "flags": SHF_ALLOC | SHF_EXECINSTR,
             "data": text, "align": 16},
            {"name": ".tdata",
             "flags": SHF_ALLOC | SHF_WRITE | SHF_TLS,
             "data": tdata, "align": 8},
            {"name": ".tbss", "type": 8,
             "flags": SHF_ALLOC | SHF_WRITE | SHF_TLS,
             "size": 4, "align": 8},
            {"name": ".data", "flags": SHF_ALLOC | SHF_WRITE,
             "data": fake, "align": 16},
        ],
        [
            {"name": "_start", "sec": ".text", "value": 0,
             "size": len(text), "bind": "global", "type": "func"},
            {"name": "tls_a", "sec": ".tdata", "value": 8, "size": 4,
             "bind": "global", "type": "tls"},
            {"name": "tls_b", "sec": ".tbss", "value": 0, "size": 4,
             "bind": "global", "type": "tls"},
            {"name": "fake_tls", "sec": ".data", "value": 0, "size": 24,
             "bind": "global", "type": "object"},
        ],
        relocs)
    path = tmp / f"a64_{prefix}_{mode}.o"
    path.write_bytes(obj)
    return path


def test_aarch64_tls_runtime_and_shared_readelf(tmp: Path, qemu: str):
    for mode in ("le", "ie"):
        opath = a64_tls_obj(tmp, "rt", mode)
        for label, args, etype in (
                ("exe", [], 2),
                ("pie", ["--pie"], 3)):
            out = tmp / f"a64_{mode}_{label}.elf"
            run_cmd([LANG, "link", *args, "-o", out, opath])
            data = out.read_bytes()
            info = T.parse_elf(data)
            if info["machine"] != 183 or info["type"] != etype:
                fail(f"a64 {mode}/{label}: wrong ELF header")
            pt = tls_phdr(info)
            # AArch64 TLS Variant I: TP points to the TLS block base, so
            # TLSLE/TLSIE add offsets directly (no negative memsz bias).
            if (pt["filesz"], pt["memsz"], pt["align"]) != (12, 24, 8):
                fail(f"a64 {mode}/{label}: PT_TLS geometry {pt}")
            check_readelf_common(out, ["TLS"])
            res = run_exe(out, (qemu,))
            if res.returncode != 0:
                fail(f"a64 {mode}/{label}: qemu exit {res.returncode} "
                     f"stderr={res.stderr!r}")

    # AArch64 shared-object structural checks for GD/LD/TLSDESC/IE models.
    insns = [
        0x90000000, 0x91000000,              # TLSGD adrp/add
        0x90000000, 0x91000000, 0x91000000,  # TLSLD + DTPREL lo12
        0x90000000, 0xf9400000,              # TLSIE adrp/ldr
        0x90000000, 0xf9400000, 0x91000000,  # TLSDESC adrp/ldr/add
        0xd63f0020,                          # blr x1 (TLSDESC call)
    ]
    relocs = [
        {"target": ".text", "offset": 0, "sym": "tls_d",
         "type": R_AARCH64_TLSGD_ADR_PAGE21, "addend": 0},
        {"target": ".text", "offset": 4, "sym": "tls_d",
         "type": R_AARCH64_TLSGD_ADD_LO12_NC, "addend": 0},
        {"target": ".text", "offset": 8, "sym": "tls_b",
         "type": R_AARCH64_TLSLD_ADR_PAGE21, "addend": 0},
        {"target": ".text", "offset": 12, "sym": "tls_b",
         "type": R_AARCH64_TLSLD_ADD_LO12_NC, "addend": 0},
        {"target": ".text", "offset": 16, "sym": "tls_b",
         "type": R_AARCH64_TLSLD_ADD_DTPREL_LO12_NC, "addend": 0},
        {"target": ".text", "offset": 20, "sym": "tls_d",
         "type": R_AARCH64_TLSIE_ADR_GOTTPREL_PAGE21, "addend": 0},
        {"target": ".text", "offset": 24, "sym": "tls_d",
         "type": R_AARCH64_TLSIE_LD64_GOTTPREL_LO12_NC, "addend": 0},
        {"target": ".text", "offset": 28, "sym": "tls_d",
         "type": R_AARCH64_TLSDESC_ADR_PAGE21, "addend": 0},
        {"target": ".text", "offset": 32, "sym": "tls_d",
         "type": R_AARCH64_TLSDESC_LD64_LO12, "addend": 0},
        {"target": ".text", "offset": 36, "sym": "tls_d",
         "type": R_AARCH64_TLSDESC_ADD_LO12, "addend": 0},
        {"target": ".text", "offset": 40, "sym": "tls_d",
         "type": R_AARCH64_TLSDESC_CALL, "addend": 0},
    ]
    obj = G.build_custom_obj(
        183,
        [
            {"name": ".text", "flags": SHF_ALLOC | SHF_EXECINSTR,
             "data": a64_write_insns(insns), "align": 16},
            {"name": ".tdata",
             "flags": SHF_ALLOC | SHF_WRITE | SHF_TLS,
             "data": struct.pack("<II", 1, 2), "align": 8},
            {"name": ".tbss", "type": 8,
             "flags": SHF_ALLOC | SHF_WRITE | SHF_TLS,
             "size": 8, "align": 8},
        ],
        [
            {"name": "tls_fn", "sec": ".text", "value": 0,
             "size": 44, "bind": "global", "type": "func"},
            {"name": "tls_d", "sec": ".tdata", "value": 0, "size": 4,
             "bind": "global", "type": "tls"},
            {"name": "tls_b", "sec": ".tbss", "value": 0, "size": 8,
             "bind": "global", "type": "tls"},
        ], relocs)
    opath = tmp / "a64_models_shared.o"
    opath.write_bytes(obj)
    so = tmp / "liba64_tls_models.so"
    run_cmd([LANG, "link", "--shared", "-o", so, opath])
    sinfo = T.parse_elf(so.read_bytes())
    if sinfo["type"] != 3 or sinfo["machine"] != 183:
        fail("AArch64 shared TLS output has wrong ELF header")
    tls_phdr(sinfo)
    rela = {r["type"] for r in sinfo["relas"].get(".rela.dyn", [])}
    for typ in (1028, 1029, 1030, 1031):
        if typ not in rela:
            fail(f"AArch64 shared TLS missing dynamic reloc {typ}: {rela}")
    reltxt = readelf(so, "-rW")
    for name in ("R_AARCH64_TLS_DTPMOD", "R_AARCH64_TLS_DTPREL",
                 "R_AARCH64_TLS_TPREL", "R_AARCH64_TLSDESC"):
        if name not in reltxt:
            fail(f"AArch64 shared TLS readelf missing {name}:\n{reltxt}")
    check_readelf_common(so, ["TLS", "STATIC_TLS",
                              "R_AARCH64_TLS_DTP",
                              "R_AARCH64_TLS_TPR",
                              "R_AARCH64_TLSDESC"])
    ltxt = llvm_readelf(so, "-rW")
    for name in ("R_AARCH64_TLS_DTPMOD", "R_AARCH64_TLS_DTPREL",
                 "R_AARCH64_TLS_TPREL", "R_AARCH64_TLSDESC"):
        if name not in ltxt:
            fail(f"AArch64 shared TLS llvm-readelf missing {name}:\n{ltxt}")
    print("PASS: AArch64 TLSLE/TLSIE runtime (exe/PIE) and shared models")


def main() -> int:
    if not LANG.is_file():
        print("test_tls_runtime: build/lang missing; run make first")
        return 2
    for tool in ("readelf", "llvm-readelf"):
        if shutil.which(tool) is None:
            fail(f"required tool {tool!r} not found in PATH")
    qemu = shutil.which("qemu-aarch64-static") or \
        shutil.which("qemu-aarch64")
    if qemu is None:
        fail("required tool 'qemu-aarch64-static'/'qemu-aarch64' not found")
    with tempfile.TemporaryDirectory(prefix="lang-tls-runtime-") as td:
        tmp = Path(td)
        test_x86_local_exec_modes(tmp)
        test_x86_initial_exec(tmp)
        test_x86_shared_gd_ld_tlsdesc_threads(tmp)
        test_x86_dynamic_modes(tmp)
        test_aarch64_tls_runtime_and_shared_readelf(tmp, qemu)
    print("ALL TLS RUNTIME/READELF TESTS PASSED")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except AssertionError as exc:
        print(f"FAIL: {exc}", file=sys.stderr)
        raise SystemExit(1)
