#!/usr/bin/env python3
"""Self-tests for benchmarks/runtime/runtime_bench.py (stdlib unittest).

Run from the repository root:

  python3 benchmarks/runtime/test_runtime_bench.py -v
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
REPO_ROOT = HERE.parents[1]
RUNNER = HERE / "runtime_bench.py"
DEFAULT_TOOLCHAINS = HERE / "toolchains.json"
sys.path.insert(0, str(HERE))
import runtime_bench  # noqa: E402


def workload_category(name: str) -> str:
  if name == "hello":
    return "startup"
  if name in ("compute", "sort", "matmul", "hash", "json"):
    return "runtime"
  return "memory"


def synthetic_receipt(wall_ratio: float = 1.1, size_ratio: float = 0.5,
                      hello_size: int = 4000, rss_ratio: float = 0.8,
                      alloc_ratio: float | None = None) -> dict:
  workloads = list(runtime_bench.WORKLOAD_NAMES)
  comparisons: dict[str, dict] = {}
  results: dict[str, dict] = {}
  for name in workloads:
    comparisons[name] = {}
    for tool in runtime_bench.RIVALS:
      entry = {
          "wall_ratio_vs_lang": wall_ratio,
          "rss_ratio_vs_lang": rss_ratio,
          "release_size_ratio_vs_lang": size_ratio,
          "size_ratio_vs_lang": size_ratio,
      }
      if alloc_ratio is not None and name in runtime_bench.PROBE_WORKLOADS:
        entry["alloc_bytes_ratio_vs_lang"] = alloc_ratio
      comparisons[name][tool] = entry
    lang = {"ok": True, "builds": {}}
    if name == "hello":
      lang["builds"]["size"] = {"binary_size_bytes": hello_size}
    results[name] = {
        "category": workload_category(name),
        "languages": {"lang": lang},
    }
  return {
      "config": {"workloads": workloads},
      "comparisons": comparisons,
      "aggregates": {},
      "workloads": results,
  }


class PureTests(unittest.TestCase):
  def test_summarize_timing_median_p95_variance(self) -> None:
    raw = [
        {"wall_ms": w, "cpu_user_ms": w / 2, "cpu_sys_ms": w / 4,
         "maxrss_kb": 100 + i}
        for i, w in enumerate([10.0, 20.0, 30.0, 40.0])
    ]
    summary = runtime_bench.summarize_timing(raw)
    wall = summary["wall_ms"]
    self.assertEqual(wall["median"], 25.0)
    self.assertEqual(wall["p95"], 40.0)
    self.assertAlmostEqual(wall["variance"], 166.667, places=3)
    self.assertAlmostEqual(wall["stdev"], 12.91, places=2)
    self.assertEqual(wall["min"], 10.0)
    self.assertEqual(wall["max"], 40.0)
    self.assertEqual(summary["cpu_ms"]["median"], 18.75)
    self.assertEqual(summary["maxrss_kb"]["median"], 101.5)

  def test_fixtures_deterministic_and_seeded(self) -> None:
    corpus = runtime_bench.load_corpus(runtime_bench.WORKLOAD_NAMES)
    for name in runtime_bench.WORKLOAD_NAMES:
      a = runtime_bench.workload_fixture(name, 7, corpus[name])
      b = runtime_bench.workload_fixture(name, 7, corpus[name])
      self.assertEqual(a, b, f"{name} fixture not deterministic")
      c = runtime_bench.workload_fixture(name, 8, corpus[name])
      if name == "hello":
        self.assertEqual(a["expected_stdout"], "hello\n")
        self.assertEqual(a["args"], [])
      else:
        self.assertNotEqual(a["args"], c["args"],
                            f"{name} fixture ignored seed")
        self.assertNotEqual(a["expected_stdout"], c["expected_stdout"],
                            f"{name} output ignored seed")
        self.assertEqual(len(a["args"]), 2)
        self.assertGreater(a["iterations"], 0)
    for name in runtime_bench.WORKLOAD_NAMES:
      seed1 = runtime_bench.workload_fixture(name, 1, corpus[name])
      committed = (HERE / name / "expected.txt").read_text(encoding="utf-8")
      self.assertEqual(seed1["expected_stdout"], committed, name)
      self.assertEqual(
          runtime_bench.workload_fixture(name, 1, corpus[name])
          ["expected_stdout_sha256"],
          runtime_bench.cbench.sha256_text(committed), name)

  def test_missing_and_mismatched_toolchains_fail_loud(self) -> None:
    base = json.loads(DEFAULT_TOOLCHAINS.read_text(encoding="utf-8"))
    with tempfile.TemporaryDirectory(prefix="runtime_bench_tools_") as td:
      root = Path(td)
      missing_manifest = json.loads(json.dumps(base))
      missing_manifest["tools"]["zig"]["binary"] = (
          "runtime-bench-missing-tool-does-not-exist")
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
      self.assertIn("zig", status["missing"])
      self.assertFalse(status["tools"]["zig"]["available"])

      mismatch = json.loads(json.dumps(base))
      mismatch["tools"]["zig"]["pinned_version"] = "0.0.0-not-real"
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
      self.assertIn("zig", status2["mismatched"])
      self.assertFalse(status2["tools"]["zig"]["pinned"])

  def test_bad_inputs_fail_loud(self) -> None:
    with tempfile.TemporaryDirectory(prefix="runtime_bench_bad_") as td:
      root = Path(td)
      proc = subprocess.run(
          [sys.executable, str(RUNNER), "--workloads", "no-such-workload",
           "--workdir", str(root / "w"), "--json", str(root / "r.json")],
          cwd=str(REPO_ROOT), text=True, stdout=subprocess.PIPE,
          stderr=subprocess.PIPE, timeout=60, check=False)
      self.assertEqual(proc.returncode, 2, proc.stdout + proc.stderr)
      self.assertIn("unknown workload", proc.stderr)
      proc2 = subprocess.run(
          [sys.executable, str(RUNNER), "--workloads", "hello",
           "--budgets", str(root / "missing-budgets.toml"),
           "--workdir", str(root / "w2"), "--json", str(root / "r2.json")],
          cwd=str(REPO_ROOT), text=True, stdout=subprocess.PIPE,
          stderr=subprocess.PIPE, timeout=60, check=False)
      self.assertEqual(proc2.returncode, 2, proc2.stdout + proc2.stderr)
      self.assertIn("budgets file not found", proc2.stderr)
    bad_toml = HERE / "no-such-pinned.toml"
    with self.assertRaises(runtime_bench.SetupError):
      runtime_bench.load_toolchains(bad_toml)
    bad_manifest = {"iterations": 0}
    with self.assertRaises(runtime_bench.SetupError):
      runtime_bench.workload_fixture("not-a-workload", 1, bad_manifest)

  def test_verify_binary_detects_output_mismatch(self) -> None:
    with tempfile.TemporaryDirectory(prefix="runtime_bench_parity_") as td:
      root = Path(td)
      good = root / "good"
      good.write_text("#!/bin/sh\nprintf '42\\n'\n", encoding="utf-8")
      good.chmod(0o755)
      bad = root / "bad"
      bad.write_text("#!/bin/sh\nprintf '0\\n'\n", encoding="utf-8")
      bad.chmod(0o755)
      ok = runtime_bench.verify_binary(good, [], b"42\n", 10)
      self.assertTrue(ok["output_matches"])
      self.assertEqual(ok["exit"], 0)
      with self.assertRaises(runtime_bench.BenchFailure):
        runtime_bench.verify_binary(bad, [], b"42\n", 10)

  def test_launcher_parse_and_timeout(self) -> None:
    parsed = runtime_bench.parse_launcher_metrics(
        "wall_ns=2500000 user_ms=1.500 sys_ms=0.250 maxrss_kb=2048 "
        "exit=0 timed_out=0\n")
    self.assertEqual(parsed["wall_ms"], 2.5)
    self.assertEqual(parsed["cpu_user_ms"], 1.5)
    self.assertEqual(parsed["cpu_sys_ms"], 0.25)
    self.assertEqual(parsed["maxrss_kb"], 2048)
    self.assertEqual(parsed["exit"], 0)
    self.assertFalse(parsed["timed_out"])
    with self.assertRaises(runtime_bench.BenchFailure):
      runtime_bench.parse_launcher_metrics("not-a-metrics-line")
    with self.assertRaises(runtime_bench.BenchFailure):
      runtime_bench.parse_launcher_metrics("wall_ns=1 exit=0")
    with tempfile.TemporaryDirectory(prefix="runtime_bench_launch_") as td:
      root = Path(td)
      launcher = runtime_bench.compile_launcher(root)
      out_file = root / "stdout.txt"
      py = sys.executable
      ok = runtime_bench.measure_program(
          launcher, out_file, Path(py), ["-c", "print(42)"], b"42\n", 10)
      self.assertEqual(ok["exit"], 0)
      self.assertTrue(ok["output_matches"])
      self.assertGreater(ok["wall_ms"], 0)
      self.assertGreater(ok["maxrss_kb"], 0)
      timed = runtime_bench.measure_program(
          launcher, out_file, Path(py),
          ["-c", "import time; time.sleep(5)"], b"", 0.2)
      self.assertTrue(timed["timed_out"])
      self.assertEqual(timed["exit"], -9)
      self.assertFalse(timed["output_matches"])

  def test_evaluate_budgets_thresholds_and_honesty(self) -> None:
    budgets = runtime_bench.load_budgets(
        REPO_ROOT / "spec" / "budgets.toml")
    good = runtime_bench.evaluate_budgets(synthetic_receipt(), budgets)
    self.assertTrue(good["runtime"]["ok"])
    self.assertTrue(good["memory"]["rss_ok"])
    # Allocation-byte/startup-allocation budgets are not measurable here, so
    # memory superiority is never claimed even when RSS targets pass.
    self.assertFalse(good["memory"]["ok"])
    self.assertFalse(good["superiority_claims"]["memory"])
    self.assertFalse(good["superiority_claims"]["binary_size"])
    self.assertTrue(good["superiority_claims"]["runtime"])
    self.assertFalse(good["ok"])
    self.assertIn("max_alloc_bytes_geomean_ratio_vs_rust",
                  good["memory"]["unmeasured"])
    self.assertFalse(good["memory"]["alloc_ok"])
    alloc_good = runtime_bench.evaluate_budgets(
        synthetic_receipt(alloc_ratio=0.8), budgets)
    self.assertTrue(alloc_good["memory"]["alloc_ok"])
    self.assertNotIn("max_alloc_bytes_geomean_ratio_vs_rust",
                     alloc_good["memory"]["unmeasured"])
    # Startup allocation counts are still unmeasured, so memory superiority
    # remains unclaimed even when RSS and allocation-byte targets pass.
    self.assertFalse(alloc_good["memory"]["ok"])
    self.assertFalse(alloc_good["superiority_claims"]["memory"])
    alloc_bad = runtime_bench.evaluate_budgets(
        synthetic_receipt(alloc_ratio=1.2), budgets)
    self.assertFalse(alloc_bad["memory"]["alloc_ok"])
    self.assertFalse(alloc_bad["memory"]["checks"][
        "max_alloc_bytes_geomean_ratio_vs_rust"]["ok"])

    size_ok = runtime_bench.evaluate_budgets(
        synthetic_receipt(hello_size=4096, size_ratio=0.1), budgets)
    self.assertTrue(size_ok["size"]["ok"])
    self.assertTrue(size_ok["superiority_claims"]["binary_size"])

    hello_gap = runtime_bench.evaluate_budgets(
        synthetic_receipt(hello_size=4112, size_ratio=0.1), budgets)
    self.assertFalse(hello_gap["size"]["ok"])
    self.assertFalse(hello_gap["size"]["checks"]
                     ["hello_freestanding_bytes"]["ok"])

    slow = runtime_bench.evaluate_budgets(
        synthetic_receipt(wall_ratio=0.8), budgets)
    self.assertFalse(slow["runtime"]["ok"])
    self.assertFalse(slow["superiority_claims"]["runtime"])

  def test_host_metadata_is_deterministic_and_fingerprinted(self) -> None:
    a = runtime_bench.cbench.host_info()
    b = runtime_bench.cbench.host_info()
    self.assertEqual(a, b)
    self.assertEqual(len(a["fingerprint_sha256"]), 64)
    self.assertGreater(a["cpu_count"], 0)
    self.assertIn("cpu_model", a)
    self.assertIn("memory_gib", a)

  def test_runtime_regression_baseline_and_allocation_gate(self) -> None:
    budgets = runtime_bench.load_regression_budgets(
        runtime_bench.DEFAULT_REGRESSION_BUDGETS)
    host = {
        "platform": "test", "machine": "x86_64", "cpu_count": 16,
        "memory_gib": 32.0, "fingerprint_sha256": "c" * 64,
    }

    def metric(scale: float) -> dict:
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
        "tools": {"lang": {"version": "v", "binary": "build/lang",
                           "pinned": True},
                  "gcc": {"version": "g", "binary": "gcc", "pinned": True}},
        "seed": 1,
        "config": {"runs": 3, "warmups": 1, "workloads": ["alloc"]},
        "fixtures": {"alloc": {"fixture_sha256": "f"}},
        "workloads": {
            "alloc": {"languages": {
                "lang": {"ok": True, "timing": {"summary": metric(1.0)},
                         "allocation_bytes": 1000},
                "gcc": {"ok": True, "timing": {"summary": metric(1.0)},
                        "allocation_bytes": 2000},
            }},
        },
    }
    baseline = runtime_bench.runtime_regression_baseline_document(
        receipt, budgets)
    self.assertEqual(baseline["kind"], "runtime-bench-regression-baseline")
    self.assertEqual(baseline["allocation_bytes"]["alloc/lang"], 1000)
    passed = runtime_bench.evaluate_runtime_regression(
        receipt, baseline, budgets)
    self.assertTrue(passed["ok"], passed)
    self.assertTrue(passed["claimed"])

    slower = json.loads(json.dumps(receipt))
    slower["workloads"]["alloc"]["languages"]["lang"]["timing"]["summary"] = (
        metric(1.4))
    failed = runtime_bench.evaluate_runtime_regression(
        slower, baseline, budgets)
    self.assertFalse(failed["ok"])
    self.assertEqual(failed["status"], "failed")
    self.assertTrue(any("wall_ms.median" in f for f in failed["failures"]))

    alloc_reg = json.loads(json.dumps(receipt))
    alloc_reg["workloads"]["alloc"]["languages"]["lang"]["allocation_bytes"] = (
        1001)
    alloc_failed = runtime_bench.evaluate_runtime_regression(
        alloc_reg, baseline, budgets)
    self.assertFalse(alloc_failed["ok"])
    self.assertTrue(any("allocation_bytes regressed" in f
                        for f in alloc_failed["failures"]))

    other = json.loads(json.dumps(receipt))
    other["host"]["fingerprint_sha256"] = "d" * 64
    mismatch = runtime_bench.evaluate_runtime_regression(
        other, baseline, budgets)
    self.assertEqual(mismatch["status"], "not-claimed")
    self.assertFalse(mismatch["host_match"])

    unqual = json.loads(json.dumps(receipt))
    unqual["host"]["memory_gib"] = 2.0
    nq = runtime_bench.evaluate_runtime_regression(
        unqual, baseline, budgets)
    self.assertEqual(nq["status"], "not-claimed")
    self.assertFalse(nq["claimed"])

    with tempfile.TemporaryDirectory(prefix="runtime_reg_budget_") as td:
      path = Path(td) / "bad.json"
      bad = json.loads(json.dumps(budgets))
      bad["kind"] = "bogus"
      path.write_text(json.dumps(bad), encoding="utf-8")
      with self.assertRaises(runtime_bench.SetupError):
        runtime_bench.load_regression_budgets(path)
      bad2 = json.loads(json.dumps(budgets))
      del bad2["thresholds"]["max_alloc_bytes_ratio"]
      path.write_text(json.dumps(bad2), encoding="utf-8")
      with self.assertRaises(runtime_bench.SetupError):
        runtime_bench.load_regression_budgets(path)

  def test_comparisons_and_aggregates_ratio_directions(self) -> None:
    def lang_entry(wall: float, rss: float, rel: int, siz: int) -> dict:
      return {
          "ok": True,
          "timing": {"summary": {
              "wall_ms": {"median": wall},
              "maxrss_kb": {"median": rss},
          }},
          "builds": {
              "release": {"binary_size_bytes": rel},
              "size": {"binary_size_bytes": siz},
          },
      }
    results = {}
    for name in runtime_bench.WORKLOAD_NAMES:
      results[name] = {
          "category": workload_category(name),
          "languages": {
              "lang": lang_entry(10.0, 100.0, 1000, 500),
              "gcc": lang_entry(20.0, 50.0, 2000, 1000),
              "rustc": lang_entry(5.0, 200.0, 4000, 2000),
              "go": lang_entry(40.0, 400.0, 5000, 2500),
              "zig": lang_entry(10.0, 100.0, 3000, 1500),
          },
      }
    comparisons = runtime_bench.build_comparisons(
        list(runtime_bench.WORKLOAD_NAMES), results)
    hello = comparisons["hello"]
    self.assertEqual(hello["gcc"]["wall_ratio_vs_lang"], 2.0)
    self.assertEqual(hello["gcc"]["rss_ratio_vs_lang"], 2.0)
    self.assertEqual(hello["gcc"]["size_ratio_vs_lang"], 0.5)
    self.assertEqual(hello["rustc"]["wall_ratio_vs_lang"], 0.5)
    self.assertEqual(hello["rustc"]["size_ratio_vs_lang"], 0.25)
    aggregates = runtime_bench.build_aggregates(
        list(runtime_bench.WORKLOAD_NAMES), results, comparisons)
    self.assertEqual(aggregates["startup_latency_ms"]["lang"], 10.0)
    self.assertEqual(aggregates["rss_ratio_geomean_vs"]["gcc"], 2.0)
    self.assertEqual(aggregates["size_ratio_geomean_vs"]["zig"], 0.333333)
    self.assertEqual(
        aggregates["runtime_workloads"],
        ["compute", "alloc", "chain", "sort", "matmul", "hash", "json",
         "strbuild"])


class IntegrationTests(unittest.TestCase):
  @classmethod
  def setUpClass(cls) -> None:
    lang_bin = REPO_ROOT / "build" / "lang"
    if not lang_bin.is_file() or not os.access(lang_bin, os.X_OK):
      raise RuntimeError(
          f"{lang_bin} not built; run 'make' in {REPO_ROOT} first (no skip policy)")

  def test_status_is_pinned_and_deterministic(self) -> None:
    with tempfile.TemporaryDirectory(prefix="runtime_bench_status_") as td:
      root = Path(td)
      out1 = root / "s1.json"
      out2 = root / "s2.json"
      for out in (out1, out2):
        proc = subprocess.run(
            [sys.executable, str(RUNNER), "--status", "--json", str(out)],
            cwd=str(REPO_ROOT), text=True, stdout=subprocess.PIPE,
            stderr=subprocess.PIPE, timeout=60, check=False)
        self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)
      self.assertEqual(out1.read_bytes(), out2.read_bytes())
      status = json.loads(out1.read_text(encoding="utf-8"))
      self.assertEqual(status["schema_version"], 1)
      self.assertEqual(status["kind"], "runtime-bench-status")
      self.assertTrue(status["ok"])
      self.assertEqual(set(status["tools"]),
                       set(runtime_bench.TOOL_NAMES))
      for name, tool in status["tools"].items():
        self.assertTrue(tool["available"], name)
        self.assertTrue(tool["pinned"], name)

  def test_regression_gate_refuses_wrong_host_before_running(self) -> None:
    with tempfile.TemporaryDirectory(prefix="runtime_reg_mismatch_") as td:
      root = Path(td)
      baseline = root / "baseline.json"
      baseline.write_text(json.dumps({
          "schema_version": 1,
          "kind": "runtime-bench-regression-baseline",
          "host_fingerprint": "0" * 64,
          "metrics": {},
      }), encoding="utf-8")
      proc = subprocess.run(
          [sys.executable, str(RUNNER), "--regression-gate", str(baseline),
           "--workloads", "hello", "--workdir", str(root / "work"),
           "--json", str(root / "out.json")],
          cwd=str(REPO_ROOT), text=True, stdout=subprocess.PIPE,
          stderr=subprocess.PIPE, timeout=60, check=False)
      self.assertEqual(proc.returncode, 2, proc.stdout + proc.stderr)
      self.assertIn("not-claimed", proc.stderr)
      self.assertIn("host fingerprint mismatch", proc.stderr)

  def test_allocation_probe_receipt_and_budget_measurement(self) -> None:
    with tempfile.TemporaryDirectory(prefix="runtime_bench_alloc_") as td:
      root = Path(td)
      receipt_path = root / "alloc.json"
      proc = subprocess.run(
          [sys.executable, str(RUNNER), "--quick", "--runs", "1",
           "--warmups", "0", "--workloads", "alloc", "--seed", "7",
           "--workdir", str(root / "work"), "--json", str(receipt_path)],
          cwd=str(REPO_ROOT), text=True, stdout=subprocess.PIPE,
          stderr=subprocess.PIPE, timeout=180, check=False)
      self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)
      rec = json.loads(receipt_path.read_text(encoding="utf-8"))
      self.assertTrue(rec["ok"])
      self.assertTrue(rec["status"]["allocation_probe_ok"])
      self.assertEqual(set(rec["status"]["allocation_bytes"]["alloc"]),
                       set(runtime_bench.TOOL_NAMES))
      for tool in runtime_bench.TOOL_NAMES:
        probe = rec["workloads"]["alloc"]["languages"][tool]["allocation_probe"]
        self.assertTrue(probe["ok"], tool)
        self.assertTrue(probe["deterministic_repeat"], tool)
        self.assertTrue(probe["output_matches_workload"], tool)
        self.assertEqual(probe["method"],
                         runtime_bench.ALLOC_BYTES_METHOD[tool])
        self.assertGreater(probe["alloc_bytes"], 0, tool)
        self.assertEqual(
            rec["workloads"]["alloc"]["allocation_bytes"][tool],
            probe["alloc_bytes"])
      for rival in runtime_bench.RIVALS:
        self.assertIn("alloc_bytes_ratio_vs_lang",
                      rec["comparisons"]["alloc"][rival])
      mem = rec["budget_checks"]["memory"]
      self.assertNotIn("max_alloc_bytes_geomean_ratio_vs_rust",
                       mem["unmeasured"])
      self.assertIn("max_alloc_bytes_geomean_ratio_vs_rust", mem["checks"])
      self.assertTrue(mem["checks"][
          "max_alloc_bytes_geomean_ratio_vs_rust"]["ok"] in (True, False))

  def test_strbuild_probe_and_json_parity(self) -> None:
    with tempfile.TemporaryDirectory(prefix="runtime_bench_new_") as td:
      root = Path(td)
      receipt_path = root / "new.json"
      proc = subprocess.run(
          [sys.executable, str(RUNNER), "--quick", "--runs", "1",
           "--warmups", "0", "--workloads", "strbuild,json", "--seed", "7",
           "--workdir", str(root / "work"), "--json", str(receipt_path)],
          cwd=str(REPO_ROOT), text=True, stdout=subprocess.PIPE,
          stderr=subprocess.PIPE, timeout=240, check=False)
      self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)
      rec = json.loads(receipt_path.read_text(encoding="utf-8"))
      self.assertTrue(rec["ok"])
      self.assertTrue(rec["status"]["allocation_probe_ok"])
      self.assertEqual(set(rec["status"]["allocation_bytes"]["strbuild"]),
                       set(runtime_bench.TOOL_NAMES))
      for tool in runtime_bench.TOOL_NAMES:
        probe = rec["workloads"]["strbuild"]["languages"][tool][
            "allocation_probe"]
        self.assertTrue(probe["ok"], tool)
        self.assertTrue(probe["deterministic_repeat"], tool)
        self.assertTrue(probe["output_matches_workload"], tool)
        self.assertGreater(probe["alloc_bytes"], 0, tool)
        self.assertEqual(probe["method"],
                         runtime_bench.ALLOC_BYTES_METHOD[tool])
      for name in ("strbuild", "json"):
        for tool in runtime_bench.TOOL_NAMES:
          res = rec["workloads"][name]["languages"][tool]
          self.assertTrue(res["ok"], f"{name}/{tool}: {res.get('error')}")
          for profile in runtime_bench.PROFILES:
            self.assertTrue(res["builds"][profile]["output_matches"],
                            f"{name}/{tool}/{profile}")
          raw = res["timing"]["raw_runs"][0]
          self.assertTrue(raw["output_matches"])
          self.assertGreater(raw["wall_ms"], 0)

  def test_quick_hello_receipt_all_languages(self) -> None:
    with tempfile.TemporaryDirectory(prefix="runtime_bench_it_") as td:
      root = Path(td)
      receipt_path = root / "receipt.json"
      workdir = root / "work"
      proc = subprocess.run(
          [sys.executable, str(RUNNER), "--quick", "--runs", "1",
           "--warmups", "0", "--workloads", "hello", "--seed", "7",
           "--workdir", str(workdir), "--json", str(receipt_path)],
          cwd=str(REPO_ROOT), text=True, stdout=subprocess.PIPE,
          stderr=subprocess.PIPE, timeout=180, check=False)
      self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)
      rec = json.loads(receipt_path.read_text(encoding="utf-8"))
      self.assertEqual(rec["schema_version"], 1)
      self.assertEqual(rec["kind"], "runtime-bench")
      self.assertTrue(rec["ok"])
      self.assertEqual(rec["seed"], 7)
      self.assertEqual(rec["config"]["workloads"], ["hello"])
      self.assertEqual(rec["config"]["runs"], 1)
      self.assertTrue(all(rec["tools"][t]["available"]
                          and rec["tools"][t]["pinned"]
                          for t in runtime_bench.TOOL_NAMES))
      self.assertTrue(rec["status"]["ok"])
      self.assertTrue(rec["status"]["all_tools_available"])
      self.assertTrue(rec["status"]["all_versions_pinned"])
      self.assertTrue(rec["status"]["parity_ok"])
      self.assertEqual(rec["workloads"]["hello"]["expected_stdout"],
                       "hello\n")
      languages = rec["workloads"]["hello"]["languages"]
      self.assertEqual(set(languages), set(runtime_bench.TOOL_NAMES))
      for tool, res in languages.items():
        self.assertTrue(res["ok"], f"hello/{tool}: {res.get('error')}")
        self.assertEqual(set(res["builds"]),
                         set(runtime_bench.PROFILES))
        for profile, build in res["builds"].items():
          self.assertTrue(build["output_matches"], f"{tool}/{profile}")
          self.assertGreater(build["binary_size_bytes"], 0)
          self.assertTrue(build["command"])
        timing = res["timing"]
        self.assertEqual(len(timing["raw_runs"]), 1)
        raw = timing["raw_runs"][0]
        self.assertEqual(raw["exit"], 0)
        self.assertTrue(raw["output_matches"])
        self.assertGreater(raw["wall_ms"], 0)
        self.assertGreater(raw["maxrss_kb"], 0)
        self.assertGreater(timing["summary"]["wall_ms"]["median"], 0)
        self.assertGreater(timing["summary"]["maxrss_kb"]["median"], 0)
        for field in ("wall_ms", "cpu_ms", "maxrss_kb"):
          summary = timing["summary"][field]
          for stat in ("median", "p95", "variance", "stdev", "min", "max"):
            self.assertIn(stat, summary)
          self.assertGreaterEqual(summary["p95"], summary["median"])
      self.assertEqual(set(rec["comparisons"]["hello"]),
                       set(runtime_bench.RIVALS))
      self.assertEqual(set(rec["status"]["startup_latency_ms"]),
                       set(runtime_bench.TOOL_NAMES))
      self.assertIn("budget_checks", rec)
      self.assertIn("superiority_claims", rec["budget_checks"])
      self.assertFalse(rec["gate"]["requested"])
      self.assertFalse(rec["gate"]["ok"])


if __name__ == "__main__":
  unittest.main()
