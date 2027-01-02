#!/usr/bin/env python3
"""Auditable status reports for `lang report`.

Reads deterministic, already-produced JSON artifacts and emits a stable
schema_version 1 summary (JSON with `--json`, readable text otherwise) with
source artifact paths and SHA-256 digests. No timestamps, host data, or
fabricated metrics are added: a report always reflects only the source
artifact and fails loudly with a registered diagnostic when an artifact is
missing, malformed, or of an unsupported schema/kind.

Exit codes:
  0  report generated and the source artifact reports success
  1  report generated but the source artifact reports failure
  2  usage error or missing/malformed source artifact (E0350/E0351)
"""
from __future__ import annotations

import hashlib
import json
import re
import sys
from pathlib import Path

SCHEMA_VERSION = 1
REPORT_KINDS = (
    "proof-status",
    "safety-status",
    "compile-speed",
    "performance",
)
DEFAULT_ARTIFACTS = {
    "proof-status": "build/proof-audit.json",
    "safety-status": "build/safety-audit.json",
    "compile-speed": "benchmarks/compile/results/quick-seed1.json",
    "performance": "benchmarks/runtime/results/quick-seed1.json",
}
REPORT_KIND = {
    "proof-status": "proof-status-report",
    "safety-status": "safety-status-report",
    "compile-speed": "compile-speed-report",
    "performance": "performance-report",
}
HELP_TEXT = """\
lang report — auditable status reports (schema_version 1)

usage: lang report <kind> [--json] [--from PATH] [--waivers PATH]
       lang report --help

kinds:
  proof-status     summarize build/proof-audit.json
  safety-status    summarize build/safety-audit.json (lang audit --json)
  compile-speed    summarize compile-bench receipt or status JSON
  performance      summarize runtime-bench receipt or status JSON

options:
  --json           print stable schema_version 1 JSON (default: text)
  --from PATH      read the source artifact from PATH instead of the default
  --waivers PATH   attach waiver JSON (object of id -> reason) to safety-status
  --help           show this help

exit codes: 0 report ok, 1 source artifact reports failure, 2 usage/artifact error
"""


class UsageError(Exception):
    def __init__(self, message: str, code: int = 2):
        super().__init__(message)
        self.code = code


class ArtifactError(Exception):
    def __init__(self, diagnostic: str, message: str):
        super().__init__(message)
        self.diagnostic = diagnostic
        self.message = message


def diagnostic(code: str, message: str, path: str) -> dict:
    return {
        "code": code,
        "message": message,
        "file": path,
        "line": 0,
        "column": 0,
        "end_line": 0,
        "end_column": 0,
        "severity": "error",
    }


def emit_error(kind: str, json_mode: bool, path: str, code: str,
               message: str) -> int:
    diag = diagnostic(code, message, path)
    if json_mode:
        payload = {
            "schema_version": SCHEMA_VERSION,
            "kind": REPORT_KIND.get(kind, "report-error"),
            "report": kind,
            "ok": False,
            "sources": [],
            "summary": {},
            "diagnostics": [diag],
        }
        sys.stdout.write(json.dumps(payload, indent=2, sort_keys=True) + "\n")
    else:
        sys.stderr.write(f"lang report: error: {code}: {message}\n")
    return 2


def load_json_artifact(path: str, role: str) -> tuple[dict, bytes, dict]:
    try:
        raw = Path(path).read_bytes()
    except OSError as exc:
        raise ArtifactError(
            "E0350",
            f"report artifact missing or unreadable: {path}: {exc.strerror or exc}",
        ) from exc
    try:
        text = raw.decode("utf-8")
        data = json.loads(text)
    except (UnicodeDecodeError, json.JSONDecodeError) as exc:
        raise ArtifactError(
            "E0351", f"malformed report artifact {path}: {exc}"
        ) from exc
    if not isinstance(data, dict):
        raise ArtifactError(
            "E0351", f"malformed report artifact {path}: root is not an object"
        )
    digest = hashlib.sha256(raw).hexdigest()
    source = {
        "path": path,
        "role": role,
        "sha256": digest,
        "schema_version": data.get("schema_version"),
    }
    return data, raw, source


def require(data: dict, field: str, types: tuple[type, ...], path: str):
    if field not in data:
        raise ArtifactError(
            "E0351", f"malformed report artifact {path}: missing field '{field}'"
        )
    value = data[field]
    if not isinstance(value, types) or (
        type(value) is bool and bool not in types
    ):
        raise ArtifactError(
            "E0351",
            f"malformed report artifact {path}: field '{field}' has wrong type",
        )
    return value


def optional(data: dict, field: str, types: tuple[type, ...], path: str,
             default=None):
    if field not in data:
        return default
    value = data[field]
    if not isinstance(value, types) or (
        type(value) is bool and bool not in types
    ):
        raise ArtifactError(
            "E0351",
            f"malformed report artifact {path}: field '{field}' has wrong type",
        )
    return value


def require_schema(data: dict, path: str) -> None:
    version = require(data, "schema_version", (int,), path)
    if version != SCHEMA_VERSION:
        raise ArtifactError(
            "E0351",
            f"unsupported report artifact schema_version {version} in {path} "
            f"(expected {SCHEMA_VERSION})",
        )


def build_proof_status(data: dict, path: str) -> tuple[dict, dict, bool]:
    require_schema(data, path)
    kind = require(data, "kind", (str,), path)
    if kind != "proof-audit-report":
        raise ArtifactError(
            "E0351",
            f"unsupported proof-status artifact kind '{kind}' in {path} "
            "(expected 'proof-audit-report')",
        )
    ok = require(data, "ok", (bool,), path)
    errors = optional(data, "errors", (list,), path, [])
    if any(not isinstance(e, str) for e in errors):
        raise ArtifactError(
            "E0351", f"malformed report artifact {path}: 'errors' must be strings"
        )
    modules = optional(data, "modules", (dict,), path, None)
    manifest = optional(data, "manifest", (dict,), path, None)
    forbidden = optional(data, "forbidden_token_scan", (dict,), path, None)
    kernel = optional(data, "kernel_axiom_audit", (dict,), path, None)
    graph = optional(data, "theorem_graph", (dict,), path, None)
    coverage = optional(data, "coverage_matrix", (dict,), path, None)
    proof_cache = optional(data, "proof_cache", (dict,), path, None)

    def nested_opt(block, key, typ):
        if not isinstance(block, dict) or key not in block:
            return None
        value = block[key]
        if not isinstance(value, typ) or (
            type(value) is bool and bool not in typ
        ):
            raise ArtifactError(
                "E0351",
                f"malformed report artifact {path}: '{key}' has wrong type",
            )
        return value

    module_count = nested_opt(modules, "count", (int,))
    violations = nested_opt(forbidden, "violations", (list,))
    forbidden_count = len(violations) if violations is not None else None
    manifest_verified = nested_opt(manifest, "verified", (int,))
    manifest_theorems = nested_opt(manifest, "theorem_count", (int,))
    kernel_executed = nested_opt(kernel, "executed", (bool,))
    kernel_results = nested_opt(kernel, "results", (list,))
    kernel_violations = nested_opt(kernel, "violations", (list,))
    graph_nodes = nested_opt(graph, "node_count", (int,))
    graph_edges = nested_opt(graph, "edge_count", (int,))
    coverage_counts = nested_opt(coverage, "status_counts", (dict,))
    if coverage_counts is not None and any(
        not isinstance(k, str) or type(v) is not int
        for k, v in coverage_counts.items()
    ):
        raise ArtifactError(
            "E0351",
            f"malformed report artifact {path}: coverage status_counts invalid",
        )
    summary = {
        "proof_ok": ok,
        "errors": sorted(errors),
        "modules": module_count,
        "theorems_total": manifest_theorems,
        "theorems_verified": manifest_verified,
        "forbidden_violations": forbidden_count,
        "kernel_axiom_audit_executed": kernel_executed,
        "kernel_axiom_results": len(kernel_results) if kernel_results is not None else None,
        "kernel_axiom_violations": len(kernel_violations)
        if kernel_violations is not None
        else None,
        "theorem_graph_nodes": graph_nodes,
        "theorem_graph_edges": graph_edges,
        "coverage_status_counts": coverage_counts if coverage_counts is not None else {},
    }
    if proof_cache is not None:
        cache_format = optional(proof_cache, "format", (int,), path, None)
        cache_key = optional(proof_cache, "key", (str,), path, None)
        if cache_format is None or cache_format < 1:
            raise ArtifactError(
                "E0351",
                f"malformed report artifact {path}: proof_cache.format invalid",
            )
        if cache_key is None or not re.fullmatch(r"[0-9a-f]{64}", cache_key):
            raise ArtifactError(
                "E0351",
                f"malformed report artifact {path}: proof_cache.key invalid",
            )
        summary["proof_cache_format"] = cache_format
        summary["proof_cache_key"] = cache_key
    return summary, {"source_kind": kind}, ok


def build_safety_status(data: dict, path: str,
                        waivers: dict | None) -> tuple[dict, dict, bool]:
    require_schema(data, path)
    command = optional(data, "command", (str,), path, None)
    kind = optional(data, "kind", (str,), path, None)
    if command not in (None, "audit") and kind != "safety-audit":
        raise ArtifactError(
            "E0351",
            f"unsupported safety-status artifact in {path} "
            "(expected lang audit --json output)",
        )
    if command is None and kind != "safety-audit":
        raise ArtifactError(
            "E0351",
            f"malformed report artifact {path}: missing audit command marker",
        )
    ok = require(data, "ok", (bool,), path)
    summary_in = require(data, "summary", (dict,), path)
    counts = {}
    for key in ("unchecked", "extern", "raw_ptr", "waivers"):
        value = summary_in.get(key)
        if type(value) is not int or value < 0:
            raise ArtifactError(
                "E0351",
                f"malformed report artifact {path}: summary.{key} invalid",
            )
        counts[key] = value
    policy = require(data, "policy", (dict,), path)
    policy_violations = optional(data, "policy_violations", (list,), path, [])
    diagnostics_in = optional(data, "diagnostics", (list,), path, [])
    if any(not isinstance(v, dict) for v in policy_violations):
        raise ArtifactError(
            "E0351", f"malformed report artifact {path}: policy_violations invalid"
        )
    if any(not isinstance(v, dict) for v in diagnostics_in):
        raise ArtifactError(
            "E0351", f"malformed report artifact {path}: diagnostics invalid"
        )
    waiver_summary = None
    if waivers is not None:
        ids = sorted(waivers)
        waiver_summary = {
            "count": len(ids),
            "ids": ids,
        }
    summary = {
        "audit_ok": ok,
        "unchecked": counts["unchecked"],
        "extern": counts["extern"],
        "raw_ptr": counts["raw_ptr"],
        "waivers": counts["waivers"],
        "policy_require_justifications": policy.get("require_justifications"),
        "policy_allow_unproved_unchecked": policy.get("allow_unproved_unchecked"),
        "policy_waiver_budget": policy.get("waiver_budget"),
        "policy_violation_count": len(policy_violations),
        "diagnostic_count": len(diagnostics_in),
        "attached_waivers": waiver_summary,
    }
    return summary, {"source_kind": command or kind}, ok


def build_compile_speed(data: dict, path: str) -> tuple[dict, dict, bool]:
    require_schema(data, path)
    kind = require(data, "kind", (str,), path)
    if kind == "compile-bench-status":
        ok = require(data, "ok", (bool,), path)
        missing = require(data, "missing", (list,), path)
        mismatched = require(data, "mismatched", (list,), path)
        errors = require(data, "errors", (list,), path)
        tools_in = require(data, "tools", (dict,), path)
        tools = {}
        for name in sorted(tools_in):
            entry = tools_in[name]
            if not isinstance(entry, dict):
                raise ArtifactError(
                    "E0351",
                    f"malformed report artifact {path}: tool '{name}' invalid",
                )
            available = entry.get("available")
            pinned = entry.get("pinned")
            if not isinstance(available, bool) or not isinstance(pinned, bool):
                raise ArtifactError(
                    "E0351",
                    f"malformed report artifact {path}: tool '{name}' flags invalid",
                )
            tools[name] = {
                "available": available,
                "pinned": pinned,
                "version": entry.get("version"),
            }
        summary = {
            "measurements_available": False,
            "status_ok": ok,
            "all_tools_available": ok and not missing,
            "all_versions_pinned": not mismatched,
            "missing": missing,
            "mismatched": mismatched,
            "errors": errors,
            "tools": tools,
        }
        return summary, {"source_kind": kind}, ok
    if kind != "compile-bench":
        raise ArtifactError(
            "E0351",
            f"unsupported compile-speed artifact kind '{kind}' in {path} "
            "(expected 'compile-bench' or 'compile-bench-status')",
        )
    ok = require(data, "ok", (bool,), path)
    mode = require(data, "mode", (str,), path)
    seed = require(data, "seed", (int,), path)
    config_in = require(data, "config", (dict,), path)
    status_in = require(data, "status", (dict,), path)
    comparisons = require(data, "comparisons", (dict,), path)
    reasons = optional(data, "reasons", (list,), path, [])
    config = {}
    for key in ("runs", "warmups", "modules", "funcs_per_module", "funcs_total"):
        value = config_in.get(key)
        if type(value) is not int:
            raise ArtifactError(
                "E0351",
                f"malformed report artifact {path}: config.{key} invalid",
            )
        config[key] = value
    scenarios_ok = require(status_in, "scenarios_ok", (dict,), path)
    if any(not isinstance(k, str) or not isinstance(v, bool)
           for k, v in scenarios_ok.items()):
        raise ArtifactError(
            "E0351",
            f"malformed report artifact {path}: status.scenarios_ok invalid",
        )
    summary = {
        "measurements_available": True,
        "receipt_ok": ok,
        "mode": mode,
        "seed": seed,
        "config": config,
        "all_tools_available": require(
            status_in, "all_tools_available", (bool,), path
        ),
        "all_versions_pinned": require(
            status_in, "all_versions_pinned", (bool,), path
        ),
        "parity_ok": require(status_in, "parity_ok", (bool,), path),
        "scenarios_ok": scenarios_ok,
        "fastest_wall_tool": require(
            status_in, "fastest_wall_tool", (dict,), path
        ),
        "comparisons": comparisons,
        "reasons": reasons,
    }
    return summary, {"source_kind": kind}, ok


def build_performance(data: dict, path: str) -> tuple[dict, dict, bool]:
    require_schema(data, path)
    kind = require(data, "kind", (str,), path)
    if kind == "runtime-bench-status":
        ok = require(data, "ok", (bool,), path)
        missing = require(data, "missing", (list,), path)
        mismatched = require(data, "mismatched", (list,), path)
        errors = require(data, "errors", (list,), path)
        tools_in = require(data, "tools", (dict,), path)
        tools = {}
        for name in sorted(tools_in):
            entry = tools_in[name]
            if not isinstance(entry, dict):
                raise ArtifactError(
                    "E0351",
                    f"malformed report artifact {path}: tool '{name}' invalid",
                )
            available = entry.get("available")
            pinned = entry.get("pinned")
            if not isinstance(available, bool) or not isinstance(pinned, bool):
                raise ArtifactError(
                    "E0351",
                    f"malformed report artifact {path}: tool '{name}' flags invalid",
                )
            tools[name] = {
                "available": available,
                "pinned": pinned,
                "version": entry.get("version"),
            }
        summary = {
            "measurements_available": False,
            "status_ok": ok,
            "all_tools_available": ok and not missing,
            "all_versions_pinned": not mismatched,
            "missing": missing,
            "mismatched": mismatched,
            "errors": errors,
            "tools": tools,
        }
        return summary, {"source_kind": kind}, ok
    if kind != "runtime-bench":
        raise ArtifactError(
            "E0351",
            f"unsupported performance artifact kind '{kind}' in {path} "
            "(expected 'runtime-bench' or 'runtime-bench-status')",
        )
    ok = require(data, "ok", (bool,), path)
    mode = require(data, "mode", (str,), path)
    seed = require(data, "seed", (int,), path)
    config_in = require(data, "config", (dict,), path)
    status_in = require(data, "status", (dict,), path)
    aggregates = require(data, "aggregates", (dict,), path)
    budget_checks = require(data, "budget_checks", (dict,), path)
    reasons = optional(data, "reasons", (list,), path, [])
    workloads = config_in.get("workloads")
    if not isinstance(workloads, list) or any(
        not isinstance(w, str) for w in workloads
    ):
        raise ArtifactError(
            "E0351",
            f"malformed report artifact {path}: config.workloads invalid",
        )
    workloads_ok = require(status_in, "workloads_ok", (dict,), path)
    if any(not isinstance(k, str) or not isinstance(v, bool)
           for k, v in workloads_ok.items()):
        raise ArtifactError(
            "E0351",
            f"malformed report artifact {path}: status.workloads_ok invalid",
        )
    budget_ok = require(budget_checks, "ok", (bool,), path)
    claims = require(budget_checks, "superiority_claims", (dict,), path)
    if any(not isinstance(k, str) or not isinstance(v, bool)
           for k, v in claims.items()):
        raise ArtifactError(
            "E0351",
            f"malformed report artifact {path}: superiority_claims invalid",
        )
    gate_in = optional(data, "gate", (dict,), path, None)
    gate = None
    if gate_in is not None:
        requested = gate_in.get("requested")
        gate_ok = gate_in.get("ok")
        if not isinstance(requested, bool) or not isinstance(gate_ok, bool):
            raise ArtifactError(
                "E0351", f"malformed report artifact {path}: gate invalid"
            )
        gate = {"requested": requested, "ok": gate_ok}
    effective_ok = ok and budget_ok and (gate is None or not gate["requested"] or gate["ok"])
    summary = {
        "measurements_available": True,
        "receipt_ok": ok,
        "mode": mode,
        "seed": seed,
        "config": {
            "runs": config_in.get("runs"),
            "warmups": config_in.get("warmups"),
            "workloads": workloads,
        },
        "all_tools_available": require(
            status_in, "all_tools_available", (bool,), path
        ),
        "all_versions_pinned": require(
            status_in, "all_versions_pinned", (bool,), path
        ),
        "parity_ok": require(status_in, "parity_ok", (bool,), path),
        "workloads_ok": workloads_ok,
        "budget_checks_ok": budget_ok,
        "superiority_claims": claims,
        "gate": gate,
        "aggregates": aggregates,
        "reasons": reasons,
    }
    return summary, {"source_kind": kind}, effective_ok


def render_text(report: dict) -> str:
    lines = [
        f"report: {report['report']}",
        f"status: {'ok' if report['ok'] else 'FAIL'}",
        "sources:",
    ]
    for source in report["sources"]:
        lines.append(
            f"  {source['path']} role={source['role']} "
            f"kind={source['source_kind']} "
            f"schema_version={source['schema_version']} "
            f"sha256={source['sha256']}"
        )
    lines.append("summary:")
    for key in sorted(report["summary"]):
        lines.append(f"  {key}: {json.dumps(report['summary'][key], sort_keys=True)}")
    return "\n".join(lines) + "\n"


def parse_args(argv: list[str]) -> dict:
    if not argv:
        raise UsageError("missing report kind (try 'lang report --help')")
    json_mode = False
    artifact = None
    waivers = None
    kind = None
    i = 0
    while i < len(argv):
        arg = argv[i]
        if arg in ("--help", "-h"):
            return {"help": True}
        if arg == "--json":
            json_mode = True
        elif arg == "--from":
            if i + 1 >= len(argv) or not argv[i + 1]:
                raise UsageError("--from requires an artifact path")
            artifact = argv[i + 1]
            i += 1
        elif arg.startswith("--from="):
            artifact = arg[len("--from="):]
            if not artifact:
                raise UsageError("--from requires an artifact path")
        elif arg == "--waivers":
            if i + 1 >= len(argv) or not argv[i + 1]:
                raise UsageError("--waivers requires a path")
            waivers = argv[i + 1]
            i += 1
        elif arg.startswith("--waivers="):
            waivers = arg[len("--waivers="):]
            if not waivers:
                raise UsageError("--waivers requires a path")
        elif arg.startswith("-"):
            raise UsageError(f"unknown option '{arg}' for report")
        elif kind is None:
            kind = arg
        else:
            raise UsageError("report accepts one kind and optional flags")
        i += 1
    if kind is None:
        raise UsageError("missing report kind (try 'lang report --help')")
    if kind not in REPORT_KINDS:
        raise UsageError(
            f"unknown report kind '{kind}' (expected one of: "
            + ", ".join(REPORT_KINDS)
            + ")"
        )
    if waivers is not None and kind != "safety-status":
        raise UsageError("--waivers is only valid with safety-status")
    return {
        "help": False,
        "kind": kind,
        "json": json_mode,
        "artifact": artifact or DEFAULT_ARTIFACTS[kind],
        "waivers": waivers,
    }


def main(argv: list[str]) -> int:
    try:
        opts = parse_args(argv)
    except UsageError as exc:
        sys.stderr.write(f"lang: error: {exc}\n")
        return exc.code
    if opts["help"]:
        sys.stdout.write(HELP_TEXT)
        return 0
    kind = opts["kind"]
    path = opts["artifact"]
    json_mode = opts["json"]
    try:
        data, _raw, source = load_json_artifact(path, "primary")
        sources = [source]
        waiver_data = None
        if opts["waivers"] is not None:
            waiver_data, _wraw, wsource = load_json_artifact(
                opts["waivers"], "waivers"
            )
            if "schema_version" in waiver_data or "kind" in waiver_data:
                raise ArtifactError(
                    "E0351",
                    f"malformed waiver artifact {opts['waivers']}: expected "
                    "an object mapping obligation id to reason string",
                )
            if any(not isinstance(k, str) or not k or not isinstance(v, str)
                   for k, v in waiver_data.items()):
                raise ArtifactError(
                    "E0351",
                    f"malformed waiver artifact {opts['waivers']}: values "
                    "must be strings",
                )
            wsource["source_kind"] = "waivers"
            sources.append(wsource)
        if kind == "proof-status":
            summary, meta, ok = build_proof_status(data, path)
        elif kind == "safety-status":
            summary, meta, ok = build_safety_status(data, path, waiver_data)
        elif kind == "compile-speed":
            summary, meta, ok = build_compile_speed(data, path)
        else:
            summary, meta, ok = build_performance(data, path)
    except ArtifactError as exc:
        return emit_error(kind, json_mode, path, exc.diagnostic, exc.message)
    # Attach source kind metadata to the primary and waiver sources.
    sources[0]["source_kind"] = meta["source_kind"]
    report = {
        "schema_version": SCHEMA_VERSION,
        "kind": REPORT_KIND[kind],
        "report": kind,
        "ok": bool(ok),
        "sources": sources,
        "summary": summary,
        "diagnostics": [],
    }
    if json_mode:
        sys.stdout.write(json.dumps(report, indent=2, sort_keys=True) + "\n")
    else:
        sys.stdout.write(render_text(report))
    return 0 if report["ok"] else 1


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
