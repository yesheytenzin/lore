#!/usr/bin/env python3
"""Focused tests for the fast AArch64 backend slice.

Builds code with `lang build --backend=fast --target=aarch64`, verifies
EM_AARCH64 ELF output, deterministic images, object/assembly emit and
structured diagnostics for unsupported operations, and compares behavior
under qemu-aarch64-static with the existing direct AArch64 backend.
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
CORE = ROOT / "tests" / "backend" / "fast_arm64_core.lore"
EXT = ROOT / "tests" / "backend" / "fast_arm64_ext.lore"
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


def build(src, out, backend_args):
    res = run([LANG, "build", *backend_args, src, "-o", out])
    if res.returncode != 0:
        fail(f"build failed for {src} {backend_args}:\n{res.stderr}")
    return res


def main():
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

        # Object + assembly emission.
        obj = tmp / "core.o"
        build(CORE, obj, ["--backend=fast", "--target=aarch64", "--emit=obj"])
        if check_elf(obj) != 1:
            fail("object is not ET_REL")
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

        # VM fixtures that exercise the extended subset.
        for src_path in (ROOT / "tests" / "conformance" / "views.lore",
                         ROOT / "tests" / "conformance" / "ptr_pointer.lore",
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
