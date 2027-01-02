#!/usr/bin/env python3
"""Self-tests for benchmarks/scale/scale_gate.py (stdlib unittest only).

Run from the repository root:

  python3 benchmarks/scale/test_scale_gate.py -v

Pure budget-comparison tests always run.  The CLI integration tests use the
real ``build/lang`` binary and a small 12k-LOC corpus when the binary exists;
they are skipped if ``build/lang`` has not been built yet.
"""
from __future__ import annotations

import json
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
LANG_ROOT = HERE.parents[1]
SCALE_GATE = HERE / "scale_gate.py"
sys.path.insert(0, str(HERE))
import scale_gate  # noqa: E402


SYNTHETIC_TARGETS = {
    "incremental_check_1m_loc_ms": 20.0,
    "cold_check_100m_loc_s": 3.0,
    "noop_check_ms": 10.0,
    "incremental_check_100m_loc_ms": 100.0,
}


class PureBudgetTests(unittest.TestCase):
  def test_compare_budget_boundaries(self) -> None:
    self.assertTrue(scale_gate.compare_budget(19.999, 20.0))
    self.assertTrue(scale_gate.compare_budget(20.0, 20.0))
    self.assertFalse(scale_gate.compare_budget(20.001, 20.0))
    self.assertTrue(scale_gate.compare_budget(2.999, 3.0, "<"))
    self.assertFalse(scale_gate.compare_budget(3.0, 3.0, "<"))
    self.assertTrue(scale_gate.compare_budget(41.0, 40.0, ">="))
    with self.assertRaises(ValueError):
      scale_gate.compare_budget(float("nan"), 20.0)
    with self.assertRaises(ValueError):
      scale_gate.compare_budget(1.0, 2.0, "!=")

  def test_budget_scale_matching(self) -> None:
    self.assertIsNone(scale_gate.budget_scale_for_loc(12_000))
    self.assertIsNone(scale_gate.budget_scale_for_loc(20_000))
    self.assertEqual(scale_gate.budget_scale_for_loc(1_000_000), "1m")
    self.assertEqual(scale_gate.budget_scale_for_loc(100_000_000), "100m")

  def test_1m_incremental_budget_pass_and_fail(self) -> None:
    pass_checks = scale_gate.evaluate_budgets(
        1_000_000,
        {"cold_check_ms": 500.0, "warm_check_ms": 5.0,
         "leaf_edit_check_ms": 15.0},
        SYNTHETIC_TARGETS)
    self.assertEqual(len(pass_checks), 1)
    self.assertEqual(pass_checks[0]["budget_key"],
                     "incremental_check_1m_loc_ms")
    self.assertTrue(pass_checks[0]["ok"])

    fail_checks = scale_gate.evaluate_budgets(
        1_000_000,
        {"cold_check_ms": 500.0, "warm_check_ms": 5.0,
         "leaf_edit_check_ms": 25.0},
        SYNTHETIC_TARGETS)
    self.assertFalse(fail_checks[0]["ok"])

  def test_100m_budgets_pass_and_fail(self) -> None:
    good = {"cold_check_ms": 2500.0, "warm_check_ms": 5.0,
            "leaf_edit_check_ms": 50.0}
    checks = scale_gate.evaluate_budgets(100_000_000, good, SYNTHETIC_TARGETS)
    self.assertEqual(
        [c["budget_key"] for c in checks],
        ["cold_check_100m_loc_s", "noop_check_ms",
         "incremental_check_100m_loc_ms"])
    self.assertTrue(all(c["ok"] for c in checks))
    self.assertEqual(checks[0]["limit_ms"], 3000.0)

    for key, bad_value in (("cold_check_ms", 3500.0),
                           ("warm_check_ms", 12.0),
                           ("leaf_edit_check_ms", 150.0)):
      scenarios = dict(good)
      scenarios[key] = bad_value
      checks = scale_gate.evaluate_budgets(100_000_000, scenarios,
                                           SYNTHETIC_TARGETS)
      self.assertFalse(all(c["ok"] for c in checks), key)

  def test_quick_loc_has_no_absolute_budgets(self) -> None:
    scenarios = {"cold_check_ms": 10.0, "warm_check_ms": 2.0,
                 "leaf_edit_check_ms": 3.0}
    self.assertEqual(scale_gate.evaluate_budgets(12_000, scenarios,
                                                 SYNTHETIC_TARGETS), [])
    report, reasons = scale_gate._budget_report(
        "spec/budgets.toml", SYNTHETIC_TARGETS, 12_000, scenarios, True)
    self.assertFalse(report["enforced"])
    self.assertEqual(report["checks"], [])
    self.assertEqual(reasons, [])

  def test_budget_report_reasons_on_failure(self) -> None:
    scenarios = {"cold_check_ms": 500.0, "warm_check_ms": 5.0,
                 "leaf_edit_check_ms": 25.0}
    report, reasons = scale_gate._budget_report(
        "spec/budgets.toml", SYNTHETIC_TARGETS, 1_000_000, scenarios, True)
    self.assertTrue(report["enforced"])
    self.assertFalse(report["ok"])
    self.assertEqual(len(reasons), 1)
    self.assertIn("incremental_check_1m_loc_ms", reasons[0])


class IntegrationTests(unittest.TestCase):
  binary: str | None = None
  tmp_obj: tempfile.TemporaryDirectory | None = None
  base: Path | None = None

  @classmethod
  def setUpClass(cls) -> None:
    candidate = LANG_ROOT / "build" / "lang"
    if not candidate.is_file() or not os.access(candidate, os.X_OK):
      raise RuntimeError(
          f"{candidate} not built; run 'make' in {LANG_ROOT} first (no skip policy)")
    cls.binary = str(candidate)
    cls.tmp_obj = tempfile.TemporaryDirectory(prefix="lang_scale_gate_test_")
    cls.base = Path(cls.tmp_obj.name)

  @classmethod
  def tearDownClass(cls) -> None:
    if cls.tmp_obj is not None:
      cls.tmp_obj.cleanup()

  def _run_gate(self, extra: list[str], workdir: Path,
                receipt: Path | None = None) -> subprocess.CompletedProcess:
    cmd = [sys.executable, str(SCALE_GATE)]
    if "--bin" not in extra:
      cmd.extend(["--bin", self.binary or ""])
    cmd.extend(extra)
    cmd.extend(["--workdir", str(workdir)])
    if receipt is not None:
      cmd.extend(["--json", str(receipt)])
    return subprocess.run(cmd, cwd=str(LANG_ROOT), text=True,
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                          timeout=120)

  def test_quick_12k_receipt_determinism_and_incremental(self) -> None:
    assert self.base is not None
    r1 = self.base / "receipt1.json"
    r2 = self.base / "receipt2.json"
    w1 = self.base / "work1"
    w2 = self.base / "work2"
    common = ["--quick", "--loc", "12000", "--packages", "4",
              "--topology", "mix", "--profile", "mixed", "--seed", "7"]
    p1 = self._run_gate(common, w1, r1)
    self.assertEqual(p1.returncode, 0, p1.stdout + p1.stderr)
    self.assertTrue(r1.is_file())
    rec1 = json.loads(r1.read_text(encoding="utf-8"))
    p2 = self._run_gate(common, w2, r2)
    self.assertEqual(p2.returncode, 0, p2.stdout + p2.stderr)
    rec2 = json.loads(r2.read_text(encoding="utf-8"))

    self.assertEqual(rec1["schema_version"], 1)
    self.assertEqual(rec1["kind"], "scale-gate")
    self.assertEqual(rec1["loc"], 12000)
    self.assertEqual(rec1["packages"], 4)
    self.assertEqual(rec1["topology"], "mix")
    self.assertEqual(rec1["profile"], "mixed")
    self.assertEqual(
        set(rec1),
        {"schema_version", "kind", "loc", "packages", "topology", "profile",
         "host", "scenarios", "counts", "budgets", "ok"})
    self.assertTrue(rec1["ok"])
    self.assertEqual(
        set(rec1["scenarios"]),
        {"cold_check_ms", "warm_check_ms", "leaf_edit_check_ms"})
    for value in rec1["scenarios"].values():
      self.assertIsInstance(value, (int, float))
      self.assertGreater(value, 0)
    self.assertEqual(rec1["counts"]["warm_files_checked"], 0)
    self.assertEqual(rec1["counts"]["edit_files_checked"], 1)
    self.assertGreater(rec1["counts"]["cold_files_checked"], 0)
    self.assertIn("cpu_count", rec1["host"])
    self.assertIn("compile_targets", rec1["budgets"])
    self.assertFalse(rec1["budgets"]["enforced"])
    self.assertEqual(rec1["budgets"]["checks"], [])

    # Deterministic receipt fields (timings naturally vary run to run).
    for key in ("schema_version", "kind", "loc", "packages", "topology",
                "profile", "host", "counts", "budgets", "ok"):
      self.assertEqual(rec1[key], rec2[key], key)

  def test_quick_gate_mode_has_no_absolute_budget_checks(self) -> None:
    assert self.base is not None
    receipt = self.base / "gate_quick.json"
    workdir = self.base / "work_gate_quick"
    proc = self._run_gate(
        ["--quick", "--loc", "12000", "--packages", "4", "--gate"], workdir,
        receipt)
    self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)
    rec = json.loads(receipt.read_text(encoding="utf-8"))
    self.assertTrue(rec["ok"])
    self.assertTrue(rec["budgets"]["gate_requested"])
    self.assertIsNone(rec["budgets"]["scale"])
    self.assertFalse(rec["budgets"]["enforced"])
    self.assertEqual(rec["budgets"]["checks"], [])

  def test_missing_binary_exits_2_with_clear_error(self) -> None:
    assert self.base is not None
    proc = self._run_gate(
        ["--quick", "--loc", "12000", "--bin",
         str(self.base / "does-not-exist-lang")],
        self.base / "work_missing")
    self.assertEqual(proc.returncode, 2)
    self.assertIn("compiler binary not found", proc.stderr)

  def test_large_loc_refused_without_allow_large(self) -> None:
    assert self.base is not None
    workdir = self.base / "work_large"
    receipt = self.base / "large.json"
    proc = self._run_gate(
        ["--loc", str(scale_gate.LARGE_LOC_LIMIT + 1)], workdir, receipt)
    self.assertEqual(proc.returncode, 2)
    self.assertIn("--allow-large", proc.stderr)
    self.assertFalse(receipt.exists())
    self.assertFalse(workdir.exists())

  def test_missing_budgets_file_exits_2(self) -> None:
    assert self.base is not None
    proc = self._run_gate(
        ["--quick", "--loc", "12000", "--budgets",
         str(self.base / "no-budgets.toml")],
        self.base / "work_nobudget")
    self.assertEqual(proc.returncode, 2)
    self.assertIn("budgets file not found", proc.stderr)


if __name__ == "__main__":
  unittest.main()
