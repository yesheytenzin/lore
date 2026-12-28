#!/usr/bin/env python3
"""Self-tests for bench_gate.py (Python stdlib unittest only)."""
from __future__ import annotations

import json
import os
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
if HERE not in sys.path:
  sys.path.insert(0, HERE)
import bench_gate  # noqa: E402

SCRIPT = os.path.join(HERE, "bench_gate.py")

DEFAULT_BUDGETS = """
schema_version = 1
[runtime.targets]
min_ratio_every_benchmark = 0.952381
min_geomean_ratio = 1.052632
max_loss_fraction = 0.10
[memory.targets]
max_rss_geomean_ratio_vs_rust = 0.90
max_rss_any_benchmark_ratio = 1.05
"""


def receipt(wall: float, rss: float, label: str = "bench", **overrides) -> dict:
  rec = {
      "schema_version": 1,
      "kind": "time",
      "label": label,
      "ok": True,
      "summary": {
          "wall_ms_median": wall,
          "maxrss_kb_median": rss,
      },
  }
  for key, value in overrides.items():
    if key == "summary":
      rec["summary"].update(value)
    else:
      rec[key] = value
  return rec


def write_json(path: str, data: object) -> None:
  with open(path, "w", encoding="utf-8") as fh:
    json.dump(data, fh, indent=2, sort_keys=True)
    fh.write("\n")


def write_receipts(directory: str, items: dict[str, dict],
                   suffix: str = "") -> None:
  os.makedirs(directory, exist_ok=True)
  for name, rec in items.items():
    filename = f"{name}{suffix}.json"
    write_json(os.path.join(directory, filename), rec)


class GateCase(unittest.TestCase):
  def setUp(self) -> None:
    self._td = tempfile.TemporaryDirectory()
    self.td = self._td.name
    self.budgets = os.path.join(self.td, "budgets.toml")
    with open(self.budgets, "w", encoding="utf-8") as fh:
      fh.write(DEFAULT_BUDGETS)
    self.lang_dir = os.path.join(self.td, "lang")
    self.rival_dir = os.path.join(self.td, "rust")

  def tearDown(self) -> None:
    self._td.cleanup()

  def setup_dirs(self, lang: dict[str, tuple[float, float]],
                 rival: dict[str, tuple[float, float]],
                 lang_suffix: str = "", rival_suffix: str = "-rust") -> None:
    write_receipts(self.lang_dir,
                   {n: receipt(w, r, n) for n, (w, r) in lang.items()},
                   suffix=lang_suffix)
    write_receipts(self.rival_dir,
                   {n: receipt(w, r, n) for n, (w, r) in rival.items()},
                   suffix=rival_suffix)

  def run_gate(self, extra: list[str] | None = None,
               lang_dir: str | None = None,
               rival_dir: str | None = None) -> subprocess.CompletedProcess:
    args = [sys.executable, SCRIPT, "--budgets", self.budgets,
            "--lang-receipts", lang_dir if lang_dir is not None else self.lang_dir,
            "--rival-receipts", rival_dir if rival_dir is not None else self.rival_dir,
            "--rival-name", "rust"]
    if extra:
      args.extend(extra)
    return subprocess.run(args, capture_output=True, text=True, check=False)

  def evaluate_direct(self, ratios_lang_rival: list[tuple[str, float, float]],
                      budgets_text: str = DEFAULT_BUDGETS,
                      waivers: dict | None = None) -> dict:
    budgets_path = os.path.join(self.td, "b-direct.toml")
    with open(budgets_path, "w", encoding="utf-8") as fh:
      fh.write(budgets_text)
    budgets = bench_gate.load_budgets(budgets_path)
    pairs = {}
    for name, lang_wall, rival_wall in ratios_lang_rival:
      pairs[name] = {
          "lang": {"path": f"lang/{name}.json", "wall_ms_median": lang_wall,
                   "maxrss_kb_median": 90.0, "label": name},
          "rival": {"path": f"rust/{name}.json", "wall_ms_median": rival_wall,
                    "maxrss_kb_median": 100.0, "label": name},
          "rival_name": "rust",
      }
    return bench_gate.evaluate(budgets, pairs, waivers or {})


class TestBenchGate(GateCase):
  def test_pass_case_json_and_table(self) -> None:
    names = [f"b{i}" for i in range(5)]
    self.setup_dirs({n: (100.0, 90.0) for n in names},
                    {n: (110.0, 100.0) for n in names})
    res = self.run_gate(["--json"])
    self.assertEqual(res.returncode, 0, res.stderr)
    data = json.loads(res.stdout)
    self.assertEqual(data["schema_version"], 1)
    self.assertEqual(data["suite"], "runtime")
    self.assertTrue(data["ok"])
    self.assertEqual(data["benchmark_count"], 5)
    self.assertEqual(data["total_losses"], 0)
    self.assertAlmostEqual(data["loss_fraction"], 0.0)
    self.assertAlmostEqual(data["geomean_ratio"], 1.1, places=5)
    self.assertIn("committed_wall_ms_median", data)
    self.assertIn("lang_ms_median", data)
    self.assertAlmostEqual(data["committed_wall_ms_median"], 100.0)
    self.assertAlmostEqual(data["lang_ms_median"], 100.0)
    self.assertAlmostEqual(data["rss_geomean_ratio"], 0.9, places=5)
    self.assertTrue(all(v["verdict"] == "win" for v in data["verdicts"]))
    res_table = self.run_gate(["--table"])
    self.assertEqual(res_table.returncode, 0, res_table.stderr)
    self.assertIn("suite verdict: PASS", res_table.stdout)
    self.assertIn("b0", res_table.stdout)

  def test_fail_one_slow_benchmark(self) -> None:
    names = [f"b{i}" for i in range(10)]
    lang = {n: (66.6667, 50.0) for n in names}  # ratio ~1.5
    rival = {n: (100.0, 100.0) for n in names}
    lang["b0"] = (200.0, 50.0)  # ratio 0.5
    self.setup_dirs(lang, rival)
    res = self.run_gate(["--json"])
    self.assertEqual(res.returncode, 1)
    data = json.loads(res.stdout)
    self.assertFalse(data["ok"])
    self.assertTrue(any("benchmark b0" in r for r in data["reasons"]), data["reasons"])
    self.assertAlmostEqual(data["loss_fraction"], 0.1)
    self.assertLessEqual(data["geomean_ratio"], 10.0)
    by_name = {v["name"]: v for v in data["verdicts"]}
    self.assertEqual(by_name["b0"]["verdict"], "loss")
    self.assertEqual(by_name["b1"]["verdict"], "win")

  def test_fail_geomean_only(self) -> None:
    names = ["a", "b", "c"]
    self.setup_dirs({n: (100.0, 90.0) for n in names},
                    {n: (101.0, 100.0) for n in names})
    res = self.run_gate(["--json"])
    self.assertEqual(res.returncode, 1)
    data = json.loads(res.stdout)
    self.assertFalse(data["ok"])
    self.assertTrue(any("geomean_ratio" in r for r in data["reasons"]), data["reasons"])
    self.assertEqual(data["total_losses"], 0)
    self.assertTrue(all(v["verdict"] == "win" for v in data["verdicts"]))

  def test_fail_rss_geomean_and_any(self) -> None:
    names = ["a", "b", "c"]
    # Runtime fast, RSS 0.95 ratio: any <= 1.05 but geomean > 0.90.
    self.setup_dirs({n: (50.0, 95.0) for n in names},
                    {n: (100.0, 100.0) for n in names})
    res = self.run_gate(["--json"])
    self.assertEqual(res.returncode, 1)
    data = json.loads(res.stdout)
    self.assertTrue(any("rss geomean" in r for r in data["reasons"]), data["reasons"])
    # One benchmark at 1.2x RSS: per-benchmark max violated.
    self.setup_dirs({**{n: (50.0, 80.0) for n in names}, "a": (50.0, 120.0)},
                    {n: (100.0, 100.0) for n in names})
    res2 = self.run_gate(["--json"])
    self.assertEqual(res2.returncode, 1)
    data2 = json.loads(res2.stdout)
    self.assertTrue(any("rss ratio" in r and "benchmark a" in r
                        for r in data2["reasons"]), data2["reasons"])

  def test_memory_section_optional(self) -> None:
    self.setup_dirs({"a": (50.0, 120.0)}, {"a": (100.0, 100.0)})
    budgets_path = os.path.join(self.td, "no-mem.toml")
    with open(budgets_path, "w", encoding="utf-8") as fh:
      fh.write("[runtime.targets]\nmin_ratio_every_benchmark = 0.5\n"
               "min_geomean_ratio = 0.5\nmax_loss_fraction = 1.0\n")
    res = subprocess.run(
        [sys.executable, SCRIPT, "--budgets", budgets_path,
         "--lang-receipts", self.lang_dir, "--rival-receipts", self.rival_dir,
         "--json"], capture_output=True, text=True, check=False)
    self.assertEqual(res.returncode, 0, res.stderr)
    data = json.loads(res.stdout)
    self.assertFalse(data["memory_evaluated"])
    self.assertNotIn("max_rss_any_benchmark_ratio", data["budgets"])

  def test_waiver_behavior(self) -> None:
    names = [f"b{i}" for i in range(10)]
    lang = {n: (66.6667, 50.0) for n in names}
    rival = {n: (100.0, 100.0) for n in names}
    lang["b0"] = (200.0, 50.0)
    self.setup_dirs(lang, rival)
    # Without waiver: FAIL (b0 ratio and loss fraction? loss fraction is 0.1 <=0.10).
    no = self.run_gate(["--json"])
    self.assertEqual(no.returncode, 1)
    self.assertIn("benchmark b0", json.loads(no.stdout)["reasons"][0])
    waivers = os.path.join(self.td, "waivers.json")
    write_json(waivers, {
        "b0": {"reason": "known allocator regression", "issue": "https://example.invalid/1"},
    })
    yes = self.run_gate(["--json", "--waivers", waivers])
    self.assertEqual(yes.returncode, 0, yes.stderr)
    data = json.loads(yes.stdout)
    self.assertTrue(data["ok"])
    self.assertEqual(data["total_losses"], 1)
    self.assertEqual(data["waived_losses"], 1)
    self.assertEqual(data["unwaived_losses"], 0)
    self.assertAlmostEqual(data["loss_fraction"], 0.1)
    self.assertAlmostEqual(data["unwaived_loss_fraction"], 0.0)
    self.assertEqual(len(data["waived_failures"]), 1)
    self.assertEqual(data["reasons"], [])
    row = next(v for v in data["verdicts"] if v["name"] == "b0")
    self.assertTrue(row["waived"])
    self.assertIn("waiver", row)
    table = self.run_gate(["--table", "--waivers", waivers])
    self.assertIn("waived failures:", table.stdout)
    self.assertIn("suite verdict: PASS", table.stdout)

  def test_waiver_requires_reason_and_issue_and_known_bench(self) -> None:
    self.setup_dirs({"a": (50.0, 50.0)}, {"a": (100.0, 100.0)})
    w1 = os.path.join(self.td, "w1.json")
    write_json(w1, {"a": {"reason": "", "issue": "x"}})
    self.assertEqual(self.run_gate(["--waivers", w1]).returncode, 2)
    w2 = os.path.join(self.td, "w2.json")
    write_json(w2, {"a": {"reason": "x"}})
    self.assertEqual(self.run_gate(["--waivers", w2]).returncode, 2)
    w3 = os.path.join(self.td, "w3.json")
    write_json(w3, {"missing": {"reason": "x", "issue": "y"}})
    self.assertEqual(self.run_gate(["--waivers", w3]).returncode, 2)

  def test_missing_fields_rejected(self) -> None:
    write_receipts(self.rival_dir,
                   {"a": receipt(100.0, 50.0)}, suffix="-rust")
    missing_rss = receipt(100.0, 50.0)
    del missing_rss["summary"]["maxrss_kb_median"]
    os.makedirs(self.lang_dir, exist_ok=True)
    write_json(os.path.join(self.lang_dir, "a-lang.json"), missing_rss)
    res = self.run_gate(["--json"])
    self.assertEqual(res.returncode, 2)
    self.assertIn("maxrss_kb_median", res.stderr)
    # Missing summary entirely.
    bad = receipt(100.0, 50.0)
    del bad["summary"]
    write_json(os.path.join(self.lang_dir, "a-lang.json"), bad)
    write_json(os.path.join(self.rival_dir, "a-rust.json"), receipt(100.0, 50.0))
    res2 = self.run_gate(["--json"])
    self.assertEqual(res2.returncode, 2)
    self.assertIn("missing summary", res2.stderr)

  def test_zero_and_negative_medians_rejected(self) -> None:
    for field, value in (("wall_ms_median", 0), ("wall_ms_median", -1.0),
                         ("maxrss_kb_median", 0), ("maxrss_kb_median", -5)):
      with self.subTest(field=field, value=value):
        self.setup_dirs({"a": (100.0, 50.0)}, {"a": (100.0, 50.0)})
        bad = receipt(100.0, 50.0, summary={field: value})
        write_json(os.path.join(self.lang_dir, "a-lang.json"), bad)
        res = self.run_gate(["--json"])
        self.assertEqual(res.returncode, 2, res.stdout)
        self.assertIn(field, res.stderr)

  def test_schema_and_kind_rejected(self) -> None:
    self.setup_dirs({"a": (100.0, 50.0)}, {"a": (100.0, 50.0)})
    write_json(os.path.join(self.lang_dir, "a-lang.json"),
               receipt(100.0, 50.0, schema_version=2))
    self.assertEqual(self.run_gate(["--json"]).returncode, 2)
    write_json(os.path.join(self.lang_dir, "a-lang.json"),
               receipt(100.0, 50.0, kind="size"))
    res = self.run_gate(["--json"])
    self.assertEqual(res.returncode, 2)
    self.assertIn("kind", res.stderr)
    write_json(os.path.join(self.lang_dir, "a-lang.json"),
               receipt(100.0, 50.0, ok=False))
    self.assertEqual(self.run_gate(["--json"]).returncode, 2)

  def test_mismatched_benchmark_names(self) -> None:
    self.setup_dirs({"a": (100.0, 50.0)}, {"b": (100.0, 50.0)})
    res = self.run_gate(["--json"])
    self.assertEqual(res.returncode, 2)
    self.assertIn("mismatch", res.stderr)
    self.assertIn("a", res.stderr)
    self.assertIn("b", res.stderr)

  def test_discovery_filename_patterns(self) -> None:
    self.setup_dirs({"a": (50.0, 50.0), "b": (50.0, 50.0)},
                    {"a": (100.0, 100.0), "b": (100.0, 100.0)},
                    lang_suffix="-lang", rival_suffix="-rust")
    res = self.run_gate(["--json"])
    self.assertEqual(res.returncode, 0, res.stderr)
    data = json.loads(res.stdout)
    self.assertEqual(sorted(v["name"] for v in data["verdicts"]), ["a", "b"])
    # Duplicate derived name is a usage error.
    write_json(os.path.join(self.lang_dir, "a.json"), receipt(50.0, 50.0))
    res2 = self.run_gate(["--json"])
    self.assertEqual(res2.returncode, 2)
    self.assertIn("duplicate", res2.stderr)

  def test_single_file_receipts(self) -> None:
    os.makedirs(self.lang_dir, exist_ok=True)
    os.makedirs(self.rival_dir, exist_ok=True)
    lang_file = os.path.join(self.lang_dir, "a-lang.json")
    rival_file = os.path.join(self.rival_dir, "a-rust.json")
    write_json(lang_file, receipt(50.0, 50.0))
    write_json(rival_file, receipt(100.0, 100.0))
    res = self.run_gate(["--json"], lang_dir=lang_file, rival_dir=rival_file)
    self.assertEqual(res.returncode, 0, res.stderr)
    self.assertEqual(json.loads(res.stdout)["verdicts"][0]["name"], "a")

  def test_pairs_manifest(self) -> None:
    manifest_dir = os.path.join(self.td, "manifest")
    os.makedirs(manifest_dir, exist_ok=True)
    for name in ("x", "y"):
      write_json(os.path.join(manifest_dir, f"{name}-l.json"),
                 receipt(50.0, 50.0))
      write_json(os.path.join(manifest_dir, f"{name}-r.json"),
                 receipt(100.0, 100.0))
      write_json(os.path.join(manifest_dir, f"{name}-c.json"),
                 receipt(200.0, 150.0))
    manifest = {
        "x": {"lang": "x-l.json", "rivals": {"rust": "x-r.json", "c": "x-c.json"}},
        "y": {"lang": "y-l.json", "rivals": {"rust": "y-r.json", "c": "y-c.json"}},
    }
    mpath = os.path.join(manifest_dir, "pairs.json")
    write_json(mpath, manifest)
    res = subprocess.run(
        [sys.executable, SCRIPT, "--budgets", self.budgets,
         "--pairs", mpath, "--json"],
        capture_output=True, text=True, check=False)
    self.assertEqual(res.returncode, 0, res.stderr)
    data = json.loads(res.stdout)
    self.assertEqual(data["rival"], "rust")
    self.assertEqual([v["name"] for v in data["verdicts"]], ["x", "y"])
    self.assertEqual(data["verdicts"][0]["ratio"], 2.0)

  def test_json_output_determinism(self) -> None:
    names = [f"b{i}" for i in range(4)]
    self.setup_dirs({n: (50.0 + i, 80.0) for i, n in enumerate(names)},
                    {n: (100.0, 100.0) for n in names})
    r1 = self.run_gate(["--json"])
    r2 = self.run_gate(["--json"])
    self.assertEqual(r1.returncode, 0, r1.stderr)
    self.assertEqual(r1.stdout, r2.stdout)
    data = json.loads(r1.stdout)
    self.assertEqual(
        [v["name"] for v in data["verdicts"]], ["b0", "b1", "b2", "b3"])
    for key in ("schema_version", "suite", "ok", "committed_wall_ms_median",
                "lang_ms_median", "geomean_ratio", "loss_fraction"):
      self.assertIn(key, data)

  def test_ratio_helper_and_tie_boundaries(self) -> None:
    self.assertAlmostEqual(bench_gate.ratio(100.0, 50.0), 2.0)
    self.assertAlmostEqual(bench_gate.ratio(105.0, 100.0), 1.05)
    self.assertAlmostEqual(bench_gate.rss_ratio(90.0, 100.0), 0.9)
    with self.assertRaises(bench_gate.GateError):
      bench_gate.ratio(0, 10)
    with self.assertRaises(bench_gate.GateError):
      bench_gate.ratio(10, -1)
    self.assertEqual(bench_gate.classify_verdict(1.0), "tie")
    self.assertEqual(bench_gate.classify_verdict(1.0 + 1e-10), "tie")
    self.assertEqual(bench_gate.classify_verdict(1.0 - 1e-10), "tie")
    self.assertEqual(bench_gate.classify_verdict(1.0 + 1e-8), "win")
    self.assertEqual(bench_gate.classify_verdict(1.0 - 1e-8), "loss")
    self.assertEqual(bench_gate.classify_verdict(0.952381), "loss")
    # Exact budget boundary passes per-benchmark; below it fails.
    at = self.evaluate_direct([("a", 100.0, 95.2381), ("b", 100.0, 200.0)])
    self.assertFalse(any("benchmark a" in r for r in at["reasons"]), at["reasons"])
    below = self.evaluate_direct([("a", 100.0, 95.2380), ("b", 100.0, 200.0)])
    self.assertTrue(any("benchmark a" in r for r in below["reasons"]),
                    below["reasons"])

  def test_loss_fraction_gate_boundary(self) -> None:
    # 10 benchmarks, 1 loss (0.10) is allowed; 2 losses (0.20) fails.
    # Losses use ratio 0.98 (within the 1.05x per-benchmark tolerance) while
    # the remaining benchmarks are 2.0x so geomean passes.
    one_loss = [("a", 102.0, 100.0)] + [(f"b{i}", 100.0, 200.0) for i in range(9)]
    r1 = self.evaluate_direct(one_loss)
    self.assertTrue(r1["ok"], r1["reasons"])
    self.assertAlmostEqual(r1["loss_fraction"], 0.1)
    two_losses = [("a", 102.0, 100.0), ("b", 102.0, 100.0)] + [
        (f"c{i}", 100.0, 200.0) for i in range(8)]
    r2 = self.evaluate_direct(two_losses)
    self.assertFalse(r2["ok"])
    self.assertTrue(any("loss fraction" in r for r in r2["reasons"]),
                    r2["reasons"])

  def test_usage_errors(self) -> None:
    # Missing inputs.
    res = subprocess.run([sys.executable, SCRIPT, "--budgets", self.budgets,
                          "--json"], capture_output=True, text=True, check=False)
    self.assertEqual(res.returncode, 2)
    self.assertIn("provide --lang-receipts", res.stderr)
    # Bad JSON receipt.
    write_receipts(self.lang_dir, {"a": receipt(100.0, 50.0)}, suffix="-lang")
    write_receipts(self.rival_dir, {"a": receipt(100.0, 50.0)}, suffix="-rust")
    with open(os.path.join(self.lang_dir, "a-lang.json"), "w", encoding="utf-8") as fh:
      fh.write("{not json")
    res2 = self.run_gate(["--json"])
    self.assertEqual(res2.returncode, 2)
    self.assertIn("invalid JSON", res2.stderr)
    # Restore valid receipt, then test missing budgets file.
    write_json(os.path.join(self.lang_dir, "a-lang.json"), receipt(100.0, 50.0))
    res3 = subprocess.run(
        [sys.executable, SCRIPT, "--budgets", os.path.join(self.td, "nope.toml"),
         "--lang-receipts", self.lang_dir, "--rival-receipts", self.rival_dir],
        capture_output=True, text=True, check=False)
    self.assertEqual(res3.returncode, 2)
    self.assertIn("cannot read budgets", res3.stderr)

  def test_empty_directory_and_missing_path(self) -> None:
    empty = os.path.join(self.td, "empty")
    os.makedirs(empty, exist_ok=True)
    write_receipts(self.rival_dir, {"a": receipt(100.0, 50.0)})
    res = self.run_gate(["--json"], lang_dir=empty)
    self.assertEqual(res.returncode, 2)
    self.assertIn("no .json receipts", res.stderr)
    res2 = self.run_gate(["--json"], lang_dir=os.path.join(self.td, "missing"))
    self.assertEqual(res2.returncode, 2)
    self.assertIn("does not exist", res2.stderr)


if __name__ == "__main__":
  unittest.main()
