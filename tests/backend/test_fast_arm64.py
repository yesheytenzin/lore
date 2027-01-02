#!/usr/bin/env python3
"""Focused tests for the fast AArch64 backend slice.

Builds code with `lang build --backend=fast --target=aarch64`, verifies
EM_AARCH64 ELF output, deterministic images, object/assembly emit and
structured diagnostics for unsupported operations, and compares behavior
under qemu-aarch64-static with the existing direct AArch64 backend.
"""
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
LANG = ROOT / "build" / "lang"
CORE = ROOT / "tests" / "backend" / "fast_arm64_core.lore"
EXT = ROOT / "tests" / "backend" / "fast_arm64_ext.lore"
MORE = ROOT / "tests" / "backend" / "fast_arm64_more.lore"
BT = ROOT / "tests" / "backend" / "fast_arm64_bt.lore"
OPS = ROOT / "tests" / "backend" / "fast_arm64_ops.lore"
QEMU = shutil.which("qemu-aarch64-static") or shutil.which("qemu-aarch64")


def run(cmd, **kw):
    return subprocess.run([str(c) for c in cmd], text=True,
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE, **kw)


def fail(msg):
    raise AssertionError(msg)


def check_elf(path: Path):
    data = path.read_bytes()
    if len(data) < 64 or data[:4] != b"\x7fELF":
        fail(f"{path}: not ELF")
    if data[4] != 2 or data[5] != 1:
        fail(f"{path}: not ELF64 little-endian")
    e_type, e_machine = struct.unpack_from("<HH", data, 16)
    if e_machine != 183:
        fail(f"{path}: e_machine={e_machine}, expected EM_AARCH64")
    return e_type


def elf_sections(path: Path):
    data = path.read_bytes()
    if len(data) < 64 or data[:4] != b"\x7fELF":
        fail(f"{path}: not ELF")
    e_shoff = struct.unpack_from("<Q", data, 40)[0]
    e_shentsize, e_shnum = struct.unpack_from("<HH", data, 58)
    e_shstrndx = struct.unpack_from("<H", data, 62)[0]
    if e_shoff == 0 or e_shnum == 0:
        return []
    shstr_off = struct.unpack_from("<Q", data, e_shoff +
                                   e_shstrndx * e_shentsize + 24)[0]
    shstr_size = struct.unpack_from("<Q", data, e_shoff +
                                    e_shstrndx * e_shentsize + 32)[0]
    names = data[shstr_off:shstr_off + shstr_size]
    out = []
    for i in range(e_shnum):
        off = e_shoff + i * e_shentsize
        name_off = struct.unpack_from("<I", data, off)[0]
        end = names.find(b"\0", name_off)
        out.append(names[name_off:end].decode("ascii", "replace"))
    return out


def check_debug_metadata(path: Path, executable: bool):
    secs = set(elf_sections(path))
    required = {".debug_line", ".debug_info", ".debug_abbrev", ".debug_str",
                ".eh_frame"}
    missing = required - secs
    if missing:
        fail(f"{path}: missing debug/unwind sections {sorted(missing)}")
    if executable and ".eh_frame_hdr" not in secs:
        fail(f"{path}: executable missing .eh_frame_hdr")


def check_lowering_coverage():
    """Every IR op and builtin must have an explicit fast lowering case."""
    ir = (ROOT / "src" / "ir" / "ir.h").read_text()
    src = (ROOT / "src" / "backend" / "fast_arm64.c").read_text()

    def enum_names(name):
        body = re.search(r"typedef enum %s \{(.*?)\n\} %s;" % (name, name),
                         ir, re.S).group(1)
        body = re.sub(r"/\*.*?\*/", "", body, flags=re.S)
        return [n for n in re.findall(r"\bLIR_\w+", body)
                if not n.endswith("_COUNT")]

    def region(start, end):
        lo = src.index(start)
        return src[lo:src.index(end, lo)]

    for enum, start, end in (
            ("LangIrOp", "static void emit_function_fast(",
             "static void emit_runtime_helpers_fast("),
            ("LangIrBuiltin", "static void emit_builtin_call(",
             "static void emit_frame_push_fast(")):
        names = enum_names(enum)
        cases = set(re.findall(r"case (LIR_\w+):", region(start, end)))
        missing = [n for n in names if n not in cases]
        if not names or missing:
            fail(f"fast arm64 has no lowering for {enum}: {missing}")


def check_bt_meta(path: Path, want):
    """The linked image must carry the LBT1 table naming `want` functions."""
    data = path.read_bytes()
    off = data.find(b"LBT1")
    if off < 0:
        fail(f"{path}: missing __lang_bt_meta (LBT1) table")
    count = struct.unpack_from("<I", data, off + 8)[0]
    names = set()
    for i in range(count):
        ent = off + 32 + 48 * i
        size, name_off = struct.unpack_from("<QI", data, ent + 8)
        if size == 0:
            fail(f"{path}: empty function range in LBT1 entry {i}")
        lo = off + name_off
        names.add(data[lo:data.index(b"\0", lo)].decode())
    if not set(want) <= names:
        fail(f"{path}: LBT1 functions {sorted(names)} missing {want}")


def build(src, out, backend_args):
    res = run([LANG, "build", *backend_args, src, "-o", out])
    if res.returncode != 0:
        fail(f"build failed for {src} {backend_args}:\n{res.stderr}")
    return res


MODES = (("standalone", []), ("shared", ["--runtime=shared"]),
         ("pie", ["--emit=pie"]))


def check_ops_and_traps(tmp: Path):
    fast = ["--backend=fast", "--target=aarch64"]
    ops_expect = "6\n-6\n1\n-4\n2147483648\n-1\n2\ntrue\n3\n10\n"
    for label, extra in MODES:
        exe = tmp / f"ops.{label}"
        again = tmp / f"ops.{label}.2"
        build(OPS, exe, [*fast, *extra])
        build(OPS, again, [*fast, *extra])
        if exe.read_bytes() != again.read_bytes():
            fail(f"fast arm64 {label} image is not deterministic")
        if QEMU:
            r = run([QEMU, exe])
            if (r.returncode, r.stdout) != (0, ops_expect):
                fail(f"ops/{label}: {r.returncode} {r.stdout!r} {r.stderr!r}")

    # __lang_rt_init runs the global initializer and must save fp/lr below sp.
    asm = tmp / "ops.s"
    build(OPS, asm, [*fast, "--emit=asm"])
    first = asm.read_text().split("__lang_rt_init:\n", 1)[1].split("\n", 1)[0]
    if "stp" not in first or "#-16]!" not in first:
        fail(f"__lang_rt_init does not push fp/lr: {first!r}")

    # R0001-R0005: same exit code and message line in every link mode.
    for name, line in (
            ("trap_bounds", "[R0001]: index out of bounds"),
            ("trap_overflow", "[R0002]: integer overflow"),
            ("trap_cast_signedness", "[R0002]: cast out of range"),
            ("trap_divide_by_zero", "[R0003]: divide by zero"),
            ("trap_contract_requires", "[R0004]: contract violation"),
            ("trap_ptr_null", "[R0005]: null pointer dereference")):
        src = ROOT / "tests" / "conformance" / f"{name}.lore"
        for label, extra in MODES:
            exe = tmp / f"{name}.{label}"
            build(src, exe, [*fast, *extra])
            if QEMU:
                r = run([QEMU, exe])
                got = r.stderr.split("\n", 1)[0]
                if r.returncode != 101 or \
                        got != f"lang: runtime error {line}":
                    fail(f"{name}/{label}: {r.returncode} {r.stderr!r}")

    # Linked images have no debug sections but keep the backtrace table.
    for label, extra in MODES:
        exe = tmp / f"meta.{label}"
        build(BT, exe, [*fast, *extra])
        check_bt_meta(exe, ["inner", "middle", "main"])

    # `~` on f64 is invalid: rejected with a diagnostic, no output written.
    bad = tmp / "bad.lore"
    bad.write_text("fn main() -> i32 {\n  f64 x = 1.5;\n  f64 y = ~x;\n"
                   "  return y as i32;\n}\n")
    out = tmp / "bad.out"
    r = run([LANG, "build", *fast, bad, "-o", out])
    if r.returncode == 0 or out.exists() or \
            "integer operand" not in r.stdout + r.stderr:
        fail(f"f64 bitnot not rejected: {r.returncode} {r.stderr!r}")


def main():
    check_lowering_coverage()
    if not LANG.exists():
        print("test_fast_arm64: build/lang missing; run make first")
        return 2
    with tempfile.TemporaryDirectory(prefix="lang-fast-arm64-") as td:
        tmp = Path(td)
        core = tmp / "core.fast"
        build(CORE, core, ["--backend=fast", "--target=aarch64"])
        if check_elf(core) != 2:
            fail("executable is not ET_EXEC")
        dcore = tmp / "core.direct"
        build(CORE, dcore, ["--backend=arm64"])
        if QEMU:
            fr = run([QEMU, core])
            dr = run([QEMU, dcore])
            if (fr.returncode, fr.stdout, fr.stderr) != \
               (dr.returncode, dr.stdout, dr.stderr):
                fail(f"qemu core parity mismatch:\nfast={fr.returncode} "
                     f"{fr.stdout!r} {fr.stderr!r}\ndirect={dr.returncode} "
                     f"{dr.stdout!r} {dr.stderr!r}")
            if fr.returncode != 0 or "10\n36\n55\n2099\n18\ntrue\n" not in fr.stdout:
                fail(f"unexpected core output: {fr.stdout!r}")
        else:
            print("test_fast_arm64: qemu-aarch64-static not found; "
                  "skipping execution checks")

        # Determinism: byte-identical executable on repeated builds.
        core2 = tmp / "core.fast2"
        build(CORE, core2, ["--backend=fast", "--target=aarch64"])
        if core.read_bytes() != core2.read_bytes():
            fail("fast arm64 executable is not deterministic")
        check_debug_metadata(core, True)

        # Object + assembly emission.
        obj = tmp / "core.o"
        build(CORE, obj, ["--backend=fast", "--target=aarch64", "--emit=obj"])
        if check_elf(obj) != 1:
            fail("object is not ET_REL")
        check_debug_metadata(obj, False)
        asm = tmp / "core.s"
        build(CORE, asm, ["--backend=fast", "--target=aarch64", "--emit=asm"])
        text = asm.read_text()
        if ".globl main" not in text or "ret" not in text:
            fail("assembly output missing expected text")
        clang = shutil.which("clang")
        if clang:
            asmobj = tmp / "core_asm.o"
            res = run([clang, "--target=aarch64-linux-gnu", "-c", asm,
                       "-o", asmobj])
            if res.returncode != 0:
                fail(f"clang cross-assembly failed:\n{res.stderr}")

        # VM fixtures parity (supported subset).
        for name in ("hello", "fib", "exit7", "divzero", "overflow",
                     "trap_bounds"):
            src = ROOT / "tests" / "vm" / f"{name}.lore"
            fo = tmp / f"{name}.fast"
            do = tmp / f"{name}.direct"
            build(src, fo, ["--backend=fast", "--target=aarch64"])
            build(src, do, ["--backend=arm64"])
            if QEMU:
                fr = run([QEMU, fo])
                dr = run([QEMU, do])
                if (fr.returncode, fr.stdout) != (dr.returncode, dr.stdout):
                    fail(f"{name}: fast/direct mismatch fast={fr.returncode} "
                         f"{fr.stdout!r} direct={dr.returncode} {dr.stdout!r}")

        # Extended coverage (f64, enums, Box, views/raw pointers): parity with
        # the direct AArch64 backend, no software-float helpers in the asm.
        ext = tmp / "ext.fast"
        build(EXT, ext, ["--backend=fast", "--target=aarch64"])
        dext = tmp / "ext.direct"
        build(EXT, dext, ["--backend=arm64"])
        ext_expect = "6\n3\ntrue\n20\n11\n21\n13\n60\ntrue\n"
        if QEMU:
            fr = run([QEMU, ext])
            dr = run([QEMU, dext])
            if (fr.returncode, fr.stdout, fr.stderr) != \
               (dr.returncode, dr.stdout, dr.stderr):
                fail(f"qemu ext parity mismatch:\nfast={fr.returncode} "
                     f"{fr.stdout!r} {fr.stderr!r}\ndirect={dr.returncode} "
                     f"{dr.stdout!r} {dr.stderr!r}")
            if fr.returncode != 0 or fr.stdout != ext_expect:
                fail(f"unexpected ext output: {fr.returncode} {fr.stdout!r}")
        extasm = tmp / "ext.s"
        build(EXT, extasm, ["--backend=fast", "--target=aarch64",
                            "--emit=asm"])
        exttext = extasm.read_text()
        if "__lang_rt_f64" in exttext:
            fail("f64 lowering still uses software float helpers")
        if "fadd" not in exttext or "fcmp" not in exttext:
            fail("f64 lowering missing hardware FP instructions")

        # Runtime view traps: read-only mutation and dangling stack/Box
        # views trap R0008/R0007 identically on fast and direct AArch64.
        for name, text, code in (
            ("view_ro",
             "fn main() -> i32 {\n"
             "  i32 x = 1;\n"
             "  view i32 v = &x;\n"
             "  *v = 2;\n"
             "  return 0;\n"
             "}\n", b"R0008"),
            ("view_dangle",
             "fn bad() -> view i32 {\n"
             "  i32 x = 1;\n"
             "  return &x;\n"
             "}\n"
             "fn main() -> i32 {\n"
             "  view i32 v = bad();\n"
             "  print_i32(*v);\n"
             "  return 0;\n"
             "}\n", b"R0007"),
            ("view_box",
             "fn main() -> i32 {\n"
             "  Box[i32] b = box(7);\n"
             "  view i32 v = &*b;\n"
             "  box_free(b);\n"
             "  print_i32(*v);\n"
             "  return 0;\n"
             "}\n", b"R0007"),
        ):
            vsrc = tmp / f"{name}.lore"
            vsrc.write_text(text)
            vf = tmp / f"{name}.fast"
            vd = tmp / f"{name}.direct"
            build(vsrc, vf, ["--backend=fast", "--target=aarch64"])
            build(vsrc, vd, ["--backend=arm64"])
            if QEMU:
                fr = run([QEMU, vf])
                dr = run([QEMU, vd])
                if fr.returncode != 101 or dr.returncode != 101 or \
                   code not in fr.stderr.encode() or \
                   code not in dr.stderr.encode() or \
                   fr.stdout != "" or dr.stdout != "":
                    fail(f"{name}: view trap mismatch "
                         f"fast={fr.returncode} {fr.stderr!r} "
                         f"direct={dr.returncode} {dr.stderr!r}")

        # Compact layout coverage across all packed enum encodings and
        # nested fixed-size aggregates; parity with direct for decl/compact.
        more_expect = "756\n25\nleft-right\ntrue\n250\n40\ntrue\n"
        for label, extra in (("decl", []), ("compact", ["--layout=compact"]),
                             ("min-size-compact",
                              ["--min-size", "--layout=compact"])):
            mo = tmp / f"more.{label}.fast"
            mdo = tmp / f"more.{label}.direct"
            build(MORE, mo, ["--backend=fast", "--target=aarch64", *extra])
            build(MORE, mdo, ["--backend=arm64", *extra])
            check_debug_metadata(mo, True)
            if QEMU:
                fr = run([QEMU, mo])
                dr = run([QEMU, mdo])
                if (fr.returncode, fr.stdout, fr.stderr) != \
                        (dr.returncode, dr.stdout, dr.stderr):
                    fail(f"qemu more/{label} parity mismatch:\nfast="
                         f"{fr.returncode} {fr.stdout!r} {fr.stderr!r}\ndirect="
                         f"{dr.returncode} {dr.stdout!r} {dr.stderr!r}")
                if fr.returncode != 0 or fr.stdout != more_expect:
                    fail(f"unexpected more/{label} output: "
                         f"{fr.returncode} {fr.stdout!r}")
        for label, extra in (("decl", []), ("compact", ["--layout=compact"])):
            eo = tmp / f"ext.{label}.fast"
            edo = tmp / f"ext.{label}.direct"
            build(EXT, eo, ["--backend=fast", "--target=aarch64", *extra])
            build(EXT, edo, ["--backend=arm64", *extra])
            if QEMU:
                fr = run([QEMU, eo])
                dr = run([QEMU, edo])
                if (fr.returncode, fr.stdout, fr.stderr) != \
                        (dr.returncode, dr.stdout, dr.stderr):
                    fail(f"qemu ext/{label} parity mismatch:\nfast="
                         f"{fr.returncode} {fr.stdout!r} {fr.stderr!r}\ndirect="
                         f"{dr.returncode} {dr.stdout!r} {dr.stderr!r}")
                if fr.returncode != 0 or fr.stdout != ext_expect:
                    fail(f"unexpected ext/{label} output: "
                         f"{fr.returncode} {fr.stdout!r}")

        # VM fixtures that exercise the extended subset.
        for src_path in (ROOT / "tests" / "conformance" / "views.lore",
                         ROOT / "tests" / "conformance" / "ptr_pointer.lore",
                         ROOT / "tests" / "conformance" / "array_returns.lore",
                         ROOT / "tests" / "conformance" / "payload_patterns.lore",
                         ROOT / "tests" / "conformance" / "string_patterns.lore",
                         ROOT / "tests" / "conformance" / "string_interpolation.lore",
                         ROOT / "tests" / "conformance" / "defer_labeled.lore",
                         ROOT / "tests" / "conformance" / "drop_semantics.lore",
                         ROOT / "tests" / "conformance" / "drop_nested_aggregate.lore",
                         ROOT / "tests" / "conformance" / "drop_match_payload.lore",
                         ROOT / "tests" / "conformance" / "drop_owner_nested.lore",
                         ROOT / "tests" / "conformance" / "drop_partial_move.lore",
                         ROOT / "tests" / "conformance" / "drop_match_partial_errdefer.lore",
                         ROOT / "tests" / "conformance" / "drop_array_move.lore",
                         ROOT / "tests" / "conformance" / "drop_generic.lore",
                         ROOT / "tests" / "conformance" / "cast_checked_ok.lore",
                         ROOT / "tests" / "conformance" / "string_format_specs.lore",
                         ROOT / "tests" / "conformance" / "byte_strings.lore",
                         ROOT / "tests" / "conformance" / "char_literals.lore",
                         ROOT / "tests" / "conformance" / "compound_assignment.lore",
                         ROOT / "tests" / "conformance" / "slice_coercion.lore",
                         ROOT / "tests" / "conformance" / "views_nested_slice.lore",
                         ROOT / "tests" / "conformance" / "generics.lore",
                         ROOT / "tests" / "conformance" / "impl_trait.lore",
                         ROOT / "tests" / "conformance" / "traits_impls.lore",
                         ROOT / "tests" / "conformance" / "trap_cast_narrow.lore",
                         ROOT / "tests" / "conformance" / "trap_ptr_null.lore",
                         ROOT / "tests" / "conformance" / "trap_contract_requires.lore",
                         ROOT / "tests" / "vm" / "ptr_null.lore",
                         ROOT / "tests" / "vm" / "box_recursive.lore",
                         ROOT / "tests" / "vm" / "generic_traits.lore"):
            fo = tmp / f"{src_path.stem}.fast"
            do = tmp / f"{src_path.stem}.direct"
            build(src_path, fo, ["--backend=fast", "--target=aarch64"])
            build(src_path, do, ["--backend=arm64"])
            if QEMU:
                fr = run([QEMU, fo])
                dr = run([QEMU, do])
                if (fr.returncode, fr.stdout) != (dr.returncode, dr.stdout):
                    fail(f"{src_path.name}: fast/direct mismatch "
                         f"fast={fr.returncode} {fr.stdout!r} "
                         f"direct={dr.returncode} {dr.stdout!r}")

        # Runtime trap backtraces: automatic shadow frames and source
        # symbolization match direct AArch64 (standalone, shared and PIE).
        bt_fast = tmp / "bt_nested.fast"
        bt_direct = tmp / "bt_nested.direct"
        build(BT, bt_fast, ["--backend=fast", "--target=aarch64"])
        build(BT, bt_direct, ["--backend=arm64"])
        if QEMU:
            fr = run([QEMU, bt_fast])
            dr = run([QEMU, bt_direct])
            if (fr.returncode, fr.stderr) != (dr.returncode, dr.stderr):
                fail(f"trap backtrace mismatch:\nfast={fr.returncode} "
                     f"{fr.stderr!r}\ndirect={dr.returncode} {dr.stderr!r}")
            for need in ("inner (fast_arm64_bt.lore:",
                         "middle (fast_arm64_bt.lore:",
                         "main (fast_arm64_bt.lore:"):
                if need not in fr.stderr:
                    fail(f"trap backtrace missing {need!r}: {fr.stderr!r}")
            # Backtraces must also survive shared-runtime linking and PIE.
            bt_shared = tmp / "bt_nested.shared"
            bt_pie = tmp / "bt_nested.pie"
            build(BT, bt_shared, ["--backend=fast", "--target=aarch64",
                                  "--runtime=shared"])
            build(BT, bt_pie, ["--backend=fast", "--target=aarch64",
                               "--emit=pie"])
            for label, exe in (("shared", bt_shared), ("pie", bt_pie)):
                br = run([QEMU, exe])
                if br.returncode != 101 or \
                        ("inner (fast_arm64_bt.lore:" not in br.stderr or
                         "main (fast_arm64_bt.lore:" not in br.stderr):
                    fail(f"fast arm64 {label} trap backtrace mismatch: "
                         f"{br.returncode} {br.stderr!r}")

        check_ops_and_traps(tmp)

        # Shared runtime and static PIE emission are supported.
        shared = tmp / "core.shared"
        build(CORE, shared, ["--backend=fast", "--target=aarch64",
                             "--runtime=shared"])
        if check_elf(shared) != 2:
            fail("shared-runtime fast arm64 image is not ET_EXEC")
        pie = tmp / "core.pie"
        build(CORE, pie, ["--backend=fast", "--target=aarch64",
                          "--emit=pie"])
        if check_elf(pie) != 3:
            fail("fast arm64 --emit=pie is not ET_DYN")
        if QEMU:
            for label, exe in (("shared", shared), ("pie", pie)):
                fr = run([QEMU, exe])
                if fr.returncode != 0 or \
                        "10\n36\n55\n2099\n18\ntrue\n" not in fr.stdout:
                    fail(f"fast arm64 {label} parity mismatch: "
                         f"{fr.returncode} {fr.stdout!r} {fr.stderr!r}")

    print("test_fast_arm64: OK")
    return 0


if __name__ == "__main__":
    sys.exit(main())
