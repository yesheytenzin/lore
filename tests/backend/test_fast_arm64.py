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

        # Unsupported ops: structured E0000 diagnostic, no fallback.
        unsupported = tmp / "unsupported.lore"
        unsupported.write_text("fn main() -> i32 { f64 x = 1.5; return 0; }\n")
        res = run([LANG, "build", "--backend=fast", "--target=aarch64",
                   unsupported, "-o", tmp / "unsupported"])
        if res.returncode == 0:
            fail("f64 module unexpectedly built")
        if "E0000" not in res.stderr or "fast arm64 backend" not in res.stderr:
            fail(f"missing structured diagnostic: {res.stderr!r}")
        if (tmp / "unsupported").exists():
            fail("failed build left an output file")

        # PIE remains unsupported for the fast arm64 slice (x86-64 fast intact).
        res = run([LANG, "build", "--backend=fast", "--target=aarch64",
                   "--emit=pie", CORE, "-o", tmp / "core.pie"])
        if res.returncode == 0 or "not supported" not in res.stderr:
            fail("expected clear --emit=pie rejection")

    print("test_fast_arm64: OK")
    return 0


if __name__ == "__main__":
    sys.exit(main())
