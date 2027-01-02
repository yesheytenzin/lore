#!/usr/bin/env python3
"""Guard that normal builds never invoke Lean or proof checking.

Covers two separate boundaries:
  * `make all`/`make build/lang` recipes and Makefile parse-time evaluation do
    not resolve or run Lean (a trap `lean` on PATH/LEAN/LEAN_BIN must never be
    executed).
  * `lang build`/`lang check` do not run Lean or any proof-audit tool (same
    trap environment plus isolated store/cache directories).

Run from the repository root after `make -s all`.
"""
from __future__ import annotations

import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
LANG = ROOT / "build" / "lang"
MAKEFILE = ROOT / "Makefile"

FORBIDDEN_OUTPUT = re.compile(
    r"proof_audit\.py|proofs/lean|proof-audit|lean-proofs|(?:^|[;&|\s])lean(?:\s|$)"
)


def run(args: list[str], cwd: Path, env: dict[str, str],
        timeout: int = 180) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        [str(a) for a in args],
        cwd=str(cwd),
        env=env,
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        timeout=timeout,
    )


def trap_env(tmp: Path) -> tuple[dict[str, str], Path]:
    trap = tmp / "lean"
    log = tmp / "lean-trap.log"
    trap.write_text(
        "#!/bin/sh\n"
        'printf "%s\\n" "$*" >> "$TRAP_LOG"\n'
        "echo 'proof separation guard: Lean must not be invoked' >&2\n"
        "exit 97\n",
        encoding="utf-8",
    )
    trap.chmod(0o755)
    log.write_text("", encoding="utf-8")
    env = os.environ.copy()
    env["PATH"] = f"{tmp}:{env.get('PATH', '')}"
    env["LEAN"] = str(trap)
    env["LEAN_BIN"] = str(trap)
    env["ELAN_HOME"] = str(tmp / "empty-elan")
    env["TRAP_LOG"] = str(log)
    for key in (
        "LANG_PROOF_CACHE",
        "LANG_PROOF_CACHE_DIR",
        "LANG_PROOF_CACHE_REPORT",
        "LANG_BUILD_CACHE",
        "LANG_BUILD_CACHE_DIR",
        "LANG_BUILD_CACHE_REPORT",
    ):
        env.pop(key, None)
    return env, log


def assert_no_trap(log: Path, label: str) -> None:
    data = log.read_text(encoding="utf-8")
    assert data == "", f"{label} invoked Lean: {data!r}"


def test_makefile_recipes_exclude_proof_checking() -> None:
    with tempfile.TemporaryDirectory(prefix="lore-proof-sep-make-") as td:
        tmp = Path(td)
        env, log = trap_env(tmp)
        proc = run(["make", "-n", "-B", "all"], ROOT, env)
        assert proc.returncode == 0, proc.stderr
        assert_no_trap(log, "make -n -B all")
        match = FORBIDDEN_OUTPUT.search(proc.stdout)
        assert match is None, match.group(0) if match else ""
        proc = run(["make", "-n", "-B", "build/lang"], ROOT, env)
        assert proc.returncode == 0, proc.stderr
        assert_no_trap(log, "make -n -B build/lang")
        assert FORBIDDEN_OUTPUT.search(proc.stdout) is None
        # Actual `make all` is a no-op when up to date and must not resolve Lean.
        proc = run(["make", "-s", "all"], ROOT, env)
        assert proc.returncode == 0, (proc.stdout, proc.stderr)
        assert_no_trap(log, "make -s all")
        # Proof targets still exist and explicitly resolve Lean only there.
        proc = run(["make", "-n", "-B", "proof-audit"], ROOT, env)
        assert proc.returncode == 0, proc.stderr
        assert "scripts/proof_audit.py" in proc.stdout


def test_lang_build_and_check_exclude_proof_checking() -> None:
    assert LANG.is_file(), f"missing {LANG}; run make -s all first"
    with tempfile.TemporaryDirectory(prefix="lore-proof-sep-lang-") as td:
        tmp = Path(td)
        env, log = trap_env(tmp)
        env["LANG_STORE"] = str(tmp / "store")
        env["LANG_BUILD_CACHE_DIR"] = str(tmp / "build-cache")
        src = tmp / "main.lore"
        src.write_text(
            "fn main() -> i32 {\n"
            '    print_str("ok");\n'
            "    print_nl();\n"
            "    return 0;\n"
            "}\n",
            encoding="utf-8",
        )
        out = tmp / "main"
        proc = run(
            [LANG, "build", str(src), "-o", str(out), "--no-cache"],
            ROOT, env,
        )
        assert proc.returncode == 0, (proc.stdout, proc.stderr)
        assert_no_trap(log, "lang build")
        run_out = run([out], tmp, env)
        assert run_out.returncode == 0 and run_out.stdout == "ok\n", run_out
        proc = run([LANG, "check", "--no-cache", "--json", str(src)], ROOT, env)
        assert proc.returncode == 0, (proc.stdout, proc.stderr)
        assert '"diagnostics":[]' in proc.stdout.replace(" ", "")
        assert_no_trap(log, "lang check")


def main() -> int:
    checks = [
        test_makefile_recipes_exclude_proof_checking,
        test_lang_build_and_check_exclude_proof_checking,
    ]
    for test in checks:
        test()
        print(f"ok {test.__name__}")
    print(f"proof separation guard passed ({len(checks)} tests)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
