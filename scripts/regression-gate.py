#!/usr/bin/env python3
"""Deterministic proof-coverage and safety regression gate.

Compares the current proof-audit and safety-audit artifacts against a
checked-in baseline derived from proofs/lean/proof-manifest.json and
spec/safety-inventory.json.  The gate fails closed when proof theorems,
modules, coverage entries, artifacts, or limits are removed or weakened, when
new disallowed axioms appear, when the proof audit is stale, or when the
safety audit gains unchecked/extern/raw-pointer/inline-asm/FFI sites, waivers,
policy violations, or removes/changes audited inventory coverage.

Baseline creation is explicit (`--write-baseline`) so coverage or safety
improvements require a reviewed baseline update instead of silently drifting.

Usage:
  regression-gate.py [--root DIR] [--baseline PATH]
                     [--proof-audit PATH] [--safety-audit PATH]
  regression-gate.py [--root DIR] --write-baseline PATH
"""
from __future__ import annotations

import argparse
import hashlib
import importlib.util
import json
import sys
from pathlib import Path

ROOT_DEFAULT = Path(__file__).resolve().parents[1]
BASELINE_DEFAULT = "spec/regression-baseline.json"
PROOF_AUDIT_DEFAULT = "build/proof-audit.json"
SAFETY_AUDIT_DEFAULT = "build/safety-audit.json"
MANIFEST_PATH = "proofs/lean/proof-manifest.json"
INVENTORY_PATH = "spec/safety-inventory.json"
STATUS_RANK = {
    "infrastructure": 0,
    "executable-only": 1,
    "partial": 2,
    "model-proved": 3,
}
SAFETY_ZERO_KEYS = ("unchecked", "extern", "raw_ptr", "inline_asm", "ffi",
                    "waivers")


def sha256_text(text: str) -> str:
    return hashlib.sha256(text.encode("utf-8")).hexdigest()


def digest_entry(entry: dict) -> str:
    payload = "\0".join([
        str(entry.get("status", "")),
        str(entry.get("reason", "")),
        str(entry.get("evidence", "")),
    ])
    return sha256_text(payload)


def normalize_coverage(entries: list[dict]) -> list[dict]:
    out = []
    for e in entries:
        out.append({
            "task": str(e.get("task", "")),
            "feature": str(e.get("feature", "")),
            "status": str(e.get("status", "")),
            "modules": sorted(str(x) for x in e.get("modules", [])),
            "theorems": sorted(str(x) for x in e.get("theorems", [])),
            "artifacts": sorted(str(x) for x in e.get("artifacts", [])),
            "limits_sha256": sha256_text(str(e.get("limits", ""))),
        })
    out.sort(key=lambda e: (e["task"], e["feature"]))
    return out


def baseline_from_sources(root: Path) -> dict:
    manifest_path = root / MANIFEST_PATH
    inventory_path = root / INVENTORY_PATH
    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    inventory = json.loads(inventory_path.read_text(encoding="utf-8"))
    entries = inventory.get("entries")
    if not isinstance(entries, list) or not entries:
        raise ValueError(f"{INVENTORY_PATH}: entries must be a non-empty list")
    status_counts: dict[str, int] = {}
    serialized_entries = []
    api_ids = []
    seen: set[str] = set()
    for entry in entries:
        if not isinstance(entry, dict) or not isinstance(entry.get("id"), str):
            raise ValueError(f"{INVENTORY_PATH}: malformed entry")
        eid = entry["id"]
        if eid in seen:
            raise ValueError(f"{INVENTORY_PATH}: duplicate entry {eid}")
        seen.add(eid)
        status = entry.get("status")
        if not isinstance(status, str):
            raise ValueError(f"{INVENTORY_PATH}: {eid} missing status")
        status_counts[status] = status_counts.get(status, 0) + 1
        serialized_entries.append([eid, digest_entry(entry)])
        if eid.startswith("api."):
            api_ids.append(eid)
    coverage = normalize_coverage(manifest.get("coverage", []))
    modules = manifest.get("modules", [])
    theorems = manifest.get("theorems", [])
    allowed_axioms = sorted(manifest.get("allowed_axioms", []))
    return {
        "schema_version": 1,
        "proof": {
            "module_count": len(modules),
            "theorem_count": len(theorems),
            "allowed_axioms": allowed_axioms,
            "coverage": coverage,
        },
        "safety": {
            "entry_count": len(entries),
            "status_counts": {
                k: status_counts[k] for k in sorted(status_counts)
            },
            "api_ids": sorted(api_ids),
            "entries": sorted(serialized_entries),
        },
    }


def load_proof_audit_module(root: Path):
    script = root / "scripts" / "proof_audit.py"
    spec = importlib.util.spec_from_file_location("lore_proof_audit", script)
    if spec is None or spec.loader is None:
        raise ValueError(f"cannot load proof auditor: {script}")
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def validate_proof(root: Path, baseline: dict, audit: dict,
                   errors: list[str]) -> None:
    if not isinstance(audit, dict):
        errors.append("proof audit artifact is not a JSON object")
        return
    if audit.get("schema_version") != 1:
        errors.append("proof audit schema_version must be 1")
    if audit.get("kind") != "proof-audit-report":
        errors.append("proof audit kind must be 'proof-audit-report'")
    if audit.get("ok") is not True:
        errors.append("proof audit reports ok != true")
    if audit.get("errors"):
        errors.append(f"proof audit reports errors: {audit['errors']}")
    forbidden = audit.get("forbidden_token_scan", {})
    if forbidden.get("violations"):
        errors.append("proof audit reports forbidden-token violations")
    modules = audit.get("modules", {})
    manifest = audit.get("manifest", {})
    kernel = audit.get("kernel_axiom_audit", {})
    coverage = audit.get("coverage_matrix", {})
    bp = baseline["proof"]
    if not isinstance(modules, dict) or not isinstance(manifest, dict) \
            or not isinstance(kernel, dict) or not isinstance(coverage, dict):
        errors.append("proof audit artifact is missing required sections")
        return
    if kernel.get("executed") is not True:
        errors.append("proof audit kernel axiom audit was not executed")
    if kernel.get("violations"):
        errors.append("proof audit kernel axiom audit has violations")
    if sorted(kernel.get("allowed_axioms", [])) != bp["allowed_axioms"]:
        errors.append("proof audit allowed_axioms differ from baseline")
    if manifest.get("verified") != manifest.get("theorem_count"):
        errors.append("proof audit manifest has unverified theorems")
    if int(manifest.get("theorem_count", 0)) < bp["theorem_count"]:
        errors.append(
            "proof theorem count regressed: "
            f"{manifest.get('theorem_count')} < {bp['theorem_count']}")
    if int(modules.get("count", 0)) < bp["module_count"]:
        errors.append(
            "proof module count regressed: "
            f"{modules.get('count')} < {bp['module_count']}")
    try:
        auditor = load_proof_audit_module(root)
        live_digest = auditor.proof_source_sha256(root)
    except Exception as exc:  # fail closed on auditor/source errors
        errors.append(f"cannot compute live proof source digest: {exc}")
        live_digest = None
    if live_digest is not None and audit.get("proof_source_sha256") != live_digest:
        errors.append("proof audit artifact is stale (source digest mismatch)")
    actual_entries = normalize_coverage(coverage.get("entries", []))
    actual_by_key = {(e["task"], e["feature"]): e for e in actual_entries}
    for expected in bp["coverage"]:
        key = (expected["task"], expected["feature"])
        got = actual_by_key.get(key)
        if got is None:
            errors.append(f"proof coverage entry removed: {key[0]}/{key[1]}")
            continue
        exp_rank = STATUS_RANK.get(expected["status"], -1)
        got_rank = STATUS_RANK.get(got["status"], -1)
        if exp_rank < 0 or got_rank < exp_rank:
            errors.append(
                f"proof coverage status regressed for {key[0]}/{key[1]}: "
                f"{expected['status']} -> {got['status']}")
        for field in ("modules", "theorems", "artifacts"):
            missing = sorted(set(expected[field]) - set(got[field]))
            if missing:
                errors.append(
                    f"proof coverage {field} removed for {key[0]}/{key[1]}: "
                    + ", ".join(missing))
        if got["limits_sha256"] != expected["limits_sha256"]:
            errors.append(
                f"proof coverage limits changed for {key[0]}/{key[1]} "
                "(review and update the baseline if intentional)")


def validate_safety(root: Path, baseline: dict, audit: dict,
                    errors: list[str]) -> None:
    if not isinstance(audit, dict):
        errors.append("safety audit artifact is not a JSON object")
        return
    if audit.get("schema_version") != 1:
        errors.append("safety audit schema_version must be 1")
    command = audit.get("command")
    kind = audit.get("kind")
    if command != "audit" and kind != "safety-audit":
        errors.append("safety audit artifact is not a lang audit report")
    if audit.get("ok") is not True:
        errors.append("safety audit reports ok != true")
    if audit.get("policy_violations"):
        errors.append("safety audit reports policy violations")
    if audit.get("diagnostics"):
        errors.append("safety audit reports diagnostics")
    policy = audit.get("policy")
    if not isinstance(policy, dict):
        errors.append("safety audit missing policy block")
    else:
        if policy.get("require_justifications") is not True:
            errors.append("safety audit weakened require_justifications")
        if policy.get("allow_unproved_unchecked") is not False:
            errors.append("safety audit allows unproved unchecked code")
        if policy.get("waiver_budget") != -1:
            errors.append("safety audit waiver_budget is reduced")
    summary = audit.get("summary")
    if not isinstance(summary, dict):
        errors.append("safety audit missing summary block")
        return
    for key in SAFETY_ZERO_KEYS:
        value = summary.get(key)
        if type(value) is not int or value != 0:
            errors.append(
                f"safety audit {key} must be 0 (found {value!r})")
    bs = baseline["safety"]
    entry_count = summary.get("apis")
    if type(entry_count) is not int or entry_count < len(bs["api_ids"]):
        errors.append(
            "safety audit API coverage regressed: "
            f"{entry_count!r} < {len(bs['api_ids'])}")
    apis = audit.get("apis")
    if not isinstance(apis, list):
        errors.append("safety audit missing apis list")
    else:
        ids = sorted(a.get("id") for a in apis
                     if isinstance(a, dict) and isinstance(a.get("id"), str))
        if len(ids) != len(apis):
            errors.append("safety audit has malformed API entries")
        missing = sorted(set(bs["api_ids"]) - set(ids))
        if missing:
            errors.append(
                "safety audit removed API coverage: " + ", ".join(missing[:10])
                + (f" (+{len(missing) - 10} more)" if len(missing) > 10 else ""))
    inv_path = root / INVENTORY_PATH
    try:
        inventory = json.loads(inv_path.read_text(encoding="utf-8"))
        entries = inventory.get("entries", [])
    except (OSError, json.JSONDecodeError) as exc:
        errors.append(f"cannot read safety inventory: {exc}")
        return
    current = {}
    for entry in entries:
        if isinstance(entry, dict) and isinstance(entry.get("id"), str):
            current[entry["id"]] = digest_entry(entry)
    for eid, digest in bs["entries"]:
        if eid not in current:
            errors.append(f"safety inventory entry removed: {eid}")
        elif current[eid] != digest:
            errors.append(
                f"safety inventory entry changed without baseline update: {eid}")


def verify(root: Path, baseline: dict, proof_audit: dict,
           safety_audit: dict) -> list[str]:
    errors: list[str] = []
    if baseline.get("schema_version") != 1:
        errors.append("baseline schema_version must be 1")
        return errors
    if not isinstance(baseline.get("proof"), dict) or \
            not isinstance(baseline.get("safety"), dict):
        errors.append("baseline missing proof/safety sections")
        return errors
    validate_proof(root, baseline, proof_audit, errors)
    validate_safety(root, baseline, safety_audit, errors)
    return errors


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--root", default=str(ROOT_DEFAULT))
    ap.add_argument("--baseline", default=BASELINE_DEFAULT)
    ap.add_argument("--proof-audit", default=PROOF_AUDIT_DEFAULT)
    ap.add_argument("--safety-audit", default=SAFETY_AUDIT_DEFAULT)
    ap.add_argument("--write-baseline", default="")
    args = ap.parse_args(argv)
    root = Path(args.root).resolve()

    def under_root(path_str: str) -> Path:
        p = Path(path_str)
        return p if p.is_absolute() else root / p

    if args.write_baseline:
        try:
            baseline = baseline_from_sources(root)
        except (OSError, ValueError, json.JSONDecodeError) as exc:
            print(f"regression-gate: {exc}", file=sys.stderr)
            return 2
        out = under_root(args.write_baseline)
        out.parent.mkdir(parents=True, exist_ok=True)
        out.write_text(
            json.dumps(baseline, indent=2, sort_keys=True) + "\n",
            encoding="utf-8")
        print(f"regression-gate: wrote baseline {args.write_baseline}")
        return 0

    baseline_path = under_root(args.baseline)
    try:
        baseline = json.loads(baseline_path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        print(f"regression-gate: cannot read baseline {baseline_path}: {exc}",
              file=sys.stderr)
        return 2
    artifacts = {}
    for role, path_str in (("proof audit", args.proof_audit),
                           ("safety audit", args.safety_audit)):
        path = under_root(path_str)
        try:
            artifacts[role] = json.loads(path.read_text(encoding="utf-8"))
        except (OSError, json.JSONDecodeError) as exc:
            print(f"regression-gate: cannot read {role} {path}: {exc}",
                  file=sys.stderr)
            return 2
    errors = verify(root, baseline, artifacts["proof audit"],
                    artifacts["safety audit"])
    if errors:
        for err in errors:
            print(f"regression-gate: FAIL: {err}", file=sys.stderr)
        print(f"regression-gate: FAILED ({len(errors)} regressions)",
              file=sys.stderr)
        return 1
    print("regression-gate: OK (proof coverage and safety baseline intact)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
