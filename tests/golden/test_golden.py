#!/usr/bin/env python3
"""Self-tests for the deterministic golden snapshot harness (#116).

Stdlib-only tests cover repository verification, deterministic receipts,
text and binary mismatch diffs, snapshot updates (changed and missing),
relocated-root/cwd portability, path/timestamp normalization, and loud
failure when the compiler binary is unavailable.
"""
from __future__ import annotations

import importlib.util
import json
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from typing import Any

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
RUNNER = HERE / "run_golden.py"
LANG = ROOT / "build" / "lang"
GOLDEN_DIR = ROOT / "tests" / "golden"


def load_runner():
    spec = importlib.util.spec_from_file_location("lore_run_golden", RUNNER)
    if spec is None or spec.loader is None:
        raise AssertionError("cannot load tests/golden/run_golden.py")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def run_golden(args: list[str], cwd: Path,
               timeout: int = 120) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        [sys.executable, str(RUNNER), *args],
        cwd=str(cwd), stdout=subprocess.PIPE, stderr=subprocess.PIPE,
        text=True, timeout=timeout, check=False,
    )


def tree_snapshot(base: Path) -> dict[str, bytes]:
    result: dict[str, bytes] = {}
    if not base.exists():
        return result
    for path in sorted(base.rglob("*")):
        if path.is_file():
            result[path.relative_to(base).as_posix()] = path.read_bytes()
    return result


class GoldenHarnessTest(unittest.TestCase):
    def setUp(self) -> None:
        self._td = tempfile.TemporaryDirectory(prefix="lore-golden-test-")
        self.tmp = Path(self._td.name)
        if not LANG.is_file():
            self.fail(f"missing compiler binary {LANG}; run make all first")

    def tearDown(self) -> None:
        self._td.cleanup()

    def copy_golden_tree(self, root_name: str = "relocated repo") -> Path:
        root = self.tmp / root_name
        dest = root / "tests" / "golden"
        dest.parent.mkdir(parents=True, exist_ok=True)
        shutil.copytree(
            GOLDEN_DIR, dest,
            ignore=shutil.ignore_patterns("__pycache__"),
        )
        return root

    def test_verify_repository_corpus_and_deterministic_receipt(self) -> None:
        manifest = json.loads((GOLDEN_DIR / "cases.json").read_text("utf-8"))
        before_golden = tree_snapshot(GOLDEN_DIR)
        receipt_a = self.tmp / "a.json"
        receipt_b = self.tmp / "b.json"
        proc_a = run_golden(
            ["--verify", "--receipt", str(receipt_a)], self.tmp)
        self.assertEqual(proc_a.returncode, 0, proc_a.stdout + proc_a.stderr)
        self.assertIn("golden: OK", proc_a.stdout)
        proc_b = run_golden(["--verify", "--receipt", str(receipt_b)], ROOT)
        self.assertEqual(proc_b.returncode, 0, proc_b.stdout + proc_b.stderr)
        text_a = receipt_a.read_text("utf-8")
        text_b = receipt_b.read_text("utf-8")
        self.assertEqual(text_a, text_b)
        self.assertTrue(text_a.endswith("}\n"))
        self.assertNotIn(str(ROOT), text_a)
        self.assertNotIn(str(self.tmp), text_a)
        receipt = json.loads(text_a)
        self.assertEqual(receipt["schema_version"], 1)
        self.assertEqual(receipt["kind"], "golden")
        self.assertEqual(receipt["mode"], "verify")
        self.assertTrue(receipt["ok"])
        self.assertEqual(receipt["totals"]["cases"], len(manifest["cases"]))
        self.assertGreaterEqual(receipt["totals"]["snapshots"], len(manifest["cases"]))
        ids = [case["id"] for case in receipt["cases"]]
        self.assertEqual(ids, sorted(ids))
        for case in receipt["cases"]:
            self.assertEqual(case["status"], "pass", case)
            for snap in case["snapshots"]:
                self.assertEqual(snap["status"], "matched", snap)
                self.assertRegex(snap["actual_sha256"], r"^[0-9a-f]{64}$")
        self.assertEqual(before_golden, tree_snapshot(GOLDEN_DIR))
        self.assertFalse(any(GOLDEN_DIR.rglob(".lang")))

    def test_text_mismatch_reports_diff_and_keeps_snapshot(self) -> None:
        root = self.copy_golden_tree()
        snap = root / "tests/golden/snapshots/diagnostics/E0200-type-mismatch.json"
        original = snap.read_bytes()
        tampered = original + b"TAMPERED\n"
        snap.write_bytes(tampered)
        receipt_path = self.tmp / "mismatch.json"
        proc = run_golden([
            "--root", str(root), "--lang", str(LANG),
            "--case", "diagnostics/E0200-type-mismatch-json",
            "--receipt", str(receipt_path),
        ], self.tmp)
        self.assertEqual(proc.returncode, 1, proc.stdout + proc.stderr)
        self.assertIn("MISMATCH diagnostics/E0200-type-mismatch.json",
                      proc.stdout)
        self.assertIn("--- expected/diagnostics/E0200-type-mismatch.json",
                      proc.stdout)
        self.assertIn("+++ actual/diagnostics/E0200-type-mismatch.json",
                      proc.stdout)
        self.assertIn("-TAMPERED", proc.stdout)
        self.assertEqual(snap.read_bytes(), tampered)
        text = receipt_path.read_text("utf-8")
        self.assertNotIn(str(root), text)
        receipt = json.loads(text)
        self.assertFalse(receipt["ok"])
        case = receipt["cases"][0]
        self.assertEqual(case["status"], "mismatch")
        self.assertEqual(case["snapshots"][0]["status"], "mismatch")
        self.assertEqual(receipt["totals"]["mismatched"], 1)

    def test_binary_mismatch_reports_hash_and_byte_offset(self) -> None:
        root = self.copy_golden_tree()
        snap = root / "tests/golden/snapshots/elf/x86_64/hello.bin"
        original = bytearray(snap.read_bytes())
        index = len(original) // 2
        original[index] ^= 0xFF
        snap.write_bytes(bytes(original))
        receipt_path = self.tmp / "binary-mismatch.json"
        proc = run_golden([
            "--root", str(root), "--lang", str(LANG),
            "--case", "elf/x86_64/hello-O1",
            "--receipt", str(receipt_path),
        ], self.tmp)
        self.assertEqual(proc.returncode, 1, proc.stdout + proc.stderr)
        self.assertIn("MISMATCH elf/x86_64/hello.bin", proc.stdout)
        self.assertIn("binary snapshot elf/x86_64/hello.bin", proc.stdout)
        self.assertIn("expected:", proc.stdout)
        self.assertIn("actual:", proc.stdout)
        self.assertIn(f"first difference at byte offset {index}", proc.stdout)
        receipt = json.loads(receipt_path.read_text("utf-8"))
        self.assertFalse(receipt["ok"])
        self.assertEqual(receipt["cases"][0]["status"], "mismatch")

    def test_update_goldens_rewrites_changed_and_missing(self) -> None:
        root = self.copy_golden_tree()
        changed = root / "tests/golden/snapshots/diagnostics/E0200-type-mismatch.json"
        missing = root / "tests/golden/snapshots/diagnostics/E0200-type-mismatch.txt"
        expected_changed = changed.read_bytes()
        expected_missing = missing.read_bytes()
        changed.write_bytes(expected_changed + b"TAMPERED\n")
        missing.unlink()

        receipt_path = self.tmp / "update.json"
        proc = run_golden([
            "--root", str(root), "--lang", str(LANG),
            "--update-goldens",
            "--case", "diagnostics/E0200-type-mismatch-json",
            "--case", "diagnostics/E0200-type-mismatch-text",
            "--receipt", str(receipt_path),
        ], self.tmp)
        self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)
        self.assertIn("UPDATE diagnostics/E0200-type-mismatch.json",
                      proc.stdout)
        self.assertIn("UPDATE (new) diagnostics/E0200-type-mismatch.txt",
                      proc.stdout)
        self.assertIn("-TAMPERED", proc.stdout)
        self.assertIn("+lang: check failed: 1 error(s)", proc.stdout)
        self.assertEqual(changed.read_bytes(), expected_changed)
        self.assertEqual(missing.read_bytes(), expected_missing)
        receipt = json.loads(receipt_path.read_text("utf-8"))
        self.assertEqual(receipt["mode"], "update-goldens")
        self.assertTrue(receipt["ok"])
        by_id = {case["id"]: case for case in receipt["cases"]}
        self.assertEqual(
            by_id["diagnostics/E0200-type-mismatch-json"]["status"], "updated")
        self.assertEqual(
            by_id["diagnostics/E0200-type-mismatch-text"]["status"], "updated")
        self.assertEqual(
            by_id["diagnostics/E0200-type-mismatch-json"]["snapshots"][0]["status"],
            "updated")
        self.assertEqual(
            by_id["diagnostics/E0200-type-mismatch-text"]["snapshots"][0]["status"],
            "created")

        verify = run_golden([
            "--root", str(root), "--lang", str(LANG),
            "--case", "diagnostics/E0200-type-mismatch-json",
            "--case", "diagnostics/E0200-type-mismatch-text",
            "--receipt", str(self.tmp / "verify-after.json"),
        ], self.tmp)
        self.assertEqual(verify.returncode, 0, verify.stdout + verify.stderr)
        second = run_golden([
            "--root", str(root), "--lang", str(LANG),
            "--update-goldens",
            "--case", "diagnostics/E0200-type-mismatch-json",
            "--receipt", str(self.tmp / "update-again.json"),
        ], self.tmp)
        self.assertEqual(second.returncode, 0, second.stdout + second.stderr)
        self.assertNotIn("UPDATE ", second.stdout)
        again = json.loads(
            (self.tmp / "update-again.json").read_text("utf-8"))
        self.assertEqual(again["cases"][0]["status"], "pass")

    def test_portability_relocated_root_and_cwd(self) -> None:
        root = self.copy_golden_tree("portable root with spaces")
        receipt_repo = self.tmp / "repo.json"
        receipt_temp = self.tmp / "relocated.json"
        proc_repo = run_golden([
            "--verify", "--receipt", str(receipt_repo),
        ], ROOT)
        self.assertEqual(proc_repo.returncode, 0,
                         proc_repo.stdout + proc_repo.stderr)
        proc_temp = run_golden([
            "--verify", "--root", str(root), "--lang", str(LANG),
            "--receipt", str(receipt_temp),
        ], self.tmp)
        self.assertEqual(proc_temp.returncode, 0,
                         proc_temp.stdout + proc_temp.stderr)
        self.assertNotIn(str(root), proc_temp.stdout)
        self.assertEqual(receipt_repo.read_bytes(), receipt_temp.read_bytes())
        diag_snap = (root / "tests/golden/snapshots/diagnostics/E0001-syntax.json")
        ir_snap = (root / "tests/golden/snapshots/ir_json/hello-O1.json")
        self.assertIn("<ROOT>/tests/golden/fixtures/", diag_snap.read_text("utf-8"))
        self.assertIn("<ROOT>/tests/golden/fixtures/", ir_snap.read_text("utf-8"))
        self.assertNotIn(str(root), diag_snap.read_text("utf-8"))
        self.assertNotIn(str(ROOT), diag_snap.read_text("utf-8"))

    def test_normalize_text_paths_cwd_tmp_and_timestamps(self) -> None:
        module = load_runner()
        text = (
            f"file={Path('/srv/agent/repo/src/a.lore')}\r\n"
            f"cwd={Path('/srv/agent/other')}\n"
            f"tmp={Path('/tmp/work-123/out.bin')}\n"
            "at 2027-01-01T12:34:56Z and 2027-01-01 12:34:56.123+02:00\n"
        )
        normalized = module.normalize_text(
            text,
            root=Path("/srv/agent/repo"),
            cwd=Path("/srv/agent/other"),
            tmp=Path("/tmp/work-123"),
        )
        self.assertEqual(
            normalized,
            "file=<ROOT>/src/a.lore\n"
            "cwd=<CWD>\n"
            "tmp=<TMP>/out.bin\n"
            "at <TIMESTAMP> and <TIMESTAMP>\n",
        )
        self.assertNotIn("\r", normalized)
        self.assertNotIn("/srv/agent", normalized)
        self.assertNotIn("/tmp/work-123", normalized)
        self.assertNotIn("2027-01-01", normalized)

    def test_missing_compiler_fails_loudly(self) -> None:
        receipt_path = self.tmp / "missing-lang.json"
        proc = run_golden([
            "--lang", str(self.tmp / "does-not-exist"),
            "--receipt", str(receipt_path),
        ], self.tmp)
        self.assertEqual(proc.returncode, 2, proc.stdout + proc.stderr)
        self.assertIn("compiler binary not found", proc.stderr)
        self.assertFalse(receipt_path.exists())


if __name__ == "__main__":
    unittest.main()
