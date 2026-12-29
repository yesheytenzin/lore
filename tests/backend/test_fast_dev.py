#!/usr/bin/env python3
"""Tests for the TPDE-style copy-and-patch fast development x86-64 backend.

Builds `tests/backend/fast_dev_harness.c` with the project's strict
warnings-as-errors flags and compares the fast backend against the direct
x86-64 backend on stdout, stderr and exit status for hello, arithmetic and
loops, recursion/calls, branches, print/exit, arrays/strings, structs, enums,
stack-spilled arguments, f64 operations and traps.

Also checks:
  * pre-encoded template table contents and patched immediate bytes;
  * deterministic byte-identical builds and deterministic statistics;
  * ELF64 ET_EXEC layout with W^X segments and no interpreter;
  * anti-cheating sanity: real x86-64 machine code at `_start`.

Standard library only.  Uses gcc/clang as the host C compiler; the emitted
ELF executables are freestanding (no host libc/CRT).
"""
import os
import re
import resource
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SRC = ROOT / "src"
HARNESS = ROOT / "tests" / "backend" / "fast_dev_harness.c"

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

PT_LOAD = 1
PF_X = 1
PF_W = 2
PF_R = 4
ET_EXEC = 2
EM_X86_64 = 62
SHF_WRITE = 1
SHF_ALLOC = 2
SHF_EXECINSTR = 4
SHT_PROGBITS = 1
SHT_NOBITS = 8


def fail(msg):
    raise AssertionError(msg)


def run(cmd, env=None, timeout=30, preexec_fn=None):
    return subprocess.run([str(c) for c in cmd], text=True,
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                          env=env, timeout=timeout, preexec_fn=preexec_fn)


def harness_sources():
    srcs = [HARNESS, SRC / "backend" / "fast_dev.c",
            SRC / "backend" / "direct_x64.c",
            SRC / "backend" / "dwarf_line.c"]
    srcs += sorted((SRC / "frontend").glob("*.c"))
    srcs += sorted((SRC / "ir").glob("*.c"))
    return [str(p) for p in srcs]


def compile_harness(tmp: Path) -> Path:
    cc = os.environ.get("CC", "cc")
    out = tmp / "fast_dev_harness"
    cmd = [cc, *CFLAGS, "-DFAST_DEV_ENABLE_TEST_HOOKS",
           *harness_sources(), "-o", str(out)]
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        print(res.stdout)
        print(res.stderr)
        fail("harness compilation failed (warnings are errors)")
    if res.stderr.strip():
        fail(f"compiler emitted warnings:\n{res.stderr}")
    return out


def parse_elf_image(data: bytes):
    if len(data) < 64 or data[:4] != b"\x7fELF":
        fail("not an ELF image")
    if data[4] != 2 or data[5] != 1 or data[6] != 1:
        fail("expected ELF64 little-endian version 1")
    (e_type, e_machine, e_version, e_entry, e_phoff, e_shoff, e_flags,
     e_ehsize, e_phentsize, e_phnum, e_shentsize, e_shnum,
     e_shstrndx) = struct.unpack_from("<HHIQQQIHHHHHH", data, 16)
    phdrs = []
    for i in range(e_phnum):
        off = e_phoff + i * e_phentsize
        (p_type, p_flags, p_offset, p_vaddr, p_paddr, p_filesz, p_memsz,
         p_align) = struct.unpack_from("<IIQQQQQQ", data, off)
        phdrs.append(dict(type=p_type, flags=p_flags, offset=p_offset,
                          vaddr=p_vaddr, paddr=p_paddr, filesz=p_filesz,
                          memsz=p_memsz, align=p_align))
    return dict(e_type=e_type, e_machine=e_machine, e_version=e_version,
                e_entry=e_entry, e_phoff=e_phoff, e_shoff=e_shoff,
                e_ehsize=e_ehsize, e_phentsize=e_phentsize,
                e_phnum=e_phnum, e_shentsize=e_shentsize, e_shnum=e_shnum,
                e_shstrndx=e_shstrndx, phdrs=phdrs)


def parse_sections(path: Path):
    data = path.read_bytes()
    elf = parse_elf_image(data)
    if elf["e_shoff"] == 0 or elf["e_shnum"] == 0:
        return {}
    if elf["e_shentsize"] != 64:
        fail(f"{path}: unexpected section header size")
    raw = []
    for i in range(elf["e_shnum"]):
        off = elf["e_shoff"] + i * 64
        if off + 64 > len(data):
            fail(f"{path}: section header {i} outside file")
        (sh_name, sh_type, sh_flags, sh_addr, sh_offset, sh_size,
         sh_link, sh_info, sh_addralign,
         sh_entsize) = struct.unpack_from("<IIQQQQIIQQ", data, off)
        raw.append(dict(name=sh_name, type=sh_type, flags=sh_flags,
                        addr=sh_addr, offset=sh_offset, size=sh_size,
                        link=sh_link, info=sh_info, align=sh_addralign,
                        entsize=sh_entsize))
    if elf["e_shstrndx"] >= len(raw):
        fail(f"{path}: bad e_shstrndx")
    shstr = raw[elf["e_shstrndx"]]
    if shstr["offset"] + shstr["size"] > len(data):
        fail(f"{path}: shstrtab outside file")
    names = data[shstr["offset"]:shstr["offset"] + shstr["size"]]
    out = {}
    for sec in raw:
        n = sec["name"]
        if n >= len(names):
            fail(f"{path}: bad section name offset")
        end = names.find(b"\0", n)
        if end < 0:
            fail(f"{path}: unterminated section name")
        name = names[n:end].decode("utf-8", "replace")
        out[name] = sec
    return out


def decoded_lines(path: Path):
    res = run(["readelf", "--debug-dump=decodedline", str(path)])
    if res.returncode != 0:
        fail(f"readelf decodedline failed for {path}: {res.stderr}")
    return res.stdout


def raw_lines(path: Path):
    res = run(["readelf", "--debug-dump=rawline", str(path)])
    if res.returncode != 0:
        fail(f"readelf rawline failed for {path}: {res.stderr}")
    return res.stdout


def parse_decoded_rows(text: str):
    rows = []
    for line in text.splitlines():
        m = re.match(r"^\s*\S+\s+(\d+|-)\s+(0x[0-9a-fA-F]+)\b", line)
        if m:
            rows.append((m.group(1), int(m.group(2), 16)))
    return rows


def check_elf(path: Path, expect_entry=None):
    data = path.read_bytes()
    elf = parse_elf_image(data)
    if elf["e_type"] != ET_EXEC:
        fail(f"{path}: expected ET_EXEC")
    if elf["e_machine"] != EM_X86_64:
        fail(f"{path}: expected EM_X86_64")
    if elf["e_version"] != 1:
        fail(f"{path}: expected ELF version 1")
    if elf["e_phnum"] < 1:
        fail(f"{path}: no program headers")
    loads = [p for p in elf["phdrs"] if p["type"] == PT_LOAD]
    if len(loads) != 3:
        fail(f"{path}: expected 3 PT_LOAD segments, got {len(loads)}")
    if elf["e_phnum"] != 3:
        fail(f"{path}: expected 3 program headers")
    for p in elf["phdrs"]:
        if p["type"] == 3:  # PT_INTERP
            fail(f"{path}: unexpected PT_INTERP")
        if p["type"] != PT_LOAD:
            fail(f"{path}: unexpected program header type {p['type']}")
        if p["flags"] & PF_W and p["flags"] & PF_X:
            fail(f"{path}: W+X segment present")
        if p["align"] != 0x1000:
            fail(f"{path}: segment p_align != 0x1000")
        if (p["offset"] % 0x1000) != (p["vaddr"] % 0x1000):
            fail(f"{path}: p_offset != p_vaddr (mod page)")
        if p["filesz"] > p["memsz"]:
            fail(f"{path}: segment filesz exceeds memsz")
    rx, ro, rw = loads
    if rx["flags"] != (PF_R | PF_X):
        fail(f"{path}: first segment flags {rx['flags']:#x}, expected R+X")
    if ro["flags"] != PF_R:
        fail(f"{path}: second segment flags {ro['flags']:#x}, expected R-only")
    if rw["flags"] != (PF_R | PF_W):
        fail(f"{path}: third segment flags {rw['flags']:#x}, expected R+W")
    if not (rx["offset"] == 0 and rx["vaddr"] == 0x400000):
        fail(f"{path}: text segment does not start at offset/vaddr 0")
    if ro["offset"] % 0x1000 != 0 or ro["vaddr"] % 0x1000 != 0:
        fail(f"{path}: read-only segment not page aligned")
    if rw["offset"] % 0x1000 != 0 or rw["vaddr"] % 0x1000 != 0:
        fail(f"{path}: writable segment not page aligned")
    if not (rx["vaddr"] < ro["vaddr"] < rw["vaddr"]):
        fail(f"{path}: segment virtual order is not text/rodata/data")
    if not (ro["filesz"] == ro["memsz"] and ro["filesz"] > 0):
        fail(f"{path}: read-only segment empty or sparse")
    if not (rx["vaddr"] <= elf["e_entry"] < rx["vaddr"] + rx["memsz"]):
        fail(f"{path}: entry not inside R+X segment")
    if expect_entry is not None and elf["e_entry"] != expect_entry:
        fail(f"{path}: entry mismatch")
    return data, elf


def parse_kv(text: str):
    stats = {}
    for line in text.strip().splitlines():
        key, _, val = line.partition("=")
        if not key or not val:
            fail(f"bad stats line: {line!r}")
        stats[key] = int(val)
    return stats


def write_lore(path: Path, text: str):
    path.write_text(text)


def compare_case(harness: Path, src: Path, tmp: Path, name: str,
                 expected_stdout=None, expected_rc=None,
                 expected_stderr_contains=None, env=None):
    fast = tmp / f"{name}.fast"
    direct = tmp / f"{name}.direct"
    res = run([harness, "emit-both", src, fast, direct], env=env)
    if res.returncode != 0:
        fail(f"{name}: emit-both failed: {res.stderr}")
    fast.chmod(0o755)
    direct.chmod(0o755)
    check_elf(fast)
    rf = run([fast], env=env, timeout=10)
    rd = run([direct], env=env, timeout=10)
    if (rf.returncode, rf.stdout, rf.stderr) != \
       (rd.returncode, rd.stdout, rd.stderr):
        fail(f"{name}: fast/direct mismatch\n"
             f"  fast  : rc={rf.returncode} out={rf.stdout!r} "
             f"err={rf.stderr!r}\n"
             f"  direct: rc={rd.returncode} out={rd.stdout!r} "
             f"err={rd.stderr!r}")
    if expected_rc is not None and rf.returncode != expected_rc:
        fail(f"{name}: expected rc={expected_rc}, got {rf.returncode}")
    if expected_stdout is not None and rf.stdout != expected_stdout:
        fail(f"{name}: expected stdout {expected_stdout!r}, got {rf.stdout!r}")
    if expected_stderr_contains is not None and \
       expected_stderr_contains not in rf.stderr:
        fail(f"{name}: expected stderr to contain "
             f"{expected_stderr_contains!r}, got {rf.stderr!r}")
    return rf, rd


def check_templates(harness: Path):
    res = run([harness, "templates"])
    if res.returncode != 0:
        fail(f"templates command failed: {res.stderr}")
    lines = res.stdout.strip().splitlines()
    if len(lines) < 100:
        fail(f"expected a substantial template table, got {len(lines)}")
    names = {}
    for line in lines:
        parts = line.split()
        if len(parts) < 4:
            fail(f"malformed template row: {line!r}")
        idx = int(parts[0])
        names[parts[1]] = (idx, int(parts[2]), bytes(
            int(x, 16) for x in parts[3:]))
    for required in ("MOV_IMM64_RAX", "MOV_RBP_TO_RAX", "LEA_RIP_RSI",
                     "CALL_REL32", "JMP_REL32", "JE_REL32", "JAE_REL32",
                     "ADDSD_XMM0_XMM1", "DIV_RCX", "SYSCALL"):
        if required not in names:
            fail(f"template table missing {required}")
    # Pre-encoded stub with an unpatched 64-bit immediate hole.
    _, n, b = names["MOV_IMM64_RAX"]
    if n != 10 or b[:2] != b"\x48\xb8" or b[2:] != b"\x00" * 8:
        fail(f"unexpected MOV_IMM64_RAX template bytes: {b.hex()}")
    # Relative branch stub ends in a 4-byte rel32 hole.
    _, n, b = names["JMP_REL32"]
    if n != 5 or b[0] != 0xE9 or b[1:] != b"\x00" * 4:
        fail(f"unexpected JMP_REL32 template bytes: {b.hex()}")
    # SSE template is a fixed pre-encoded instruction.
    _, n, b = names["ADDSD_XMM0_XMM1"]
    if n != 4 or b != bytes.fromhex("f20f58c1"):
        fail(f"unexpected ADDSD template bytes: {b.hex()}")
    return len(lines)


def main() -> int:
    with tempfile.TemporaryDirectory(prefix="lang-fast-dev-") as td:
        tmp = Path(td)
        harness = compile_harness(tmp)
        env = dict(os.environ)
        env["LANG_STDLIB"] = str(ROOT / "stdlib")

        ntemplates = check_templates(harness)
        print(f"templates: {ntemplates} pre-encoded stubs")

        # Existing corpus fixtures: compare fast vs direct exactly.
        fixtures = [
            ("hello", ROOT / "tests/vm/hello.lore", "hello\n", 0, None),
            ("fib", ROOT / "tests/vm/fib.lore", "55\n", 0, None),
            ("exit7", ROOT / "tests/vm/exit7.lore", "", 7, None),
            ("compound", ROOT / "tests/conformance/compound_assignment.lore",
             None, None, None),
            ("defer_labeled", ROOT / "tests/conformance/defer_labeled.lore",
             "f21:41\n31:7\nd:0\n415\n", 0, None),
            ("try_coalesce", ROOT / "tests/conformance/try_coalesce_errdefer.lore",
             "-g7:!-g7:12\nd:de:12\n5:s9:3:s6\n", 0, None),
            ("trap_bounds", ROOT / "tests/conformance/trap_bounds.lore",
             "", 101, "[R0001]"),
            ("trap_div0", ROOT / "tests/conformance/trap_divide_by_zero.lore",
             "", 101, "[R0003]"),
            ("trap_overflow", ROOT / "tests/conformance/trap_overflow.lore",
             "", 101, "[R0002]"),
            ("trap_contract_requires",
             ROOT / "tests/conformance/trap_contract_requires.lore",
             "", 101, "[R0004]"),
            ("trap_contract_ensures",
             ROOT / "tests/conformance/trap_contract_ensures.lore",
             "", 101, "[R0004]"),
            ("contract_ok", ROOT / "tests/conformance/contract_runtime_ok.lore",
             "", 0, None),
            ("loops_rec", ROOT / "tests/stdlib/idioms_loops_recursion.lore",
             "55\n120\n43\n", 0, None),
            ("struct", ROOT / "tests/stdlib/idioms_struct.lore",
             "10\n14\n", 0, None),
            ("arrays_str", ROOT / "tests/stdlib/idioms_arrays_strings.lore",
             "30\n9\n37\n", 0, None),
            ("enum_match", ROOT / "tests/stdlib/idioms_enum_match.lore",
             "10\n200\n", 0, None),
            ("prelude", ROOT / "tests/stdlib/driver_prelude.lore",
             "4\ntrue\nfalse\n", 0, None),
            ("math_f64", ROOT / "tests/stdlib/driver_math.lore",
             None, 0, None),
        ]
        for name, path, out, rc, err in fixtures:
            compare_case(harness, path, tmp, name, out, rc, err, env=env)
            print(f"parity: {name}: OK")

        # Generated sources cover branchy arithmetic/loops, stack-spilled
        # integer/f64/mixed calls, and f64 comparisons/casts.
        arg_src = tmp / "args.lore"
        write_lore(arg_src, """
fn sum10(a: i32, b: i32, c: i32, d: i32, e: i32,
         f: i32, g: i32, h: i32, i: i32, j: i32) -> i32 {
  return a + b + c + d + e + f + g + h + i + j;
}
fn sumf10(a: f64, b: f64, c: f64, d: f64, e: f64,
          f: f64, g: f64, h: f64, i: f64, j: f64) -> f64 {
  return a + b + c + d + e + f + g + h + i + j;
}
fn mixed(a: f64, b: i32, c: f64, d: i32, e: f64, f: i32,
         g: f64, h: i32, i: f64, j: i32, k: f64, l: i32,
         m: f64, n: i32) -> i32 {
  f64 s = a + c + e + g + i + k + m;
  i32 t = b + d + f + h + j + l + n;
  return (s as i32) + t;
}
fn main() -> i32 {
  print_i32(sum10(1, 2, 3, 4, 5, 6, 7, 8, 9, 10));
  print_nl();
  print_i32(sumf10(1.0, 2.0, 3.0, 4.0, 5.0, 6.0, 7.0, 8.0, 9.0, 10.0) as i32);
  print_nl();
  print_i32(mixed(1.0, 1, 2.0, 2, 3.0, 3, 4.0, 4,
                  5.0, 5, 6.0, 6, 7.0, 7));
  print_nl();
  return 0;
}
""")
        compare_case(harness, arg_src, tmp, "args", "55\n55\n56\n", 0, None,
                     env=env)
        print("parity: stack_spills_f64: OK")

        f64_src = tmp / "f64.lore"
        write_lore(f64_src, """
fn main() -> i32 {
  f64 x = 1.5;
  f64 y = 2.5;
  f64 z = x + y * 2.0;
  print_bool(z == 6.5);
  print_nl();
  print_bool(z != 6.5);
  print_nl();
  print_bool(x < y);
  print_nl();
  print_bool(x > y);
  print_nl();
  print_bool(-x < 0.0);
  print_nl();
  print_i32(z as i32);
  print_nl();
  print_i32(3 << 4);
  print_nl();
  print_i32(-7 / 2);
  print_nl();
  print_i32(-7 % 2);
  print_nl();
  i32 acc = 0;
  i32 i = 0;
  while i < 10 {
    if (i % 2) == 0 {
      acc = acc + i;
    } else {
      acc = acc - 1;
    }
    i = i + 1;
  }
  print_i32(acc);
  print_nl();
  return 0;
}
""")
        compare_case(harness, f64_src, tmp, "f64",
                     "true\nfalse\ntrue\nfalse\ntrue\n6\n48\n-3\n-1\n15\n",
                     0, None, env=env)
        print("parity: f64_branches_arith: OK")

        # Writable globals live in .bss (NOBITS) inside the R+W segment and
        # remain readable/writable at runtime; allocator state uses .data.
        globals_src = tmp / "globals.lore"
        write_lore(globals_src, """global counter: i32 = 0;
fn bump(x: i32) -> i32 {
  counter = counter + x;
  return counter;
}
fn main() -> i32 {
  print_i32(bump(3));
  print_nl();
  print_i32(counter);
  print_nl();
  return 0;
}
""")
        compare_case(harness, globals_src, tmp, "globals", "3\n3\n", 0,
                     None, env=env)
        globals_fast = tmp / "globals.fast"
        globals_data, globals_elf = check_elf(globals_fast)
        gsecs = parse_sections(globals_fast)
        for sec in (".text", ".rodata", ".data", ".bss", ".symtab",
                    ".strtab", ".debug_line", ".shstrtab"):
            if sec not in gsecs:
                fail(f"globals executable missing {sec} section")
        if gsecs[".bss"]["type"] != SHT_NOBITS:
            fail("globals .bss is not SHT_NOBITS")
        if gsecs[".bss"]["flags"] != (SHF_ALLOC | SHF_WRITE):
            fail(f"globals .bss flags {gsecs['.bss']['flags']:#x}")
        if gsecs[".bss"]["size"] <= 0:
            fail("globals .bss unexpectedly empty")
        if gsecs[".data"]["flags"] != (SHF_ALLOC | SHF_WRITE):
            fail(f"globals .data flags {gsecs['.data']['flags']:#x}")
        if gsecs[".rodata"]["flags"] != SHF_ALLOC:
            fail(f"globals .rodata flags {gsecs['.rodata']['flags']:#x}")
        rw_seg = [p for p in globals_elf["phdrs"] if p["type"] == PT_LOAD][2]
        if rw_seg["filesz"] != gsecs[".data"]["size"]:
            fail("globals .data size does not match RW p_filesz")
        if rw_seg["memsz"] < rw_seg["filesz"] + gsecs[".bss"]["size"]:
            fail("globals RW p_memsz does not cover .data + .bss")
        if rw_seg["memsz"] <= rw_seg["filesz"]:
            fail("globals .bss was not represented as p_memsz - p_filesz")
        # The string literal lives in the read-only segment, not RW data.
        ro_seg = [p for p in globals_elf["phdrs"] if p["type"] == PT_LOAD][1]
        ro_bytes = globals_data[ro_seg["offset"]:
                                 ro_seg["offset"] + ro_seg["filesz"]]
        if b"true" not in ro_bytes or b"false" not in ro_bytes:
            fail("read-only literals missing from R-only .rodata segment")
        print("parity: globals_bss: OK")

        # Statistics and patched machine code sanity.
        stats = run([harness, "stats", ROOT / "tests/vm/fib.lore"], env=env)
        if stats.returncode != 0:
            fail(f"stats failed: {stats.stderr}")
        kv = parse_kv(stats.stdout)
        for required in ("templates", "template_copies", "patched_sites",
                         "code_bytes", "rodata_bytes", "data_bytes",
                         "bss_bytes", "image_bytes",
                         "functions", "labels", "call_sites", "trap_sites",
                         "debug_line_bytes", "debug_rows",
                         "accumulator_writes", "accumulator_reads",
                         "entry_vaddr", "code_offset", "rodata_offset",
                         "data_offset"):
            if required not in kv:
                fail(f"stats missing {required}")
        if kv["templates"] != ntemplates:
            fail("stats template count mismatch")
        if kv["template_copies"] <= 0 or kv["patched_sites"] <= 0:
            fail(f"expected template copies/patches, got {kv}")
        if kv["patched_sites"] > kv["template_copies"]:
            fail("patched sites exceed template copies")
        # Accumulator/register reuse must actually elide stack slot traffic
        # and reduce the pre-accumulator fib template-copy count (312).
        if kv["accumulator_writes"] <= 0 or kv["accumulator_reads"] <= 0:
            fail(f"accumulator lowering did not trigger: {kv}")
        if kv["template_copies"] >= 312:
            fail(f"accumulator lowering did not reduce template copies: "
                 f"{kv['template_copies']} >= 312")
        if kv["functions"] < 2:
            fail(f"expected at least fib and main, got {kv['functions']}")
        if kv["call_sites"] < 1:
            fail("expected call sites in fib program")
        if kv["trap_sites"] != 6:
            fail(f"expected 6 trap blocks, got {kv['trap_sites']}")
        if kv["image_bytes"] <= kv["code_bytes"] or kv["code_bytes"] <= 0:
            fail("implausible code/image sizes")
        if kv["rodata_bytes"] <= 0 or kv["data_bytes"] <= 0:
            fail(f"expected non-empty .rodata/.data, got {kv}")
        if kv["rodata_offset"] != 0x1000 or kv["data_offset"] != 0x2000:
            fail(f"unexpected segment offsets: {kv}")
        if kv["debug_line_bytes"] <= 0 or kv["debug_rows"] <= 0:
            fail(f"expected non-empty .debug_line metadata, got {kv}")
        if kv["debug_rows"] > kv["code_bytes"]:
            fail("implausible debug row count")

        fib_fast = tmp / "fib.fast"
        res = run([harness, "emit-fast", ROOT / "tests/vm/fib.lore",
                   fib_fast], env=env)
        if res.returncode != 0:
            fail(f"emit-fast fib failed: {res.stderr}")
        data, elf = check_elf(fib_fast, expect_entry=kv["entry_vaddr"])
        if (elf["e_entry"] - 0x400000) != kv["entry_vaddr"] - 0x400000:
            fail("entry address layout mismatch")
        entry_off = kv["entry_vaddr"] - 0x400000
        expected_head = bytes.fromhex("31ed4881e4f0ffffff")
        if data[entry_off:entry_off + len(expected_head)] != expected_head:
            fail("_start entry does not start with the expected template bytes")
        # Section metadata: separated .rodata/.data/.bss plus .debug_line and
        # symbol/string tables, with flags matching their segment permissions.
        fib_secs = parse_sections(fib_fast)
        for sec in (".text", ".rodata", ".data", ".bss", ".symtab",
                    ".strtab", ".debug_line", ".shstrtab"):
            if sec not in fib_secs:
                fail(f"fib executable missing {sec} section")
        if fib_secs[".text"]["size"] != kv["code_bytes"]:
            fail("stats .text size mismatch")
        if fib_secs[".rodata"]["size"] != kv["rodata_bytes"]:
            fail("stats .rodata size mismatch")
        if fib_secs[".data"]["size"] != kv["data_bytes"]:
            fail("stats .data size mismatch")
        if fib_secs[".bss"]["size"] != kv["bss_bytes"]:
            fail("stats .bss size mismatch")
        if fib_secs[".debug_line"]["size"] != kv["debug_line_bytes"]:
            fail("stats .debug_line size mismatch")
        if fib_secs[".text"]["flags"] != (SHF_ALLOC | SHF_EXECINSTR):
            fail("fib .text flags are not AX")
        if fib_secs[".rodata"]["flags"] != SHF_ALLOC:
            fail("fib .rodata flags are not alloc-only")
        if fib_secs[".rodata"]["type"] != SHT_PROGBITS:
            fail("fib .rodata is not PROGBITS")
        if fib_secs[".data"]["flags"] != (SHF_ALLOC | SHF_WRITE):
            fail("fib .data flags are not WA")
        if fib_secs[".bss"]["flags"] != (SHF_ALLOC | SHF_WRITE):
            fail("fib .bss flags are not WA")
        if fib_secs[".bss"]["type"] != SHT_NOBITS:
            fail("fib .bss is not NOBITS")
        loads = [p for p in elf["phdrs"] if p["type"] == PT_LOAD]
        rx, ro, rw = loads
        if fib_secs[".rodata"]["addr"] != ro["vaddr"] or \
           fib_secs[".rodata"]["offset"] != ro["offset"]:
            fail("fib .rodata not mapped by the R-only segment")
        if fib_secs[".data"]["addr"] != rw["vaddr"] or \
           fib_secs[".data"]["offset"] != rw["offset"]:
            fail("fib .data not mapped by the R+W segment")
        if fib_secs[".bss"]["size"] > 0:
            if not (rw["vaddr"] <= fib_secs[".bss"]["addr"] <
                    rw["vaddr"] + rw["memsz"]):
                fail("fib .bss not mapped by the R+W segment")
        elif not (rw["vaddr"] <= fib_secs[".bss"]["addr"] <=
                  rw["vaddr"] + rw["memsz"]):
            fail("fib empty .bss address outside R+W segment")
        if rw["filesz"] != fib_secs[".data"]["size"]:
            fail("fib RW p_filesz does not match .data size")
        # Read-only strings/messages must be file-backed in the R segment and
        # absent from the writable data bytes.
        ro_bytes = data[ro["offset"]:ro["offset"] + ro["filesz"]]
        rw_data = data[rw["offset"]:rw["offset"] + rw["filesz"]]
        for blob in (b"lang: runtime error [R0001]",
                     b"lang: runtime error [R0002]",
                     b"lang: runtime error [R0003]",
                     b"lang: runtime error [R0004]",
                     b"lang: runtime error", b"true", b"false"):
            if blob not in ro_bytes:
                fail(f"read-only literal missing from .rodata: {blob!r}")
        if b"R0001" in rw_data or b"true" in rw_data or \
           b"false" in rw_data:
            fail("read-only literals leaked into writable .data")
        if any(b != 0 for b in rw_data):
            fail("writable .data unexpectedly contains non-zero bytes")
        symres = run(["readelf", "-s", str(fib_fast)])
        if symres.returncode != 0 or "main" not in symres.stdout or \
           "_start" not in symres.stdout:
            fail(f"symbol table missing main/_start: {symres.stdout}")
        text_addr = fib_secs[".text"]["addr"]
        text_size = fib_secs[".text"]["size"]
        dec = decoded_lines(fib_fast)
        raw = raw_lines(fib_fast)
        if "fib.lore" not in dec:
            fail(f"missing leaf filename in .debug_line:\n{dec}")
        if str(ROOT) in dec or str(ROOT) in raw:
            fail("absolute host path leaked into .debug_line")
        if "tests/vm" in raw:
            fail(f"absolute source path was not reduced to leaf:\n{raw}")
        frows = parse_decoded_rows(dec)
        if not frows:
            fail("no decoded rows in fib .debug_line")
        flines = {tok for tok, _a in frows if tok != "-"}
        for want in ("2", "3", "7", "8", "9"):
            if want not in flines:
                fail(f"fib .debug_line missing line {want}: {sorted(flines)}")
        for tok, a in frows:
            if tok == "-":
                if a > text_addr + text_size:
                    fail(f"fib sequence end {a:#x} exceeds .text end")
            elif not (text_addr <= a < text_addr + text_size):
                fail(f"fib debug row {a:#x} outside .text")
        # exit7 pushes immediate 7 via the patched MOV_IMM64_RAX stub.
        exit7_fast = tmp / "exit7.fast"
        res = run([harness, "emit-fast", ROOT / "tests/vm/exit7.lore",
                   exit7_fast], env=env)
        if res.returncode != 0:
            fail(f"emit-fast exit7 failed: {res.stderr}")
        ex_data, _ = check_elf(exit7_fast)
        patched_imm7 = bytes.fromhex("48b80700000000000000")
        if patched_imm7 not in ex_data:
            fail("patched MOV_IMM64_RAX $7 stub not found in exit7 image")

        # Zero-code instructions and unreachable tails must not create
        # debug rows; sequence ends are clamped to .text, and source paths
        # follow the shared relative-normalized / absolute-leaf policy.
        edge_fast = tmp / "debug_edge.fast"
        res = run([harness, "debug-edge", edge_fast], env=env)
        if res.returncode != 0:
            fail(f"debug-edge emit failed: {res.stderr}")
        check_elf(edge_fast)
        edge_secs = parse_sections(edge_fast)
        et_addr = edge_secs[".text"]["addr"]
        et_size = edge_secs[".text"]["size"]
        edec = decoded_lines(edge_fast)
        eraw = raw_lines(edge_fast)
        if "debug_edge.lore" not in edec or "src" not in eraw or \
           "samples" in eraw:
            fail(f"relative path normalization mismatch:\n{eraw}")
        erows = parse_decoded_rows(edec)
        elines = {tok for tok, _a in erows if tok != "-"}
        for present in ("10", "14"):
            if present not in elines:
                fail(f"debug-edge missing line {present}:\n{edec}")
        for absent in ("11", "12", "13", "90", "91", "92"):
            if absent in elines:
                fail(f"debug-edge emitted zero-code line {absent}:\n{edec}")
        prev = None
        eends = []
        eline_addrs = []
        for tok, a in erows:
            if prev is not None and a <= prev:
                fail(f"debug-edge non-increasing row address {a:#x}")
            prev = a
            if tok == "-":
                eends.append(a)
            else:
                eline_addrs.append(a)
                if not (et_addr <= a < et_addr + et_size):
                    fail(f"debug-edge row {a:#x} outside .text")
        if len(eends) != 1:
            fail(f"debug-edge expected one sequence end, got {eends}")
        if eends[0] > et_addr + et_size:
            fail(f"debug-edge sequence end {eends[0]:#x} exceeds .text")
        if eline_addrs and eends[0] <= max(eline_addrs):
            fail("debug-edge sequence end not after last code row")

        # Non-alloc debug/section metadata is still packed into the page gap
        # between the end of .text and the R-only segment: the hello image is
        # exactly R segment start + .data size (no metadata appended after
        # the writable segment).
        hello_fast = tmp / "hello.fast"
        hello_data, hello_elf = check_elf(hello_fast)
        hsecs = parse_sections(hello_fast)
        hloads = [p for p in hello_elf["phdrs"] if p["type"] == PT_LOAD]
        hrx, hro, hrw = hloads
        hexpect = hrw["offset"] + hrw["filesz"]
        if hello_fast.stat().st_size != hexpect:
            fail(f"hello fast metadata was not packed into the text/rodata "
                 f"gap: size {hello_fast.stat().st_size} != {hexpect}")
        for sec in (".symtab", ".strtab", ".debug_line", ".shstrtab"):
            if hsecs[sec]["offset"] + hsecs[sec]["size"] > hro["offset"]:
                fail(f"hello {sec} metadata overlaps the mapped segments")
        hro_bytes = hello_data[hro["offset"]:
                                hro["offset"] + hro["filesz"]]
        if b"hello" not in hro_bytes:
            fail("hello string missing from read-only .rodata")
        hrw_data = hello_data[hrw["offset"]:
                              hrw["offset"] + hrw["filesz"]]
        if b"hello" in hrw_data or any(b != 0 for b in hrw_data):
            fail("hello writable .data contains string or non-zero bytes")
        if hsecs[".rodata"]["size"] <= 0:
            fail("hello .rodata empty")
        # Determinism: identical bytes and statistics across rebuilds.
        a1 = tmp / "det1.bin"
        a2 = tmp / "det2.bin"
        for out in (a1, a2):
            res = run([harness, "emit-fast", ROOT / "tests/vm/fib.lore", out],
                      env=env)
            if res.returncode != 0:
                fail(f"determinism emit failed: {res.stderr}")
        if a1.read_bytes() != a2.read_bytes():
            fail("fast backend output is not deterministic")
        s1 = run([harness, "stats", ROOT / "tests/stdlib/idioms_struct.lore"],
                 env=env)
        s2 = run([harness, "stats", ROOT / "tests/stdlib/idioms_struct.lore"],
                 env=env)
        if s1.stdout != s2.stdout or parse_kv(s1.stdout) != \
           parse_kv(s2.stdout):
            fail("fast backend statistics are not deterministic")
        print("determinism: OK")

        # Fault-injected allocation failures: every fast-dev allocation in
        # the emission pipeline is swept, and each failure must propagate as
        # a nonzero return, no output buffer, and an out-of-memory diagnostic.
        for sweep_fixture in (ROOT / "tests/vm/fib.lore",
                              ROOT / "tests/stdlib/idioms_arrays_strings.lore"):
            sw = run([harness, "oom-sweep", sweep_fixture], env=env)
            if sw.returncode != 0:
                fail(f"oom-sweep {sweep_fixture.name} failed: {sw.stderr}")
            parts = sw.stdout.split()
            if len(parts) < 2:
                fail(f"bad oom-sweep output: {sw.stdout!r}")
            success_at = int(parts[0].split("=")[1])
            failures = int(parts[1].split("=")[1])
            if success_at < 10 or failures != success_at:
                fail(f"unexpected oom-sweep stats: {sw.stdout!r}")
        print("oom fault injection: OK")

        # Runtime allocator overflow/mmap-failure traps: a synthetic module
        # calls __lang_rt_alloc with an alignment-wrapping size and with an
        # unmappable size; both must exit 1 with the OOM diagnostic.
        for kind in ("wrap", "mmap"):
            ov = tmp / f"alloc_{kind}.fast"
            res = run([harness, "alloc-overflow", kind, ov], env=env)
            if res.returncode != 0:
                fail(f"alloc-overflow {kind} emit failed: {res.stderr}")
            ov.chmod(0o755)
            orun = run([ov], timeout=10)
            if orun.returncode != 1 or "out of memory" not in orun.stderr:
                fail(f"alloc-overflow {kind}: expected OOM trap, got "
                     f"rc={orun.returncode} out={orun.stdout!r} "
                     f"err={orun.stderr!r}")
            if kind == "wrap":
                adec = decoded_lines(ov)
                if "input.lore" not in adec:
                    fail(f"missing fallback input.lore filename:\n{adec}")
        print("runtime allocator overflow/mmap traps: OK")

        # Runtime mmap failure trap parity under RLIMIT_AS (both backends
        # emit the same out-of-memory diagnostic and exit status).
        oom_src = tmp / "oom_runtime.lore"
        write_lore(oom_src, """fn main() -> i32 {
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
""")
        compare_case(harness, oom_src, tmp, "oom_runtime", "200000\n", 0,
                     None, env=env)
        if hasattr(resource, "RLIMIT_AS"):
            def _limit():
                lim = 2 * 1024 * 1024
                resource.setrlimit(resource.RLIMIT_AS, (lim, lim))
            lf = run([tmp / "oom_runtime.fast"], env=env, timeout=10,
                     preexec_fn=_limit)
            ld = run([tmp / "oom_runtime.direct"], env=env, timeout=10,
                     preexec_fn=_limit)
            if (lf.returncode, lf.stdout, lf.stderr) != \
               (ld.returncode, ld.stdout, ld.stderr):
                fail("fast/direct mmap-failure mismatch: "
                     f"fast={lf.returncode},{lf.stdout!r},{lf.stderr!r} "
                     f"direct={ld.returncode},{ld.stdout!r},{ld.stderr!r}")
            if lf.returncode != 1 or lf.stdout != "" or \
               "out of memory" not in lf.stderr:
                fail(f"unexpected fast mmap-failure result: "
                     f"rc={lf.returncode} out={lf.stdout!r} "
                     f"err={lf.stderr!r}")
            print("runtime mmap OOM trap parity: OK")
        else:
            print("runtime mmap OOM trap parity: skipped (no RLIMIT_AS)")

        # Programs without main are rejected cleanly (frontend/IR check).
        nomain = tmp / "nomain.lore"
        write_lore(nomain, "fn helper(x: i32) -> i32 { return x + 1; }\n")
        res = run([harness, "emit-fast", nomain, tmp / "nomain.bin"],
                  env=env)
        if res.returncode == 0 or "main" not in res.stderr:
            fail(f"expected missing-main diagnostic, got rc={res.returncode} "
                 f"stderr={res.stderr!r}")
        print("diagnostics: OK")

    print("fast dev backend tests: OK")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
