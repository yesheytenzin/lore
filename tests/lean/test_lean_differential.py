#!/usr/bin/env python3
"""Tests for Lean x86-64 differential corpora and full-corpus gating.

Exercises the real `tests/differential/run_diff.py` harness with the
`lean-x64` engine: supported corpus parity against native direct, explicit
unsupported-feature handling (failure by default, `unsupported` only with
`--allow-unsupported`), `--min-passed` guards, hyphenated engine-pair parsing,
and curated corpus breadth.
"""
from __future__ import annotations

import json
import os
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
RUN_DIFF = ROOT / "tests" / "differential" / "run_diff.py"
LANG = ROOT / "build" / "lang"
CHECKS = 0


def check(cond, msg):
    global CHECKS
    if not cond:
        raise AssertionError(msg)
    CHECKS += 1


def run_diff(args, timeout=300):
    return subprocess.run([sys.executable, str(RUN_DIFF), *args],
                          cwd=str(ROOT), text=True, stdout=subprocess.PIPE,
                          stderr=subprocess.PIPE, timeout=timeout)


def main() -> int:
    if not LANG.exists():
        raise SystemExit(f"missing compiler binary: {LANG}")

    # Curated corpus breadth and fast pair parsing with hyphenated engine name.
    listing = run_diff(["--pair", "direct-lean-x64", "--corpus", "lean-x64",
                        "--list"])
    check(listing.returncode == 0,
          f"lean-x64 --list failed: {listing.stderr}")
    files = [line for line in listing.stdout.splitlines() if line.strip()]
    check(len(files) >= 30, f"lean-x64 curated corpus too small: {len(files)}")

    # Fast supported corpus passes against native direct (the default engine);
    # explicit legacy VM pairs are optional and only tested when built.
    ver = json.loads(subprocess.run(
        [str(LANG), "version", "--json"], cwd=str(ROOT), text=True,
        stdout=subprocess.PIPE, check=True).stdout)
    pairs = ["direct-lean-x64"]
    if ver.get("vm_available"):
        pairs.append("vm-lean-x64")
    for pair in pairs:
        p = run_diff(["--pair", pair, "--corpus", "lean-x64-fast", "--json"])
        check(p.returncode == 0,
              f"{pair} fast differential failed: {p.stderr}")
        payload = json.loads(p.stdout)
        check(payload["schema_version"] == 1, "bad diff schema")
        check(payload["pair"] == pair, f"unexpected pair {payload['pair']}")
        check(payload["failed"] == 0, f"{pair} had failures: {payload}")
        check(payload["skipped"] == 0, f"{pair} skipped fixtures: {payload}")
        check(payload["unsupported"] == 0,
              f"{pair} classed supported fixture unsupported: {payload}")
        check(payload["passed"] == 12,
              f"{pair} expected 12 passed, got {payload['passed']}")

    # Full corpus preset still includes many fixtures outside the Lean subset,
    # while the curated preset has only supported ones.
    full_list = run_diff(["--corpus", "full", "--list"])
    check(full_list.returncode == 0, "full --list failed")
    check(len(full_list.stdout.splitlines()) > len(files),
          "full corpus is not broader than lean-x64 preset")

    with tempfile.TemporaryDirectory(prefix="lean-x64-diff-") as td:
        tmp = Path(td)
        unsupported = tmp / "unsupported.lore"
        unsupported.write_text(
            'fn main() -> i32 { str a = "x"; str b = "y"; '
            'str c = a + b; return 0; }\n',
            encoding="utf-8")

        # Unsupported IR fails by default (no silent pass/skip).
        p = run_diff(["--pair", "direct-lean-x64", "--json", str(unsupported)])
        check(p.returncode == 1, f"unsupported fixture should fail: {p}")
        payload = json.loads(p.stdout)
        check(payload["failed"] == 1 and payload["passed"] == 0,
              f"unexpected failure payload: {payload}")
        check(payload["unsupported"] == 0, payload)
        check("lean-x64 subset" in p.stderr or
              "outside the bounded" in p.stderr,
              f"missing unsupported detail: {p.stderr}")

        # Nightly mode records it explicitly as unsupported, never passed.
        p = run_diff(["--pair", "direct-lean-x64", "--allow-unsupported",
                      "--json", str(unsupported)])
        check(p.returncode == 0, f"--allow-unsupported failed: {p}")
        payload = json.loads(p.stdout)
        check(payload["failed"] == 0, payload)
        check(payload["passed"] == 0, payload)
        check(payload["unsupported"] == 1, payload)
        check(payload["results"][0]["status"] == "unsupported", payload)
        check("outside the bounded" in payload["results"][0]["detail"],
              payload)

        # --min-passed rejects an all-unsupported run.
        p = run_diff(["--pair", "direct-lean-x64", "--allow-unsupported",
                      "--min-passed", "1", "--json", str(unsupported)])
        check(p.returncode == 1, f"--min-passed did not fail: {p}")
        check("min-passed" in p.stderr, p.stderr)
        payload = json.loads(p.stdout)
        check(payload["passed"] == 0 and payload["unsupported"] == 1,
              payload)

    # --allow-unsupported is rejected for non-Lean pairs.
    p = run_diff(["--pair", "direct-llvm", "--allow-unsupported", "--list"])
    check(p.returncode == 2 and "only valid" in p.stderr,
          f"allow-unsupported guard failed: {p}")

    # Malformed pair still rejected.
    p = run_diff(["--pair", "direct-direct", "--list"])
    check(p.returncode == 2, f"same-engine pair should be rejected: {p}")

    print(f"test_lean_differential: {CHECKS} checks passed")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except AssertionError as exc:
        print(f"FAIL: {exc}", file=sys.stderr)
        raise SystemExit(1)
