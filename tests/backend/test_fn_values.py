#!/usr/bin/env python3
"""Non-capturing function values across VM/direct/fast/ARM64/LLVM and IR."""
from __future__ import annotations

import json
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
LANG = ROOT / "build" / "lang"
FIXTURE = ROOT / "tests" / "vm" / "fn_values.lore"
RISCV_FIXTURE = ROOT / "tests" / "vm" / "fn_values_riscv.lore"
EXPECTED_OUT = (
    "3\n"
    "11\n"
    "10\n"
    "14\n"
    "21\n"
    "16\n"
    "4\n"
    "fn\n"
    "v\n"
    "5\n"
    "12\n"
    "wide42\n"
    "22\n"
    "10\n"
    "8\n"
    "16\n"
    "10\n"
    "20\n"
    "12\n"
    "24\n"
    "13\n"
    "14\n"
    "31\n"
    "17\n"
    "18\n"
)
RISCV_EXPECTED_OUT = (
    "3\n"
    "11\n"
    "14\n"
    "5\n"
    "5\n"
    "6\n"
    "v\n"
    "5\n"
    "12\n"
    "wide42\n"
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

    with tempfile.TemporaryDirectory(prefix="lang-fn-values-") as td:
        tmp = Path(td)
        for backend in ("direct", "fast", "llvm"):
            build_and_run(tmp, backend, [f"--backend={backend}"])
            build_and_run(tmp, f"{backend}-O2",
                          [f"--backend={backend}", "-O2"])
        build_and_run(tmp, "compact", ["--backend=direct", "--layout=compact"])
        build_and_run(tmp, "min-size", ["--backend=direct", "--min-size"])

        ir = run([str(LANG), "build", "--emit=ir", str(FIXTURE)])
        check(ir.returncode == 0, f"emit ir failed: {ir.stderr}")
        check("call.indirect" in ir.stdout and "fn.addr" in ir.stdout,
              f"function-value IR missing ops: {ir.stdout[:400]}")
        check("fn(i32) -> i32" in ir.stdout,
              "function type missing from IR text")
        ir_json = tmp / "fn_values.ir.json"
        jp = run([str(LANG), "build", "--emit=ir-json", str(FIXTURE),
                  "-o", str(ir_json)])
        check(jp.returncode == 0, f"emit ir-json failed: {jp.stderr}")
        doc = json.loads(ir_json.read_text(encoding="utf-8"))
        check(doc.get("schema") == "lore-ir", "ir-json schema mismatch")
        check(any(t.get("fn_params") and t.get("fn_ret") is not None
                  for t in doc.get("types", [])),
              "function type metadata missing from ir-json")

        arm = tmp / "arm64"
        proc = run([str(LANG), "build", "--backend=arm64", str(FIXTURE),
                    "-o", str(arm)])
        check(proc.returncode == 0, f"arm64 build failed: {proc.stderr}")
        qemu = shutil.which("qemu-aarch64-static") or shutil.which(
            "qemu-aarch64")
        if qemu:
            res = run([qemu, str(arm)])
            check(res.returncode == 0,
                  f"arm64 run rc={res.returncode}: {res.stderr}")
            check(res.stdout == EXPECTED_OUT,
                  f"arm64 output {res.stdout!r} != {EXPECTED_OUT!r}")

        fast_arm = tmp / "fast_arm64"
        proc = run([str(LANG), "build", "--backend=fast", "--target=aarch64",
                    str(FIXTURE), "-o", str(fast_arm)])
        check(proc.returncode == 0,
              f"fast arm64 build failed: {proc.stderr}")
        if qemu:
            res = run([qemu, str(fast_arm)])
            check(res.returncode == 0,
                  f"fast arm64 run rc={res.returncode}: {res.stderr}")
            check(res.stdout == EXPECTED_OUT,
                  f"fast arm64 output {res.stdout!r} != {EXPECTED_OUT!r}")

        # RISC-V64 lowering executes the scalar/str function-value ABI on the
        # independent RV64I emulator and matches the VM output.
        sys.path.insert(0, str(ROOT / "tests" / "backend"))
        from test_riscv64_direct import check_executable, emulator_run

        vm_rv = run([str(LANG), "run", str(RISCV_FIXTURE)])
        check(vm_rv.returncode == 0,
              f"riscv fixture VM run failed: {vm_rv.stderr}")
        check(vm_rv.stdout == RISCV_EXPECTED_OUT,
              f"riscv fixture VM output {vm_rv.stdout!r}")
        for opt_flags, suffix in (([], ""), (["-O2"], "-O2")):
            rv = run([str(LANG), "build", "--backend=riscv64", *opt_flags,
                      str(RISCV_FIXTURE),
                      "-o", str(tmp / f"riscv64{suffix}")])
            check(rv.returncode == 0,
                  f"riscv64 function-value build failed: {rv.stderr}")
            data = (tmp / f"riscv64{suffix}").read_bytes()
            check_executable(data)
            rc, out, err, _steps = emulator_run(data)
            check(rc == 0, f"riscv64 emulator rc={rc}: {err!r}")
            check(out.decode() == RISCV_EXPECTED_OUT,
                  f"riscv64{suffix} output {out!r}")

        # The wider fixture uses aggregates/f64, which RISC-V still rejects
        # loudly as unsupported; function values themselves are no longer the
        # reason for failure.
        rv = run([str(LANG), "build", "--backend=riscv64", str(FIXTURE),
                  "-o", str(tmp / "riscv64_full")])
        check(rv.returncode == 1,
              "riscv64 aggregate/f64 fixture should fail closed")
        check("[E0000]" in rv.stderr and
              "direct riscv64 backend" in rv.stderr and
              "function values" not in rv.stderr,
              f"riscv64 unsupported-feature diagnostic wrong: {rv.stderr}")

        # Every function-value failure fixture must be rejected with its
        # declared registered diagnostic code.
        fixtures = sorted((ROOT / "tests" / "conformance").glob(
            "err_fn_value_*.lore"))
        fixtures.append(ROOT / "tests" / "conformance" /
                        "err_fn_type_variadic.lore")
        for fixture in fixtures:
            code = None
            for line in fixture.read_text(encoding="utf-8").splitlines():
                if "expect-error:" in line:
                    code = line.split("expect-error:", 1)[1].strip()
                    break
            check(code is not None,
                  f"missing expect-error directive in {fixture.name}")
            err = run([str(LANG), "check", "--json", str(fixture)])
            check(err.returncode == 1,
                  f"{fixture.name} was not rejected")
            check(code in err.stdout,
                  f"{fixture.name} missing {code}: {err.stdout}")

    print("backend function-value tests: OK")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
