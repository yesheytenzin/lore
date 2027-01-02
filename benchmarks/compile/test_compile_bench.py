#!/usr/bin/env python3
"""Self-tests for benchmarks/compile/compile_bench.py (stdlib unittest).

Run from the repository root:

  python3 benchmarks/compile/test_compile_bench.py -v
"""
from __future__ import annotations

import json
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO_ROOT = HERE.parents[1]
RUNNER = HERE / "compile_bench.py"
CORPUS_CLI = HERE / "scale_corpus.py"
DEFAULT_TOOLCHAINS = HERE / "toolchains.json"
DEFAULT_SCALE_BUDGETS = HERE / "scale_budgets.json"
sys.path.insert(0, str(HERE))
import compile_bench  # noqa: E402
import scale_corpus  # noqa: E402


class PureTests(unittest.TestCase):
  def test_summarize_median_p95_variance(self) -> None:
    summary = compile_bench.summarize([10.0, 20.0, 30.0, 40.0])
    self.assertEqual(summary["median"], 25.0)
    self.assertEqual(summary["p95"], 40.0)
    self.assertAlmostEqual(summary["variance"], 166.667, places=3)
    self.assertAlmostEqual(summary["stdev"], 12.91, places=2)
    self.assertEqual(summary["min"], 10.0)
    self.assertEqual(summary["max"], 40.0)
    self.assertEqual(compile_bench.summarize([]),
                     {"median": 0.0, "p95": 0.0, "variance": 0.0,
                      "stdev": 0.0, "min": 0.0, "max": 0.0})

  def test_generation_is_deterministic_and_seeded(self) -> None:
    for tool in compile_bench.TOOL_NAMES:
      for mode in ("single", "multi"):
        a = compile_bench.program_files(tool, mode, 7, 3, 2, False)
        b = compile_bench.program_files(tool, mode, 7, 3, 2, False)
        c = compile_bench.program_files(tool, mode, 8, 3, 2, False)
        self.assertEqual(a, b, f"{tool}/{mode} not deterministic")
        self.assertNotEqual(compile_bench.corpus_hash(a),
                            compile_bench.corpus_hash(c),
                            f"{tool}/{mode} ignored seed")
        edited = compile_bench.program_files(tool, mode, 7, 3, 2, True)
        changed = [rel for rel in sorted(a) if a[rel] != edited[rel]]
        self.assertEqual(len(changed), 1,
                         f"{tool}/{mode} edit changed {changed}")

  def test_reference_output_changes_after_edit(self) -> None:
    for mode in ("single", "multi"):
      original = compile_bench.reference_output(1, mode, 4, 2, False)
      edited = compile_bench.reference_output(1, mode, 4, 2, True)
      self.assertNotEqual(original, edited, mode)
    self.assertEqual(
        compile_bench.edit_step_index("single", 4, 2), 0)
    self.assertEqual(
        compile_bench.edit_step_index("multi", 4, 2), 6)
    for mode in ("single", "multi"):
      base = compile_bench.reference_output(1, mode, 4, 2, False)
      self.assertEqual(
          compile_bench.reference_output(1, mode, 4, 2, True, edit="root")
          != base, True)
      self.assertEqual(
          compile_bench.reference_output(1, mode, 4, 2, True,
                                         edit="whitespace"), base)
      self.assertEqual(
          compile_bench.reference_output(1, mode, 4, 2, True,
                                         edit="import"), base)

  def test_edit_variants_change_one_root_file_and_are_deterministic(self) -> None:
    for tool in compile_bench.TOOL_NAMES:
      for mode, edit in (("single", "whitespace"),
                         ("multi", "root"),
                         ("multi", "import")):
        base = compile_bench.generated_files(tool, mode, 7, 4, 2, False)
        edited = compile_bench.generated_files(tool, mode, 7, 4, 2, True,
                                               edit)
        edited2 = compile_bench.generated_files(tool, mode, 7, 4, 2, True,
                                                edit)
        self.assertEqual(edited, edited2, f"{tool}/{mode}/{edit}")
        changed = [rel for rel in sorted(base) if base[rel] != edited[rel]]
        self.assertEqual(changed, [compile_bench._root_rel(tool)],
                         f"{tool}/{mode}/{edit}")
    self.assertEqual(
        compile_bench.scaling_jobs(12, 8), [1, 2, 4, 8])
    self.assertEqual(
        compile_bench.scaling_jobs(6, 8), [1, 2, 4, 6])
    self.assertEqual(compile_bench.scaling_jobs(1, 8), [1])
    self.assertEqual(compile_bench.scaling_jobs(64, 4), [1, 2, 4])

  def test_missing_and_mismatched_toolchains_fail_loud(self) -> None:
    base = json.loads(DEFAULT_TOOLCHAINS.read_text(encoding="utf-8"))
    with tempfile.TemporaryDirectory(prefix="compile_bench_tools_") as td:
      root = Path(td)
      missing_manifest = json.loads(json.dumps(base))
      missing_manifest["tools"]["gcc"]["binary"] = (
          "compile-bench-missing-tool-does-not-exist")
      missing_path = root / "missing.json"
      missing_path.write_text(json.dumps(missing_manifest), encoding="utf-8")
      out = root / "missing-status.json"
      proc = subprocess.run(
          [sys.executable, str(RUNNER), "--status",
           "--toolchains", str(missing_path), "--json", str(out)],
          cwd=str(REPO_ROOT), text=True, stdout=subprocess.PIPE,
          stderr=subprocess.PIPE, timeout=60, check=False)
      self.assertEqual(proc.returncode, 2, proc.stdout + proc.stderr)
      status = json.loads(out.read_text(encoding="utf-8"))
      self.assertFalse(status["ok"])
      self.assertIn("gcc", status["missing"])
      self.assertFalse(status["tools"]["gcc"]["available"])

      mismatch = json.loads(json.dumps(base))
      mismatch["tools"]["gcc"]["pinned_version"] = "0.0.0-not-real"
      mismatch_path = root / "mismatch.json"
      mismatch_path.write_text(json.dumps(mismatch), encoding="utf-8")
      out2 = root / "mismatch-status.json"
      proc2 = subprocess.run(
          [sys.executable, str(RUNNER), "--status",
           "--toolchains", str(mismatch_path), "--json", str(out2)],
          cwd=str(REPO_ROOT), text=True, stdout=subprocess.PIPE,
          stderr=subprocess.PIPE, timeout=60, check=False)
      self.assertEqual(proc2.returncode, 2, proc2.stdout + proc2.stderr)
      status2 = json.loads(out2.read_text(encoding="utf-8"))
      self.assertFalse(status2["ok"])
      self.assertIn("gcc", status2["mismatched"])
      self.assertFalse(status2["tools"]["gcc"]["pinned"])

  def test_binary_output_mismatch_is_detected(self) -> None:
    with tempfile.TemporaryDirectory(prefix="compile_bench_parity_") as td:
      root = Path(td)
      good = root / "good"
      good.write_text("#!/bin/sh\nprintf '42\\n'\n", encoding="utf-8")
      good.chmod(0o755)
      bad = root / "bad"
      bad.write_text("#!/bin/sh\nprintf '0\\n'\n", encoding="utf-8")
      bad.chmod(0o755)
      ok = compile_bench.check_binary_output(good, "42\n", 10)
      self.assertTrue(ok["output_matches"])
      self.assertEqual(ok["exit"], 0)
      mismatch = compile_bench.check_binary_output(bad, "42\n", 10)
      self.assertFalse(mismatch["output_matches"])

  def test_measure_command_failure_and_timeout(self) -> None:
    py = sys.executable
    with tempfile.TemporaryDirectory(prefix="compile_bench_measure_") as td:
      env = dict(os.environ)
      r = compile_bench.measure_command(
          [py, "-c", "import sys; sys.exit(3)"], Path(td), env, 10)
      self.assertEqual(r["exit"], 3)
      self.assertFalse(r["timed_out"])
      t = compile_bench.measure_command(
          [py, "-c", "import time; time.sleep(5)"], Path(td), env, 0.2)
      self.assertTrue(t["timed_out"])
      self.assertEqual(t["exit"], -9)

  def test_scale_generator_determinism_shape_and_edits(self) -> None:
    with tempfile.TemporaryDirectory(prefix="compile_scale_gen_") as td:
      root = Path(td)
      a = root / "a"
      b = root / "b"
      c = root / "c"
      meta_a = scale_corpus.write_corpus(a, 3, 40, 7)
      meta_b = scale_corpus.write_corpus(b, 3, 40, 7)
      scale_corpus.write_corpus(c, 3, 40, 8)
      self.assertEqual(meta_a["corpus_sha256"], meta_b["corpus_sha256"])
      self.assertEqual(scale_corpus.tree_hash(a), scale_corpus.tree_hash(b))
      self.assertNotEqual(scale_corpus.tree_hash(a),
                          scale_corpus.tree_hash(c))
      self.assertEqual(meta_a["source_lines"], 3 * 40 + 7)
      self.assertEqual(meta_a["target_loc"], 120)
      self.assertEqual(meta_a["files"], 4)
      for rel, expected in (("src/part_0.lore", 40),
                            ("src/part_1.lore", 40),
                            ("src/part_2.lore", 40),
                            ("src/main.lore", 7)):
        lines = (a / rel).read_text(encoding="utf-8").splitlines()
        self.assertEqual(len(lines), expected, rel)
      base_out = scale_corpus.reference_output(7, 3, 40, False)
      val_out = scale_corpus.reference_output(7, 3, 40, True, "value")
      root_out = scale_corpus.reference_output(7, 3, 40, True, "root")
      self.assertNotEqual(base_out, val_out)
      self.assertNotEqual(base_out, root_out)
      for edit, expected_out, want_changed in (
          ("value", val_out, ["src/part_2.lore"]),
          ("root", root_out, ["src/main.lore"]),
          ("import", base_out, ["src/main.lore"]),
          ("whitespace", base_out, ["src/main.lore"]),
      ):
        trial = root / f"edit_{edit}"
        shutil.copytree(a, trial)
        changed = scale_corpus.apply_scale_edit(trial, 3, 40, 7, edit)
        self.assertEqual(changed, want_changed, edit)
        manifest_c = scale_corpus.tree_manifest(trial)
        diff = [rel for rel in manifest_c
                if manifest_c[rel] != scale_corpus.tree_manifest(a)[rel]]
        self.assertEqual(diff, want_changed, edit)
        self.assertEqual(
            scale_corpus.reference_output(7, 3, 40, True, edit),
            expected_out, edit)
      self.assertEqual(scale_corpus.reference_output(
          7, 3, 40, True, "import"), base_out)
      self.assertEqual(scale_corpus.reference_output(
          7, 3, 40, True, "whitespace"), base_out)

  def test_scale_generator_cli_check_same_and_large_guard(self) -> None:
    with tempfile.TemporaryDirectory(prefix="compile_scale_cli_") as td:
      root = Path(td)
      for name, seed in (("a", 5), ("b", 5), ("c", 6)):
        proc = subprocess.run(
            [sys.executable, str(CORPUS_CLI), "--modules", "2",
             "--lines-per-module", "20", "--seed", str(seed),
             "--out", str(root / name), "--json"],
            cwd=str(REPO_ROOT), text=True, stdout=subprocess.PIPE,
            stderr=subprocess.PIPE, timeout=30, check=False)
        self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)
        meta = json.loads(proc.stdout)
        self.assertEqual(meta["kind"], "compile-scale-corpus")
        self.assertEqual(meta["source_lines"], 2 * 20 + 7)
      same = subprocess.run(
          [sys.executable, str(CORPUS_CLI), "--check-same",
           str(root / "a"), str(root / "b")],
          cwd=str(REPO_ROOT), text=True, stdout=subprocess.PIPE,
          stderr=subprocess.PIPE, timeout=30, check=False)
      self.assertEqual(same.returncode, 0, same.stdout + same.stderr)
      diff = subprocess.run(
          [sys.executable, str(CORPUS_CLI), "--check-same",
           str(root / "a"), str(root / "c")],
          cwd=str(REPO_ROOT), text=True, stdout=subprocess.PIPE,
          stderr=subprocess.PIPE, timeout=30, check=False)
      self.assertEqual(diff.returncode, 1)
      refused = subprocess.run(
          [sys.executable, str(CORPUS_CLI), "--loc", "6000000",
           "--out", str(root / "large")],
          cwd=str(REPO_ROOT), text=True, stdout=subprocess.PIPE,
          stderr=subprocess.PIPE, timeout=30, check=False)
      self.assertEqual(refused.returncode, 2)
      self.assertIn("--allow-large", refused.stderr)
      self.assertFalse((root / "large").exists())

  def test_scale_jobs_oversubscription_and_budget_validation(self) -> None:
    self.assertEqual(
        compile_bench.parse_scale_jobs("1,2,4", 12), [1, 2, 4])
    for bad, available in (("0,1", 12), ("2,4", 12), ("1,4,4", 12),
                           ("1,13", 12), ("1,65", 64), ("x", 12)):
      with self.assertRaises(compile_bench.SetupError, msg=bad):
        compile_bench.parse_scale_jobs(bad, available)
    with self.assertRaises(compile_bench.SetupError):
      compile_bench.scaling_jobs(128, 65)
    budgets = compile_bench.load_scale_budgets(DEFAULT_SCALE_BUDGETS)
    self.assertEqual(budgets["claim_status"], "not-claimed")
    self.assertEqual(budgets["required_scale"]["target_loc"], 100_000_000)
    unqualified = compile_bench.claim_status_document(
        budgets, DEFAULT_SCALE_BUDGETS,
        {"cpu_count": 12, "memory_gib": 15.0}, gate_requested=False)
    self.assertFalse(unqualified["claimed"])
    self.assertEqual(unqualified["status"], "not-claimed")
    self.assertFalse(unqualified["host_qualified"])
    self.assertTrue(any("logical CPUs" in r for r in unqualified["reasons"]))
    with tempfile.TemporaryDirectory(prefix="compile_scale_budget_") as td:
      root = Path(td)
      missing = root / "missing.json"
      with self.assertRaises(compile_bench.SetupError):
        compile_bench.load_scale_budgets(missing)
      bad = json.loads(DEFAULT_SCALE_BUDGETS.read_text(encoding="utf-8"))
      del bad["thresholds"]["parallel_speedup_min"]
      bad_path = root / "bad.json"
      bad_path.write_text(json.dumps(bad), encoding="utf-8")
      with self.assertRaises(compile_bench.SetupError):
        compile_bench.load_scale_budgets(bad_path)
      bad = json.loads(DEFAULT_SCALE_BUDGETS.read_text(encoding="utf-8"))
      bad["claim_status"] = "claimed"
      bad_path.write_text(json.dumps(bad), encoding="utf-8")
      with self.assertRaises(compile_bench.SetupError):
        compile_bench.load_scale_budgets(bad_path)

  def test_host_metadata_is_deterministic_and_fingerprinted(self) -> None:
    a = compile_bench.host_info()
    b = compile_bench.host_info()
    self.assertEqual(a, b)
    self.assertEqual(len(a["fingerprint_sha256"]), 64)
    self.assertGreater(a["cpu_count"], 0)
    self.assertGreater(a["page_size"], 0)
    self.assertIn("cpu_model", a)
    self.assertIn("release", a)
    cloned = json.loads(json.dumps(a))
    cloned["cpu_model"] = "a different machine"
    self.assertNotEqual(
        compile_bench.hostmeta.host_fingerprint(cloned),
        a["fingerprint_sha256"])

  def test_compile_regression_baseline_and_gate(self) -> None:
    budgets = compile_bench.load_regression_budgets(
        compile_bench.DEFAULT_REGRESSION_BUDGETS)
    host = {
        "platform": "test", "machine": "x86_64", "cpu_count": 16,
        "memory_gib": 32.0, "fingerprint_sha256": "a" * 64,
    }

    def summary(scale: float) -> dict:
      return {
          "wall_ms": {"median": 10.0 * scale, "p95": 12.0 * scale,
                      "variance": 0.5, "stdev": 0.7, "min": 9.0, "max": 13.0},
          "cpu_ms": {"median": 5.0 * scale, "p95": 6.0 * scale,
                     "variance": 0.2, "stdev": 0.4, "min": 4.0, "max": 7.0},
          "maxrss_kb": {"median": 1000.0 * scale, "p95": 1100.0 * scale,
                        "variance": 100.0, "stdev": 10.0, "min": 990.0,
                        "max": 1120.0},
      }

    receipt = {
        "host": host,
        "seed": 1,
        "tools": {"lang": {"version": "v", "binary": "build/lang",
                           "pinned": True},
                  "gcc": {"version": "g", "binary": "gcc", "pinned": True}},
        "config": {"seed": 1, "runs": 3, "warmups": 1, "modules": 4,
                   "funcs_per_module": 2},
        "corpus": {"single_source_sha256": {"lang": "1"},
                   "multi_source_sha256": {"lang": "2"}},
        "scenarios": {
            "single_clean": {
                "lang": {"ok": True, "summary": summary(1.0)},
                "gcc": {"ok": True, "summary": summary(1.0)},
            },
        },
        "scaling": {"curve": [
            {"jobs": 1, "ok": True, "summary": summary(1.0)},
            {"jobs": 2, "ok": True, "summary": summary(1.0)},
        ]},
    }
    baseline = compile_bench.compile_regression_baseline_document(
        receipt, budgets)
    self.assertEqual(baseline["kind"], "compile-bench-regression-baseline")
    self.assertEqual(baseline["host_fingerprint"], "a" * 64)
    self.assertIn("single_clean/lang", baseline["metrics"])
    self.assertIn("scaling/jobs_2", baseline["metrics"])
    passed = compile_bench.evaluate_compile_regression(
        receipt, baseline, budgets)
    self.assertTrue(passed["ok"], passed)
    self.assertTrue(passed["claimed"])
    self.assertEqual(passed["status"], "passed")

    regressed = json.loads(json.dumps(receipt))
    regressed["scenarios"]["single_clean"]["lang"]["summary"] = summary(1.3)
    failed = compile_bench.evaluate_compile_regression(
        regressed, baseline, budgets)
    self.assertFalse(failed["ok"])
    self.assertEqual(failed["status"], "failed")
    self.assertTrue(any("wall_ms.median" in f for f in failed["failures"]))

    other_host = json.loads(json.dumps(receipt))
    other_host["host"]["fingerprint_sha256"] = "b" * 64
    mismatch = compile_bench.evaluate_compile_regression(
        other_host, baseline, budgets)
    self.assertFalse(mismatch["ok"])
    self.assertFalse(mismatch["claimed"])
    self.assertEqual(mismatch["status"], "not-claimed")
    self.assertFalse(mismatch["host_match"])

    unqualified = json.loads(json.dumps(receipt))
    unqualified["host"]["cpu_count"] = 2
    not_claim = compile_bench.evaluate_compile_regression(
        unqualified, baseline, budgets)
    self.assertEqual(not_claim["status"], "not-claimed")
    self.assertFalse(not_claim["claimed"])

    bad = json.loads(json.dumps(budgets))
    bad["claim_status"] = "claimed"
    with tempfile.TemporaryDirectory(prefix="compile_reg_budget_") as td:
      path = Path(td) / "bad.json"
      path.write_text(json.dumps(bad), encoding="utf-8")
      with self.assertRaises(compile_bench.SetupError):
        compile_bench.load_regression_budgets(path)
      bad2 = json.loads(json.dumps(budgets))
      bad2["thresholds"]["max_wall_median_ratio"] = 0.5
      path.write_text(json.dumps(bad2), encoding="utf-8")
      with self.assertRaises(compile_bench.SetupError):
        compile_bench.load_regression_budgets(path)

  def test_scale_claim_evaluation_requires_qualified_host_and_thresholds(
      self) -> None:
    budgets = compile_bench.load_scale_budgets(DEFAULT_SCALE_BUDGETS)
    req = budgets["required_scale"]
    config = {
        "modules": req["modules"],
        "lines_per_module": req["lines_per_module"],
        "target_loc": req["target_loc"],
        "max_jobs": req["max_jobs"],
    }
    scenarios = {
        sc: {
            "ok": True,
            "summary": {"wall_ms": {"median": 10.0},
                        "maxrss_kb": {"median": 1024.0}},
        } for sc in compile_bench.SCALE_SCENARIOS
    }
    scaling = {
        "ok": True,
        "jobs": [1, 64],
        "binary_identical_across_jobs": True,
        "output_matches": True,
        "curve": [
            {"jobs": 1, "ok": True,
             "summary": {"wall_ms": {"median": 1000.0}}},
            {"jobs": 64, "ok": True,
             "summary": {"wall_ms": {"median": 10.0}}},
        ],
    }
    host = {"cpu_count": 64, "memory_gib": 128.0}
    claim = compile_bench.evaluate_scale_claim(
        scenarios, scaling, config, budgets, host)
    self.assertTrue(claim["claimed"], claim)
    self.assertEqual(claim["status"], "passed")
    self.assertEqual(claim["reasons"], [])
    unqual = compile_bench.evaluate_scale_claim(
        scenarios, scaling, config, budgets,
        {"cpu_count": 12, "memory_gib": 15.0})
    self.assertFalse(unqual["claimed"])
    self.assertEqual(unqual["status"], "not-claimed")
    slow = {
        sc: {"ok": True,
             "summary": {"wall_ms": {"median": 100000.0},
                         "maxrss_kb": {"median": 1024.0}}}
        for sc in compile_bench.SCALE_SCENARIOS
    }
    failed = compile_bench.evaluate_scale_claim(
        slow, scaling, config, budgets, host)
    self.assertFalse(failed["claimed"])
    self.assertEqual(failed["status"], "failed")
    # Optional exact host fingerprint pins the qualification to one machine.
    pinned_budgets = compile_bench.load_scale_budgets(DEFAULT_SCALE_BUDGETS)
    pinned_budgets["qualified_host"] = dict(
        pinned_budgets["qualified_host"], host_fingerprint="e" * 64)
    pinned_host = dict(host, fingerprint_sha256="e" * 64)
    pinned_claim = compile_bench.evaluate_scale_claim(
        scenarios, scaling, config, pinned_budgets, pinned_host)
    self.assertTrue(pinned_claim["claimed"], pinned_claim)
    wrong_host = dict(host, fingerprint_sha256="f" * 64)
    wrong_claim = compile_bench.evaluate_scale_claim(
        scenarios, scaling, config, pinned_budgets, wrong_host)
    self.assertFalse(wrong_claim["claimed"])
    self.assertEqual(wrong_claim["status"], "not-claimed")
    self.assertTrue(any("fingerprint" in r for r in wrong_claim["reasons"]))


class IntegrationTests(unittest.TestCase):
  @classmethod
  def setUpClass(cls) -> None:
    lang_bin = REPO_ROOT / "build" / "lang"
    if not lang_bin.is_file() or not os.access(lang_bin, os.X_OK):
      raise RuntimeError(
          f"{lang_bin} not built; run 'make' in {REPO_ROOT} first (no skip policy)")

  def test_quick_small_receipt_and_status(self) -> None:
    with tempfile.TemporaryDirectory(prefix="compile_bench_it_") as td:
      root = Path(td)
      receipt_path = root / "receipt.json"
      workdir = root / "work"
      proc = subprocess.run(
          [sys.executable, str(RUNNER), "--quick", "--runs", "1",
           "--warmups", "0", "--modules", "2", "--funcs-per-module", "1",
           "--seed", "7", "--workdir", str(workdir),
           "--json", str(receipt_path)],
          cwd=str(REPO_ROOT), text=True, stdout=subprocess.PIPE,
          stderr=subprocess.PIPE, timeout=120, check=False)
      self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)
      rec = json.loads(receipt_path.read_text(encoding="utf-8"))
      self.assertEqual(rec["schema_version"], 1)
      self.assertEqual(rec["kind"], "compile-bench")
      self.assertTrue(rec["ok"])
      self.assertEqual(rec["seed"], 7)
      self.assertEqual(rec["config"]["runs"], 1)
      self.assertEqual(rec["config"]["modules"], 2)
      self.assertEqual(set(rec["scenarios"]), set(compile_bench.SCENARIOS))
      self.assertTrue(all(rec["tools"][t]["available"]
                          and rec["tools"][t]["pinned"]
                          for t in compile_bench.TOOL_NAMES))
      self.assertTrue(rec["status"]["ok"])
      self.assertTrue(rec["status"]["all_tools_available"])
      self.assertTrue(rec["status"]["all_versions_pinned"])
      self.assertTrue(rec["status"]["parity_ok"])
      for scenario, tools in rec["scenarios"].items():
        self.assertEqual(set(tools), set(compile_bench.TOOL_NAMES), scenario)
        for tool, res in tools.items():
          self.assertTrue(res["ok"], f"{scenario}/{tool}: {res.get('error')}")
          self.assertTrue(res["output_matches"], f"{scenario}/{tool}")
          self.assertEqual(len(res["raw_runs"]), 1)
          summary = res["summary"]
          for field in ("wall_ms", "cpu_ms", "maxrss_kb"):
            for stat in ("median", "p95", "variance", "stdev", "min", "max"):
              self.assertIn(stat, summary[field])
            self.assertGreaterEqual(summary[field]["p95"],
                                    summary[field]["median"])
          self.assertGreater(summary["wall_ms"]["median"], 0)
          self.assertGreater(summary["maxrss_kb"]["median"], 0)
          self.assertGreater(summary["lines_per_second_median"], 0)
          raw = res["raw_runs"][0]
          self.assertEqual(raw["exit"], 0)
          self.assertTrue(raw["output_matches"])
      for scenario in compile_bench.SCENARIOS:
        self.assertIn("gcc", rec["comparisons"][scenario])
        self.assertIn("go", rec["comparisons"][scenario])
        self.assertIn("clang", rec["comparisons"][scenario])
        self.assertIn("rustc", rec["comparisons"][scenario])
        self.assertIn("cargo", rec["comparisons"][scenario])
        self.assertIn(rec["status"]["fastest_wall_tool"][scenario],
                      compile_bench.TOOL_NAMES)
      # Corpus hashes in the receipt match the deterministic generator.
      for tool in compile_bench.TOOL_NAMES:
        single = compile_bench.program_files(tool, "single", 7, 2, 1, False)
        multi = compile_bench.program_files(tool, "multi", 7, 2, 1, False)
        self.assertEqual(rec["corpus"]["single_source_sha256"][tool],
                         compile_bench.corpus_hash(single))
        self.assertEqual(rec["corpus"]["multi_source_sha256"][tool],
                         compile_bench.corpus_hash(multi))
      scaling = rec["scaling"]
      self.assertTrue(scaling["ok"])
      self.assertEqual(scaling["tool"], "lang")
      self.assertEqual(scaling["modules"], 2)
      self.assertEqual(scaling["jobs"][0], 1)
      self.assertEqual(scaling["jobs"][-1],
                       min(os.cpu_count() or 1, 64))
      self.assertTrue(scaling["binary_identical_across_jobs"])
      self.assertTrue(scaling["output_matches"])
      self.assertTrue(scaling["parallel_build"]["ok"])
      self.assertEqual(scaling["parallel_build"]["modules"], 2)
      for point in scaling["curve"]:
        self.assertTrue(point["ok"], point)
        self.assertEqual(len(point["raw_runs"]), 1)
        for field in ("wall_ms", "cpu_ms", "maxrss_kb"):
          for stat in ("median", "p95", "variance", "stdev", "min", "max"):
            self.assertIn(stat, point["summary"][field])
        self.assertEqual(len(point["binary_sha256"]), 1)
      self.assertTrue(rec["status"]["scaling_ok"])
      for sc in ("single_whitespace", "multi_root_edit",
                 "multi_import_edit"):
        self.assertIn(sc, rec["scenarios"])

  def test_regression_gate_refuses_wrong_host_before_running(self) -> None:
    with tempfile.TemporaryDirectory(prefix="compile_reg_mismatch_") as td:
      root = Path(td)
      baseline = root / "baseline.json"
      baseline.write_text(json.dumps({
          "schema_version": 1,
          "kind": "compile-bench-regression-baseline",
          "host_fingerprint": "0" * 64,
          "metrics": {},
      }), encoding="utf-8")
      proc = subprocess.run(
          [sys.executable, str(RUNNER), "--regression-gate", str(baseline),
           "--workdir", str(root / "work"), "--json", str(root / "out.json")],
          cwd=str(REPO_ROOT), text=True, stdout=subprocess.PIPE,
          stderr=subprocess.PIPE, timeout=60, check=False)
      self.assertEqual(proc.returncode, 2, proc.stdout + proc.stderr)
      self.assertIn("not-claimed", proc.stderr)
      self.assertIn("host fingerprint mismatch", proc.stderr)
      self.assertFalse((root / "out.json").exists())

  def test_scale_quick_receipt_artifacts_and_claim_status(self) -> None:
    with tempfile.TemporaryDirectory(prefix="compile_scale_it_") as td:
      root = Path(td)
      receipt_path = root / "scale-receipt.json"
      workdir = root / "work"
      proc = subprocess.run(
          [sys.executable, str(RUNNER), "--scale",
           "--scale-modules", "3", "--scale-lines-per-module", "40",
           "--runs", "1", "--warmups", "0", "--max-jobs", "2",
           "--scale-jobs", "1,2", "--seed", "7",
           "--workdir", str(workdir), "--json", str(receipt_path)],
          cwd=str(REPO_ROOT), text=True, stdout=subprocess.PIPE,
          stderr=subprocess.PIPE, timeout=180, check=False)
      self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)
      rec = json.loads(receipt_path.read_text(encoding="utf-8"))
      self.assertEqual(rec["schema_version"], 1)
      self.assertEqual(rec["kind"], "compile-scale")
      self.assertTrue(rec["ok"])
      self.assertTrue(rec["measurement_ok"])
      self.assertEqual(rec["seed"], 7)
      self.assertEqual(rec["config"]["modules"], 3)
      self.assertEqual(rec["config"]["lines_per_module"], 40)
      self.assertEqual(rec["config"]["target_loc"], 120)
      self.assertEqual(rec["config"]["source_lines"], 127)
      self.assertEqual(rec["config"]["jobs"], [1, 2])
      self.assertEqual(rec["corpus"]["source_lines"], 127)
      self.assertEqual(rec["corpus"]["files"], 4)
      self.assertEqual(len(rec["corpus"]["corpus_sha256"]), 64)
      self.assertEqual(set(rec["scenarios"]),
                       set(compile_bench.SCALE_SCENARIOS))
      expected_by_scenario = {}
      for sc, res in rec["scenarios"].items():
        self.assertTrue(res["ok"], f"{sc}: {res.get('error')}")
        self.assertTrue(res["output_matches"], sc)
        self.assertTrue(res["artifact_identical"], sc)
        self.assertEqual(len(res["artifact_sha256"]), 1, sc)
        self.assertEqual(len(res["raw_runs"]), 1, sc)
        expected_by_scenario[sc] = res["expected_stdout_sha256"]
        for field in ("wall_ms", "cpu_ms", "maxrss_kb"):
          for stat in ("median", "p95", "variance", "stdev", "min", "max"):
            self.assertIn(stat, res["summary"][field], (sc, field))
        self.assertGreater(res["summary"]["wall_ms"]["median"], 0)
        self.assertGreater(res["summary"]["maxrss_kb"]["median"], 0)
      self.assertNotEqual(expected_by_scenario["incremental"],
                          expected_by_scenario["clean"])
      self.assertNotEqual(expected_by_scenario["root_edit"],
                          expected_by_scenario["clean"])
      self.assertEqual(expected_by_scenario["import_edit"],
                       expected_by_scenario["clean"])
      self.assertEqual(expected_by_scenario["whitespace_edit"],
                       expected_by_scenario["clean"])
      scaling = rec["scaling"]
      self.assertTrue(scaling["ok"], scaling["reasons"])
      self.assertEqual(scaling["jobs"], [1, 2])
      self.assertEqual(scaling["available_cores"], os.cpu_count() or 1)
      self.assertFalse(scaling["oversubscribed"])
      all_hashes = set()
      for point in scaling["curve"]:
        self.assertTrue(point["ok"], point)
        self.assertTrue(point["output_matches"])
        self.assertTrue(point["artifact_identical"])
        self.assertEqual(len(point["binary_sha256"]), 1)
        all_hashes.update(point["binary_sha256"])
        self.assertEqual(len(point["raw_runs"]), 1)
        for field in ("wall_ms", "cpu_ms", "maxrss_kb"):
          for stat in ("median", "p95", "variance", "stdev", "min", "max"):
            self.assertIn(stat, point["summary"][field])
      self.assertEqual(len(all_hashes), 1)
      self.assertTrue(scaling["binary_identical_across_jobs"])
      self.assertTrue(scaling["parallel_build"]["ok"])
      self.assertFalse(rec["budgets"]["gate_requested"])
      self.assertFalse(rec["budgets"]["claimed"])
      self.assertEqual(rec["budgets"]["status"], "not-claimed")
      self.assertFalse(rec["claim"]["claimed"])
      self.assertEqual(rec["claim"]["status"], "not-claimed")
      self.assertFalse(rec["status"]["claimed"])
      self.assertEqual(rec["status"]["claim_status"], "not-claimed")
      self.assertTrue(rec["status"]["parity_ok"])
      self.assertTrue(rec["status"]["scaling_ok"])
      self.assertTrue(all(rec["status"]["scenarios_ok"].values()))
      self.assertTrue(rec["tools"]["lang"]["available"])
      self.assertTrue(rec["tools"]["lang"]["pinned"])

  def test_scale_fails_loud_on_missing_tool_and_oversubscription(self) -> None:
    with tempfile.TemporaryDirectory(prefix="compile_scale_err_") as td:
      root = Path(td)
      missing = subprocess.run(
          [sys.executable, str(RUNNER), "--scale",
           "--scale-modules", "2", "--scale-lines-per-module", "20",
           "--lang-bin", str(root / "no-such-lang"),
           "--workdir", str(root / "w1"), "--json", str(root / "r1.json")],
          cwd=str(REPO_ROOT), text=True, stdout=subprocess.PIPE,
          stderr=subprocess.PIPE, timeout=60, check=False)
      self.assertEqual(missing.returncode, 2, missing.stdout + missing.stderr)
      self.assertIn("compiler binary not found", missing.stderr)
      over = subprocess.run(
          [sys.executable, str(RUNNER), "--scale",
           "--scale-modules", "2", "--scale-lines-per-module", "20",
           "--scale-jobs", "1,999",
           "--workdir", str(root / "w2"), "--json", str(root / "r2.json")],
          cwd=str(REPO_ROOT), text=True, stdout=subprocess.PIPE,
          stderr=subprocess.PIPE, timeout=60, check=False)
      self.assertEqual(over.returncode, 2, over.stdout + over.stderr)
      self.assertIn("oversubscription", over.stderr)
      cap = subprocess.run(
          [sys.executable, str(RUNNER), "--scale",
           "--scale-modules", "2", "--scale-lines-per-module", "20",
           "--max-jobs", "65",
           "--workdir", str(root / "w3"), "--json", str(root / "r3.json")],
          cwd=str(REPO_ROOT), text=True, stdout=subprocess.PIPE,
          stderr=subprocess.PIPE, timeout=60, check=False)
      self.assertEqual(cap.returncode, 2, cap.stdout + cap.stderr)
      self.assertIn("between 1 and 64", cap.stderr)

  def test_scale_gate_unqualified_writes_not_claimed_status(self) -> None:
    with tempfile.TemporaryDirectory(prefix="compile_scale_gate_") as td:
      root = Path(td)
      receipt = root / "gate-status.json"
      workdir = root / "work"
      proc = subprocess.run(
          [sys.executable, str(RUNNER), "--scale", "--scale-gate",
           "--scale-modules", "2", "--scale-lines-per-module", "20",
           "--max-jobs", "2", "--workdir", str(workdir),
           "--json", str(receipt)],
          cwd=str(REPO_ROOT), text=True, stdout=subprocess.PIPE,
          stderr=subprocess.PIPE, timeout=60, check=False)
      self.assertEqual(proc.returncode, 2, proc.stdout + proc.stderr)
      doc = json.loads(receipt.read_text(encoding="utf-8"))
      self.assertEqual(doc["kind"], "compile-scale-claim-status")
      self.assertFalse(doc["claimed"])
      self.assertEqual(doc["status"], "not-claimed")
      self.assertTrue(doc["gate_requested"])
      self.assertTrue(doc["reasons"])
      self.assertFalse(workdir.exists())

  def test_claim_status_cli_reports_not_claimed(self) -> None:
    with tempfile.TemporaryDirectory(prefix="compile_claim_cli_") as td:
      out = Path(td) / "claim.json"
      proc = subprocess.run(
          [sys.executable, str(RUNNER), "--claim-status", "--json", str(out)],
          cwd=str(REPO_ROOT), text=True, stdout=subprocess.PIPE,
          stderr=subprocess.PIPE, timeout=60, check=False)
      self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)
      doc = json.loads(out.read_text(encoding="utf-8"))
      self.assertEqual(doc["kind"], "compile-scale-claim-status")
      self.assertFalse(doc["claimed"])
      self.assertEqual(doc["status"], "not-claimed")
      self.assertEqual(doc["budgets"]["file"],
                       "benchmarks/compile/scale_budgets.json")
      self.assertEqual(doc["requirements"]["required_scale"]["target_loc"],
                       100_000_000)


if __name__ == "__main__":
  unittest.main()
