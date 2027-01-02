#!/usr/bin/env python3
"""Generic Option/Result callback combinators across VM/IR/native backends."""
from __future__ import annotations

import json
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
LANG = ROOT / "build" / "lang"
FIXTURE = ROOT / "tests" / "vm" / "option_combinators.lore"
EXPECTED_OUT = (
    "5\n"
    "7\n"
    "10\n"
    "hi\n"
    "true\n"
    "d1d2d12d50|51d51||30d30|d5d6d7|9d9\n"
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


def check_negative(tmp: Path, name: str, source: str, code: str,
                   needle: str = "") -> None:
    path = tmp / f"{name}.lore"
    path.write_text(source, encoding="utf-8")
    proc = run([str(LANG), "check", "--json", str(path)])
    check(proc.returncode == 1, f"{name} was not rejected: {proc.stdout}")
    check(code in proc.stdout,
          f"{name} missing {code}: {proc.stdout}")
    if needle:
        check(needle in proc.stdout,
              f"{name} missing {needle!r}: {proc.stdout}")


def check_trap(tmp: Path, name: str, source: str) -> None:
    path = tmp / f"{name}.lore"
    path.write_text(source, encoding="utf-8")
    vm = run([str(LANG), "run", str(path)])
    check(vm.returncode != 0, f"{name} VM did not trap")
    check("assertion failed" in vm.stderr,
          f"{name} VM trap stderr missing assertion: {vm.stderr}")
    exe = tmp / f"{name}_bin"
    bld = run([str(LANG), "build", str(path), "-o", str(exe)])
    check(bld.returncode == 0, f"{name} build failed: {bld.stderr}")
    nat = run([str(exe)])
    check(nat.returncode != 0, f"{name} native did not trap")
    check("assertion failed" in nat.stderr,
          f"{name} native trap stderr missing assertion: {nat.stderr}")


def main() -> int:
    vm = run([str(LANG), "run", str(FIXTURE)])
    check(vm.returncode == 0, f"VM run failed: {vm.stderr}")
    check(vm.stdout == EXPECTED_OUT,
          f"VM output {vm.stdout!r} != {EXPECTED_OUT!r}")

    with tempfile.TemporaryDirectory(prefix="lang-option-combinators-") as td:
        tmp = Path(td)

        # Compiler and ownership checks for every accepted fixture shape.
        for cmd in ("check", "own"):
            chk = run([str(LANG), cmd, str(FIXTURE)])
            check(chk.returncode == 0,
                  f"{cmd} fixture failed: {chk.stdout}{chk.stderr}")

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
        check("fn(i32) -> i32" in ir.stdout and
              "fn(i32) -> enum prelude__Option" in ir.stdout and
              "fn() -> enum prelude__Option" in ir.stdout,
              "function type signatures missing from IR text")
        ir_json = tmp / "option_combinators.ir.json"
        jp = run([str(LANG), "build", "--emit=ir-json", str(FIXTURE),
                  "-o", str(ir_json)])
        check(jp.returncode == 0, f"emit ir-json failed: {jp.stderr}")
        doc = json.loads(ir_json.read_text(encoding="utf-8"))
        check(doc.get("schema") == "lore-ir", "ir-json schema mismatch")
        fn_types = [t for t in doc.get("types", [])
                    if t.get("kind") == 11]
        check(len(fn_types) >= 3 and any(
            len(t.get("fn_params", [])) == 1 for t in fn_types),
            f"function type metadata missing: {fn_types[:2]}")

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

        # Generic Option/Result requires enum/match support, which direct
        # RISC-V still lacks; the rejection is explicit and fail-closed.
        rv = run([str(LANG), "build", "--backend=riscv64", str(FIXTURE),
                  "-o", str(tmp / "riscv64")])
        check(rv.returncode == 1,
              "riscv64 Option/Result fixture should fail closed")
        check("[E0000]" in rv.stderr and
              "direct riscv64 backend" in rv.stderr and
              "enums and match" in rv.stderr,
              f"riscv64 diagnostic wrong: {rv.stderr}")

        # Negative type/bound/ownership tests for callback combinators.
        negative = ROOT / "tests" / "conformance"
        for name in ("err_option_map_callback_type.lore",
                     "err_option_map_box_payload.lore",
                     "err_result_map_generic_bound.lore"):
            fixture = negative / name
            code = None
            for line in fixture.read_text(encoding="utf-8").splitlines():
                if "expect-error:" in line:
                    code = line.split("expect-error:", 1)[1].strip()
                    break
            check(code is not None, f"missing expect-error in {name}")
            err = run([str(LANG), "check", "--json", str(fixture)])
            check(err.returncode == 1, f"{name} was not rejected")
            check(code in err.stdout, f"{name} missing {code}: {err.stdout}")

        check_negative(
            tmp, "moved_receiver",
            "import std::prelude;\n"
            "fn inc(x: i32) -> i32 { return x + 1; }\n"
            "fn main() -> i32 {\n"
            "  prelude::Option[i32] o = prelude::Option::Some(1);\n"
            "  prelude::Option[i32] a = prelude::option_map[i32, i32](o, inc);\n"
            "  prelude::Option[i32] b = prelude::option_map[i32, i32](o, inc);\n"
            "  return 0;\n"
            "}\n",
            "E0301", "moved value 'o'")
        check_negative(
            tmp, "bad_arity",
            "import std::prelude;\n"
            "fn two(x: i32, y: i32) -> i32 { return x + y; }\n"
            "fn main() -> i32 {\n"
            "  prelude::Option[i32] o = prelude::Option::Some(1);\n"
            "  prelude::Option[i32] r = prelude::option_map[i32, i32](o, two);\n"
            "  return 0;\n"
            "}\n",
            "E0200", "argument type mismatch")
        check_negative(
            tmp, "non_function_callback",
            "import std::prelude;\n"
            "fn main() -> i32 {\n"
            "  prelude::Option[i32] o = prelude::Option::Some(1);\n"
            "  prelude::Option[i32] r = prelude::option_map[i32, i32](o, 7);\n"
            "  return 0;\n"
            "}\n",
            "E0200", "expected 'fn(i32) -> i32'")

        # Traps from callbacks or expect helpers propagate on VM and native.
        check_trap(
            tmp, "callback_trap",
            "import std::prelude;\n"
            "fn boom(x: i32) -> i32 { assert(false); return x; }\n"
            "fn main() -> i32 {\n"
            "  prelude::Option[i32] o = prelude::Option::Some(1);\n"
            "  return prelude::option_unwrap_or[i32](\n"
            "    prelude::option_map[i32, i32](o, boom), 0);\n"
            "}\n")
        check_trap(
            tmp, "expect_none_trap",
            "import std::prelude;\n"
            "fn main() -> i32 {\n"
            "  return prelude::option_expect[i32](\n"
            "    prelude::Option::None, 0);\n"
            "}\n")
        check_trap(
            tmp, "result_expect_err_trap",
            "import std::prelude;\n"
            "fn main() -> i32 {\n"
            "  return prelude::result_expect_ok[i32, str](\n"
            "    prelude::Result::Err(\"bad\"), 0);\n"
            "}\n")

    print("backend Option/Result combinator tests: OK")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
