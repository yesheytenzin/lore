#!/usr/bin/env python3
"""Bounded @derive(Copy)/@derive(Eq) parity across VM, IR, and native backends."""
from __future__ import annotations

import shutil
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
LANG = ROOT / "build" / "lang"
FIXTURE = ROOT / "tests" / "vm" / "derive.lore"
EXPECTED_OUT = "derive-ok\n"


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
    check(vm.stdout == EXPECTED_OUT, f"VM output {vm.stdout!r}")

    check_proc = run([str(LANG), "check", str(FIXTURE), "--json"])
    check(check_proc.returncode == 0,
          f"check failed: {check_proc.stdout}{check_proc.stderr}")

    with tempfile.TemporaryDirectory(prefix="lang-derive-") as td:
        tmp = Path(td)
        for backend in ("direct", "fast", "llvm"):
            build_and_run(tmp, backend, [f"--backend={backend}"])
        build_and_run(tmp, "compact", ["--layout=compact"])

        ir = run([str(LANG), "build", "--emit=ir", str(FIXTURE)])
        check(ir.returncode == 0, f"emit ir failed: {ir.stderr}")
        check("enum.tag" in ir.stdout and "enum.payload" in ir.stdout,
              f"derive IR missing structural enum lowering: {ir.stdout[:200]}")

        ir_json = tmp / "derive.ir.json"
        jp = run([str(LANG), "build", "--emit=ir-json", str(FIXTURE),
                  "-o", str(ir_json)])
        check(jp.returncode == 0, f"emit ir-json failed: {jp.stderr}")
        first = ir_json.read_bytes()
        jp2 = run([str(LANG), "build", "--emit=ir-json", str(FIXTURE),
                   "-o", str(ir_json)])
        check(jp2.returncode == 0 and ir_json.read_bytes() == first,
              "derive IR JSON output is not deterministic")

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

    print("backend derive tests: OK")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
