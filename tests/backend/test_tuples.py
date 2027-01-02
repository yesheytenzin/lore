#!/usr/bin/env python3
"""Tuple types across VM/direct/fast/ARM64/LLVM, IR JSON, and compact layout."""
from __future__ import annotations

import os
import shutil
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
LANG = ROOT / "build" / "lang"
FIXTURE = ROOT / "tests" / "vm" / "tuples.lore"
EXPECTED_OUT = (
    "7\n"
    "3:9\n"
    "eq\n"
    "22:x\n"
    "8\n"
    "streq\n"
    "8\n"
    "d7"
)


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
    check(res.returncode == 0,
          f"run {name} rc={res.returncode}: {res.stderr}")
    check(res.stdout == EXPECTED_OUT,
          f"run {name} output {res.stdout!r} != {EXPECTED_OUT!r}")


def main() -> int:
    vm = run([str(LANG), "run", str(FIXTURE)])
    check(vm.returncode == 0, f"VM run failed: {vm.stderr}")
    check(vm.stdout == EXPECTED_OUT,
          f"VM output {vm.stdout!r} != {EXPECTED_OUT!r}")

    with tempfile.TemporaryDirectory(prefix="lang-tuples-") as td:
        tmp = Path(td)
        for backend in ("direct", "fast", "llvm"):
            build_and_run(tmp, backend, [f"--backend={backend}"])
        build_and_run(tmp, "compact", ["--layout=compact"])

        ir = run([str(LANG), "build", "--emit=ir", str(FIXTURE)])
        check(ir.returncode == 0, f"emit ir failed: {ir.stderr}")
        check("struct" in ir.stdout and "struct.new" in ir.stdout,
              f"tuple IR missing struct lowering: {ir.stdout[:200]}")
        ir_json = tmp / "tuples.ir.json"
        jp = run([str(LANG), "build", "--emit=ir-json", str(FIXTURE),
                  "-o", str(ir_json)])
        check(jp.returncode == 0, f"emit ir-json failed: {jp.stderr}")
        check('"schema":"lore-ir"' in ir_json.read_text(encoding="utf-8"),
              "ir-json schema mismatch")

        proc = run([str(LANG), "build", "--backend=arm64", str(FIXTURE),
                    "-o", str(tmp / "arm64")])
        check(proc.returncode == 0, f"arm64 build failed: {proc.stderr}")
        qemu = shutil.which("qemu-aarch64-static") or shutil.which(
            "qemu-aarch64")
        if qemu:
            res = run([qemu, str(tmp / "arm64")])
            check(res.returncode == 0,
                  f"arm64 run rc={res.returncode}: {res.stderr}")
            check(res.stdout == EXPECTED_OUT,
                  f"arm64 output {res.stdout!r} != {EXPECTED_OUT!r}")

    print("backend tuple tests: OK")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
