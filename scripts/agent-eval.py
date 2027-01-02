#!/usr/bin/env python3
"""Measured AI-agent ergonomics evaluation harness for Lore.

Produces a deterministic, versioned JSON receipt (schema_version 1) with
pinned host/compiler metadata and measurements for:

  * cold/warm `lang check --json` latency on a small fixture package,
  * diagnostic JSON validity, code/span contracts, and determinism across
    repeated runs, working directories, and locales,
  * `--help` command surface and JSON command schema coverage,
  * bounded targeted Lean proof-check latency and pinned proof toolchain,
  * repeated-mistake classes enforced by `scripts/strict-check.py`.

Policy/regression failures exit nonzero after writing the receipt. All
compiler invocations use isolated temporary stores so the harness leaves no
hidden state in the repository.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import math
import os
import platform
import re
import shutil
import statistics
import subprocess
import sys
import tempfile
import time
from pathlib import Path

SCHEMA_VERSION = 1
ROOT = Path(__file__).resolve().parents[1]
DEFAULT_LANG = ROOT / "build" / "lang"
DIAG_CODE_RE = re.compile(r"^[EWR]\d{4}$")
STRICT_RULE_RE = re.compile(r"\[([a-z0-9_]+)\]")
REQUIRED_HELP_COMMANDS = (
    "version", "check", "own", "run", "build", "link", "verify", "fmt",
    "lint", "fix", "pkg", "lsp", "doc", "audit", "report", "bench",
    "test", "qe-demo", "help",
)
CHECK_FIXTURE_FILES = {
    "main.lore": "fn main() -> i32 { return 0; }\n",
    "helper.lore": "fn helper() -> i32 { return 1; }\n",
    "util.lore": "fn util() -> i32 { return 2; }\n",
}
DIAG_CASES = (
    {
        "name": "check-clean",
        "command": ["check", "--json"],
        "fixture": "tests/conformance/hello.lore",
        "expect_rc": 0,
        "expect_codes": [],
    },
    {
        "name": "check-error",
        "command": ["check", "--json"],
        "fixture": "tests/conformance/err_type_mismatch.lore",
        "expect_rc": 1,
        "expect_codes": ["E0200"],
    },
    {
        "name": "lint-warning",
        "command": ["lint", "--json"],
        "fixture": "tests/conformance/lint_unused_value.lore",
        "expect_rc": 1,
        "expect_codes": ["W0101"],
    },
    {
        "name": "ownership-error",
        "command": ["own", "--json"],
        "fixture": "tests/ownership/err_use_after_move.lore",
        "expect_rc": 1,
        "expect_codes": ["E0301"],
    },
)
SURFACE_CASES = (
    ("version", ["version", "--json"], 0),
    ("check-clean", ["check", "--json", "tests/conformance/hello.lore"], 0),
    ("check-error", ["check", "--json",
                     "tests/conformance/err_type_mismatch.lore"], 1),
    ("own-clean", ["own", "--json",
                   "tests/ownership/valid_linear.lore"], 0),
    ("own-error", ["own", "--json",
                   "tests/ownership/err_use_after_move.lore"], 1),
    ("verify", ["verify", "--json", "tests/verify/proved.lore"], 0),
    ("fmt", ["fmt", "--check", "--json",
             "tests/tools/formatted.lore"], 0),
    ("lint", ["lint", "--json", "tests/tools/lint_unused.lore"], 1),
    ("doc", ["doc", "--check", "--json", "stdlib/math.lore"], 0),
    ("audit", ["audit", "--json",
               "tests/tools/doc/audit_justified.lore"], 0),
    ("report", ["report", "compile-speed", "--json", "--from",
                "tests/cli/fixtures/reports/compile-receipt.json"], 0),
    ("pkg", ["pkg", "tree", "tests/pkg/fixtures/basic/root", "--json"], 0),
    ("test", ["test", "--json", "tests/tools/doc/documented.lore"], 0),
    ("qe-demo", ["qe-demo", "--json"], 0),
)
PROOF_TARGET = "proofs/lean/Backend.lean"
LEAN_TOOLCHAIN_FILE = "proofs/lean/lean-toolchain"
DEFAULT_CHECK_BUDGET_MS = 5000.0
DEFAULT_PROOF_BUDGET_MS = 60000.0
DEFAULT_TIMEOUT_S = 180.0
QUICK_RUNS = 2
FULL_RUNS = 5
QUICK_PROOF_RUNS = 1
FULL_PROOF_RUNS = 3


class EvalError(Exception):
    """Configuration/environment error that prevents evaluation."""


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def sha256_file(path: Path) -> str:
    return sha256_bytes(path.read_bytes())


def rel(path: Path) -> str:
    return path.relative_to(ROOT).as_posix()


def percentile_nearest_rank(values: list[float], percent: float) -> float:
    if not values:
        raise ValueError("percentile of empty sequence")
    ordered = sorted(values)
    rank = max(1, math.ceil(percent / 100.0 * len(ordered)))
    return ordered[min(rank, len(ordered)) - 1]


def latency_summary(runs_ms: list[float]) -> dict:
    values = [round(v, 3) for v in runs_ms]
    return {
        "runs": len(values),
        "raw_runs_ms": values,
        "median_ms": round(float(statistics.median(values)), 3),
        "p95_ms": round(float(percentile_nearest_rank(values, 95.0)), 3),
        "min_ms": min(values),
        "max_ms": max(values),
    }


def host_info() -> dict:
    return {
        "platform": platform.platform(),
        "system": platform.system(),
        "release": platform.release(),
        "machine": platform.machine(),
        "processor": platform.processor() or "unknown",
        "cpu_count": os.cpu_count() or 0,
        "python_version": platform.python_version(),
    }


def run_command(cmd: list[str], cwd: Path, env_extra: dict[str, str] | None,
                timeout: float) -> dict:
    env = os.environ.copy()
    if env_extra:
        env.update(env_extra)
    t0 = time.perf_counter_ns()
    try:
        proc = subprocess.run(
            cmd,
            cwd=str(cwd),
            env=env,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            timeout=timeout,
            check=False,
        )
        wall_ms = (time.perf_counter_ns() - t0) / 1e6
        return {
            "rc": proc.returncode,
            "stdout": proc.stdout,
            "stderr": proc.stderr,
            "wall_ms": wall_ms,
            "timed_out": False,
        }
    except subprocess.TimeoutExpired as exc:
        wall_ms = (time.perf_counter_ns() - t0) / 1e6
        return {
            "rc": -9,
            "stdout": exc.stdout or b"",
            "stderr": exc.stderr or b"",
            "wall_ms": wall_ms,
            "timed_out": True,
        }


def isolated_env(store: Path, extra: dict[str, str] | None = None) -> dict[str, str]:
    env = {
        "LANG_STORE": str(store),
        "LANG_TEST_CACHE": str(store / "test-cache"),
    }
    if extra:
        env.update(extra)
    return env


def validate_diagnostic(diag: object) -> list[str]:
    errors: list[str] = []
    if not isinstance(diag, dict):
        return ["diagnostic is not an object"]
    code = diag.get("code")
    if not isinstance(code, str) or not DIAG_CODE_RE.match(code):
        errors.append("diagnostic lacks stable E/W/R#### code")
    for key in ("message", "file", "severity"):
        value = diag.get(key)
        if not isinstance(value, str) or not value:
            errors.append(f"diagnostic missing non-empty {key}")
    for key in ("line", "column", "end_line", "end_column"):
        value = diag.get(key)
        if type(value) is not int or value < 0:
            errors.append(f"diagnostic has invalid {key}")
    if not errors:
        if diag["line"] > 0 and diag["column"] > 0 and diag["end_line"] > 0:
            if (diag["end_line"], diag["end_column"]) < (
                diag["line"], diag["column"]
            ):
                errors.append("diagnostic has inverted span")
        if "\x1b[" in diag["message"]:
            errors.append("diagnostic contains ANSI escape")
    return errors


def parse_diag_json(proc: dict, label: str) -> tuple[dict | None, list[str]]:
    errors: list[str] = []
    if proc["timed_out"]:
        return None, [f"{label}: command timed out"]
    try:
        data = json.loads(proc["stdout"].decode("utf-8"))
    except Exception:
        return None, [f"{label}: stdout is not valid UTF-8 JSON"]
    if not isinstance(data, dict):
        return None, [f"{label}: JSON root is not an object"]
    if data.get("schema_version") != SCHEMA_VERSION:
        errors.append(f"{label}: missing or invalid schema_version")
    return data, errors


def snapshot_tree(path: Path) -> dict[str, str]:
    entries: dict[str, str] = {}
    if not path.exists():
        return entries
    for p in sorted(path.rglob("*")):
        if p.is_file():
            entries[p.relative_to(path).as_posix()] = sha256_file(p)
    return entries


def measure_compiler(lang: Path, store: Path, timeout: float) -> dict:
    if not lang.exists() or not os.access(lang, os.R_OK | os.X_OK):
        raise EvalError("lang compiler binary is missing or not executable")
    version_proc = run_command(
        [str(lang), "version", "--json"], ROOT, isolated_env(store), timeout
    )
    data, errors = parse_diag_json(version_proc, "version")
    if version_proc["rc"] != 0 or errors or data is None:
        raise EvalError("lang version --json failed; cannot pin compiler metadata")
    for key in ("name", "version", "stage"):
        if not isinstance(data.get(key), str):
            raise EvalError(f"lang version --json missing {key}")
    return {
        "name": data["name"],
        "version": data["version"],
        "stage": data["stage"],
        "sha256": sha256_file(lang),
    }


def measure_check_latency(lang: Path, runs: int, store_root: Path,
                          timeout: float) -> tuple[dict, list[str]]:
    failures: list[str] = []
    fixture_parent = store_root / "latency-fixture"
    fixture = fixture_parent / "src"
    fixture.mkdir(parents=True)
    for name, content in sorted(CHECK_FIXTURE_FILES.items()):
        (fixture / name).write_text(content, encoding="utf-8")
    before = snapshot_tree(fixture_parent)

    cold_ms: list[float] = []
    warm_ms: list[float] = []
    cold_ok = 0
    warm_ok = 0
    total = len(CHECK_FIXTURE_FILES)
    for i in range(runs):
        store = store_root / f"latency-store-{i}"
        cold = run_command(
            [str(lang), "check", "--json", str(fixture)],
            ROOT, isolated_env(store), timeout,
        )
        cold_ms.append(cold["wall_ms"])
        cdata, cerrors = parse_diag_json(cold, f"latency-cold-{i}")
        if cold["rc"] == 0 and not cerrors and cdata is not None:
            if (cdata.get("ok") is True and cdata.get("diagnostics") == []
                    and cdata.get("files_total") == total
                    and cdata.get("files_checked") == total
                    and cdata.get("files_cached") == 0):
                cold_ok += 1
            else:
                failures.append(f"check_latency: cold run {i} cache/count invariant broken")
        else:
            failures.append(f"check_latency: cold run {i} failed")

        warm = run_command(
            [str(lang), "check", "--json", str(fixture)],
            ROOT, isolated_env(store), timeout,
        )
        warm_ms.append(warm["wall_ms"])
        wdata, werrors = parse_diag_json(warm, f"latency-warm-{i}")
        if warm["rc"] == 0 and not werrors and wdata is not None:
            if (wdata.get("ok") is True and wdata.get("diagnostics") == []
                    and wdata.get("files_total") == total
                    and wdata.get("files_checked") == 0
                    and wdata.get("files_cached") == total):
                warm_ok += 1
            else:
                failures.append(f"check_latency: warm run {i} cache/count invariant broken")
        else:
            failures.append(f"check_latency: warm run {i} failed")

    after = snapshot_tree(fixture_parent)
    fixture_unchanged = before == after
    if not fixture_unchanged:
        failures.append("check_latency: compiler created or modified files in fixture")
    fixture_hashes = {
        name: sha256_bytes(content.encode("utf-8"))
        for name, content in sorted(CHECK_FIXTURE_FILES.items())
    }
    return {
        "fixture_files": len(CHECK_FIXTURE_FILES),
        "fixture_sha256": fixture_hashes,
        "cold": {
            **latency_summary(cold_ms),
            "valid_runs": cold_ok,
        },
        "warm": {
            **latency_summary(warm_ms),
            "valid_runs": warm_ok,
        },
        "fixture_unchanged": fixture_unchanged,
    }, failures


def measure_diagnostics(lang: Path, store_root: Path,
                        timeout: float) -> tuple[dict, list[str]]:
    failures: list[str] = []
    case_reports: list[dict] = []
    total_diags = 0
    valid_code = 0
    valid_span = 0
    json_valid_runs = 0
    json_runs_total = 0
    deterministic_cases = 0

    for case in DIAG_CASES:
        fixture_rel = case["fixture"]
        fixture_abs = ROOT / fixture_rel
        contexts = (
            ("repeat-a", ROOT, [str(fixture_abs)], {}),
            ("repeat-b", ROOT, [str(fixture_abs)], {}),
            ("locale-c", ROOT, [str(fixture_abs)], {"LC_ALL": "C", "LANG": "C"}),
            ("cwd-root", Path("/"), [str(fixture_abs)], {}),
        )
        outputs: list[bytes] = []
        rcs: list[int] = []
        case_diags: list[dict] = []
        case_json_valid = True
        for idx, (ctx_name, cwd, path_args, env_extra) in enumerate(contexts):
            store = store_root / f"diag-{case['name']}-{idx}"
            proc = run_command(
                [str(lang), *case["command"], *path_args],
                cwd, isolated_env(store, env_extra), timeout,
            )
            json_runs_total += 1
            outputs.append(proc["stdout"])
            rcs.append(proc["rc"])
            data, errors = parse_diag_json(proc, f"{case['name']}:{ctx_name}")
            if errors or data is None:
                case_json_valid = False
                failures.extend(errors)
                continue
            json_valid_runs += 1
            if proc["rc"] != case["expect_rc"]:
                failures.append(
                    f"diagnostics: {case['name']} {ctx_name} expected rc="
                    f"{case['expect_rc']} got {proc['rc']}"
                )
            diags = data.get("diagnostics")
            if not isinstance(diags, list):
                case_json_valid = False
                failures.append(
                    f"diagnostics: {case['name']} {ctx_name} lacks diagnostics list"
                )
                continue
            if ctx_name == "repeat-a":
                case_diags = diags
                codes = [d.get("code") for d in diags if isinstance(d, dict)]
                if codes != case["expect_codes"]:
                    failures.append(
                        f"diagnostics: {case['name']} expected codes "
                        f"{case['expect_codes']} got {codes}"
                    )
            for diag in diags:
                if ctx_name == "repeat-a":
                    total_diags += 1
                    errs = validate_diagnostic(diag)
                    for err in errs:
                        failures.append(f"diagnostics: {case['name']}: {err}")
                    if isinstance(diag, dict):
                        code = diag.get("code")
                        if isinstance(code, str) and DIAG_CODE_RE.match(code):
                            valid_code += 1
                        span_keys = ("line", "column", "end_line", "end_column")
                        span_ok = all(
                            type(diag.get(k)) is int and diag.get(k) >= 0
                            for k in span_keys
                        )
                        if span_ok and diag["line"] > 0 and diag["column"] > 0 \
                                and diag["end_line"] > 0:
                            if (diag["end_line"], diag["end_column"]) < (
                                diag["line"], diag["column"]
                            ):
                                span_ok = False
                        if span_ok:
                            valid_span += 1
        deterministic = (
            len(set(outputs)) == 1 and len(set(rcs)) == 1 and case_json_valid
        )
        if deterministic:
            deterministic_cases += 1
        else:
            failures.append(
                f"diagnostics: {case['name']} output differs across runs/cwd/locale"
            )
        case_reports.append({
            "name": case["name"],
            "fixture": fixture_rel,
            "expect_rc": case["expect_rc"],
            "expect_codes": case["expect_codes"],
            "json_valid": case_json_valid,
            "deterministic": deterministic,
            "diagnostic_count": len(case_diags),
        })

    return {
        "cases": case_reports,
        "cases_total": len(case_reports),
        "deterministic_cases": deterministic_cases,
        "json_valid_runs": json_valid_runs,
        "json_runs_total": json_runs_total,
        "diagnostics_checked": total_diags,
        "diagnostics_with_valid_code": valid_code,
        "diagnostics_with_valid_span": valid_span,
        "all_json_valid": json_valid_runs == json_runs_total,
        "all_deterministic": deterministic_cases == len(case_reports),
        "all_diagnostics_valid": (
            valid_code == total_diags and valid_span == total_diags
        ),
    }, failures


def measure_machine_surface(lang: Path, store_root: Path,
                            timeout: float) -> tuple[dict, list[str]]:
    failures: list[str] = []
    help_outputs: list[bytes] = []
    help_rcs: list[int] = []
    for idx, (cwd, env_extra) in enumerate((
        (ROOT, {}),
        (ROOT, {"LC_ALL": "C", "LANG": "C"}),
        (Path("/"), {}),
    )):
        proc = run_command(
            [str(lang), "--help"], cwd,
            isolated_env(store_root / f"help-{idx}", env_extra), timeout,
        )
        help_outputs.append(proc["stdout"])
        help_rcs.append(proc["rc"])
    help_ok = (
        all(rc == 0 for rc in help_rcs)
        and len(set(help_outputs)) == 1
    )
    if not help_ok:
        failures.append("machine_surface: --help failed or is nondeterministic")
    help_text = help_outputs[0].decode("utf-8", "replace")
    missing_commands = [
        cmd for cmd in REQUIRED_HELP_COMMANDS if cmd not in help_text
    ]
    if missing_commands:
        failures.append(
            "machine_surface: --help missing commands: "
            + ", ".join(missing_commands)
        )

    case_reports: list[dict] = []
    passed = 0
    for idx, (name, args, expect_rc) in enumerate(SURFACE_CASES):
        proc = run_command(
            [str(lang), *args], ROOT,
            isolated_env(store_root / f"surface-{idx}"), timeout,
        )
        data, errors = parse_diag_json(proc, f"surface:{name}")
        schema_ok = data is not None and not errors
        rc_ok = proc["rc"] == expect_rc
        case_ok = schema_ok and rc_ok
        if case_ok:
            passed += 1
        else:
            if not rc_ok:
                failures.append(
                    f"machine_surface: {name} expected rc={expect_rc} "
                    f"got {proc['rc']}"
                )
            for err in errors:
                failures.append(f"machine_surface: {err}")
        case_reports.append({
            "name": name,
            "expect_rc": expect_rc,
            "actual_rc": proc["rc"],
            "schema_version_valid": schema_ok,
            "ok": case_ok,
        })

    return {
        "help_ok": help_ok,
        "help_deterministic": len(set(help_outputs)) == 1,
        "help_commands_required": list(REQUIRED_HELP_COMMANDS),
        "help_commands_missing": missing_commands,
        "json_cases_total": len(SURFACE_CASES),
        "json_cases_passed": passed,
        "json_cases": case_reports,
        "coverage_ok": (
            help_ok and not missing_commands and passed == len(SURFACE_CASES)
        ),
    }, failures


def measure_proof_boundedness(lean: str, proof_runs: int,
                               budget_ms: float,
                               timeout: float) -> tuple[dict, list[str]]:
    failures: list[str] = []
    lean_path = shutil.which(lean)
    if lean_path is None:
        raise EvalError("Lean binary not found for proof-check measurement")
    target = ROOT / PROOF_TARGET
    toolchain_path = ROOT / LEAN_TOOLCHAIN_FILE
    if not target.is_file():
        raise EvalError(f"proof target missing: {PROOF_TARGET}")
    if not toolchain_path.is_file():
        raise EvalError(f"proof toolchain file missing: {LEAN_TOOLCHAIN_FILE}")

    version_proc = run_command(
        [lean_path, "--version"], ROOT,
        {"LANG": "C", "LC_ALL": "C"}, timeout,
    )
    if version_proc["rc"] != 0:
        raise EvalError("lean --version failed")
    lean_version = version_proc["stdout"].decode("utf-8", "replace").strip()

    proofs_dir = ROOT / "proofs" / "lean"
    before = snapshot_tree(proofs_dir)
    runs_ms: list[float] = []
    ok_runs = 0
    for i in range(proof_runs):
        proc = run_command(
            [lean_path, PROOF_TARGET], ROOT,
            {"LANG": "C", "LC_ALL": "C"}, timeout,
        )
        runs_ms.append(proc["wall_ms"])
        if proc["rc"] == 0 and not proc["timed_out"]:
            ok_runs += 1
        else:
            failures.append(f"proof_boundedness: lean check run {i} failed")
    after = snapshot_tree(proofs_dir)
    proof_dir_unchanged = before == after
    if not proof_dir_unchanged:
        failures.append("proof_boundedness: lean check modified proofs/lean")
    summary = latency_summary(runs_ms)
    within_budget = summary["p95_ms"] <= budget_ms
    if not within_budget:
        failures.append(
            f"proof_boundedness: p95 {summary['p95_ms']} ms exceeds "
            f"budget {budget_ms} ms"
        )
    return {
        "target": PROOF_TARGET,
        "target_sha256": sha256_file(target),
        "toolchain_file": LEAN_TOOLCHAIN_FILE,
        "toolchain": toolchain_path.read_text(encoding="utf-8").strip(),
        "toolchain_sha256": sha256_file(toolchain_path),
        "lean_version": lean_version,
        "budget_ms": round(budget_ms, 3),
        "valid_runs": ok_runs,
        "proof_dir_unchanged": proof_dir_unchanged,
        "within_budget": within_budget,
        "timing": summary,
    }, failures


def measure_strict_classes(timeout: float) -> tuple[dict, list[str]]:
    failures: list[str] = []
    script = ROOT / "scripts" / "strict-check.py"
    proc = run_command(
        [sys.executable, str(script)], ROOT,
        {"LANG": "C", "LC_ALL": "C"}, timeout,
    )
    text = proc["stderr"].decode("utf-8", "replace")
    by_rule: dict[str, int] = {}
    for line in text.splitlines():
        match = STRICT_RULE_RE.search(line)
        if match:
            rule = match.group(1)
            by_rule[rule] = by_rule.get(rule, 0) + 1
    violations_total = sum(by_rule.values())
    ok = proc["rc"] == 0 and violations_total == 0
    if not ok:
        if proc["rc"] != 0 and violations_total == 0:
            by_rule["unknown"] = 1
            violations_total = 1
        failures.append(
            f"repeated_mistakes: strict-check failed with {violations_total} violations"
        )
    return {
        "strict_check_rc": proc["rc"],
        "violations_total": violations_total,
        "by_rule": dict(sorted(by_rule.items())),
        "zero_expected_ok": ok,
    }, failures


def evaluate(lang: Path, lean: str, quick: bool, runs_override: int,
             check_budget_ms: float, proof_budget_ms: float,
             timeout: float) -> dict:
    if not lang.exists() or not os.access(lang, os.R_OK | os.X_OK):
        raise EvalError("lang compiler binary is missing or not executable")
    check_runs = runs_override if runs_override > 0 else (
        QUICK_RUNS if quick else FULL_RUNS
    )
    proof_runs = QUICK_PROOF_RUNS if quick else FULL_PROOF_RUNS
    if check_runs <= 0 or proof_runs <= 0:
        raise EvalError("run counts must be positive")
    if not (lang.exists() and os.access(lang, os.R_OK | os.X_OK)):
        raise EvalError("lang compiler binary is missing or not executable")

    failures: list[str] = []
    with tempfile.TemporaryDirectory(prefix="lore-agent-eval-") as td:
        store_root = Path(td)
        compiler = measure_compiler(lang, store_root / "compiler-store",
                                    timeout)
        check_metrics, check_failures = measure_check_latency(
            lang, check_runs, store_root, timeout
        )
        failures.extend(check_failures)
        check_within_budget = (
            check_metrics["cold"]["median_ms"] <= check_budget_ms
            and check_metrics["warm"]["median_ms"] <= check_budget_ms
            and check_metrics["cold"]["p95_ms"] <= check_budget_ms
            and check_metrics["warm"]["p95_ms"] <= check_budget_ms
        )
        check_metrics["budget_ms"] = round(check_budget_ms, 3)
        check_metrics["within_budget"] = check_within_budget
        if not check_within_budget:
            failures.append(
                "check_latency: median/p95 exceeds budget "
                f"{check_budget_ms} ms"
            )
        check_metrics["ok"] = (
            check_within_budget
            and check_metrics["cold"]["valid_runs"] == check_runs
            and check_metrics["warm"]["valid_runs"] == check_runs
            and check_metrics["fixture_unchanged"]
        )
        diag_metrics, diag_failures = measure_diagnostics(
            lang, store_root, timeout
        )
        failures.extend(diag_failures)
        diag_metrics["ok"] = (
            diag_metrics["all_json_valid"]
            and diag_metrics["all_deterministic"]
            and diag_metrics["all_diagnostics_valid"]
        )
        surface_metrics, surface_failures = measure_machine_surface(
            lang, store_root, timeout
        )
        failures.extend(surface_failures)
        surface_metrics["ok"] = surface_metrics["coverage_ok"]

    proof_metrics, proof_failures = measure_proof_boundedness(
        lean, proof_runs, proof_budget_ms, timeout
    )
    failures.extend(proof_failures)
    proof_metrics["ok"] = (
        proof_metrics["valid_runs"] == proof_runs
        and proof_metrics["proof_dir_unchanged"]
        and proof_metrics["within_budget"]
    )
    strict_metrics, strict_failures = measure_strict_classes(timeout)
    failures.extend(strict_failures)
    strict_metrics["ok"] = strict_metrics["zero_expected_ok"]

    toolchain_path = ROOT / LEAN_TOOLCHAIN_FILE
    compiler["lean_toolchain"] = (
        toolchain_path.read_text(encoding="utf-8").strip()
        if toolchain_path.is_file() else ""
    )
    failures = sorted(set(failures))
    return {
        "schema_version": SCHEMA_VERSION,
        "kind": "agent-eval",
        "quick": quick,
        "config": {
            "check_runs": check_runs,
            "proof_runs": proof_runs,
            "check_budget_ms": round(check_budget_ms, 3),
            "proof_budget_ms": round(proof_budget_ms, 3),
            "timeout_s": round(timeout, 3),
            "p95_method": "nearest-rank",
            "cold_definition": "fresh isolated LANG_STORE per run",
            "warm_definition": "same LANG_STORE immediately after cold run",
        },
        "host": host_info(),
        "compiler": compiler,
        "metrics": {
            "check_latency": check_metrics,
            "diagnostics": diag_metrics,
            "machine_surface": surface_metrics,
            "proof_boundedness": proof_metrics,
            "repeated_mistakes": strict_metrics,
        },
        "ok": len(failures) == 0,
        "failures": failures,
    }


def dump_receipt(receipt: dict) -> str:
    return json.dumps(receipt, indent=2, sort_keys=True) + "\n"


def self_test() -> int:
    failures = 0

    def check(cond: bool, msg: str) -> None:
        nonlocal failures
        if not cond:
            failures += 1
            print(f"agent-eval self-test: FAIL: {msg}", file=sys.stderr)

    good_diag = {
        "code": "E0200",
        "message": "return type mismatch",
        "file": "x.lore",
        "line": 1,
        "column": 2,
        "end_line": 1,
        "end_column": 3,
        "severity": "error",
    }
    check(validate_diagnostic(good_diag) == [], "valid diagnostic rejected")
    bad_code = dict(good_diag, code="E12")
    check(bool(validate_diagnostic(bad_code)), "invalid diagnostic code accepted")
    inverted = dict(good_diag, column=5, end_column=2)
    check(bool(validate_diagnostic(inverted)), "inverted span accepted")
    ansi = dict(good_diag, message="\x1b[31mred")
    check(bool(validate_diagnostic(ansi)), "ANSI message accepted")
    missing = dict(good_diag)
    del missing["severity"]
    check(bool(validate_diagnostic(missing)), "missing severity accepted")

    values = [1.0, 2.0, 3.0, 4.0, 100.0]
    check(percentile_nearest_rank(values, 50.0) == 3.0, "median rank wrong")
    check(percentile_nearest_rank(values, 95.0) == 100.0, "p95 rank wrong")
    summary = latency_summary([5.0, 1.0, 3.0])
    check(summary["median_ms"] == 3.0, "latency median wrong")
    check(summary["min_ms"] == 1.0 and summary["max_ms"] == 5.0,
          "latency min/max wrong")

    rendered_a = dump_receipt({"schema_version": 1, "b": 2, "a": 1})
    rendered_b = dump_receipt({"a": 1, "schema_version": 1, "b": 2})
    check(rendered_a == rendered_b, "receipt serialization is not canonical")
    check(rendered_a.endswith("}\n"), "receipt missing trailing newline")

    if failures:
        print(f"agent-eval self-test: FAILED ({failures})", file=sys.stderr)
        return 1
    print("agent-eval self-test: OK")
    return 0


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(
        description=__doc__,
        formatter_class=argparse.RawDescriptionHelpFormatter,
    )
    parser.add_argument("--json", dest="json_path", default="",
                        help="write receipt JSON to PATH instead of stdout")
    parser.add_argument("--quick", action="store_true",
                        help="fewer latency/proof runs for fast gate checks")
    parser.add_argument("--self-test", action="store_true",
                        help="run harness self-tests")
    parser.add_argument("--lang", default=str(DEFAULT_LANG),
                        help="compiler binary to evaluate")
    parser.add_argument("--lean", default="lean",
                        help="Lean executable used for proof-check timing")
    parser.add_argument("--runs", type=int, default=0,
                        help="override check latency run count")
    parser.add_argument("--check-budget-ms", type=float,
                        default=DEFAULT_CHECK_BUDGET_MS)
    parser.add_argument("--proof-budget-ms", type=float,
                        default=DEFAULT_PROOF_BUDGET_MS)
    parser.add_argument("--timeout", type=float, default=DEFAULT_TIMEOUT_S)
    args = parser.parse_args(argv)
    if args.self_test:
        return self_test()
    if args.runs < 0:
        print("agent-eval: error: --runs must be non-negative", file=sys.stderr)
        return 2
    if args.timeout <= 0:
        print("agent-eval: error: --timeout must be positive", file=sys.stderr)
        return 2
    try:
        receipt = evaluate(
            Path(args.lang),
            args.lean,
            args.quick,
            args.runs,
            args.check_budget_ms,
            args.proof_budget_ms,
            args.timeout,
        )
    except EvalError as exc:
        print(f"agent-eval: error: {exc}", file=sys.stderr)
        return 2

    rendered = dump_receipt(receipt)
    if args.json_path:
        out_path = Path(args.json_path)
        out_path.parent.mkdir(parents=True, exist_ok=True)
        out_path.write_text(rendered, encoding="utf-8")
    else:
        sys.stdout.write(rendered)
    if receipt["ok"]:
        print("agent-eval: OK", file=sys.stderr)
        return 0
    print(
        "agent-eval: FAILED (" + "; ".join(receipt["failures"]) + ")",
        file=sys.stderr,
    )
    return 1


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
