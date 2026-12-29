#!/usr/bin/env python3
"""Native backend reproducibility tests (checklist #16).

Builds the same program twice and requires byte-identical output for:
  * direct backend assembly (`lang build --emit=asm`),
  * direct backend relocatable object (`lang build --emit=obj`),
  * direct backend freestanding ELF executable (`--emit=elf` and
    `lang build --backend=direct`),
  * LLVM backend executables (`lang build --backend=llvm`).

The direct emitters contain no timestamps, random names, absolute source
paths or host data by construction, so determinism is unconditional.

LLVM executables are produced by invoking clang (`CLANG` overrides the
toolchain binary) on the deterministic textual LLVM IR emitted by
`src/codegen/emit_llvm.c`.  The emitter uses a fixed `source_filename =
"lang"`, emits no debug info and no date/time data, and is deterministic for
identical inputs; therefore, for a fixed deterministic clang/linker and
environment, repeated builds are byte-identical.  Across toolchains or hosts,
linker build-ids, debug paths and compiler random seeds may differ.  The
canonical reproducibility flags for a clang/linker are:

    -frandom-seed=0
    -ffile-prefix-map=<repo-root>=.
    -fdebug-compilation-dir=.
    -Wl,--build-id=none

plus a deterministic environment (`LC_ALL=C`, `TZ=UTC`,
`SOURCE_DATE_EPOCH=0`, `ZERO_AR_DATE=1`).  Because `lang` does not expose a
separate clang-flags option, the test also exercises these flags through a
small `CLANG` wrapper script, which is the supported way to inject extra
toolchain flags while keeping `build/lang` unchanged.

Standard library only; requires `build/lang` (built by `make`) and clang for
the LLVM portion (the same requirement as tests/backend/test_direct.py).
Executable structural checks avoid requiring readelf/objdump.
"""
from __future__ import annotations

import os
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
LANG = ROOT / "build" / "lang"

PROGRAM = r"""const LIMIT: i32 = 3;
global total: i32 = 5;

struct Point {
  x: i32,
  y: i64,
}

enum Shape {
  Empty,
  Circle(i32),
  Rect(i32, i32),
}

fn fib(n: i32) -> i32 {
  if n < 2 { return n; }
  return fib(n - 1) + fib(n - 2);
}

fn code(s: Shape) -> i32 {
  match s {
    Shape::Empty => { return 0; }
    Shape::Circle => { return 1; }
    Shape::Rect => { return 2; }
  }
  return -1;
}

fn main() -> i32 {
  str s = str_concat("repro-", "test");
  print_str(s);
  print_nl();
  print_i32(fib(10) + LIMIT + total);
  print_nl();
  i32[4] a = [3, 1, 4, 1];
  a[2] = a[0] + a[1];
  i32 sum = 0;
  for v in a { sum += v; }
  print_i32(sum);
  print_nl();
  Point p = Point(7, -9i64);
  print_i64(p.y);
  print_nl();
  Shape c = Shape::Circle(1);
  Shape r = Shape::Rect(2, 3);
  print_i32(code(Shape::Empty) + code(c) + code(r));
  print_nl();
  return 3;
}
"""

EXPECTED_STDOUT = b"repro-test\n63\n9\n-9\n3\n"
EXPECTED_RC = 3

ET_REL = 1
ET_EXEC = 2
EM_X86_64 = 62

WRAPPER = r'''#!/usr/bin/env python3
import os
import sys

real = os.environ["LANG_REPRO_REAL_CLANG"]
root = os.environ["LANG_REPRO_ROOT"]
flags = [
    "-frandom-seed=0",
    f"-ffile-prefix-map={root}=.",
    "-fdebug-compilation-dir=.",
    "-Wl,--build-id=none",
]
os.execv(real, [real, *flags, *sys.argv[1:]])
'''


def fail(msg: str) -> None:
    raise AssertionError(msg)


def repro_env() -> dict[str, str]:
    env = os.environ.copy()
    env.update({
        "LC_ALL": "C",
        "LANG": "C",
        "TZ": "UTC",
        "SOURCE_DATE_EPOCH": "0",
        "ZERO_AR_DATE": "1",
    })
    return env


def run_raw(cmd: list[str], env: dict[str, str], cwd: Path | None = None):
    return subprocess.run([str(c) for c in cmd], cwd=str(cwd) if cwd else None,
                          env=env, stdout=subprocess.PIPE,
                          stderr=subprocess.PIPE, timeout=120)


def check_ok(result, what: str):
    if result.returncode != 0:
        fail(f"{what} failed rc={result.returncode}\n"
             f"stdout:\n{result.stdout.decode(errors='replace')}\n"
             f"stderr:\n{result.stderr.decode(errors='replace')}")
    return result


def parse_elf_header(data: bytes) -> tuple[int, int]:
    if len(data) < 64 or data[:4] != b"\x7fELF":
        fail("not an ELF file")
    if data[4] != 2 or data[5] != 1 or data[6] != 1:
        fail("expected ELF64 little-endian v1")
    e_type, e_machine = struct.unpack_from("<HH", data, 16)
    return e_type, e_machine


def emit(kind: str, source: Path, opt: int, env: dict[str, str]) -> bytes:
    result = check_ok(
        run_raw([LANG, "build", f"--emit={kind}", f"-O{opt}", source], env),
        f"--emit={kind} -O{opt}",
    )
    if not result.stdout:
        fail(f"--emit={kind} produced no output")
    return result.stdout


def build_direct(source: Path, out: Path, opt: int,
                 env: dict[str, str]) -> bytes:
    check_ok(
        run_raw([LANG, "build", "--backend=direct", f"-O{opt}", source,
                 "-o", out], env),
        f"direct build -O{opt}",
    )
    if not out.exists():
        fail(f"direct build did not create {out}")
    if not os.access(out, os.X_OK):
        fail(f"direct executable {out} is not executable")
    return out.read_bytes()


def build_llvm(source: Path, out: Path, opt: int,
               env: dict[str, str]) -> bytes:
    check_ok(
        run_raw([LANG, "build", "--backend=llvm", f"-O{opt}", source,
                 "-o", out], env),
        f"llvm build -O{opt}",
    )
    if not out.exists():
        fail(f"llvm build did not create {out}")
    if not os.access(out, os.X_OK):
        fail(f"llvm executable {out} is not executable")
    return out.read_bytes()


def run_executable(path: Path, env: dict[str, str]) -> None:
    result = run_raw([path], env)
    if result.returncode != EXPECTED_RC:
        fail(f"{path.name}: exit {result.returncode} != {EXPECTED_RC}\n"
             f"stderr:\n{result.stderr.decode(errors='replace')}")
    if result.stdout != EXPECTED_STDOUT:
        fail(f"{path.name}: stdout {result.stdout!r} != {EXPECTED_STDOUT!r}")


def write_executable(path: Path, data: bytes) -> None:
    path.write_bytes(data)
    path.chmod(0o755)


def main() -> int:
    if not LANG.exists():
        fail(f"missing compiler binary {LANG}; run `make` first")
    clang_real = shutil.which(os.environ.get("CLANG", "clang"))
    if clang_real is None:
        fail("clang not found in PATH (required for LLVM reproducibility)")

    checks = 0
    env = repro_env()
    with tempfile.TemporaryDirectory(prefix="lang-repro-") as td:
        tmp = Path(td)
        source = tmp / "repro.lore"
        source.write_text(PROGRAM, encoding="utf-8")

        # 1. Direct asm / object / ELF are byte-identical across rebuilds.
        for opt in (0, 2):
            asm_a = emit("asm", source, opt, env)
            asm_b = emit("asm", source, opt, env)
            if asm_a != asm_b:
                fail(f"direct asm -O{opt} not byte-deterministic")
            if b".text" not in asm_a or b"fib" not in asm_a:
                fail(f"direct asm -O{opt} missing expected symbols")
            checks += 1

            obj_a = emit("obj", source, opt, env)
            obj_b = emit("obj", source, opt, env)
            if obj_a != obj_b:
                fail(f"direct object -O{opt} not byte-deterministic")
            e_type, e_machine = parse_elf_header(obj_a)
            if (e_type, e_machine) != (ET_REL, EM_X86_64):
                fail(f"direct object -O{opt} bad ELF header "
                     f"type={e_type} machine={e_machine}")
            checks += 1

            elf_a = emit("elf", source, opt, env)
            elf_b = emit("elf", source, opt, env)
            if elf_a != elf_b:
                fail(f"direct ELF -O{opt} not byte-deterministic")
            e_type, e_machine = parse_elf_header(elf_a)
            if (e_type, e_machine) != (ET_EXEC, EM_X86_64):
                fail(f"direct ELF -O{opt} bad ELF header "
                     f"type={e_type} machine={e_machine}")
            emitted_path = tmp / f"direct_emit_O{opt}"
            write_executable(emitted_path, elf_a)
            run_executable(emitted_path, env)
            checks += 1

            direct_a = tmp / f"direct_a_O{opt}"
            direct_b = tmp / f"direct_b_O{opt}"
            bin_a = build_direct(source, direct_a, opt, env)
            bin_b = build_direct(source, direct_b, opt, env)
            if bin_a != bin_b:
                fail(f"direct executable -O{opt} not byte-deterministic")
            if bin_a != elf_a:
                fail(f"direct build -O{opt} differs from --emit=elf")
            run_executable(direct_a, env)
            run_executable(direct_b, env)
            checks += 1

        # 2. LLVM executables are byte-identical across rebuilds and run
        #    with the same observable behavior for -O0 and -O2.
        llvm_bytes: dict[int, bytes] = {}
        for opt in (0, 2):
            llvm_a = tmp / f"llvm_a_O{opt}"
            llvm_b = tmp / f"llvm_b_O{opt}"
            bytes_a = build_llvm(source, llvm_a, opt, env)
            bytes_b = build_llvm(source, llvm_b, opt, env)
            if bytes_a != bytes_b:
                fail(f"LLVM executable -O{opt} not byte-deterministic")
            run_executable(llvm_a, env)
            run_executable(llvm_b, env)
            llvm_bytes[opt] = bytes_a
            checks += 1

        # 3. Output does not depend on the absolute source directory (debug info
        # records the source filename, not the host directory).
        alt_dir = tmp / "other-checkout" / "sub"
        alt_dir.mkdir(parents=True)
        alt_source = alt_dir / "repro.lore"
        alt_source.write_text(PROGRAM, encoding="utf-8")
        direct_alt = tmp / "direct_alt"
        if build_direct(alt_source, direct_alt, 0, env) != (
                tmp / "direct_a_O0").read_bytes():
            fail("direct executable depends on absolute source directory")
        llvm_alt = tmp / "llvm_alt"
        if build_llvm(alt_source, llvm_alt, 0, env) != llvm_bytes[0]:
            fail("LLVM executable depends on absolute source directory")
        run_executable(direct_alt, env)
        run_executable(llvm_alt, env)
        checks += 1

        # 4. Explicit LLVM reproducibility flags via the supported CLANG
        #    wrapper: -frandom-seed=0, prefix/debug path mapping and no
        #    linker build-id keep the executable reproducible.
        wrapper = tmp / "clang_repro.py"
        wrapper.write_text(WRAPPER, encoding="utf-8")
        wrapper.chmod(0o755)
        wrap_env = dict(env)
        wrap_env.update({
            "CLANG": str(wrapper),
            "LANG_REPRO_REAL_CLANG": clang_real,
            "LANG_REPRO_ROOT": str(ROOT),
        })
        for opt in (0, 2):
            wrap_a = tmp / f"llvm_wrap_a_O{opt}"
            wrap_b = tmp / f"llvm_wrap_b_O{opt}"
            bytes_a = build_llvm(source, wrap_a, opt, wrap_env)
            bytes_b = build_llvm(source, wrap_b, opt, wrap_env)
            if bytes_a != bytes_b:
                fail(f"LLVM wrapper flags -O{opt} not byte-deterministic")
            run_executable(wrap_a, wrap_env)
            run_executable(wrap_b, wrap_env)
            checks += 1

        # The direct binary and LLVM binary are both self-consistent and
        # execute identically even though their bytes differ (different
        # runtimes/linkage).
        if llvm_bytes[0] == (tmp / "direct_a_O0").read_bytes():
            fail("unexpectedly identical direct and LLVM executable bytes")

    print(f"reproducibility tests: {checks} checks passed")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except AssertionError as exc:
        print(f"FAIL: {exc}", file=sys.stderr)
        raise SystemExit(1)
