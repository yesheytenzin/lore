#!/usr/bin/env python3
"""CLI/build review regression tests.

Covers the build/CLI fixes in src/main.c, src/build/build.c and
src/build/link_pipeline.c:

  * default output derivation never overwrites extensionless source files;
  * input == output (path, symlink, hardlink, canonical form) is rejected;
  * `--emit=...` supports atomic `-o PATH` output and still works on stdout;
  * `--backend=fast --emit=asm|obj` emits deterministic asm/ET_REL objects
    (and the object round-trips through `lang link`);
  * flag/backend/emit combinations are validated with exit code 2;
  * `--target`/`--llvm-target` LLVM target selection: validation, x86-64
    default build, and AArch64 cross-build (readelf machine/type, QEMU
    execution, deterministic bytes) when clang/lld/qemu are available;
  * `--min-size` reaches IR emit;
  * delegate/exec failures report a clear errno-based diagnostic;
  * stdout write failures (for example /dev/full) return nonzero.

Standard library only. Run from the repository root after `make -s all`:

    python3 tests/cli/test_build_cli.py
"""
from __future__ import annotations

import glob
import json
import os
import re
import shlex
import shutil
import stat
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
LANG = ROOT / "build" / "lang"

HELLO = """\
fn main() -> i32 {
    print_str("ok");
    print_nl();
    return 0;
}
"""

BAD = """\
fn main() -> i32 {
    return missing_name;
}
"""

CONTRACT_TRAP = """\
fn positive(x: i32) -> i32 requires x > 0 { return x; }
fn main() -> i32 { return positive(0); }
"""

MIN_PROGRAM = """\
global live: i32 = 1;
global dead: i32 = 2;
fn same_a(x: i32) -> i32 { return x * 2 + live; }
fn same_b(x: i32) -> i32 { return x * 2 + live; }
fn main() -> i32 {
    dead = 3;
    print_i32(same_a(2));
    print_nl();
    print_i32(same_b(3));
    print_nl();
    return 0;
}
"""


def fail(message: str) -> None:
    raise AssertionError(message)


def check(cond: bool, message: str) -> None:
    if not cond:
        fail(message)


def run(args, cwd: Path, env: dict[str, str] | None = None,
        timeout: int = 90) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        [str(a) for a in args],
        cwd=str(cwd),
        env=env,
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        timeout=timeout,
    )


def run_to_dev_full(args, cwd: Path) -> subprocess.CompletedProcess[bytes]:
    with open("/dev/full", "wb") as full:
        return subprocess.run(
            [str(a) for a in args],
            cwd=str(cwd),
            stdout=full,
            stderr=subprocess.PIPE,
            timeout=90,
        )


def write(path: Path, text: str) -> Path:
    path.write_text(text, encoding="utf-8")
    return path


def find_aarch64_lld() -> str | None:
    env = os.environ.get("LANG_LLVM_LLD")
    if env:
        return env if os.access(env, os.X_OK) else None
    for name in ("ld.lld", "lld"):
        found = shutil.which(name)
        if found is not None:
            return found
    for pattern in ("/usr/lib/llvm-*/bin/ld.lld",
                    "/usr/local/opt/llvm/bin/ld.lld",
                    "/opt/homebrew/opt/llvm/bin/ld.lld",
                    "/usr/lib/llvm/bin/ld.lld"):
        for candidate in sorted(glob.glob(pattern)):
            if os.access(candidate, os.X_OK):
                return candidate
    return None


def find_aarch64_qemu() -> list[str] | None:
    env = os.environ.get("QEMU_AARCH64")
    if env:
        return shlex.split(env)
    for name in ("qemu-aarch64-static", "qemu-aarch64"):
        found = shutil.which(name)
        if found is not None:
            return [found]
    return None


def check_no_temp_files(tmp: Path) -> None:
    leftovers = list(tmp.glob(".lang-out-*")) + list(tmp.glob(".lang-link-*"))
    if leftovers:
        fail(f"temporary output files left behind: {leftovers}")


def test_source_overwrite_protection() -> None:
    with tempfile.TemporaryDirectory(prefix="lang-cli-overwrite-") as td:
        tmp = Path(td)
        # Extensionless input: default output must be distinct ("prog.out").
        src = write(tmp / "prog", HELLO)
        before = src.read_bytes()
        res = run([LANG, "build", "prog"], tmp)
        check(res.returncode == 0,
              f"build extensionless source failed: {res.stderr}")
        check(src.read_bytes() == before,
              "extensionless source file was overwritten")
        out = tmp / "prog.out"
        check(out.exists(), "default extensionless output 'prog.out' missing")
        exe = run([out], tmp)
        check(exe.returncode == 0 and exe.stdout == "ok\n",
              f"default output execution failed: {exe.stdout!r} {exe.stderr!r}")
        check_no_temp_files(tmp)

        # Regular .lore input still defaults to the extension-stripped path.
        src2 = write(tmp / "hello.lore", HELLO)
        res = run([LANG, "build", "hello.lore"], tmp)
        check(res.returncode == 0, f"default .lore build failed: {res.stderr}")
        check((tmp / "hello").exists(), "default .lore output missing")
        check(src2.read_text(encoding="utf-8") == HELLO,
              ".lore source was modified by default build")

        # Explicit -o equal to input, via path variants, symlink and hardlink.
        src3 = write(tmp / "same.lore", HELLO)
        original = src3.read_bytes()
        symlink = tmp / "link.lore"
        os.symlink(src3.name, symlink)
        hardlink = tmp / "hard.lore"
        os.link(src3, hardlink)
        cases = [
            [LANG, "build", "same.lore", "-o", "same.lore"],
            [LANG, "build", "same.lore", "-o", "./same.lore"],
            [LANG, "build", "same.lore", "-o", "link.lore"],
            [LANG, "build", "same.lore", "-o", "hard.lore"],
            [LANG, "build", "--emit=ir", "same.lore", "-o", "same.lore"],
            [LANG, "build", "--emit=asm", "same.lore", "-o", "same.lore"],
            [LANG, "build", "--emit=elf", "same.lore", "-o", "same.lore"],
            [LANG, "build", "--backend=fast", "--emit=asm", "same.lore",
             "-o", "same.lore"],
            [LANG, "build", "--backend=fast", "--emit=obj", "same.lore",
             "-o", "same.lore"],
        ]
        for args in cases:
            res = run(args, tmp)
            check(res.returncode == 2,
                  f"{args!r}: expected rc 2, got {res.returncode}: "
                  f"{res.stderr}")
            check("refusing to overwrite input" in res.stderr,
                  f"{args!r}: diagnostic missing input/output message: "
                  f"{res.stderr!r}")
            check(src3.read_bytes() == original,
                  f"{args!r}: source bytes changed")


def test_emit_output_paths() -> None:
    with tempfile.TemporaryDirectory(prefix="lang-cli-emit-") as td:
        tmp = Path(td)
        src = write(tmp / "hello.lore", HELLO)

        # IR -> file, stdout must be empty, mode 0644, no temp files.
        out_ir = tmp / "out.ir"
        res = run([LANG, "build", "--emit=ir", src, "-o", out_ir], tmp)
        check(res.returncode == 0 and res.stdout == "",
              f"emit=ir -o failed: rc={res.returncode} out={res.stdout!r} "
              f"err={res.stderr!r}")
        check(out_ir.read_text(encoding="utf-8").startswith("ir v1"),
              "emitted IR file missing header")
        check(stat.S_IMODE(out_ir.stat().st_mode) == 0o644,
              "IR output mode is not 0644")

        # ASM -> file.
        out_asm = tmp / "out.s"
        res = run([LANG, "build", "--emit=asm", src, "-o", out_asm], tmp)
        check(res.returncode == 0 and res.stdout == "",
              f"emit=asm -o failed: rc={res.returncode} err={res.stderr!r}")
        asm = out_asm.read_text(encoding="utf-8")
        check(".text" in asm and "main:" in asm, "asm output missing content")
        check(stat.S_IMODE(out_asm.stat().st_mode) == 0o644,
              "asm output mode is not 0644")

        # OBJ -> file.
        out_obj = tmp / "out.o"
        res = run([LANG, "build", "--emit=obj", src, "-o", out_obj], tmp)
        check(res.returncode == 0 and res.stdout == "",
              f"emit=obj -o failed: rc={res.returncode} err={res.stderr!r}")
        check(out_obj.read_bytes()[:4] == b"\x7fELF",
              "object output is not ELF")
        check(stat.S_IMODE(out_obj.stat().st_mode) == 0o644,
              "object output mode is not 0644")

        # ELF -> file, executable mode, actually runs.
        out_elf = tmp / "out.elf"
        res = run([LANG, "build", "--emit=elf", src, "-o", out_elf], tmp)
        check(res.returncode == 0 and res.stdout == "",
              f"emit=elf -o failed: rc={res.returncode} err={res.stderr!r}")
        check(stat.S_IMODE(out_elf.stat().st_mode) == 0o755,
              "ELF output mode is not 0755")
        exe = run([out_elf], tmp)
        check(exe.returncode == 0 and exe.stdout == "ok\n",
              f"emitted ELF did not run: {exe.stdout!r} {exe.stderr!r}")

        # Default emit without -o still writes to stdout.
        res = run([LANG, "build", "--emit=ir", src], tmp)
        check(res.returncode == 0 and res.stdout.startswith("ir v1"),
              "emit=ir without -o no longer writes IR to stdout")
        res_bin = subprocess.run(
            [str(LANG), "build", "--emit=obj", str(src)],
            cwd=str(tmp), stdout=subprocess.PIPE,
            stderr=subprocess.PIPE, timeout=90,
        )
        check(res_bin.returncode == 0 and
              res_bin.stdout[:1] == b"\x7f",
              "emit=obj without -o no longer writes object to stdout")

        # A failing emit must not clobber an existing target.
        bad = write(tmp / "bad.lore", BAD)
        keep = tmp / "keep.ir"
        keep.write_text("sentinel\n", encoding="utf-8")
        res = run([LANG, "build", "--emit=ir", bad, "-o", keep], tmp)
        check(res.returncode == 1,
              f"bad emit expected rc 1, got {res.returncode}")
        check(keep.read_text(encoding="utf-8") == "sentinel\n",
              "failed emit clobbered existing output")

        # Missing output directory is an I/O failure (exit 2).
        res = run([LANG, "build", "--emit=ir", src, "-o",
                   tmp / "missing" / "x.ir"], tmp)
        check(res.returncode == 2,
              f"emit to missing directory expected rc 2, got {res.returncode}")

        # --min-size reaches IR emit.
        msrc = write(tmp / "min.lore", MIN_PROGRAM)
        base_ir = tmp / "base.ir"
        min_ir = tmp / "min.ir"
        res = run([LANG, "build", "--emit=ir", "-O1", msrc, "-o", base_ir], tmp)
        check(res.returncode == 0, f"baseline IR emit failed: {res.stderr}")
        res = run([LANG, "build", "--emit=ir", "-O1", "--min-size", msrc,
                   "-o", min_ir], tmp)
        check(res.returncode == 0, f"min-size IR emit failed: {res.stderr}")
        base_text = base_ir.read_text(encoding="utf-8")
        min_text = min_ir.read_text(encoding="utf-8")
        check("dead" in base_text, "baseline IR unexpectedly missing dead")
        check("dead" not in min_text,
              "--min-size did not reach --emit=ir (dead global kept)")
        check(len(min_text) < len(base_text),
              "--min-size did not shrink emitted IR")
        check_no_temp_files(tmp)


def test_fast_emit_targets() -> None:
    with tempfile.TemporaryDirectory(prefix="lang-cli-fast-emit-") as td:
        tmp = Path(td)
        src = write(tmp / "hello.lore", HELLO)

        # Deterministic asm and obj outputs installed atomically at 0644.
        for emit, magic in (("asm", None), ("obj", b"\x7fELF")):
            out1 = tmp / f"fast1.{emit}"
            out2 = tmp / f"fast2.{emit}"
            for out in (out1, out2):
                res = run([LANG, "build", "--backend=fast",
                           f"--emit={emit}", src, "-o", out], tmp)
                check(res.returncode == 0 and res.stdout == "",
                      f"fast emit={emit} -o failed: rc={res.returncode} "
                      f"out={res.stdout!r} err={res.stderr!r}")
                check(out.exists(),
                      f"fast emit={emit} did not create output")
                check(stat.S_IMODE(out.stat().st_mode) == 0o644,
                      f"fast emit={emit} output mode is not 0644")
            if out1.read_bytes() != out2.read_bytes():
                fail(f"fast emit={emit} output is not deterministic")
            if magic is not None:
                check(out1.read_bytes()[:4] == magic,
                      "fast emit=obj output is not ELF")

        asm = (tmp / "fast1.asm").read_text(encoding="utf-8")
        check(".text" in asm and "main:" in asm,
              "fast asm output missing content")

        # Emit without -o writes to stdout (binary for obj, text for asm).
        res_s = subprocess.run(
            [str(LANG), "build", "--backend=fast", "--emit=asm", str(src)],
            cwd=str(tmp), stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            timeout=90,
        )
        check(res_s.returncode == 0 and
              res_s.stdout == (tmp / "fast1.asm").read_bytes(),
              f"fast emit=asm stdout mismatch: rc={res_s.returncode} "
              f"err={res_s.stderr!r}")
        res_o = subprocess.run(
            [str(LANG), "build", "--backend=fast", "--emit=obj", str(src)],
            cwd=str(tmp), stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            timeout=90,
        )
        check(res_o.returncode == 0 and
              res_o.stdout == (tmp / "fast1.obj").read_bytes(),
              f"fast emit=obj stdout mismatch: rc={res_o.returncode} "
              f"err={res_o.stderr!r}")

        # Object is ET_REL and round-trips through `lang link`.
        hdr = run(["readelf", "-h", tmp / "fast1.obj"], tmp)
        check("REL (Relocatable file)" in hdr.stdout, hdr.stdout)
        linked = tmp / "fast_linked"
        res = run([LANG, "link", "-o", linked, tmp / "fast1.obj"], tmp)
        check(res.returncode == 0, f"lang link fast obj failed: {res.stderr}")
        exe = run([linked], tmp)
        check(exe.returncode == 0 and exe.stdout == "ok\n",
              f"linked fast obj failed: rc={exe.returncode} "
              f"out={exe.stdout!r} err={exe.stderr!r}")

        # Fast --emit=ir / --emit=elf / --emit=pie are supported too.
        ir_out = tmp / "fast.ir"
        res = run([LANG, "build", "--backend=fast", "--emit=ir", src,
                   "-o", ir_out], tmp)
        check(res.returncode == 0 and ir_out.read_text().startswith("ir v1"),
              f"fast emit=ir failed: rc={res.returncode} err={res.stderr!r}")
        arm_ir = tmp / "arm.ir"
        res = run([LANG, "build", "--backend=arm64", "--emit=ir", src,
                   "-o", arm_ir], tmp)
        check(res.returncode == 0 and arm_ir.read_text().startswith("ir v1"),
              f"arm64 emit=ir failed: rc={res.returncode} err={res.stderr!r}")
        for emit, want_type in (("elf", "EXEC"), ("pie", "DYN")):
            out = tmp / f"fast.{emit}"
            res = run([LANG, "build", "--backend=fast", f"--emit={emit}",
                       src, "-o", out], tmp)
            check(res.returncode == 0,
                  f"fast emit={emit} failed: rc={res.returncode} "
                  f"err={res.stderr!r}")
            hdr = run(["readelf", "-h", out], tmp)
            check(want_type in hdr.stdout, hdr.stdout)
            ran = run([out], tmp)
            check(ran.returncode == 0 and ran.stdout == "ok\n",
                  f"fast emit={emit} output failed: rc={ran.returncode} "
                  f"out={ran.stdout!r} err={ran.stderr!r}")
            check(stat.S_IMODE(out.stat().st_mode) == 0o755,
                  f"fast emit={emit} output mode is not 0755")
        qemu = (shutil.which("qemu-aarch64-static") or
                shutil.which("qemu-aarch64"))
        for emit, want_type in (("elf", "EXEC"), ("pie", "DYN")):
            out = tmp / f"arm64.{emit}"
            res = run([LANG, "build", "--backend=arm64", f"--emit={emit}",
                       src, "-o", out], tmp)
            check(res.returncode == 0,
                  f"arm64 emit={emit} failed: rc={res.returncode} "
                  f"err={res.stderr!r}")
            hdr = run(["readelf", "-h", out], tmp)
            check(want_type in hdr.stdout and "AArch64" in hdr.stdout,
                  hdr.stdout)
            if qemu:
                ran = run([qemu, out], tmp)
                check(ran.returncode == 0 and ran.stdout == "ok\n",
                      f"arm64 emit={emit} run failed: rc={ran.returncode} "
                      f"out={ran.stdout!r} err={ran.stderr!r}")
        check_no_temp_files(tmp)


def test_flag_combinations() -> None:
    with tempfile.TemporaryDirectory(prefix="lang-cli-flags-") as td:
        tmp = Path(td)
        src = write(tmp / "hello.lore", HELLO)

        llvm_only = [
            "--lto",
            "--pgo=generate",
            "--autofdo=sample.prof",
            "--bolt",
            "--llvm-report",
            "--keep-temps",
            "--target=aarch64",
            "--llvm-target=x86_64",
        ]
        for flag in llvm_only:
            res = run([LANG, "build", flag, src, "-o", tmp / "x"], tmp)
            check(res.returncode == 2,
                  f"{flag} without --backend=llvm expected rc 2, got "
                  f"{res.returncode}: {res.stderr}")
            check("--backend=llvm" in res.stderr and flag.split("=")[0] in
                  res.stderr,
                  f"{flag} diagnostic unclear: {res.stderr!r}")
            check(not (tmp / "x").exists(),
                  f"{flag} created an output despite rejection")

        dependency_flags = [
            ("--bolt-profile=bolt.prof", "requires --bolt"),
            ("--pgo-profile=profile.profdata", "requires --pgo=generate"),
            ("--pgo-train", "requires --pgo=generate"),
            ("--pgo-runs=3", "requires --pgo=generate"),
            ("--pgo=use", "requires --pgo-profile"),
        ]
        for flag, needle in dependency_flags:
            res = run([LANG, "build", flag, src, "-o", tmp / "x"], tmp)
            check(res.returncode == 2,
                  f"{flag} expected rc 2, got {res.returncode}: {res.stderr}")
            check(needle in res.stderr and flag.split("=")[0] in res.stderr,
                  f"{flag} diagnostic unclear: {res.stderr!r}")
            check(not (tmp / "x").exists(),
                  f"{flag} created an output despite rejection")

        backend_cases = [
            (["--backend=llvm", "--pgo-train"], "requires --pgo=generate"),
            (["--backend=llvm", "--pgo-runs=3"], "requires --pgo=generate"),
            (["--backend=llvm", "--pgo=generate", "--pgo-runs=0"],
             "must be an integer >= 1"),
            (["--backend=llvm", "--pgo=generate", "--pgo-runs=abc"],
             "must be an integer >= 1"),
            (["--backend=llvm", "--pgo=generate",
              "--pgo-runs=999999999999999999999"],
             "must be an integer >= 1"),
            (["--backend=llvm", "--pgo-profile=p"], "requires --pgo=generate"),
            (["--backend=llvm", "--pgo=use"], "requires --pgo-profile"),
            (["--backend=llvm", "--bolt-profile=p"], "requires --bolt"),
            (["--backend=direct", "--bolt-profile=p", "--bolt"],
             "only supported with --backend=llvm"),
            (["--backend=direct", "--pgo=use", "--pgo-profile=p"],
             "only supported with --backend=llvm"),
            (["--backend=llvm", "--target=riscv"], "unknown target"),
            (["--backend=llvm", "--llvm-target=bogus"], "unknown target"),
            (["--backend=llvm", "--emit=pie"],
             "not supported with --backend=llvm"),
            (["--backend=llvm", "--emit=ir", "--lto"],
             "not supported with --backend=llvm --emit=ir"),
            (["--backend=llvm", "--emit=ir", "--pgo=generate"],
             "not supported with --backend=llvm --emit=ir"),
            (["--backend=llvm", "--emit=ir", "--autofdo=sample.prof"],
             "not supported with --backend=llvm --emit=ir"),
            (["--backend=llvm", "--emit=ir", "--bolt"],
             "not supported with --backend=llvm --emit=ir"),
            (["--backend=bogus"], "unknown backend"),
            (["--emit=bogus"], "unknown --emit target"),
        ]
        for flags, needle in backend_cases:
            res = run([LANG, "build", *flags, src], tmp)
            check(res.returncode == 2,
                  f"{flags!r}: expected rc 2, got {res.returncode}: "
                  f"{res.stderr}")
            check(needle in res.stderr,
                  f"{flags!r}: expected {needle!r} in stderr, got "
                  f"{res.stderr!r}")

        res = run([LANG, "build", "--min-size"], tmp)
        check(res.returncode == 2 and "missing input file" in res.stderr,
              f"missing input expected rc 2, got {res.returncode}: "
              f"{res.stderr}")

        missing_value_cases = [
            [LANG, "build", src, "-o"],
            [LANG, "build", "--backend"],
            [LANG, "build", "--emit"],
            [LANG, "build", "--pgo-profile"],
            [LANG, "build", "--pgo-runs"],
            [LANG, "build", "--autofdo"],
            [LANG, "build", "--bolt-profile"],
            [LANG, "build", "--target"],
            [LANG, "build", "--llvm-target"],
        ]
        for args in missing_value_cases:
            res = run(args, tmp)
            check(res.returncode == 2,
                  f"{args!r}: expected rc 2, got {res.returncode}: "
                  f"{res.stderr}")
            check("requires" in res.stderr,
                  f"{args!r}: expected missing-value diagnostic, got "
                  f"{res.stderr!r}")

        # Explicit direct backend still supports every emit target.
        for emit in ("ir", "asm", "obj", "elf"):
            out = tmp / f"d.{emit}"
            res = run([LANG, "build", "--backend=direct", f"--emit={emit}",
                       src, "-o", out], tmp)
            check(res.returncode == 0,
                  f"direct --emit={emit} failed: {res.stderr}")
            check(out.exists(), f"direct --emit={emit} did not create output")

        res = run([LANG, "help"], tmp)
        check(res.returncode == 0 and "--pgo-runs=N" in res.stdout,
              "build help does not document --pgo-runs=N")
        check("--target=x86_64|aarch64" in res.stdout,
              "build help does not document --target=x86_64|aarch64")


def test_llvm_target_build() -> None:
    with tempfile.TemporaryDirectory(prefix="lang-cli-llvm-target-") as td:
        tmp = Path(td)
        src = write(tmp / "hello.lore", HELLO)
        clang = shutil.which("clang")

        # Invalid target forms are rejected before compilation.
        for flag in ("--target=aarch64e", "--llvm-target=arm64"):
            res = run([LANG, "build", "--backend=llvm", flag, src,
                       "-o", tmp / "bad"], tmp)
            check(res.returncode == 2,
                  f"{flag}: expected rc 2, got {res.returncode}: {res.stderr}")
            check("unknown target" in res.stderr,
                  f"{flag}: diagnostic unclear: {res.stderr!r}")
            check(not (tmp / "bad").exists(),
                  f"{flag}: created an output despite rejection")

        if clang is None:
            print("skip: real LLVM x86_64/aarch64 target builds (clang missing)")
            return

        # Explicit x86_64 preserves the default native build behavior.
        out_x86 = tmp / "hello_x86_target"
        res = run([LANG, "build", "--backend=llvm", "--target=x86_64", src,
                   "-o", out_x86], tmp)
        check(res.returncode == 0,
              f"explicit --target=x86_64 build failed: {res.stderr}")
        exe = run([out_x86], tmp)
        check(exe.returncode == 0 and exe.stdout == "ok\n",
              f"x86_64 target executable failed: "
              f"rc={exe.returncode} out={exe.stdout!r} err={exe.stderr!r}")

        out_alias = tmp / "hello_x86_alias"
        res = run([LANG, "build", "--backend=llvm", "--llvm-target", "x86_64",
                   src, "-o", out_alias], tmp)
        check(res.returncode == 0,
              f"--llvm-target x86_64 build failed: {res.stderr}")
        check(out_alias.read_bytes() == out_x86.read_bytes(),
              "--llvm-target x86_64 output differs from --target=x86_64")

        # LLVM object and assembly outputs (no link step).
        for emit in ("obj", "asm"):
            out = tmp / f"hello_llvm.{emit}"
            res = run([LANG, "build", "--backend=llvm", f"--emit={emit}",
                       src, "-o", out], tmp)
            check(res.returncode == 0,
                  f"llvm --emit={emit} failed: {res.stderr}")
            check(out.exists() and
                  stat.S_IMODE(out.stat().st_mode) == 0o644,
                  f"llvm --emit={emit} output missing or wrong mode")
            if emit == "obj":
                check(out.read_bytes()[:4] == b"\x7fELF",
                      "llvm --emit=obj is not ELF")
                hdr = run(["readelf", "-h", out], tmp)
                check("REL (Relocatable file)" in hdr.stdout, hdr.stdout)
            else:
                text = out.read_text(encoding="utf-8", errors="replace")
                check(".text" in text and "main:" in text,
                      "llvm --emit=asm missing text/main")
        # LLVM textual IR output: deterministic LLVM IR, no tool invocation.
        llvm_ir = tmp / "llvm.ir"
        res = run([LANG, "build", "--backend=llvm", "--emit=ir", src,
                   "-o", llvm_ir], tmp)
        check(res.returncode == 0,
              f"llvm --emit=ir failed: rc={res.returncode} "
              f"err={res.stderr!r}")
        check(llvm_ir.exists() and
              stat.S_IMODE(llvm_ir.stat().st_mode) == 0o644,
              "llvm --emit=ir output missing or wrong mode")
        llvm_ir_text = llvm_ir.read_text(encoding="utf-8", errors="replace")
        check(llvm_ir_text.startswith("; Generated by the Lang LLVM backend."),
              f"llvm --emit=ir is not LLVM IR: {llvm_ir_text[:60]!r}")
        check("define i32 @main()" in llvm_ir_text and
              "!llvm.dbg.cu" in llvm_ir_text,
              "llvm --emit=ir missing main wrapper or debug metadata")
        llvm_ir2 = tmp / "llvm2.ir"
        run([LANG, "build", "--backend=llvm", "--emit=ir", src,
             "-o", llvm_ir2], tmp)
        check(llvm_ir.read_bytes() == llvm_ir2.read_bytes(),
              "llvm --emit=ir is not deterministic")
        # Lang IR emission (no LLVM backend) stays separate.
        lang_ir = tmp / "lang.ir"
        res = run([LANG, "build", "--emit=ir", src, "-o", lang_ir], tmp)
        check(res.returncode == 0 and
              lang_ir.read_text(encoding="utf-8",
                                errors="replace").startswith("ir v1"),
              "Lang IR emission regressed")

        # Multiple Lang source inputs link through the LLVM pipeline: one
        # module has main, the other is a library module. Output is runnable
        # and deterministic across runs.
        lib_src = write(tmp / "hello_lib.lore",
                        "fn helper(x: i32) -> i32 {\n"
                        "  if x > 0 { return x; }\n"
                        "  return 0;\n"
                        "}\n")
        multi1 = tmp / "multi_hello"
        multi2 = tmp / "multi_hello2"
        for out in (multi1, multi2):
            res = run([LANG, "build", "--backend=llvm", "-O2", src,
                       lib_src, "-o", out], tmp)
            check(res.returncode == 0,
                  f"multi-source LLVM build failed: {res.stderr}")
        exe = run([multi1], tmp)
        check(exe.returncode == 0 and exe.stdout == "ok\n",
              f"multi-source executable failed: rc={exe.returncode} "
              f"out={exe.stdout!r} err={exe.stderr!r}")
        check(multi1.read_bytes() == multi2.read_bytes(),
              "multi-source LLVM executable is not deterministic")

        # AArch64 object output needs no AArch64 linker and targets AArch64.
        arm_obj = tmp / "hello_arm64.o"
        res = run([LANG, "build", "--backend=llvm", "--target=aarch64",
                   "--emit=obj", src, "-o", arm_obj], tmp)
        check(res.returncode == 0,
              f"aarch64 --emit=obj failed: {res.stderr}")
        hdr = run(["readelf", "-h", arm_obj], tmp)
        check("AArch64" in hdr.stdout,
              f"aarch64 object not AArch64: {hdr.stdout}")

        lld = find_aarch64_lld()
        if lld is None:
            print("skip: real AArch64 CLI target build (no AArch64 linker/lld; "
                  "install lld or set LANG_LLVM_LLD)")
            return
        env = os.environ.copy()
        env.pop("LANG_LLVM_RUNTIME", None)
        env["LANG_LLVM_LLD"] = lld
        out_arm1 = tmp / "hello_arm64_1"
        res = run([LANG, "build", "--backend=llvm", "--target=aarch64", src,
                   "-o", out_arm1], tmp, env=env)
        check(res.returncode == 0,
              f"--target=aarch64 build failed: {res.stderr}")
        readelf = shutil.which("readelf") or shutil.which("llvm-readelf")
        check(readelf is not None, "readelf not found")
        hdr = run([readelf, "-h", out_arm1], tmp)
        check(hdr.returncode == 0, f"readelf -h failed: {hdr.stderr}")
        check(re.search(r"Machine:\s+AArch64", hdr.stdout) is not None,
              f"readelf -h missing AArch64 machine: {hdr.stdout}")
        check(re.search(r"Type:\s+EXEC", hdr.stdout) is not None,
              f"readelf -h expected EXEC type: {hdr.stdout}")
        segs = run([readelf, "-l", out_arm1], tmp)
        check(segs.returncode == 0, f"readelf -l failed: {segs.stderr}")
        check("INTERP" not in segs.stdout and "DYNAMIC" not in segs.stdout,
              f"AArch64 build is not freestanding static: {segs.stdout}")

        out_arm2 = tmp / "hello_arm64_2"
        res = run([LANG, "build", "--backend=llvm", "--target", "aarch64",
                   src, "-o", out_arm2], tmp, env=env)
        check(res.returncode == 0,
              f"second --target aarch64 build failed: {res.stderr}")
        check(out_arm1.read_bytes() == out_arm2.read_bytes(),
              "AArch64 CLI builds are not byte-identical across runs")

        qemu = find_aarch64_qemu()
        if qemu is None:
            print("skip: AArch64 CLI execution (qemu-aarch64(-static) missing; "
                  "readelf/determinism checks passed)")
            return
        exe = subprocess.run(
            qemu + [str(out_arm1)],
            cwd=str(tmp),
            text=True,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            timeout=60,
        )
        check(exe.returncode == 0,
              f"AArch64 CLI executable under qemu exited {exe.returncode}: "
              f"{exe.stderr!r}")
        check(exe.stdout == "ok\n",
              f"AArch64 CLI executable stdout {exe.stdout!r} != 'ok\\n'")


def test_exec_failure_reporting() -> None:
    with tempfile.TemporaryDirectory(prefix="lang-cli-exec-") as td:
        tmp = Path(td)
        empty_path = tmp / "empty-bin"
        empty_path.mkdir()
        env = os.environ.copy()
        env["PATH"] = str(empty_path)

        # Missing python3 on PATH reports exec failure via the CLOEXEC pipe,
        # not an ambiguous exit code 127. Run from ROOT so the scripts exist.
        for cmd, script in (
            (["test"], "scripts/run_conformance.py"),
            (["bench"], "benchmarks/scale/scale_gate.py"),
        ):
            res = run([LANG, *cmd], ROOT, env=env)
            check(res.returncode == 2,
                  f"{cmd} with missing python3 expected rc 2, got "
                  f"{res.returncode}: {res.stderr}")
            check("cannot execute delegate program" in res.stderr and
                  script in res.stderr,
                  f"{cmd} exec diagnostic unclear: {res.stderr!r}")
            check("No such file or directory" in res.stderr,
                  f"{cmd} exec diagnostic missing errno text: {res.stderr!r}")

        # Missing delegate script is reported clearly before spawning.
        for cmd, script in (
            (["test"], "scripts/run_conformance.py"),
            (["bench"], "benchmarks/scale/scale_gate.py"),
        ):
            res = run([LANG, *cmd], tmp)
            check(res.returncode == 2,
                  f"{cmd} missing script expected rc 2, got "
                  f"{res.returncode}: {res.stderr}")
            check("delegate script" in res.stderr and script in res.stderr,
                  f"{cmd} missing-script diagnostic unclear: {res.stderr!r}")
            check("No such file or directory" in res.stderr,
                  f"{cmd} missing-script diagnostic lacks errno: {res.stderr!r}")

        # Non-executable python3 on PATH reports EACCES, not an exit-127 lie.
        noexec_bin = tmp / "noexec-bin"
        noexec_bin.mkdir()
        fake_python = noexec_bin / "python3"
        fake_python.write_text("#!/bin/sh\nexit 0\n", encoding="utf-8")
        fake_python.chmod(0o644)
        env2 = os.environ.copy()
        env2["PATH"] = str(noexec_bin)
        res = run([LANG, "test"], ROOT, env=env2)
        check(res.returncode == 2,
              f"noexec python3 expected rc 2, got {res.returncode}: "
              f"{res.stderr}")
        check("cannot execute delegate program" in res.stderr and
              "scripts/run_conformance.py" in res.stderr,
              f"noexec diagnostic unclear: {res.stderr!r}")
        check("Permission denied" in res.stderr or
              "not executable" in res.stderr,
              f"noexec diagnostic missing permission detail: {res.stderr!r}")


def test_stdout_failure() -> None:
    if not Path("/dev/full").exists():
        print("skip: /dev/full not available")
        return
    with tempfile.TemporaryDirectory(prefix="lang-cli-stdout-") as td:
        tmp = Path(td)
        src = write(tmp / "hello.lore", HELLO)
        bad = write(tmp / "bad.lore", BAD)

        for emit in ("ir", "asm", "obj", "elf"):
            res = run_to_dev_full(
                [LANG, "build", f"--emit={emit}", src], tmp)
            check(res.returncode != 0,
                  f"--emit={emit} to /dev/full returned 0")
            check(b"error" in res.stderr.lower(),
                  f"--emit={emit} to /dev/full printed no diagnostic: "
                  f"{res.stderr!r}")
        for emit in ("asm", "obj"):
            res = run_to_dev_full(
                [LANG, "build", "--backend=fast", f"--emit={emit}", src],
                tmp)
            check(res.returncode != 0,
                  f"fast --emit={emit} to /dev/full returned 0")
            check(b"error" in res.stderr.lower(),
                  f"fast --emit={emit} to /dev/full printed no diagnostic: "
                  f"{res.stderr!r}")

        res = run_to_dev_full([LANG, "build", "--json", bad], tmp)
        check(res.returncode != 0,
              "--json compile diagnostic to /dev/full returned 0")
        check(b"stdout" in res.stderr.lower() or
              b"error" in res.stderr.lower(),
              f"JSON diagnostic stdout failure had no stderr message: "
              f"{res.stderr!r}")

        # Link JSON diagnostics also detect stdout failure.
        res = run_to_dev_full(
            [LANG, "link", "--json", tmp / "missing.o"], tmp)
        check(res.returncode != 0,
              "link --json diagnostic to /dev/full returned 0")
        check(b"stdout" in res.stderr.lower() or
              b"error" in res.stderr.lower(),
              f"link JSON stdout failure had no stderr message: "
              f"{res.stderr!r}")

        res = run_to_dev_full([LANG, "version", "--json"], tmp)
        check(res.returncode != 0,
              "version --json to /dev/full returned 0")
        res = run_to_dev_full([LANG, "qe-demo", "--json"], tmp)
        check(res.returncode != 0,
              "qe-demo --json to /dev/full returned 0")


def test_contract_runtime_cli() -> None:
    with tempfile.TemporaryDirectory(prefix="lang-cli-contract-") as td:
        tmp = Path(td)
        src = write(tmp / "contract.lore", CONTRACT_TRAP)
        check_res = run([LANG, "check", src], tmp)
        check(check_res.returncode == 0,
              f"contract fixture rejected by check: {check_res.stderr}")
        out = tmp / "contract"
        b = run([LANG, "build", src, "-o", out], tmp)
        check(b.returncode == 0, f"contract build failed: {b.stderr}")
        r = run([out], tmp)
        check(r.returncode == 101 and "R0004" in r.stderr,
              f"contract trap mismatch: rc={r.returncode} err={r.stderr!r}")


def test_module_import_cli() -> None:
    with tempfile.TemporaryDirectory(prefix="lang-cli-imports-") as td:
        tmp = Path(td)
        write(tmp / "shared.lore",
              "pub fn base() -> i32 { return 6; }\n"
              "fn hidden() -> i32 { return 1; }\n")
        write(tmp / "mid.lore", "pub use shared::*;\n")
        sub = tmp / "sub"
        sub.mkdir()
        write(sub / "main.lore",
              "import super::mid;\n"
              "import self::super::shared as s;\n"
              "fn main() -> i32 {\n"
              "  print_i32(mid::base() + s::base());\n"
              "  print_nl();\n"
              "  return 0;\n"
              "}\n")
        main_src = sub / "main.lore"
        chk = run([LANG, "check", main_src, "--json"], tmp)
        check(chk.returncode == 0,
              f"module import check failed: {chk.stdout}{chk.stderr}")
        out = tmp / "imports_bin"
        bld = run([LANG, "build", main_src, "-o", out], tmp)
        check(bld.returncode == 0,
              f"module import build failed: {bld.stdout}{bld.stderr}")
        res = run([out], tmp)
        check(res.returncode == 0 and res.stdout == "12\n",
              f"module import program output mismatch: rc={res.returncode} "
              f"out={res.stdout!r} err={res.stderr!r}")

        priv = write(sub / "priv.lore",
                     "import super::shared;\n"
                     "fn main() -> i32 { return shared::hidden(); }\n")
        pcheck = run([LANG, "check", priv, "--json"], tmp)
        check(pcheck.returncode == 1 and '"code":"E0371"' in pcheck.stdout,
              f"private import did not report E0371: {pcheck.stdout}")

        missing = write(sub / "missing.lore",
                        "import self::does_not_exist;\n"
                        "fn main() -> i32 { return 0; }\n")
        mcheck = run([LANG, "check", missing, "--json"], tmp)
        check(mcheck.returncode == 1 and '"code":"E0341"' in mcheck.stdout,
              f"missing self import did not report E0341: {mcheck.stdout}")


TEST_DECLS = """\
test "passes" {
    assert(1 + 1 == 2);
}
test "bool passes" () -> bool {
    return 3 > 2;
}
@skip test "skipped" {
    assert(false);
}
"""

TEST_DECLS_FAIL = """\
test "bool fails" () -> bool { return false; }
@ignore test "ignored" { assert(false); }
"""

TEST_DECLS_TRAP = """\
test "bounds" {
    i32[2] a = [1, 2];
    print_i32(a[5]);
}
"""


def test_in_language_test_cli() -> None:
    with tempfile.TemporaryDirectory(prefix="lang-cli-test-decl-") as td:
        tmp = Path(td)
        ok_src = write(tmp / "tests.lore", TEST_DECLS)

        for mode in ([], ["--native"]):
            res = run([LANG, "test", *mode, ok_src], tmp)
            check(res.returncode == 0,
                  f"test {mode} ok fixture failed rc={res.returncode}: "
                  f"{res.stdout}{res.stderr}")
            check("passes" in res.stdout and "skipped" in res.stdout,
                  f"test {mode} output missing test names: {res.stdout!r}")
            check("2 passed, 0 failed, 1 skipped" in res.stdout,
                  f"test {mode} summary mismatch: {res.stdout!r}")

            jres = run([LANG, "test", "--json", *mode, ok_src], tmp)
            check(jres.returncode == 0,
                  f"test --json {mode} failed: {jres.stderr}")
            doc = json.loads(jres.stdout)
            check(doc.get("schema_version") == 1 and
                  doc.get("command") == "test",
                  f"test --json header mismatch: {doc}")
            check(doc.get("passed") == 2 and doc.get("failed") == 0 and
                  doc.get("skipped") == 1,
                  f"test --json counts mismatch: {doc}")
            statuses = [r["status"] for r in doc.get("results", [])]
            check(statuses == ["pass", "pass", "skip"],
                  f"test --json statuses mismatch: {statuses}")

        fres = run([LANG, "test", "--filter", "bool", ok_src], tmp)
        check(fres.returncode == 0 and
              "1 passed, 0 failed, 0 skipped" in fres.stdout,
              f"test --filter mismatch: {fres.stdout}{fres.stderr}")

        fail_src = write(tmp / "fail.lore", TEST_DECLS_FAIL)
        for mode in ([], ["--native"]):
            res = run([LANG, "test", *mode, fail_src], tmp)
            check(res.returncode == 1,
                  f"test {mode} fail fixture expected rc 1, got "
                  f"{res.returncode}: {res.stdout}{res.stderr}")
            check("FAIL" in res.stdout and "bool fails" in res.stdout,
                  f"test {mode} fail output mismatch: {res.stdout!r}")
            check("ignored" in res.stdout and "skip" in res.stdout,
                  f"test {mode} skipped test not reported: {res.stdout!r}")

        trap_src = write(tmp / "trap.lore", TEST_DECLS_TRAP)
        for mode in ([], ["--native"]):
            res = run([LANG, "test", *mode, trap_src], tmp)
            check(res.returncode == 101,
                  f"test {mode} trap fixture expected rc 101, got "
                  f"{res.returncode}: {res.stdout}{res.stderr}")
            check("TRAP" in res.stdout and "bounds" in res.stdout,
                  f"test {mode} trap output mismatch: {res.stdout!r}")


def test_test_selection_and_engine_cli() -> None:
    with tempfile.TemporaryDirectory(prefix="lang-cli-test-select-") as td:
        tmp = Path(td)
        lib = write(tmp / "lib.lore", "pub fn value() -> i32 { return 7; }\n")
        src = write(tmp / "tests.lore", """\
import lib;
test "uses lib" {
    assert(lib::value() > 0);
}
test "second" {
    assert(2 + 2 == 4);
}
""")
        cache = tmp / "cache"

        # Listing selected tests does not execute them.
        listed = run([LANG, "test", "--list", "--cache-dir", cache, src], tmp)
        check(listed.returncode == 0,
              f"test --list failed: {listed.stdout}{listed.stderr}")
        lines = [ln for ln in listed.stdout.splitlines() if ln]
        check(len(lines) == 2 and any("uses lib" in ln for ln in lines) and
              any("second" in ln for ln in lines),
              f"test --list output mismatch: {listed.stdout!r}")
        jlist = run([LANG, "test", "--list", "--json", "--cache-dir", cache,
                     src], tmp)
        check(jlist.returncode == 0,
              f"test --list --json failed: {jlist.stdout}{jlist.stderr}")
        doc = json.loads(jlist.stdout)
        check(doc.get("list") is True and len(doc.get("tests", [])) == 2,
              f"test --list --json shape mismatch: {doc}")
        check(all(len(t.get("digest", "")) == 64 and t.get("changed") is True
                  for t in doc.get("tests", [])),
              f"test --list --json digests mismatch: {doc}")

        # Engine flag aliases and validation.
        for flag in ("--engine=vm", "--engine=native"):
            res = run([LANG, "test", flag, src], tmp)
            check(res.returncode == 0 and
                  "2 passed, 0 failed, 0 skipped" in res.stdout,
                  f"test {flag} failed: {res.stdout}{res.stderr}")
        bad_engine = run([LANG, "test", "--engine=bogus", src], tmp)
        check(bad_engine.returncode == 2,
              f"invalid --engine expected rc 2, got {bad_engine.returncode}")

        # First --changed run executes and records receipts; repeat is cached.
        first = run([LANG, "test", "--changed", "--json", "--cache-dir", cache,
                     src], tmp)
        check(first.returncode == 0,
              f"test --changed first run failed: {first.stdout}{first.stderr}")
        fdoc = json.loads(first.stdout)
        check(fdoc.get("passed") == 2 and fdoc.get("cached") == 0,
              f"test --changed first counts mismatch: {fdoc}")
        second = run([LANG, "test", "--changed", "--json", "--cache-dir", cache,
                      src], tmp)
        check(second.returncode == 0,
              f"test --changed repeat failed: {second.stdout}{second.stderr}")
        sdoc = json.loads(second.stdout)
        check(sdoc.get("passed") == 0 and sdoc.get("failed") == 0 and
              sdoc.get("cached") == 2 and sdoc.get("results") == [],
              f"test --changed repeat did not use cache: {sdoc}")
        text_cached = run([LANG, "test", "--changed", "--cache-dir", cache,
                           src], tmp)
        check(text_cached.returncode == 0 and
              "2 cached" in text_cached.stdout and
              "0 passed" in text_cached.stdout,
              f"test --changed cached text mismatch: "
              f"{text_cached.stdout!r}")

        # Editing one test only invalidates that test's receipt.
        write(src, """\
import lib;
test "uses lib" {
    assert(lib::value() > 0);
    assert(1 + 1 == 2);
}
test "second" {
    assert(2 + 2 == 4);
}
""")
        one_edit = run([LANG, "test", "--changed", "--json", "--cache-dir",
                        cache, src], tmp)
        check(one_edit.returncode == 0,
              f"test --changed after edit failed: "
              f"{one_edit.stdout}{one_edit.stderr}")
        edoc = json.loads(one_edit.stdout)
        names = [r["name"] for r in edoc.get("results", [])]
        check(edoc.get("passed") == 1 and edoc.get("cached") == 1 and
              names == ["uses lib"],
              f"single-test edit selection mismatch: {edoc}")

        # Editing an imported module invalidates dependent test receipts.
        write(lib, "pub fn value() -> i32 { return 8; }\n")
        imp_edit = run([LANG, "test", "--changed", "--json", "--cache-dir",
                        cache, src], tmp)
        check(imp_edit.returncode == 0,
              f"test --changed after import edit failed: "
              f"{imp_edit.stdout}{imp_edit.stderr}")
        idoc = json.loads(imp_edit.stdout)
        check(idoc.get("passed") == 2 and idoc.get("cached") == 0,
              f"import edit did not invalidate tests: {idoc}")

        # Engine is part of the receipt key.
        native_changed = run([LANG, "test", "--changed", "--engine=native",
                              "--json", "--cache-dir", cache, src], tmp)
        check(native_changed.returncode == 0,
              f"native changed run failed: "
              f"{native_changed.stdout}{native_changed.stderr}")
        ndoc = json.loads(native_changed.stdout)
        check(ndoc.get("mode") == "native" and ndoc.get("passed") == 2 and
              ndoc.get("cached") == 0,
              f"engine key separation mismatch: {ndoc}")

        # --all forces execution even when receipts exist; --all/--changed
        # are mutually exclusive.
        all_run = run([LANG, "test", "--all", "--json", "--cache-dir", cache,
                       src], tmp)
        check(all_run.returncode == 0,
              f"test --all failed: {all_run.stdout}{all_run.stderr}")
        adoc = json.loads(all_run.stdout)
        check(adoc.get("passed") == 2 and adoc.get("cached") == 0,
              f"test --all did not execute: {adoc}")
        conflict = run([LANG, "test", "--changed", "--all", src], tmp)
        check(conflict.returncode == 2,
              f"--changed --all expected rc 2, got {conflict.returncode}")


LAYOUT_PROGRAM = """\
struct Inner { flag: bool, big: i64 }
struct Mixed { a: i32, b: i64, c: bool, d: str, inner: Inner }
enum Shape { Empty, Point(Mixed), Pair(i32, i64) }
enum FlagOpt { NoFlag, HasFlag(bool) }
enum NumOpt { NoNum, HasNum(i32) }
fn make(n: i32) -> Mixed {
  Inner q = Inner(true, 99i64);
  return Mixed(n, 123456789i64, false, "hi", q);
}
fn sum(m: Mixed) -> i64 {
  i64 r = m.b;
  if m.c { r = r + 1; }
  if m.inner.flag { r = r + m.inner.big; }
  return r;
}
fn main() -> i32 {
  Mixed m = make(7);
  print_i32(m.a); print_nl();
  print_i64(sum(m)); print_nl();
  m.a = m.a + 5;
  m.b = m.b - 89i64;
  m.c = true;
  print_i32(m.a); print_nl();
  print_i64(sum(m)); print_nl();
  view mut i32 pa = &mut m.a;
  *pa = 42;
  Inner iv = m.inner;
  iv.big = 5i64;
  m.inner = iv;
  print_i32(m.a); print_nl();
  print_i64(sum(m)); print_nl();
  Mixed[2] arr = [make(1), make(2)];
  for i in [0, 1] {
    Mixed tmp = arr[i];
    tmp.a = tmp.a + 10;
    arr[i] = tmp;
    print_i32(arr[i].a); print_nl();
  }
  Shape s = Shape::Point(m);
  match s {
    Shape::Empty => { print_i32(-1); print_nl(); }
    Shape::Point => { print_str("point"); print_nl(); }
    Shape::Pair => { print_i32(-2); print_nl(); }
  }
  FlagOpt fo = FlagOpt::HasFlag(true);
  match fo {
    FlagOpt::NoFlag => { print_i32(-4); print_nl(); }
    FlagOpt::HasFlag(v) => { if v { print_i32(77); print_nl(); } else { print_i32(-5); print_nl(); } }
  }
  NumOpt no = NumOpt::HasNum(-1234);
  match no {
    NumOpt::NoNum => { print_i32(-6); print_nl(); }
    NumOpt::HasNum(v) => { print_i32(v); print_nl(); }
  }
  i32[3] ns = [-5, 7, -9];
  ns[1] = ns[0] + ns[2] + 3;
  print_i32(ns[1]); print_nl();
  bool[3] flags = [true, false, true];
  flags[1] = flags[0] && !flags[2];
  print_bool(flags[1]); print_bool(flags[0]); print_nl();
  return 0;
}
"""


def test_compact_layout_flag() -> None:
    with tempfile.TemporaryDirectory(prefix="lang-cli-layout-") as td:
        tmp = Path(td)
        src = write(tmp / "layout.lore", LAYOUT_PROGRAM)

        # CLI validation and VM reference semantics.
        bad = run([LANG, "build", "--layout=bogus", src], tmp)
        check(bad.returncode == 2, "invalid --layout should exit 2")
        bad_run = run([LANG, "run", "--layout=bogus", src], tmp)
        check(bad_run.returncode == 2, "invalid --layout for run should exit 2")
        vm = run([LANG, "run", "--layout=compact", src], tmp)
        check(vm.returncode == 0 and "-2" not in vm.stdout,
              f"VM layout reference failed: {vm.stdout}{vm.stderr}")
        vm_default = run([LANG, "run", src], tmp)
        check(vm.stdout == vm_default.stdout,
              "VM semantics must be independent of --layout")

        # Declaration mode is the default and compact mode changes IR layout
        # deterministically (struct field indices remapped, no dependence on
        # prior runs).
        decl_ir = run([LANG, "build", "-O0", "--emit=ir", src], tmp)
        check(decl_ir.returncode == 0, f"decl IR failed: {decl_ir.stderr}")
        decl_explicit = run([LANG, "build", "-O0", "--layout=decl",
                             "--emit=ir", src], tmp)
        check(decl_explicit.returncode == 0 and
              decl_explicit.stdout == decl_ir.stdout,
              "explicit --layout=decl must match default layout")
        compact_ir = run([LANG, "build", "-O0", "--layout=compact",
                          "--emit=ir", src], tmp)
        compact_ir2 = run([LANG, "build", "-O0", "--layout=compact",
                           "--emit=ir", src], tmp)
        check(compact_ir.returncode == 0,
              f"compact IR failed: {compact_ir.stderr}")
        check(compact_ir.stdout == compact_ir2.stdout,
              "compact layout IR must be deterministic")
        check(compact_ir.stdout != decl_ir.stdout,
              "compact layout must reorder/remap aggregate fields")

        # End-to-end byte-identical output across available native backends.
        backends = [
            ("direct", [LANG, "build", "-O0", "--layout=compact",
                        "--backend=direct", "-o", tmp / "d", src], [tmp / "d"]),
            ("fast", [LANG, "build", "-O0", "--layout=compact",
                      "--backend=fast", "-o", tmp / "f", src], [tmp / "f"]),
        ]
        qemu = find_aarch64_qemu()
        if qemu is not None:
            pie = tmp / "a.pie"
            backends.append((
                "arm64",
                [LANG, "build", "-O0", "--layout=compact",
                 "--backend=arm64", "--emit=pie", "-o", pie, src],
                qemu + [str(pie)],
            ))
        if shutil.which("clang") is not None:
            ll = tmp / "l"
            backends.append((
                "llvm",
                [LANG, "build", "-O0", "--layout=compact",
                 "--backend=llvm", "-o", ll, src],
                [ll],
            ))
        for name, build_cmd, exec_cmd in backends:
            b = run(build_cmd, tmp)
            check(b.returncode == 0 and not b.stderr,
                  f"{name} compact build failed: {b.stdout}{b.stderr}")
            r = run(exec_cmd, tmp)
            check(r.returncode == vm.returncode and r.stdout == vm.stdout,
                  f"{name} compact parity mismatch: "
                  f"vm={vm.stdout!r} got={r.stdout!r} err={r.stderr!r}")


def test_llvm_shared_output() -> None:
    if shutil.which("clang") is None:
        print("skip: real clang shared-library CLI test (clang not found)")
        return
    with tempfile.TemporaryDirectory(prefix="lang-cli-shared-") as td:
        tmp = Path(td)
        src = write(tmp / "libshared.lore", """\
fn foo(x: i32) -> i32 { return x + 1; }
fn main() -> i32 { return foo(4) - 5; }
""")
        lib1 = tmp / "liba.so"
        lib2 = tmp / "libb.so"
        b1 = run([LANG, "build", "-O0", "--backend=llvm", "--emit=shared",
                  "-o", lib1, src], tmp)
        check(b1.returncode == 0 and not b1.stderr,
              f"LLVM shared build failed: {b1.stdout}{b1.stderr}")
        data = lib1.read_bytes()
        check(data[:4] == b"\x7fELF", "shared output is not ELF")
        check(len(data) >= 18 and int.from_bytes(data[16:18], "little") == 3,
              "shared output is not ET_DYN")
        b2 = run([LANG, "build", "-O0", "--backend=llvm", "--emit=shared",
                  "-o", lib2, src], tmp)
        check(b2.returncode == 0 and lib2.read_bytes() == data,
              "LLVM shared output must be deterministic")
        import ctypes
        lib = ctypes.CDLL(str(lib1))
        fn = lib.lang_fn_0_foo
        fn.argtypes = [ctypes.c_int32]
        fn.restype = ctypes.c_int32
        check(fn(41) == 42, "shared library Lang function call failed")
        reject = run([LANG, "build", "--backend=direct", "--emit=shared",
                      "-o", tmp / "x", src], tmp)
        check(reject.returncode == 2 and "--emit=shared" in reject.stderr,
              "non-LLVM --emit=shared must be rejected")
        reject2 = run([LANG, "build", "-O0", "--backend=llvm",
                       "--emit=shared", "--bolt", "-o", tmp / "x", src], tmp)
        check(reject2.returncode == 2 and "BOLT" in reject2.stderr,
              "BOLT must be rejected for shared output")


def test_llvm_pgo_profile_aggregation() -> None:
    if shutil.which("clang") is None or shutil.which("llvm-profdata") is None:
        print("skip: real clang/llvm-profdata PGO aggregation test")
        return
    with tempfile.TemporaryDirectory(prefix="lang-cli-pgo-agg-") as td:
        tmp = Path(td)
        src = write(tmp / "pgo.lore", """\
fn fib(n: i32) -> i32 {
  if n < 2 { return n; }
  return fib(n - 1) + fib(n - 2);
}
fn main() -> i32 { print_i32(fib(8)); print_nl(); return 0; }
""")
        profs = []
        for i in range(2):
            prof = tmp / f"p{i}.profdata"
            inst = tmp / f"inst{i}"
            r = run([LANG, "build", "-O2", "--backend=llvm", "--pgo=generate",
                     f"--pgo-profile={prof}", "--pgo-train", "-o", inst, src],
                    tmp)
            check(r.returncode == 0 and prof.exists(),
                  f"PGO generate {i} failed: {r.stdout}{r.stderr}")
            profs.append(prof)
        out = tmp / "merged"
        r = run([LANG, "build", "-O2", "--backend=llvm", "--pgo=use",
                 f"--pgo-profile={profs[0]}", f"--pgo-profile={profs[1]}",
                 "-o", out, src], tmp)
        check(r.returncode == 0 and not r.stderr,
              f"merged PGO use failed: {r.stdout}{r.stderr}")
        rr = run([out], tmp)
        check(rr.returncode == 0 and rr.stdout == "21\n",
              f"merged PGO output mismatch: {rr.stdout!r}")
        bad = run([LANG, "build", "-O2", "--backend=llvm", "--pgo=use",
                   f"--pgo-profile={profs[0]}",
                   f"--pgo-profile={tmp / 'missing.profdata'}",
                   "-o", tmp / "bad", src], tmp)
        check(bad.returncode == 0 and "falling back" in bad.stderr,
              "missing extra profile should fall back cleanly")


def main() -> int:
    if not LANG.exists():
        fail(f"{LANG} not built; run `make -s all` first")

    tests = [
        test_source_overwrite_protection,
        test_emit_output_paths,
        test_fast_emit_targets,
        test_flag_combinations,
        test_llvm_target_build,
        test_exec_failure_reporting,
        test_stdout_failure,
        test_contract_runtime_cli,
        test_module_import_cli,
        test_in_language_test_cli,
        test_test_selection_and_engine_cli,
        test_compact_layout_flag,
        test_llvm_shared_output,
        test_llvm_pgo_profile_aggregation,
    ]
    for test in tests:
        test()
        print(f"PASS: {test.__name__}")
    print("build CLI tests: OK")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except AssertionError as exc:
        print(f"FAIL: {exc}", file=sys.stderr)
        raise SystemExit(1)
