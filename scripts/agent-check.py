#!/usr/bin/env python3
"""Gate-enforced AI-agent ergonomics checks.

Verifies deterministic JSON outputs, stable diagnostics/spans, uniform exit
codes, no-side-effect check modes, documented command surface, and build
reproducibility on the local compiler binary. Used by `make agent-check` and
the gate/CI.
"""
from __future__ import annotations

import json
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
LANG = ROOT / "build" / "lang"
DIAG_CODE_RE = re.compile(r"^[EWR]\d{4}$")
_STORE_BASE: Path | None = None
_STORE_SEQ = 0


def isolated_env(extra: dict[str, str] | None = None) -> dict[str, str]:
    global _STORE_SEQ
    if _STORE_BASE is None:
        fail("internal error: store base not initialized")
    _STORE_SEQ += 1
    store = _STORE_BASE / f"store-{_STORE_SEQ}"
    env = {
        "LANG_STORE": str(store),
        "LANG_TEST_CACHE": str(store / "test-cache"),
    }
    if extra:
        env.update(extra)
    return env


def fail(msg: str) -> None:
    print(f"agent-check: FAIL: {msg}", file=sys.stderr)
    raise SystemExit(1)


def run(args: list[str], cwd: Path = ROOT, env_extra: dict[str, str] | None = None,
        timeout: int = 60) -> subprocess.CompletedProcess[bytes]:
    env = os.environ.copy()
    if env_extra:
        env.update(env_extra)
    try:
        return subprocess.run([str(a) for a in args], cwd=str(cwd), env=env,
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                              timeout=timeout)
    except subprocess.TimeoutExpired:
        fail(f"command timed out after {timeout}s: {args}")
        raise AssertionError


def json_stdout(proc: subprocess.CompletedProcess[bytes], label: str) -> dict:
    if proc.returncode != 0 and label not in {"check-error", "lint"}:
        fail(f"{label}: rc={proc.returncode} stderr={proc.stderr!r}")
    try:
        data = json.loads(proc.stdout.decode("utf-8"))
    except Exception as exc:
        fail(f"{label}: invalid JSON stdout ({exc}): {proc.stdout!r}")
        raise AssertionError
    if data.get("schema_version") != 1:
        fail(f"{label}: missing/invalid schema_version: {data!r}")
    return data


def check_diag_shape(data: dict, label: str) -> None:
    diags = data.get("diagnostics")
    if not isinstance(diags, list) or not diags:
        fail(f"{label}: expected non-empty diagnostics list: {data!r}")
    for d in diags:
        code = d.get("code")
        if not isinstance(code, str) or not DIAG_CODE_RE.match(code):
            fail(f"{label}: diagnostic lacks stable E/W/R#### code: {d!r}")
        for key in ("message", "file", "severity"):
            if not isinstance(d.get(key), str) or not d[key]:
                fail(f"{label}: diagnostic missing {key}: {d!r}")
        for key in ("line", "column", "end_line", "end_column"):
            if not isinstance(d.get(key), int) or d[key] < 0:
                fail(f"{label}: diagnostic missing valid {key}: {d!r}")
        if d["line"] > 0 and d["column"] > 0 and d["end_line"] > 0:
            if (d["end_line"], d["end_column"]) < (d["line"], d["column"]):
                fail(f"{label}: inverted diagnostic span: {d!r}")
        if "\x1b[" in d.get("message", ""):
            fail(f"{label}: ANSI escape leaked into JSON diagnostic: {d!r}")


def deterministic_json(args: list[str], label: str, expect_rc: int | None = None) -> tuple[dict, bytes]:
    p1 = run([LANG] + args, env_extra=isolated_env())
    p2 = run([LANG] + args, env_extra=isolated_env({"LC_ALL": "C"}))
    if expect_rc is not None and p1.returncode != expect_rc:
        fail(f"{label}: expected rc={expect_rc}, got {p1.returncode}: {p1.stderr!r}")
    if p1.stdout != p2.stdout:
        fail(f"{label}: JSON output not deterministic across runs/locale")
    return json_stdout(p1, label), p1.stdout


def run_checks() -> int:
    if not LANG.exists() or not os.access(LANG, os.X_OK):
        fail(f"{LANG} missing; run make first")
    hello = ROOT / "tests/conformance/hello.lore"
    bad = ROOT / "tests/conformance/err_type_mismatch.lore"
    lint_bad = ROOT / "tests/conformance/lint_unused_value.lore"
    formatted = ROOT / "tests/tools/formatted.lore"

    # 1. version schema + determinism.
    version, _ = deterministic_json(["version", "--json"], "version")
    for key in ("name", "version", "stage"):
        if not isinstance(version.get(key), str):
            fail(f"version JSON missing {key}: {version!r}")

    # 2. clean check JSON: schema, ok, no diagnostics, deterministic, cwd-independent.
    clean, clean_bytes = deterministic_json(["check", "--json", "tests/conformance/hello.lore"],
                                            "check-clean", expect_rc=0)
    if clean.get("ok") is not True or clean.get("diagnostics") != []:
        fail(f"check-clean: unexpected result: {clean!r}")
    clean_abs = run([LANG, "check", "--json", str(hello)], cwd=Path("/"),
                    env_extra=isolated_env())
    if clean_abs.returncode != 0 or clean_abs.stdout != clean_bytes:
        fail("check-clean: output depends on working directory or path spelling")

    # 3. error check JSON: stable code/span contract + determinism.
    err, err_bytes = deterministic_json(["check", "--json", "tests/conformance/err_type_mismatch.lore"],
                                        "check-error", expect_rc=1)
    if err.get("ok") is not False:
        fail(f"check-error: expected ok=false: {err!r}")
    check_diag_shape(err, "check-error")
    err_abs = run([LANG, "check", "--json", str(bad)], cwd=Path("/"),
                  env_extra=isolated_env())
    if err_abs.returncode != 1 or err_abs.stdout != err_bytes:
        fail("check-error: output depends on working directory or path spelling")

    # 4. lint JSON diagnostics.
    lint, _ = deterministic_json(["lint", "--json", str(lint_bad)], "lint", expect_rc=1)
    check_diag_shape(lint, "lint")
    if lint["diagnostics"][0].get("code") != "W0101":
        fail(f"lint: expected W0101 diagnostic: {lint!r}")

    # 5. check modes must not mutate files; fmt --check is idempotent.
    before = formatted.read_bytes()
    p = run([LANG, "fmt", "--check", str(formatted)])
    if p.returncode != 0:
        fail(f"fmt --check failed: {p.stderr!r}")
    p2 = run([LANG, "fmt", "--check", str(formatted)])
    if p2.stdout != p.stdout or p2.stderr != p.stderr:
        fail("fmt --check not deterministic")
    if formatted.read_bytes() != before:
        fail("fmt --check mutated its input file")

    # 6. Native default run determinism and trap exit-code contract.
    r1 = run([LANG, "run", "tests/vm/hello.lore"])
    r2 = run([LANG, "run", "tests/vm/hello.lore"])
    if r1.returncode != 0 or r1.stdout != b"hello\n" or r1.stdout != r2.stdout:
        fail(f"run hello mismatch: rc={r1.returncode} out={r1.stdout!r}")
    trap = run([LANG, "run", "tests/conformance/trap_bounds.lore"])
    if trap.returncode != 101 or b"R0001" not in trap.stderr:
        fail(f"trap contract broken: rc={trap.returncode} stderr={trap.stderr!r}")

    # 7. uniform usage/unknown-command exit codes and documented help surface.
    for args in (["check"], ["--bogus"], ["bogus-command"]):
        proc = run([LANG] + args)
        if proc.returncode != 2:
            fail(f"usage/unknown contract: {args} expected rc=2 got {proc.returncode}")
    help_proc = run([LANG, "--help"])
    if help_proc.returncode != 0:
        fail("--help must exit 0")
    help_text = help_proc.stdout.decode("utf-8", "replace")
    for cmd in ("check", "run", "build", "verify", "fmt", "lint", "doc",
                "test", "lsp", "link", "report"):
        if cmd not in help_text:
            fail(f"--help missing command {cmd!r}")

    # 7b. report surface: versioned JSON, source digests, loud failure
    # diagnostics, and read-only behavior on its input artifacts.
    report_help = run([LANG, "report", "--help"])
    if report_help.returncode != 0:
        fail("report --help must exit 0")
    report_help_text = report_help.stdout.decode("utf-8", "replace")
    for kind in ("proof-status", "safety-status", "compile-speed", "performance"):
        if kind not in report_help_text:
            fail(f"report --help missing kind {kind!r}")
    report, _ = deterministic_json(
        ["report", "compile-speed", "--json", "--from",
         "tests/cli/fixtures/reports/compile-receipt.json"],
        "report-compile-speed", expect_rc=0)
    if report.get("kind") != "compile-speed-report" or report.get("ok") is not True:
        fail(f"report-compile-speed: unexpected report: {report!r}")
    if not report.get("sources") or not report.get("summary", {}).get("measurements_available"):
        fail(f"report-compile-speed: missing source/measurement metadata: {report!r}")
    with tempfile.TemporaryDirectory(prefix="lore-agent-report-") as td:
        missing = Path(td) / "missing.json"
        proc = run([LANG, "report", "proof-status", "--json", "--from", str(missing)])
        if proc.returncode != 2:
            fail(f"report missing artifact expected rc=2 got {proc.returncode}")
        data = json_stdout(proc, "check-error")
        if data.get("ok") is not False or not data.get("diagnostics"):
            fail(f"report missing artifact lacks diagnostics: {data!r}")
        check_diag_shape(data, "report-missing")
        if data["diagnostics"][0].get("code") != "E0350":
            fail(f"report missing artifact expected E0350: {data!r}")
        if missing.exists():
            fail("report command created the missing artifact path")
        bad = Path(td) / "bad.json"
        bad.write_text("{bad", encoding="utf-8")
        proc = run([LANG, "report", "proof-status", "--json", "--from", str(bad)])
        if proc.returncode != 2:
            fail(f"report malformed artifact expected rc=2 got {proc.returncode}")
        data = json_stdout(proc, "check-error")
        if data["diagnostics"][0].get("code") != "E0351":
            fail(f"report malformed artifact expected E0351: {data!r}")

    # 8. reproducible build artifact for a real program.
    with tempfile.TemporaryDirectory(prefix="lore-agent-check-") as td:
        tmp = Path(td)
        a, b = tmp / "fib-a", tmp / "fib-b"
        for out in (a, b):
            proc = run([LANG, "build", "tests/vm/fib.lore", "-o", str(out)])
            if proc.returncode != 0:
                fail(f"build failed: {proc.stderr!r}")
        if a.read_bytes() != b.read_bytes():
            fail("build output is not byte-reproducible across runs")
        out = run([a])
        if out.returncode != 0 or out.stdout.strip() != b"55":
            fail(f"reproducible build output mismatch: rc={out.returncode} out={out.stdout!r}")

    print("agent-check: OK (JSON schema/spans, determinism, exit codes, side-effect-free check modes, reproducible builds)")
    return 0


def main() -> int:
    global _STORE_BASE
    with tempfile.TemporaryDirectory(prefix="lore-agent-check-state-") as td:
        _STORE_BASE = Path(td)
        return run_checks()


if __name__ == "__main__":
    raise SystemExit(main())
