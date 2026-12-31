#!/usr/bin/env python3
"""Tests for dynamic executable / CRT / libc linking.

Covers:
  * `lang link --dynamic` / `elf_link_dynamic()` ET_EXEC output with
    PT_INTERP, PT_DYNAMIC, DT_NEEDED, `.dynsym`/`.dynstr`/`.hash`,
    `.rela.dyn`/`.rela.plt`, PLT/GOT and BIND_NOW;
  * libc `puts` resolution and execution of a generated `_start` that calls
    `main` and libc `exit` (handcrafted object and, when a C compiler is
    available, a small C program), including exit status and piped output;
  * optional CRT objects (`--crt`, including system `crt1.o`) defining
    `_start`;
  * `.so` inputs / `--needed` / custom `--dynamic-linker` and DT_NEEDED
    ordering, plus a custom shared-object stub test without system libc;
  * determinism across repeated API/CLI links and readelf diagnostics.

Standard library only; uses readelf when present and a C compiler for the
C-source smoke test when available.
"""
import os
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SRC = ROOT / "src"
PIPELINE = SRC / "build" / "link_pipeline.c"
ELF_EXEC = SRC / "backend" / "elf_exec.c"
SIZE_PASS = SRC / "backend" / "size_pass.c"
HARNESS = ROOT / "tests" / "build" / "dynamic_link_harness.c"
SHARED_HARNESS = ROOT / "tests" / "build" / "shared_link_harness.c"
LANG = ROOT / "build" / "lang"

sys.path.insert(0, str(Path(__file__).resolve().parent))
import test_link_pipeline as T  # noqa: E402

ET_EXEC = 2
EM_X86_64 = 62
PT_LOAD = 1
PT_DYNAMIC = 2
PT_INTERP = 3
PT_GNU_STACK = 0x6474e551
PF_R = 4
PF_W = 2
PF_X = 1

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
R_X86_64_JUMP_SLOT = 7
R_X86_64_GLOB_DAT = 6
R_X86_64_RELATIVE = 8


def fail(msg):
    raise AssertionError(msg)


def run_cmd(cmd, expect=0, env=None, cwd=None):
    full_env = os.environ.copy()
    if env:
        full_env.update(env)
    res = subprocess.run([str(c) for c in cmd], capture_output=True,
                         text=True, env=full_env, cwd=cwd)
    if expect is not None and res.returncode != expect:
        fail(f"command {' '.join(str(c) for c in cmd)} exited "
             f"{res.returncode} (expected {expect})\nstdout:\n{res.stdout}\n"
             f"stderr:\n{res.stderr}")
    return res


def run_prog(path, expect_rc, expect_stdout, env=None):
    full_env = os.environ.copy()
    if env:
        full_env.update(env)
    res = subprocess.run([str(path)], capture_output=True, env=full_env)
    if res.returncode != expect_rc:
        fail(f"{Path(path).name}: exit {res.returncode}, expected "
             f"{expect_rc}\nstderr: {res.stderr!r}")
    if res.stdout != expect_stdout:
        fail(f"{Path(path).name}: stdout {res.stdout!r}, expected "
             f"{expect_stdout!r}")
    return res


def compile_harness(tmp: Path, source: Path, extra=()) -> Path:
    cc = os.environ.get("CC", "cc")
    out = tmp / ("harness_" + source.stem)
    cmd = [cc, *T.CFLAGS, str(PIPELINE), str(ELF_EXEC), str(SIZE_PASS),
           str(source), *[str(e) for e in extra], "-o", str(out)]
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        print(res.stdout)
        print(res.stderr)
        fail(f"harness compilation failed for {source.name}")
    if res.stderr.strip():
        fail(f"compiler emitted warnings:\n{res.stderr}")
    return out


def parse_dynamic(data: bytes):
    info = T.parse_elf(data)
    sections = info["sections"]
    dyns = {}
    dynsec = None
    for s in sections:
        if s["type"] == 6:  # SHT_DYNAMIC
            dynsec = s
            break
    if dynsec is None:
        fail("missing .dynamic section")
    if dynsec["name"] != ".dynamic":
        fail(f"SHT_DYNAMIC section is named {dynsec['name']!r}")
    needed = []
    for i in range(dynsec["size"] // 16):
        off = dynsec["offset"] + i * 16
        tag, val = struct.unpack_from("<qQ", data, off)
        if tag == DT_NULL:
            break
        dyns.setdefault(tag, val)
        if tag == DT_NEEDED:
            needed.append(val)
    strsec = None
    for s in sections:
        if s["name"] == ".dynstr":
            strsec = s
    if strsec is None:
        fail("missing .dynstr")
    strtab = data[strsec["offset"]:strsec["offset"] + strsec["size"]]

    def cstr(off):
        if off >= len(strtab):
            fail(f"string offset {off} outside .dynstr")
        end = strtab.find(b"\0", off)
        if end < 0:
            fail("unterminated .dynstr string")
        return strtab[off:end].decode("latin1")

    needed_names = [cstr(off) for off in needed]
    dynsym = {}
    dynsym_all = []
    for s in sections:
        if s["type"] != 11:  # SHT_DYNSYM
            continue
        if s["entsize"] != 24 or s["size"] % 24 != 0:
            fail("malformed .dynsym")
        for i in range(s["size"] // 24):
            off = s["offset"] + i * 24
            st_name, st_info, st_other, st_shndx, st_value, st_size = \
                struct.unpack_from("<IBBHQQ", data, off)
            e = dict(name=cstr(st_name) if st_name < len(strtab) else "",
                     bind=st_info >> 4, type=st_info & 0xf,
                     shndx=st_shndx, value=st_value, size=st_size,
                     index=i)
            dynsym_all.append(e)
            if e["name"]:
                dynsym[e["name"]] = e
    return dict(info=info, dyn=dyns, needed=needed_names,
                dynsym=dynsym, dynsym_all=dynsym_all)


def check_dynamic_invariants(parsed, expect_interp):
    info = parsed["info"]
    if info["type"] != ET_EXEC:
        fail(f"dynamic executable type is {info['type']}, expected ET_EXEC")
    if info["machine"] != EM_X86_64:
        fail("dynamic executable machine is not x86-64")
    if info["entry"] == 0:
        fail("dynamic executable has zero entry point")
    phdrs = info["phdrs"]
    interps = [p for p in phdrs if p["type"] == PT_INTERP]
    if len(interps) != 1:
        fail(f"expected one PT_INTERP, got {len(interps)}")
    interp = interps[0]
    data = parsed["data"]
    interp_bytes = data[interp["offset"]:interp["offset"] + interp["filesz"]]
    if not interp_bytes.endswith(b"\0"):
        fail("PT_INTERP string is not NUL-terminated")
    if interp_bytes[:-1].decode("latin1") != expect_interp:
        fail(f"PT_INTERP is {interp_bytes!r}, expected {expect_interp!r}")
    if len([p for p in phdrs if p["type"] == PT_DYNAMIC]) != 1:
        fail("expected one PT_DYNAMIC")
    loads = [p for p in phdrs if p["type"] == PT_LOAD]
    if len(loads) != 2:
        fail(f"expected two PT_LOAD segments, got {len(loads)}")
    for p in phdrs:
        if p["filesz"] != 0 and p["offset"] + p["filesz"] > len(data):
            fail("program header extends past end of file")
    for p in loads:
        if (p["flags"] & PF_W) and (p["flags"] & PF_X):
            fail("loadable segment is writable and executable")
    tags = parsed["dyn"]
    for tag in (DT_HASH, DT_STRTAB, DT_SYMTAB, DT_STRSZ, DT_SYMENT):
        if tag not in tags:
            fail(f"missing dynamic tag {tag}")
    if tags[DT_SYMENT] != 24:
        fail("DT_SYMENT is not 24")
    if tags.get(DT_FLAGS, 0) & 0x8 == 0:
        fail("DT_FLAGS missing DF_BIND_NOW")
    if tags.get(DT_FLAGS_1, 0) & 0x1 == 0:
        fail("DT_FLAGS_1 missing DF_1_NOW")
    if DT_BIND_NOW not in tags:
        fail("missing DT_BIND_NOW")
    if not parsed["dynsym"]:
        fail("missing .dynsym entries")
    return interp_bytes[:-1].decode("latin1")


def check_readelf(path: Path, needles):
    if not shutil.which("readelf"):
        return
    res = run_cmd(["readelf", "-h", "-l", "-S", "-d", "-r", "-s", path])
    for needle in needles:
        if needle not in res.stdout:
            fail(f"readelf output missing {needle!r} for {path.name}")


def main():
    tmp = Path(tempfile.mkdtemp(prefix="lang-dynamic-link-"))
    try:
        harness = compile_harness(tmp, HARNESS)
        shared_harness = compile_harness(tmp, SHARED_HARNESS)
        have_cli = LANG.exists()
        have_cc = shutil.which(os.environ.get("CC", "cc")) is not None
        libc_path = None
        for cand in ("/usr/lib/libc.so.6", "/lib/x86_64-linux-gnu/libc.so.6",
                     "/lib64/libc.so.6"):
            if Path(cand).exists():
                libc_path = cand
                break

        # ---- Handcrafted libc dynamic executable (puts/exit) ----
        main_obj = T.Obj()
        # sub rsp,8; lea rdi,[rip+msg]; call puts@PLT; add rsp,8;
        # mov eax,7; ret
        main_obj.text = (b"\x48\x83\xec\x08" +
                         b"\x48\x8d\x3d\x00\x00\x00\x00" +
                         b"\xe8\x00\x00\x00\x00" +
                         b"\x48\x83\xc4\x08" +
                         b"\xb8\x07\x00\x00\x00" + b"\xc3")
        main_obj.rodata = b"hello-dyn\0"
        main_obj.sym("main", "text", 0, len(main_obj.text), "global", "func")
        main_obj.sym("puts", "undef", 0, 0, "global", "func")
        main_obj.sym("msg", "rodata", 0, 10, "local", "object")
        main_obj.reloc("text", 7, "msg", T.R_X86_64_PC32, -4)
        main_obj.reloc("text", 12, "puts", T.R_X86_64_PLT32, -4)
        main_o = tmp / "main_hand.o"
        main_o.write_bytes(main_obj.build())

        dyn1 = tmp / "hand.dyn"
        run_cmd([harness, "elf-dynamic", dyn1, main_o])
        if not dyn1.read_bytes().startswith(b"\x7fELF"):
            fail("elf-dynamic output is not ELF")
        parsed = parse_dynamic(dyn1.read_bytes())
        parsed["data"] = dyn1.read_bytes()
        check_dynamic_invariants(parsed, "/lib64/ld-linux-x86-64.so.2")
        if parsed["needed"] != ["libc.so.6"]:
            fail(f"unexpected DT_NEEDED: {parsed['needed']}")
        puts = parsed["dynsym"].get("puts")
        if puts is None or puts["shndx"] != 0:
            fail("puts not in .dynsym as undefined")
        jmprels = parsed["info"]["relas"].get(".rela.plt", [])
        if not any(r["type"] == R_X86_64_JUMP_SLOT and
                   parsed["dynsym_all"][r["sym"]]["name"] == "puts"
                   for r in jmprels):
            fail(f"missing JUMP_SLOT for puts: {jmprels}")
        dyn1.chmod(0o755)
        run_prog(dyn1, 7, b"hello-dyn\n")
        check_readelf(dyn1, ["EXEC (Executable file)",
                             "/lib64/ld-linux-x86-64.so.2",
                             "libc.so.6", ".dynsym", ".dynstr", ".hash",
                             ".rela.plt", ".plt", ".got.plt", "puts",
                             "BIND_NOW", "R_X86_64_JUMP_SLO"])

        # Determinism: API, pipeline API, and CLI.
        dyn2 = tmp / "hand2.dyn"
        run_cmd([harness, "elf-dynamic", dyn2, main_o])
        if dyn1.read_bytes() != dyn2.read_bytes():
            fail("elf_link_dynamic output is not deterministic")
        dynp1 = tmp / "handp1.dyn"
        dynp2 = tmp / "handp2.dyn"
        run_cmd([harness, "pipe-dynamic", dynp1, main_o])
        run_cmd([harness, "pipe-dynamic", dynp2, main_o])
        if dynp1.read_bytes() != dynp2.read_bytes():
            fail("lang_link_files dynamic output is not deterministic")
        if have_cli:
            dyncli = tmp / "handcli.dyn"
            run_cmd([LANG, "link", "--dynamic", "-o", dyncli, main_o])
            if dyncli.read_bytes() != dynp1.read_bytes():
                fail("CLI --dynamic output differs from pipeline API output")
            dyncli.chmod(0o755)
            run_prog(dyncli, 7, b"hello-dyn\n")
            # Custom dynamic linker path and --needed.
            dyncli2 = tmp / "handcli2.dyn"
            run_cmd([LANG, "link", "--dynamic-linker", "/custom/ld.so",
                     "--needed", "libc.so.6", "-o", dyncli2, main_o])
            p2 = parse_dynamic(dyncli2.read_bytes())
            p2["data"] = dyncli2.read_bytes()
            check_dynamic_invariants(p2, "/custom/ld.so")
            if p2["needed"] != ["libc.so.6"]:
                fail(f"unexpected custom --needed list: {p2['needed']}")
            res = run_cmd([LANG, "help"])
            if "--dynamic" not in res.stdout or \
                    "--dynamic-linker" not in res.stdout or \
                    "--crt" not in res.stdout:
                fail("lang help does not document dynamic link flags")
        print("PASS: handcrafted dynamic libc executable, determinism, "
              "readelf, CLI flags")

        # ---- Optional CRT object defining _start (--crt) ----
        crt_obj = T.Obj()
        # xor ebp,ebp; and rsp,-16; call main@PLT; mov edi,eax;
        # call exit@PLT; hlt
        crt_obj.text = (b"\x31\xed" +
                        b"\x48\x83\xe4\xf0" +
                        b"\xe8\x00\x00\x00\x00" +
                        b"\x89\xc7" +
                        b"\xe8\x00\x00\x00\x00" +
                        b"\xf4")
        crt_obj.sym("_start", "text", 0, len(crt_obj.text), "global", "func")
        crt_obj.sym("main", "undef", 0, 0, "global", "func")
        crt_obj.sym("exit", "undef", 0, 0, "global", "func")
        crt_obj.reloc("text", 7, "main", T.R_X86_64_PLT32, -4)
        crt_obj.reloc("text", 14, "exit", T.R_X86_64_PLT32, -4)
        crt_o = tmp / "mini_crt.o"
        crt_o.write_bytes(crt_obj.build())

        plain_main = T.Obj()
        plain_main.text = b"\xb8\x2a\x00\x00\x00\xc3"
        plain_main.sym("main", "text", 0, 6, "global", "func")
        plain_main_o = tmp / "plain_main.o"
        plain_main_o.write_bytes(plain_main.build())

        crt_dyn = tmp / "mini_crt.dyn"
        run_cmd([harness, "elf-dynamic", crt_dyn, crt_o, plain_main_o])
        crt_parsed = parse_dynamic(crt_dyn.read_bytes())
        crt_parsed["data"] = crt_dyn.read_bytes()
        check_dynamic_invariants(crt_parsed, "/lib64/ld-linux-x86-64.so.2")
        crt_dyn.chmod(0o755)
        run_prog(crt_dyn, 42, b"")
        if have_cli:
            crt_cli = tmp / "mini_crt_cli.dyn"
            run_cmd([LANG, "link", "--dynamic", "--crt", crt_o,
                     "-o", crt_cli, plain_main_o])
            crt_cli.chmod(0o755)
            run_prog(crt_cli, 42, b"")
            # CRT object placed via option works even after user objects.
            crt_cli2 = tmp / "mini_crt_cli2.dyn"
            run_cmd([LANG, "link", "--dynamic", "-o", crt_cli2,
                     plain_main_o, "--crt", crt_o])
            crt_cli2.chmod(0o755)
            run_prog(crt_cli2, 42, b"")
        print("PASS: optional CRT object (--crt) supplying _start")

        # ---- C-source smoke test against system libc when cc available ----
        if have_cc:
            hello_c = tmp / "hello.c"
            hello_c.write_text(
                "#include <stdio.h>\n"
                "int main(void) {\n"
                "  puts(\"hello c dynamic\");\n"
                "  return 3;\n"
                "}\n")
            hello_o = tmp / "hello_c.o"
            run_cmd([os.environ.get("CC", "cc"), "-c", "-fPIE",
                     "-fno-asynchronous-unwind-tables", "-O0",
                     str(hello_c), "-o", str(hello_o)])
            c_dyn = tmp / "hello_c.dyn"
            run_cmd([harness, "elf-dynamic", c_dyn, hello_o])
            c_dyn.chmod(0o755)
            run_prog(c_dyn, 3, b"hello c dynamic\n")
            if have_cli:
                c_cli = tmp / "hello_c_cli.dyn"
                run_cmd([LANG, "link", "--dynamic", "-o", c_cli, hello_o])
                c_cli.chmod(0o755)
                run_prog(c_cli, 3, b"hello c dynamic\n")
                crt1 = Path("/usr/lib/crt1.o")
                if crt1.exists():
                    c_crt = tmp / "hello_c_crt.dyn"
                    run_cmd([LANG, "link", "--dynamic", "--crt", crt1,
                             "-o", c_crt, hello_o])
                    c_crt.chmod(0o755)
                    run_prog(c_crt, 3, b"hello c dynamic\n")
        print("PASS: C program linked dynamically against system libc")

        # ---- .so input / custom shared-object stub (no libc) ----
        stub = T.Obj()
        stub.text = (b"\x31\xc0\xc3" +
                     b"\x89\xff\xb8\xe7\x00\x00\x00\x0f\x05\xf4")
        stub.sym("puts", "text", 0, 3, "global", "func")
        stub.sym("exit", "text", 3, 10, "global", "func")
        stub_o = tmp / "stub.o"
        stub_o.write_bytes(stub.build())
        stub_so = tmp / "libstub.so"
        run_cmd([shared_harness, "elf-shared", stub_so, stub_o])
        stub_main = T.Obj()
        # call puts@PLT; mov eax,9; ret (with stack alignment around call)
        stub_main.text = (b"\x48\x83\xec\x08" +
                          b"\x31\xff" +
                          b"\xe8\x00\x00\x00\x00" +
                          b"\x48\x83\xc4\x08" +
                          b"\xb8\x09\x00\x00\x00\xc3")
        stub_main.sym("main", "text", 0, len(stub_main.text),
                      "global", "func")
        stub_main.sym("puts", "undef", 0, 0, "global", "func")
        stub_main.reloc("text", 7, "puts", T.R_X86_64_PLT32, -4)
        stub_main_o = tmp / "stub_main.o"
        stub_main_o.write_bytes(stub_main.build())
        if have_cli:
            exe = tmp / "stub_exe"
            run_cmd([LANG, "link", "--dynamic", "-o", exe, stub_main_o,
                     stub_so])
            sp = parse_dynamic(exe.read_bytes())
            sp["data"] = exe.read_bytes()
            check_dynamic_invariants(sp, "/lib64/ld-linux-x86-64.so.2")
            if sp["needed"] != ["libstub.so"]:
                fail(f"expected only libstub.so DT_NEEDED, got "
                     f"{sp['needed']}")
            exe.chmod(0o755)
            run_prog(exe, 9, b"", env={"LD_LIBRARY_PATH": str(tmp)})
            # --needed form, without libc.
            exe2 = tmp / "stub_exe2"
            run_cmd([LANG, "link", "--dynamic", "--needed", "libstub.so",
                     "-o", exe2, stub_main_o])
            sp2 = parse_dynamic(exe2.read_bytes())
            if sp2["needed"] != ["libstub.so"]:
                fail(f"unexpected --needed list: {sp2['needed']}")
            exe2.chmod(0o755)
            run_prog(exe2, 9, b"", env={"LD_LIBRARY_PATH": str(tmp)})
            # Duplicate explicit and positional dependency names collapse to
            # one DT_NEEDED entry, preserving first-seen order.
            exe3 = tmp / "stub_exe3"
            run_cmd([LANG, "link", "--dynamic", "--needed", "libstub.so",
                     "--needed", "libstub.so", "-o", exe3, stub_main_o,
                     stub_so])
            sp3 = parse_dynamic(exe3.read_bytes())
            if sp3["needed"] != ["libstub.so"]:
                fail(f"duplicate DT_NEEDED not deduplicated: "
                     f"{sp3['needed']}")
        print("PASS: .so input and --needed custom shared-object stub")

        # ---- Diagnostics and CLI validation ----
        if have_cli:
            noentry = T.Obj()
            noentry.text = b"\xc3"
            noentry.sym("helper", "text", 0, 1, "global", "func")
            noentry_o = tmp / "noentry.o"
            noentry_o.write_bytes(noentry.build())
            res = run_cmd([LANG, "link", "--dynamic", "-o", tmp / "bad",
                           noentry_o], expect=1)
            if "entry point" not in res.stderr and \
                    "entry symbol" not in res.stderr:
                fail(f"missing entry diagnostic: {res.stderr}")
            res = run_cmd([LANG, "link", "--dynamic", "--shared",
                           "-o", tmp / "bad2", main_o], expect=2)
            if "cannot be combined" not in res.stderr:
                fail(f"missing conflict diagnostic: {res.stderr}")
            res = run_cmd([LANG, "link", "--dynamic-linker=",
                           "-o", tmp / "bad3", main_o], expect=2)
            if "requires a path" not in res.stderr:
                fail(f"missing empty linker diagnostic: {res.stderr}")
            res = run_cmd([LANG, "link", "--needed", "libc.so.6",
                           "-o", tmp / "bad4", plain_main_o], expect=2)
            if "needed libraries are only supported" not in res.stderr:
                fail(f"missing needed-without-dynamic diagnostic: "
                     f"{res.stderr}")
        print("PASS: dynamic linker diagnostics and CLI validation")
        print("ALL DYNAMIC LINK TESTS PASSED")
        return 0
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    try:
        sys.exit(main())
    except AssertionError as exc:
        print(f"FAIL: {exc}", file=sys.stderr)
        sys.exit(1)
