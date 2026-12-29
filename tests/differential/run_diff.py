#!/usr/bin/env python3
"""Differential harness: compare VM execution against native direct-backend output.

For each valid source file, compile it with `lang build`, run the native binary,
and compare stdout, exit status, and (for traps) the R#### trap code against
`lang run`. Parse-error fixtures are skipped because they are compile-time
failures and are covered by the frontend/conformance suites.

Usage: run_diff.py [--bin build/lang] [paths...]
Paths default to tests/vm and tests/differential/corpus.
"""
from __future__ import annotations

import argparse
import glob
import os
import re
import subprocess
import sys
import tempfile

TRAP_RE = re.compile(r"R\d{4}")


def run_cmd(cmd: list[str], timeout: float = 20.0) -> subprocess.CompletedProcess[str]:
    return subprocess.run(cmd, text=True, stdout=subprocess.PIPE,
                          stderr=subprocess.PIPE, timeout=timeout)


def compare_one(binary: str, source: str, workdir: str) -> tuple[bool, str]:
    vm = run_cmd([binary, "run", source])
    if vm.returncode in (1, 2) and "E0001" in vm.stderr and "R000" not in vm.stderr:
        # Parse-error fixture: compile-time rejection, not an execution test.
        return True, "skip(parse)"
    if vm.stderr.strip() == "" and vm.returncode == 0:
        pass
    exe = os.path.join(workdir, "native_bin")
    bld = run_cmd([binary, "build", source, "-o", exe])
    if bld.returncode != 0:
        return False, f"native build failed rc={bld.returncode}: {bld.stderr.strip()}"
    try:
        nat = run_cmd([exe])
    except subprocess.TimeoutExpired:
        return False, "native execution timed out"
    if vm.stdout != nat.stdout:
        return False, f"stdout mismatch: vm={vm.stdout!r} native={nat.stdout!r}"
    if vm.returncode != nat.returncode:
        return False, f"exit mismatch: vm={vm.returncode} native={nat.returncode}"
    traps_vm = TRAP_RE.findall(vm.stderr)
    traps_nat = TRAP_RE.findall(nat.stderr)
    if traps_vm != traps_nat:
        return False, f"trap mismatch: vm={traps_vm} native={traps_nat}"
    return True, "ok"


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--bin", default="build/lang")
    ap.add_argument("paths", nargs="*", default=[])
    args = ap.parse_args(argv)
    paths = args.paths or ["tests/vm", "tests/differential/corpus"]
    files: list[str] = []
    for p in paths:
        if os.path.isdir(p):
            files.extend(sorted(glob.glob(os.path.join(p, "**", "*.lore"),
                                          recursive=True)))
        elif os.path.isfile(p):
            files.append(p)
    if not files:
        print("differential: no input files", file=sys.stderr)
        return 1
    passed = failed = skipped = 0
    failures: list[str] = []
    with tempfile.TemporaryDirectory(prefix="lang-diff-") as tmp:
        for i, path in enumerate(files):
            sub = os.path.join(tmp, str(i))
            os.makedirs(sub, exist_ok=True)
            try:
                ok, detail = compare_one(args.bin, path, sub)
            except Exception as exc:  # pragma: no cover - harness safety
                ok, detail = False, f"harness error: {exc}"
            if ok and detail.startswith("skip"):
                skipped += 1
            elif ok:
                passed += 1
            else:
                failed += 1
                failures.append(f"{path}: {detail}")
                print(f"differential: FAIL {path}: {detail}", file=sys.stderr)
    print(f"differential: {'OK' if failed == 0 else 'FAILED'} "
          f"(passed={passed} skipped={skipped} failed={failed})")
    return 0 if failed == 0 else 1


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
