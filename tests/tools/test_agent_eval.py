#!/usr/bin/env python3
"""Tests for scripts/agent-eval.py (stdlib unittest only)."""
from __future__ import annotations

import hashlib
import importlib.util
import json
import os
import re
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
SCRIPT = ROOT / "scripts" / "agent-eval.py"
LANG = ROOT / "build" / "lang"
VOLATILE_KEYS = {
    "raw_runs_ms",
    "median_ms",
    "p95_ms",
    "min_ms",
    "max_ms",
}


def load_module():
    spec = importlib.util.spec_from_file_location("agent_eval", SCRIPT)
    if spec is None or spec.loader is None:
        raise AssertionError("cannot load agent-eval.py")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def stable_projection(value):
    if isinstance(value, dict):
        return {
            key: stable_projection(item)
            for key, item in value.items()
            if key not in VOLATILE_KEYS
        }
    if isinstance(value, list):
        return [stable_projection(item) for item in value]
    return value


def snapshot(paths: list[Path]) -> dict[str, str]:
    entries: dict[str, str] = {}
    for base in paths:
        if base.is_file():
            entries[str(base)] = hashlib.sha256(base.read_bytes()).hexdigest()
        elif base.exists():
            for p in sorted(base.rglob("*")):
                if p.is_file():
                    entries[str(p)] = hashlib.sha256(p.read_bytes()).hexdigest()
    return entries


def run_eval(args: list[str], timeout: int = 90) -> subprocess.CompletedProcess:
    return subprocess.run(
        [sys.executable, str(SCRIPT), *args],
        cwd=str(ROOT),
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        timeout=timeout,
        check=False,
    )


class AgentEvalTest(unittest.TestCase):
    def setUp(self) -> None:
        self._td = tempfile.TemporaryDirectory(prefix="lore-agent-eval-test-")
        self.tmp = Path(self._td.name)
        if not LANG.exists():
            self.fail(f"missing {LANG}; run make build/lang first")

    def tearDown(self) -> None:
        self._td.cleanup()

    def test_self_test(self) -> None:
        proc = run_eval(["--self-test"], timeout=30)
        self.assertEqual(proc.returncode, 0, proc.stderr.decode())
        self.assertIn(b"agent-eval self-test: OK", proc.stdout)

    def test_diagnostic_validator_rejects_bad_shape(self) -> None:
        mod = load_module()
        good = {
            "code": "E0200",
            "message": "return type mismatch",
            "file": "x.lore",
            "line": 1,
            "column": 2,
            "end_line": 1,
            "end_column": 3,
            "severity": "error",
        }
        self.assertEqual(mod.validate_diagnostic(good), [])
        self.assertTrue(mod.validate_diagnostic(dict(good, code="E12")))
        self.assertTrue(mod.validate_diagnostic(dict(good, column=4, end_column=1)))
        self.assertTrue(mod.validate_diagnostic(dict(good, message="\x1b[31mred")))

    def test_receipt_schema_determinism_and_metrics(self) -> None:
        out_a = self.tmp / "a.json"
        out_b = self.tmp / "b.json"
        proc_a = run_eval(["--quick", "--json", str(out_a)])
        self.assertEqual(proc_a.returncode, 0, proc_a.stderr.decode())
        proc_b = run_eval(["--quick", "--json", str(out_b)])
        self.assertEqual(proc_b.returncode, 0, proc_b.stderr.decode())
        text_a = out_a.read_text(encoding="utf-8")
        text_b = out_b.read_text(encoding="utf-8")
        self.assertTrue(text_a.endswith("}\n"))
        self.assertNotIn(str(ROOT), text_a)
        self.assertNotIn(str(self.tmp), text_a)
        for bad_key in ("created_utc", "timestamp", "date_time"):
            self.assertNotIn(f'"{bad_key}"', text_a)
        data_a = json.loads(text_a)
        data_b = json.loads(text_b)
        self.assertEqual(data_a["schema_version"], 1)
        self.assertEqual(data_a["kind"], "agent-eval")
        self.assertEqual(data_a["quick"], True)
        self.assertTrue(data_a["ok"])
        self.assertEqual(data_a["failures"], [])
        self.assertEqual(stable_projection(data_a), stable_projection(data_b))
        self.assertRegex(
            data_a["compiler"]["sha256"], re.compile(r"^[0-9a-f]{64}$")
        )
        for key in ("platform", "machine", "python_version"):
            self.assertTrue(data_a["host"][key])
        metrics = data_a["metrics"]
        for key in ("check_latency", "diagnostics", "machine_surface",
                    "proof_boundedness", "repeated_mistakes"):
            self.assertIn(key, metrics)
            self.assertTrue(metrics[key]["ok"], key)
        latency = metrics["check_latency"]
        self.assertGreater(latency["cold"]["median_ms"], 0)
        self.assertGreater(latency["warm"]["median_ms"], 0)
        self.assertGreaterEqual(latency["cold"]["p95_ms"],
                                latency["cold"]["median_ms"])
        self.assertEqual(latency["cold"]["valid_runs"],
                         data_a["config"]["check_runs"])
        self.assertEqual(latency["warm"]["valid_runs"],
                         data_a["config"]["check_runs"])
        self.assertTrue(latency["fixture_unchanged"])
        diag = metrics["diagnostics"]
        self.assertTrue(diag["all_json_valid"])
        self.assertTrue(diag["all_deterministic"])
        self.assertTrue(diag["all_diagnostics_valid"])
        self.assertGreater(diag["diagnostics_checked"], 0)
        self.assertEqual(diag["diagnostics_with_valid_code"],
                         diag["diagnostics_checked"])
        surface = metrics["machine_surface"]
        self.assertTrue(surface["coverage_ok"])
        self.assertEqual(surface["json_cases_passed"],
                         surface["json_cases_total"])
        self.assertEqual(surface["help_commands_missing"], [])
        proof = metrics["proof_boundedness"]
        self.assertTrue(proof["within_budget"])
        self.assertTrue(proof["proof_dir_unchanged"])
        self.assertEqual(proof["valid_runs"], data_a["config"]["proof_runs"])
        self.assertGreater(proof["timing"]["median_ms"], 0)
        strict = metrics["repeated_mistakes"]
        self.assertEqual(strict["violations_total"], 0)
        self.assertEqual(strict["by_rule"], {})

    def test_no_hidden_state(self) -> None:
        watched = [
            ROOT / "tests" / "conformance",
            ROOT / "proofs" / "lean",
            ROOT / ".lang",
            ROOT / ".lang-cache",
        ]
        before = snapshot(watched)
        out = self.tmp / "state.json"
        proc = run_eval(["--quick", "--json", str(out)])
        self.assertEqual(proc.returncode, 0, proc.stderr.decode())
        after = snapshot(watched)
        self.assertEqual(before, after)

    def test_policy_regression_fails_nonzero_with_receipt(self) -> None:
        out = self.tmp / "fail.json"
        proc = run_eval([
            "--quick", "--json", str(out), "--check-budget-ms", "0",
        ])
        self.assertEqual(proc.returncode, 1, proc.stderr.decode())
        self.assertTrue(out.exists())
        data = json.loads(out.read_text(encoding="utf-8"))
        self.assertFalse(data["ok"])
        self.assertTrue(
            any("check_latency" in item for item in data["failures"]),
            data["failures"],
        )
        self.assertFalse(data["metrics"]["check_latency"]["ok"])

    def test_missing_compiler_fails_loudly(self) -> None:
        out = self.tmp / "missing.json"
        proc = run_eval([
            "--quick", "--json", str(out), "--lang",
            str(self.tmp / "absent-lang"),
        ], timeout=30)
        self.assertNotEqual(proc.returncode, 0)
        self.assertNotIn(b"Traceback", proc.stderr)
        self.assertIn(b"agent-eval: error:", proc.stderr)
        self.assertFalse(out.exists())


if __name__ == "__main__":
    unittest.main()
