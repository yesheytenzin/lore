#!/usr/bin/env python3
"""Self-tests for tests/differential/run_diff.py.

Uses a tiny fake `lang` compiler to exercise mismatch detection, compile-error
classification, engine-pair selection and corpus selection deterministically,
then runs the real differential harness over the full corpus with build/lang.
"""
from __future__ import annotations

import json
import os
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
RUN_DIFF = Path(__file__).resolve().parent / "run_diff.py"
REAL_LANG = ROOT / "build" / "lang"

FAKE_LANG = r'''#!/usr/bin/env python3
import os
import sys


def log(line):
    path = os.environ.get("FAKE_LOG")
    if path:
        with open(path, "a", encoding="utf-8") as fh:
            fh.write(line + "\n")


def fail_compile(source):
    sys.stderr.write(
        f"{source}:1:1: error: fake compile failure [E0200]\n")
    sys.exit(1)


def main():
    mode = os.environ.get("FAKE_MODE", "match")
    args = sys.argv[1:]
    if not args:
        sys.exit(2)
    cmd = args[0]
    if cmd == "run":
        source = args[-1]
        log("run " + " ".join(args[1:-1] + [source]))
        if mode == "compile":
            fail_compile(source)
        sys.stdout.write("ok\n")
        return 0
    if cmd == "build":
        backend = "direct"
        source = None
        out = None
        i = 1
        while i < len(args):
            arg = args[i]
            if arg.startswith("--backend="):
                backend = arg.split("=", 1)[1]
            elif arg == "--backend":
                backend = args[i + 1]
                i += 1
            elif arg == "-o":
                out = args[i + 1]
                i += 1
            elif arg.startswith("-"):
                pass
            else:
                source = arg
            i += 1
        if source is None or out is None:
            sys.exit(2)
        log(f"build {backend} {source}")
        if mode == "compile" or (mode == "one_compile" and backend == "direct"):
            fail_compile(source)
        if mode == "no_toolchain" and backend == "llvm":
            sys.stderr.write(
                "lang: error: LLVM toolchain 'clang' could not be executed\n")
            return 1
        out_text = "ok\n"
        err_text = ""
        rc = 0
        if mode == "stdout" and backend == "llvm":
            out_text = "different\n"
        elif mode == "exit" and backend == "llvm":
            rc = 7
        elif mode == "trap":
            rc = 101
            out_text = ""
            code = "R0001" if backend == "direct" else "R0002"
            err_text = f"lang: runtime error [{code}]: fake\n"
        script = (
            f"#!{sys.executable}\n"
            "import sys\n"
            f"sys.stdout.write({out_text!r})\n"
            f"sys.stderr.write({err_text!r})\n"
            f"sys.exit({rc})\n"
        )
        with open(out, "w", encoding="utf-8") as fh:
            fh.write(script)
        os.chmod(out, 0o755)
        return 0
    sys.exit(2)


if __name__ == "__main__":
    raise SystemExit(main())
'''


def run_check(cmd, env=None):
    result = subprocess.run(cmd, cwd=str(ROOT), text=True,
                            stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                            env=env, timeout=120)
    if result.returncode != 0:
        raise AssertionError(
            f"command failed rc={result.returncode}: {' '.join(cmd)}\n"
            f"stdout:\n{result.stdout}\nstderr:\n{result.stderr}"
        )
    return result


def run_diff(args, extra_env=None):
    env = os.environ.copy()
    if extra_env:
        env.update(extra_env)
    return subprocess.run(
        [sys.executable, str(RUN_DIFF), *args],
        cwd=str(ROOT), text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
        env=env, timeout=180,
    )


def main() -> int:
    checks = 0
    with tempfile.TemporaryDirectory(prefix="lang-diff-selftest-") as td:
        tmp = Path(td)
        fake = tmp / "fake_lang"
        fake.write_text(FAKE_LANG, encoding="utf-8")
        fake.chmod(0o755)
        fixture = tmp / "fixture.lore"
        fixture.write_text("fn main() -> i32 { return 0; }\n",
                           encoding="utf-8")
        expected_error_fixture = tmp / "expected_error.lore"
        expected_error_fixture.write_text(
            "// expect-error: E0200\n"
            "fn main() -> i32 { return \"bad\"; }\n",
            encoding="utf-8",
        )

        # 1. Matching engines pass.
        res = run_diff(["--bin", str(fake), "--pair", "direct-llvm",
                        str(fixture)], {"FAKE_MODE": "match"})
        assert res.returncode == 0, res
        assert "differential: OK (passed=1 skipped=0 failed=0)" in res.stdout, res
        checks += 1

        # 2. Stdout, exit status and trap-code mismatches are detected.
        for mode, needle in (
            ("stdout", "stdout mismatch"),
            ("exit", "exit mismatch"),
            ("trap", "trap mismatch"),
        ):
            res = run_diff(["--bin", str(fake), "--pair", "direct-llvm",
                            str(fixture)], {"FAKE_MODE": mode})
            assert res.returncode == 1, (mode, res)
            assert needle in res.stderr, (mode, res.stderr)
            checks += 1

        # 3. Compile-error fixtures are skipped, not counted as failures.
        res = run_diff(["--bin", str(fake), "--pair", "direct-llvm",
                        "--verbose", str(fixture)],
                       {"FAKE_MODE": "compile"})
        assert res.returncode == 0, res
        assert "skipped=1 failed=0" in res.stdout, res
        assert "skip(compile-error)" in res.stderr, res.stderr
        checks += 1

        res = run_diff(["--bin", str(fake), "--pair", "vm-direct",
                        str(fixture)], {"FAKE_MODE": "compile"})
        assert res.returncode == 0 and "skipped=1 failed=0" in res.stdout, res
        checks += 1

        # 4. One engine rejecting while the other builds is a failure.
        res = run_diff(["--bin", str(fake), "--pair", "direct-llvm",
                        str(fixture)], {"FAKE_MODE": "one_compile"})
        assert res.returncode == 1, res
        assert "compile mismatch" in res.stderr, res.stderr
        checks += 1

        # 5. Toolchain failures are not misclassified as compile errors.
        res = run_diff(["--bin", str(fake), "--pair", "direct-llvm",
                        str(fixture)], {"FAKE_MODE": "no_toolchain"})
        assert res.returncode == 1, res
        assert "LLVM toolchain" in res.stderr, res.stderr
        assert "failed=1" in res.stdout, res.stdout
        checks += 1

        # 6. expect-error fixtures are skipped without invoking either engine.
        res = run_diff(["--bin", str(fake), "--pair", "direct-llvm",
                        "--verbose", str(expected_error_fixture)],
                       {"FAKE_MODE": "match"})
        assert res.returncode == 0 and "skipped=1" in res.stdout, res
        assert "skip(compile-error-directive)" in res.stderr, res.stderr
        checks += 1

        # 7. Corpus and engine-pair selection.
        log_path = tmp / "fake.log"
        res = run_diff(["--bin", str(fake), "--pair", "vm,llvm",
                        "--corpus", "vm"],
                       {"FAKE_MODE": "match", "FAKE_LOG": str(log_path)})
        assert res.returncode == 0, res
        log = log_path.read_text(encoding="utf-8")
        assert "build llvm" in log and "/tests/vm/hello.lore" in log, log
        assert "run --vm" in log, log
        assert "conformance" not in log and "differential/corpus" not in log, log
        checks += 1

        # 8. JSON summary and invalid option handling.
        res = run_diff(["--bin", str(fake), "--pair", "direct/llvm",
                        "--json", str(fixture)], {"FAKE_MODE": "match"})
        assert res.returncode == 0, res
        payload = json.loads(res.stdout)
        assert payload["schema_version"] == 1, payload
        assert payload["pair"] == "direct-llvm", payload
        assert payload["passed"] == 1 and payload["failed"] == 0, payload
        assert payload["results"][0]["status"] == "pass", payload
        checks += 1

        res = run_diff(["--bin", str(fake), "--pair", "direct-direct",
                        str(fixture)])
        assert res.returncode == 2, res
        res = run_diff(["--bin", str(fake), "--corpus", "no-such-corpus"])
        assert res.returncode == 2, res
        checks += 1

        # 9. Real compiler: full default corpus parity (direct vs LLVM).
        if not REAL_LANG.exists():
            raise AssertionError(f"missing built compiler: {REAL_LANG}")
        res = run_check(
            [sys.executable, str(RUN_DIFF), "--bin", str(REAL_LANG),
             "--pair", "direct-llvm", "--corpus", "full"])
        assert "differential: OK" in res.stdout, res.stdout
        assert "failed=0" in res.stdout, res.stdout
        checks += 1

        for corpus_file in ("optimizer_pipeline.lore",
                            "optimizer_proof_cold.lore",
                            "optimizer_unroll2_range.lore",
                            "optimizer_cse_global_comm.lore",
                            "optimizer_affine_peeled.lore",
                            "optimizer_affine_peeled_trap.lore",
                            "optimizer_mutual_tail.lore",
                            "optimizer_affine_derived_symbolic.lore",
                            "optimizer_multiply_derived.lore",
                            "optimizer_derived_chain.lore",
                            "optimizer_address_scaling.lore",
                            "optimizer_profile_layout.lore",
                            "optimizer_profile_functions.lore"):
            for opt in range(4):
                res = run_check(
                    [sys.executable, str(RUN_DIFF), "--bin", str(REAL_LANG),
                     "--pair", "direct-llvm", "--opt", str(opt),
                     str(ROOT / "tests" / "differential" / "corpus" /
                         corpus_file)])
                assert "differential: OK" in res.stdout, res.stdout
                checks += 1

        ver = json.loads(subprocess.run(
            [str(REAL_LANG), "version", "--json"], text=True,
            stdout=subprocess.PIPE, check=True).stdout)
        if ver.get("vm_available"):
            res = run_check(
                [sys.executable, str(RUN_DIFF), "--bin", str(REAL_LANG),
                 "--pair", "vm-direct", "--corpus", "vm"])
            assert "differential: OK" in res.stdout, res.stdout
        else:
            vm_fail = subprocess.run(
                [sys.executable, str(RUN_DIFF), "--bin", str(REAL_LANG),
                 "--pair", "vm-direct", str(ROOT / "tests" / "vm" / "hello.lore")],
                cwd=str(ROOT), text=True, stdout=subprocess.PIPE,
                stderr=subprocess.PIPE)
            assert vm_fail.returncode == 1 and "VM engine is not available" in \
                (vm_fail.stdout + vm_fail.stderr), (vm_fail.returncode, vm_fail.stderr)
        checks += 1

    print(f"test_differential: {checks} checks passed")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except AssertionError as exc:
        print(f"FAIL: {exc}", file=sys.stderr)
        raise SystemExit(1)
