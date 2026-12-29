#!/usr/bin/env python3
"""Compile and run the --min-size pass unit tests.

`tests/backend/test_size_pass.c` is a standalone C harness that exercises
GC, ICF with relocations, string/blob merging, deterministic layout and the
size report.  This script compiles it with the repository's strict
warnings-as-errors flags and runs it.  Standard library only.
"""
import os
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SRC = ROOT / "src"
PASS_C = SRC / "backend" / "size_pass.c"
TEST_C = ROOT / "tests" / "backend" / "test_size_pass.c"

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


def main() -> int:
    cc = os.environ.get("CC", "cc")
    with tempfile.TemporaryDirectory(prefix="lang-size-pass-test-") as td:
        out = Path(td) / "test_size_pass"
        cmd = [cc, *CFLAGS, str(PASS_C), str(TEST_C), "-o", str(out)]
        print("compile:", " ".join(cmd))
        res = subprocess.run(cmd, capture_output=True, text=True)
        if res.returncode != 0:
            sys.stdout.write(res.stdout)
            sys.stderr.write(res.stderr)
            print("FAIL: compilation failed (warnings are errors)", file=sys.stderr)
            return 1
        if res.stderr.strip():
            print(f"FAIL: compiler emitted warnings:\n{res.stderr}", file=sys.stderr)
            return 1
        run = subprocess.run([str(out)], capture_output=True, text=True)
        sys.stdout.write(run.stdout)
        sys.stderr.write(run.stderr)
        if run.returncode != 0:
            print(f"FAIL: tests exited {run.returncode}", file=sys.stderr)
            return run.returncode if run.returncode > 0 else 1
    # The section-level pass is consumed by the built-in linker's ICF path
    # (src/backend/elf_exec.c); run the link-time integration suite too.
    link_test = Path(__file__).with_name("test_size_pass_link.py")
    lr = subprocess.run([sys.executable, str(link_test)], capture_output=True,
                        text=True)
    sys.stdout.write(lr.stdout)
    sys.stderr.write(lr.stderr)
    if lr.returncode != 0:
        print("FAIL: size_pass link integration tests failed", file=sys.stderr)
        return lr.returncode if lr.returncode > 0 else 1
    print("size_pass tests OK")
    return 0


if __name__ == "__main__":
    sys.exit(main())
