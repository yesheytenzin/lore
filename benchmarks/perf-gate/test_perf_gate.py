#!/usr/bin/env python3
"""Self-tests for scripts/perf-gate.py (stdlib unittest only).

Run from the repository root:

  python3 benchmarks/perf-gate/test_perf_gate.py -v
"""
from __future__ import annotations

import importlib.util
import json
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
SCRIPT = ROOT / "scripts" / "perf-gate.py"


def load_gate():
  spec = importlib.util.spec_from_file_location("lore_perf_gate", SCRIPT)
  if spec is None or spec.loader is None:
    raise AssertionError("cannot load scripts/perf-gate.py")
  mod = importlib.util.module_from_spec(spec)
  spec.loader.exec_module(mod)
  return mod


class PureTests(unittest.TestCase):
  @classmethod
  def setUpClass(cls) -> None:
    cls.gate = load_gate()

  def test_matrix_covers_backends_opt_levels_min_size_and_llvm_lto(self) -> None:
    cases = self.gate.matrix_cases()
    ids = [c["id"] for c in cases]
    self.assertEqual(len(ids), len(set(ids)))
    self.assertEqual(set(ids), {
        f"{b}/{v}" for b in ("direct", "fast", "arm64", "llvm")
        for v in ("O0", "O1", "O2", "O3", "min-size", "min-size-O3")
    } | {"llvm/O3-lto"})
    for case in cases:
      self.assertIn(case["backend"], self.gate.BACKENDS)
      self.assertTrue(case["flags"])
    self.assertEqual(cases[0]["profile"], "debug")
    self.assertIn("release", {c["profile"] for c in cases})

  def test_parse_elf_metrics_rejects_non_elf(self) -> None:
    with self.assertRaises(self.gate.GateFailure):
      self.gate.parse_elf_metrics(b"not an elf", "bad")
    with self.assertRaises(self.gate.GateFailure):
      self.gate.parse_elf_metrics(b"\x7fELF" + b"\0" * 100, "bad")

  def test_parse_elf_metrics_minimal_sections(self) -> None:
    # ELF64 LE with one PT_LOAD and two sections (.text exec, .data write).
    names = b"\0.text\0.data\0.shstrtab\0"
    shstr_off = 64
    text_off = shstr_off + len(names)
    data_off = text_off + 4
    header = bytearray(64)
    header[0:4] = b"\x7fELF"
    header[4], header[5], header[6] = 2, 1, 1
    # phoff=64, shoff=64, phentsize=56, phnum=1, shentsize=64, shnum=3,
    # shstrndx=2
    import struct
    struct.pack_into("<HHIQQQIHHHHHH", header, 16,
                     2, 62, 1, 0, 64, 64 + 56, 0, 64, 56, 1, 64, 4, 2)
    ph = struct.pack("<IIQQQQQQ", 1, 5, 0, 0, 0, 12, 24, 0x1000)
    sh0 = struct.pack("<IIQQQQIIQQ", 0, 0, 0, 0, 0, 0, 0, 0, 0, 0)
    sh1 = struct.pack("<IIQQQQIIQQ", 1, 1, 0x6, 0, text_off, 4, 0, 0, 1, 0)
    sh2 = struct.pack("<IIQQQQIIQQ", 6, 1, 0x3, 0, data_off, 4, 0, 0, 1, 0)
    sh3 = struct.pack("<IIQQQQIIQQ", 13, 3, 0, 0, shstr_off, len(names),
                      0, 0, 1, 0)
    # Rebuild header shoff=120, shnum=4.
    blob = bytearray(header)
    blob[40:48] = struct.pack("<Q", 64 + 56)
    blob[60:64] = struct.pack("<HH", 4, 2)
    blob += ph
    blob += sh0 + sh1 + sh2 + sh3
    blob += names + b"\x90\x90\x90\x90" + b"\x01\x02\x03\x04"
    metrics = self.gate.parse_elf_metrics(bytes(blob), "ok")
    self.assertEqual(metrics["image_size_bytes"], len(blob))
    self.assertEqual(metrics["load_filesz_bytes"], 12)
    self.assertEqual(metrics["load_memsz_bytes"], 24)
    self.assertEqual(metrics["code_bytes"], 4)
    self.assertEqual(metrics["data_bytes"], 4)
    self.assertEqual(metrics["section_count"], 4)
    self.assertEqual(metrics["elf_machine"], 62)

  def test_baseline_compare_pass_fail_and_escape_hatches(self) -> None:
    gate = self.gate
    base = {
        "schema_version": 1,
        "kind": gate.BASELINE_KIND,
        "toolchains": {"lang_version": "v", "clang_version": "c"},
        "cases": {},
    }
    metrics = {m: 100 for m in gate.METRICS}
    results = [{"id": "direct/O0", "metrics": metrics}]
    baseline = json.loads(json.dumps(base))
    baseline["cases"]["direct/O0"] = {
        "metrics": dict(metrics),
        "expected_stdout_sha256": gate.sha256_bytes(gate.EXPECTED_STDOUT),
        "expected_exit": gate.EXPECTED_EXIT,
    }
    with tempfile.TemporaryDirectory(prefix="perf-gate-pure-") as td:
      fixture = Path(td) / "fixture.lore"
      fixture.write_text("fixture\n", encoding="utf-8")
      baseline["fixture_sha256"] = gate.sha256_bytes(fixture.read_bytes())
      prereq = {"lang_version": "v", "clang_version": "c"}
      comp = gate.compare_to_baseline(results, baseline, fixture, prereq,
                                      fixture_path=fixture)
      self.assertTrue(comp["ok"], comp)
      worse = [{"id": "direct/O0",
                "metrics": {**metrics, "code_bytes": 101}}]
      comp_bad = gate.compare_to_baseline(worse, baseline, fixture, prereq,
                                          fixture_path=fixture)
      self.assertFalse(comp_bad["ok"])
      self.assertIn("code_bytes regressed", comp_bad["failures"][0])
      bad_fixture = json.loads(json.dumps(baseline))
      fixture.write_text("changed\n", encoding="utf-8")
      with self.assertRaises(gate.SetupError):
        gate.compare_to_baseline(results, bad_fixture, fixture, prereq,
                                 fixture_path=fixture)
      fixture.write_text("fixture\n", encoding="utf-8")
      bad_tools = json.loads(json.dumps(baseline))
      with self.assertRaises(gate.SetupError):
        gate.compare_to_baseline(
            results, bad_tools, fixture,
            {"lang_version": "other", "clang_version": "c"}, fixture_path=fixture)
      missing_case = json.loads(json.dumps(baseline))
      missing_case["cases"] = {}
      comp_missing = gate.compare_to_baseline(results, missing_case, fixture,
                                              prereq, fixture_path=fixture)
      self.assertFalse(comp_missing["ok"])
      self.assertIn("missing baseline entry", comp_missing["failures"][0])


  def test_focused_fixture_baseline_matches_committed_files(self) -> None:
    gate = self.gate
    fixture = HERE / "fixture_loops.lore"
    expected = HERE / "fixture_loops.expected"
    baseline_path = HERE / "loops-baselines.json"
    self.assertTrue(fixture.is_file())
    self.assertTrue(expected.is_file())
    self.assertTrue(baseline_path.is_file())
    baseline = json.loads(baseline_path.read_text(encoding="utf-8"))
    self.assertEqual(baseline["kind"], gate.BASELINE_KIND)
    self.assertEqual(baseline["schema_version"], gate.SCHEMA_VERSION)
    self.assertEqual(baseline["fixture"], "benchmarks/perf-gate/fixture_loops.lore")
    self.assertEqual(baseline["fixture_sha256"],
                     gate.sha256_bytes(fixture.read_bytes()))
    expected_bytes = expected.read_bytes()
    self.assertEqual(baseline["expected_stdout_sha256"],
                     gate.sha256_bytes(expected_bytes))
    self.assertEqual(set(baseline["cases"]),
                     {c["id"] for c in gate.matrix_cases()})
    for case_id, entry in baseline["cases"].items():
      self.assertEqual(entry["expected_stdout_sha256"],
                       gate.sha256_bytes(expected_bytes), case_id)
      self.assertEqual(entry["expected_exit"], 0)
      self.assertEqual(set(entry["metrics"]), set(gate.METRICS))
      for metric, value in entry["metrics"].items():
        self.assertIsInstance(value, int, f"{case_id}/{metric}")
        self.assertGreaterEqual(value, 0, f"{case_id}/{metric}")

  def test_compare_to_baseline_custom_expected_stdout(self) -> None:
    gate = self.gate
    expected = b"focused\n"
    metrics = {m: 100 for m in gate.METRICS}
    results = [{"id": "direct/O0", "metrics": metrics}]
    baseline = {
        "schema_version": gate.SCHEMA_VERSION,
        "kind": gate.BASELINE_KIND,
        "toolchains": {"lang_version": "v", "clang_version": "c"},
        "cases": {
            "direct/O0": {
                "metrics": dict(metrics),
                "expected_stdout_sha256": gate.sha256_bytes(expected),
                "expected_exit": 0,
            },
        },
    }
    with tempfile.TemporaryDirectory(prefix="perf-gate-custom-") as td:
      fixture = Path(td) / "fixture.lore"
      fixture.write_text("focused\n", encoding="utf-8")
      baseline["fixture_sha256"] = gate.sha256_bytes(fixture.read_bytes())
      prereq = {"lang_version": "v", "clang_version": "c"}
      comp = gate.compare_to_baseline(results, baseline, fixture, prereq,
                                      fixture_path=fixture,
                                      expected_stdout=expected)
      self.assertTrue(comp["ok"], comp)
      wrong = gate.compare_to_baseline(results, baseline, fixture, prereq,
                                       fixture_path=fixture,
                                       expected_stdout=b"other\n")
      self.assertFalse(wrong["ok"])
      self.assertTrue(any("expected stdout" in f for f in wrong["failures"]))

class IntegrationTests(unittest.TestCase):
  @classmethod
  def setUpClass(cls) -> None:
    lang = ROOT / "build" / "lang"
    if not lang.is_file() or not os.access(lang, os.X_OK):
      raise RuntimeError(
          f"{lang} not built; run 'make' in {ROOT} first (no skip policy)")
    if not (Path(shutil.which("qemu-aarch64-static") or "")
            .is_file()):
      if not shutil.which("qemu-aarch64"):
        raise RuntimeError(
            "qemu-aarch64-static/qemu-aarch64 missing (required by perf-gate)")

  def _run(self, args: list[str], timeout: int = 180):
    return subprocess.run(
        [sys.executable, str(SCRIPT), *args], cwd=str(ROOT), text=True,
        stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=timeout)

  def test_committed_focused_baseline_check_passes(self) -> None:
    with tempfile.TemporaryDirectory(prefix="perf-gate-focused-") as td:
      root = Path(td)
      chk = self._run([
          "--fixture", "benchmarks/perf-gate/fixture_loops.lore",
          "--expected-stdout-file",
          "benchmarks/perf-gate/fixture_loops.expected",
          "--baseline", "benchmarks/perf-gate/loops-baselines.json",
          "--workdir", str(root / "work"),
          "--json", str(root / "check.json"),
      ])
      self.assertEqual(chk.returncode, 0, chk.stdout + chk.stderr)
      rec = json.loads((root / "check.json").read_text(encoding="utf-8"))
      self.assertTrue(rec["ok"])
      self.assertEqual(rec["mode"], "check")
      self.assertEqual(len(rec["cases"]), len(load_gate().matrix_cases()))
      self.assertTrue(all(r["ok"] for r in rec["comparison"]["rows"]))

  def test_update_check_and_regression_detection(self) -> None:
    with tempfile.TemporaryDirectory(prefix="perf-gate-it-") as td:
      root = Path(td)
      baseline = root / "baseline.json"
      work = root / "work"
      receipt = root / "receipt.json"
      up = self._run(["--update-baselines", "--baseline", str(baseline),
                      "--workdir", str(work), "--json", str(receipt)])
      self.assertEqual(up.returncode, 0, up.stdout + up.stderr)
      data = json.loads(baseline.read_text(encoding="utf-8"))
      self.assertEqual(data["kind"], "perf-gate-baselines")
      self.assertEqual(data["update_command"], load_gate().UPDATE_COMMAND)
      rec = json.loads(receipt.read_text(encoding="utf-8"))
      self.assertEqual(rec["schema_version"], 1)
      self.assertEqual(rec["kind"], "perf-gate")
      self.assertEqual(rec["mode"], "update-baselines")
      self.assertTrue(rec["ok"])
      self.assertEqual(len(rec["cases"]), len(load_gate().matrix_cases()))
      self.assertFalse(rec["timing_gating"])

      chk = self._run(["--baseline", str(baseline),
                       "--workdir", str(root / "work2"),
                       "--json", str(root / "check.json")])
      self.assertEqual(chk.returncode, 0, chk.stdout + chk.stderr)
      check = json.loads((root / "check.json").read_text(encoding="utf-8"))
      self.assertTrue(check["ok"])
      self.assertEqual(check["mode"], "check")
      self.assertTrue(all(r["ok"] for r in check["comparison"]["rows"]))

      # Lower one stored baseline limit: check must fail loudly with delta.
      data["cases"]["direct/O0"]["metrics"]["code_bytes"] -= 1
      baseline.write_text(json.dumps(data, indent=2, sort_keys=True) + "\n",
                          encoding="utf-8")
      bad = self._run(["--baseline", str(baseline),
                       "--workdir", str(root / "work3")])
      self.assertEqual(bad.returncode, 1, bad.stdout + bad.stderr)
      self.assertIn("code_bytes regressed", bad.stderr)

      # Missing baseline is a setup error with explicit update command.
      missing = self._run(["--baseline", str(root / "missing.json"),
                           "--workdir", str(root / "work4")])
      self.assertEqual(missing.returncode, 2, missing.stdout + missing.stderr)
      self.assertIn("--update-baselines", missing.stderr)


if __name__ == "__main__":
  unittest.main()
