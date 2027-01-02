#!/usr/bin/env python3
"""Positive and regression-failure tests for scripts/regression-gate.py."""
from __future__ import annotations

import copy
import importlib.util
import json
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SCRIPT = ROOT / "scripts" / "regression-gate.py"
BASELINE = ROOT / "spec" / "regression-baseline.json"


def load(name: str, path: Path):
    spec = importlib.util.spec_from_file_location(name, path)
    assert spec and spec.loader
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def proof_audit_doc():
    auditor = load("proof_audit_test", ROOT / "scripts" / "proof_audit.py")
    static = auditor.static_audit(ROOT)
    report = static["report"]
    report["kernel_axiom_audit"] = {
        "executed": True,
        "allowed_axioms": sorted(static["manifest"]["allowed_axioms"]),
        "theorems": report["manifest"]["theorem_count"],
        "results": [],
        "violations": [],
    }
    return report


def safety_audit_doc():
    inventory = json.loads(
        (ROOT / "spec" / "safety-inventory.json").read_text(encoding="utf-8")
    )
    apis = [{"id": e["id"]} for e in inventory["entries"]
            if e["id"].startswith("api.")]
    return {
        "schema_version": 1,
        "command": "audit",
        "ok": True,
        "policy": {
            "require_justifications": True,
            "allow_unproved_unchecked": False,
            "waiver_budget": -1,
        },
        "summary": {
            "unchecked": 0, "extern": 0, "raw_ptr": 0, "inline_asm": 0,
            "ffi": 0, "runtime": 2, "waivers": 0, "apis": len(apis),
        },
        "apis": apis,
    }


def main() -> int:
    gate = load("regression_gate", SCRIPT)
    baseline = json.loads(BASELINE.read_text(encoding="utf-8"))
    proof = proof_audit_doc()
    safety = safety_audit_doc()
    checks = 0

    assert gate.verify(ROOT, baseline, proof, safety) == []
    checks += 1

    def expect_error(label, new_baseline=None, new_proof=None,
                     new_safety=None, needle=""):
        nonlocal checks
        errs = gate.verify(
            ROOT,
            new_baseline if new_baseline is not None else baseline,
            new_proof if new_proof is not None else proof,
            new_safety if new_safety is not None else safety,
        )
        assert errs, f"{label}: expected errors"
        assert any(needle in e for e in errs), (label, errs)
        checks += 1

    bad = copy.deepcopy(proof)
    bad["manifest"]["theorem_count"] = baseline["proof"]["theorem_count"] - 1
    expect_error("theorem-count", new_proof=bad, needle="theorem count")

    bad = copy.deepcopy(proof)
    bad["modules"]["count"] = baseline["proof"]["module_count"] - 1
    expect_error("module-count", new_proof=bad, needle="module count")

    bad = copy.deepcopy(proof)
    bad["kernel_axiom_audit"]["executed"] = False
    bad["kernel_axiom_audit"]["allowed_axioms"] = []
    expect_error("kernel-not-executed", new_proof=bad,
                 needle="kernel axiom audit was not executed")

    bad = copy.deepcopy(proof)
    bad["forbidden_token_scan"]["violations"] = [{"token": "sorry"}]
    expect_error("forbidden-token", new_proof=bad,
                 needle="forbidden-token violations")

    bad = copy.deepcopy(proof)
    bad["proof_source_sha256"] = "0" * 64
    expect_error("stale-proof", new_proof=bad, needle="stale")

    bad = copy.deepcopy(proof)
    for entry in bad["coverage_matrix"]["entries"]:
        if entry["status"] == "partial":
            entry["status"] = "infrastructure"
            break
    expect_error("coverage-status", new_proof=bad,
                 needle="coverage status regressed")

    bad = copy.deepcopy(proof)
    removed = None
    for entry in bad["coverage_matrix"]["entries"]:
        if entry["theorems"]:
            removed = entry["theorems"].pop()
            break
    assert removed is not None
    expect_error("coverage-theorem", new_proof=bad,
                 needle="coverage theorems removed")

    bad = copy.deepcopy(proof)
    for entry in bad["coverage_matrix"]["entries"]:
        entry["limits"] = "weaker limits"
        break
    expect_error("coverage-limits", new_proof=bad,
                 needle="coverage limits changed")

    bad = copy.deepcopy(safety)
    bad["summary"]["unchecked"] = 1
    expect_error("safety-unchecked", new_safety=bad,
                 needle="safety audit unchecked must be 0")

    bad = copy.deepcopy(safety)
    bad["policy"]["allow_unproved_unchecked"] = True
    expect_error("safety-policy", new_safety=bad,
                 needle="allows unproved unchecked")

    bad = copy.deepcopy(safety)
    bad["apis"].pop()
    expect_error("safety-api-removed", new_safety=bad,
                 needle="removed API coverage")

    bad = copy.deepcopy(baseline)
    bad["safety"]["entries"].append(["api.fake.missing", "0" * 64])
    expect_error("inventory-removed", new_baseline=bad,
                 needle="safety inventory entry removed")

    bad = copy.deepcopy(baseline)
    for entry in bad["safety"]["entries"]:
        entry[1] = "f" * 64
        break
    expect_error("inventory-changed", new_baseline=bad,
                 needle="safety inventory entry changed")

    with tempfile.TemporaryDirectory(prefix="lore-regression-gate-") as td:
        tmp = Path(td)
        proc = subprocess.run(
            [sys.executable, str(SCRIPT), "--root", str(ROOT),
             "--baseline", str(tmp / "missing.json"),
             "--proof-audit", str(tmp / "proof.json"),
             "--safety-audit", str(tmp / "safety.json")],
            text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        assert proc.returncode == 2, proc
        assert "cannot read baseline" in proc.stderr, proc.stderr
        checks += 1
        safety_path = tmp / "safety.json"
        proof_path = tmp / "proof.json"
        proof_path.write_text(json.dumps(proof), encoding="utf-8")
        bad_safety = copy.deepcopy(safety)
        bad_safety["summary"]["waivers"] = 1
        safety_path.write_text(json.dumps(bad_safety), encoding="utf-8")
        proc = subprocess.run(
            [sys.executable, str(SCRIPT), "--root", str(ROOT),
             "--baseline", str(BASELINE), "--proof-audit", str(proof_path),
             "--safety-audit", str(safety_path)],
            text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        assert proc.returncode == 1, proc
        assert "regression-gate: FAILED" in proc.stderr, proc.stderr
        checks += 1

    print(f"test_regression_gate: {checks} checks, 0 failures")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
