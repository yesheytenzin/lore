#!/usr/bin/env python3
"""Non-capturing closures, method paths, nested function types, error sets."""
from __future__ import annotations

import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
LANG = ROOT / "build" / "lang"
FIXTURE = ROOT / "tests" / "vm" / "closures_methods.lore"
RISCV_FIXTURE = ROOT / "tests" / "vm" / "closures_methods_riscv.lore"
EXPECTED_OUT = (
    "5\n"
    "12\n"
    "8\n"
    "14\n"
    "7\n"
    "14\n"
    "15\n"
    "-5\n"
    "!-err\n"
)
RISCV_EXPECTED_OUT = "5\n12\n7\n"


def run(cmd: list[str]) -> subprocess.CompletedProcess[str]:
    return subprocess.run(cmd, cwd=str(ROOT), text=True,
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                          timeout=90)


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

    drop_fixture = ROOT / "tests" / "ownership" / "valid_closures_drop.lore"
    drop_run = run([str(LANG), "run", str(drop_fixture)])
    check(drop_run.returncode == 0,
          f"VM closure-drop run failed: {drop_run.stderr}")
    check(drop_run.stdout == "412",
          f"VM closure-drop output {drop_run.stdout!r} != '412'")

    with tempfile.TemporaryDirectory(prefix="lang-closures-") as td:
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
        check("$lang_closure" in ir.stdout,
              "synthetic closure function missing from IR")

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
            proc = run([str(LANG), "build", "--backend=fast",
                        "--target=aarch64", str(FIXTURE), "-o",
                        str(fast_arm)])
            check(proc.returncode == 0,
                  f"fast arm64 build failed: {proc.stderr}")
            res = run([qemu, str(fast_arm)])
            check(res.returncode == 0,
                  f"fast arm64 run rc={res.returncode}: {res.stderr}")
            check(res.stdout == EXPECTED_OUT,
                  f"fast arm64 output {res.stdout!r} != {EXPECTED_OUT!r}")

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
                  f"riscv64 build failed: {rv.stderr}")
            data = (tmp / f"riscv64{suffix}").read_bytes()
            check_executable(data)
            rc, out, err, _steps = emulator_run(data)
            check(rc == 0, f"riscv64 emulator rc={rc}: {err!r}")
            check(out.decode() == RISCV_EXPECTED_OUT,
                  f"riscv64{suffix} output {out!r}")

        fixtures = []
        fixtures.extend(sorted((ROOT / "tests" / "conformance").glob(
            "err_closure_*.lore")))
        fixtures.extend(sorted((ROOT / "tests" / "conformance").glob(
            "err_error_set_*.lore")))
        fixtures.extend([
            ROOT / "tests" / "conformance" / "err_goto.lore",
            ROOT / "tests" / "conformance" /
            "err_variadic_call_spread.lore",
            ROOT / "tests" / "conformance" /
            "err_method_path_generic.lore",
            ROOT / "tests" / "conformance" / "err_fn_value_closure.lore",
            ROOT / "tests" / "conformance" /
            "err_fn_value_method_path.lore",
            ROOT / "tests" / "conformance" / "err_fn_value_method.lore",
            ROOT / "tests" / "conformance" / "err_fn_value_extern_sig.lore",
            ROOT / "tests" / "conformance" / "err_fn_type_variadic.lore",
        ])
        for fixture in fixtures:
            code = None
            must_msg = None
            for line in fixture.read_text(encoding="utf-8").splitlines():
                if "expect-error:" in line:
                    code = line.split("expect-error:", 1)[1].strip()
                if "expect-message:" in line:
                    must_msg = line.split("expect-message:", 1)[1].strip()
            check(code is not None,
                  f"missing expect-error directive in {fixture.name}")
            err = run([str(LANG), "check", "--no-cache", "--json",
                       str(fixture)])
            check(err.returncode == 1,
                  f"{fixture.name} was not rejected")
            check(code in err.stdout,
                  f"{fixture.name} missing {code}: {err.stdout}")
            if must_msg is not None:
                check(must_msg in err.stdout,
                      f"{fixture.name} missing message {must_msg!r}: "
                      f"{err.stdout}")

    print("backend closure/method/error-set tests: OK")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
