#!/usr/bin/env python3
"""Array return types across VM/direct/fast/LLVM/ARM64 and IR/asm/obj emit."""
from __future__ import annotations

import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
LANG = ROOT / "build" / "lang"
FIXTURE = ROOT / "tests" / "conformance" / "array_returns.lore"
EXPECTED_OUT = "99\n6\n30\n60\n71910\n"


def run(cmd: list[str]) -> subprocess.CompletedProcess[str]:
    return subprocess.run(cmd, cwd=str(ROOT), text=True,
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                          timeout=60)


def check(cond: bool, msg: str) -> None:
    if not cond:
        raise AssertionError(msg)


def build_and_run(tmp: Path, name: str, flags: list[str]) -> None:
    exe = tmp / name
    proc = run([str(LANG), "build", *flags, str(FIXTURE), "-o", str(exe)])
    check(proc.returncode == 0,
          f"build {name} failed: {proc.stdout}{proc.stderr}")
    res = run([str(exe)])
    check(res.returncode == 0, f"run {name} rc={res.returncode}: {res.stderr}")
    check(res.stdout == EXPECTED_OUT,
          f"run {name} output {res.stdout!r} != {EXPECTED_OUT!r}")


def main() -> int:
    if not LANG.exists():
        print("test_array_returns: build/lang missing", file=sys.stderr)
        return 1
    vm = run([str(LANG), "run", str(FIXTURE)])
    check(vm.returncode == 0, f"VM run failed: {vm.stderr}")
    check(vm.stdout == EXPECTED_OUT,
          f"VM output {vm.stdout!r} != {EXPECTED_OUT!r}")

    with tempfile.TemporaryDirectory(prefix="lang-array-returns-") as td:
        tmp = Path(td)
        for backend in ("direct", "fast", "llvm"):
            for opt in (0, 2):
                build_and_run(tmp, f"{backend}_O{opt}",
                              [f"--backend={backend}", f"-O{opt}"])
        build_and_run(tmp, "direct_min", ["--min-size"])
        build_and_run(tmp, "fast_min", ["--backend=fast", "--min-size"])
        build_and_run(tmp, "direct_shared",
                      ["--backend=direct", "--runtime=shared"])
        build_and_run(tmp, "fast_shared",
                      ["--backend=fast", "--runtime=shared"])

        arm = tmp / "arm64"
        proc = run([str(LANG), "build", "--backend=arm64", str(FIXTURE),
                    "-o", str(arm)])
        check(proc.returncode == 0, f"arm64 build failed: {proc.stderr}")
        qemu = shutil.which("qemu-aarch64-static") or shutil.which("qemu-aarch64")
        if qemu:
            res = run([qemu, str(arm)])
            check(res.returncode == 0, f"arm64 run rc={res.returncode}: {res.stderr}")
            check(res.stdout == EXPECTED_OUT,
                  f"arm64 output {res.stdout!r} != {EXPECTED_OUT!r}")

        for fmt in ("ir", "asm", "obj"):
            out = tmp / f"out.{fmt}"
            proc = subprocess.run(
                [str(LANG), "build", f"--emit={fmt}", str(FIXTURE)],
                cwd=str(ROOT), stdout=subprocess.PIPE,
                stderr=subprocess.PIPE, timeout=60,
            )
            check(proc.returncode == 0,
                  f"emit {fmt} failed: {proc.stderr.decode('utf-8', 'replace')}")
            check(len(proc.stdout) > 0, f"emit {fmt} produced no output")

    print("test_array_returns: OK")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
