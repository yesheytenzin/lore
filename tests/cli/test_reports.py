#!/usr/bin/env python3
"""Golden, schema, failure-path, side-effect, and determinism tests for
`lang report` and `--no-cache`.

Registered tool diagnostics covered here:
// expect-error: E0350
// expect-error: E0351

Run from the repository root after `make -s all`:
    python3 tests/cli/test_reports.py
"""
from __future__ import annotations

import hashlib
import json
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
LANG = ROOT / "build" / "lang"
FIXTURES = ROOT / "tests" / "cli" / "fixtures" / "reports"
GOLDEN = ROOT / "tests" / "cli" / "golden"
HELLO = """\
fn main() -> i32 {
    print_str("ok");
    print_nl();
    return 0;
}
"""


def fail(message: str) -> None:
    raise AssertionError(message)


def check(cond: bool, message: str) -> None:
    if not cond:
        fail(message)


def run(args, cwd: Path = ROOT, env: dict[str, str] | None = None,
        timeout: int = 60) -> subprocess.CompletedProcess[bytes]:
    full_env = os.environ.copy()
    if env:
        full_env.update(env)
    return subprocess.run(
        [str(a) for a in args],
        cwd=str(cwd),
        env=full_env,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        timeout=timeout,
    )


def report(args: list[str], expect_rc: int, *, cwd: Path = ROOT,
           env: dict[str, str] | None = None) -> subprocess.CompletedProcess[bytes]:
    proc = run([LANG, "report", *args], cwd=cwd, env=env)
    check(proc.returncode == expect_rc,
          f"report {args}: expected rc={expect_rc}, got {proc.returncode} "
          f"stdout={proc.stdout!r} stderr={proc.stderr!r}")
    return proc


def tree_hashes(path: Path) -> dict[str, str]:
    return {
        p.relative_to(path).as_posix(): hashlib.sha256(p.read_bytes()).hexdigest()
        for p in sorted(path.rglob("*")) if p.is_file()
    }


def check_no_timestamps(value: object, where: str = "report") -> None:
    if isinstance(value, dict):
        for key, item in value.items():
            check(key not in ("timestamp", "created_utc", "date_time", "time"),
                  f"{where}: forbidden timestamp field {key!r}")
            check_no_timestamps(item, f"{where}.{key}")
    elif isinstance(value, list):
        for i, item in enumerate(value):
            check_no_timestamps(item, f"{where}[{i}]")


def check_report_schema(data: dict, kind: str) -> None:
    check(isinstance(data, dict), "report root is not an object")
    for key in ("schema_version", "kind", "report", "ok",
                "sources", "summary", "diagnostics"):
        check(key in data, f"report missing {key}: {data!r}")
    check(data["schema_version"] == 1, f"bad schema_version: {data!r}")
    check(data["kind"] == f"{kind}-report", f"bad kind: {data!r}")
    check(data["report"] == kind, f"bad report field: {data!r}")
    check(isinstance(data["ok"], bool), f"ok not bool: {data!r}")
    check(isinstance(data["sources"], list), f"sources not list: {data!r}")
    check(isinstance(data["summary"], dict), f"summary not object: {data!r}")
    check(isinstance(data["diagnostics"], list), f"diagnostics not list: {data!r}")
    for source in data["sources"]:
        check(set(source) == {"path", "role", "sha256", "schema_version",
                              "source_kind"},
              f"unexpected source keys: {source!r}")
        check(isinstance(source["path"], str) and source["path"],
              f"bad source path: {source!r}")
        check(re.fullmatch(r"[0-9a-f]{64}", source["sha256"]) is not None,
              f"bad source digest: {source!r}")
        path = Path(source["path"])
        if not path.is_absolute():
            path = ROOT / path
        check(hashlib.sha256(path.read_bytes()).hexdigest() == source["sha256"],
              f"source digest does not match file: {source!r}")
    check_no_timestamps(data)


def test_help_snapshots() -> None:
    proc = report(["--help"], 0)
    snapshot = (GOLDEN / "report-help.txt").read_bytes()
    check(proc.stdout == snapshot,
          f"report --help differs from snapshot:\n{proc.stdout!r}\nvs\n{snapshot!r}")
    check(proc.stderr == b"", f"report --help wrote stderr: {proc.stderr!r}")
    for kind in ("proof-status", "safety-status", "compile-speed", "performance"):
        check(kind in proc.stdout.decode(), f"--help missing kind {kind}")
    for flag in ("--json", "--from PATH", "--waivers PATH"):
        check(flag in proc.stdout.decode(), f"--help missing flag {flag}")
    top = run([LANG, "--help"])
    check(top.returncode == 0, "lang --help failed")
    top_text = top.stdout.decode()
    for needle in ("report <proof-status|safety-status|compile-speed|performance>",
                   "--from PATH", "--waivers PATH", "--no-cache"):
        check(needle in top_text, f"lang --help missing {needle!r}")


def test_json_and_text_goldens() -> None:
    cases = [
        ("proof-status", ["--from", "tests/cli/fixtures/reports/proof-audit.json"],
         "report-proof-status.json", 0),
        ("safety-status",
         ["--from", "tests/cli/fixtures/reports/safety-audit.json",
          "--waivers", "tests/cli/fixtures/reports/waivers.json"],
         "report-safety-status.json", 0),
        ("compile-speed",
         ["--from", "tests/cli/fixtures/reports/compile-receipt.json"],
         "report-compile-receipt.json", 0),
        ("compile-speed",
         ["--from", "tests/cli/fixtures/reports/compile-status.json"],
         "report-compile-status.json", 0),
        ("performance",
         ["--from", "tests/cli/fixtures/reports/runtime-receipt.json"],
         "report-performance-receipt.json", 1),
        ("performance",
         ["--from", "tests/cli/fixtures/reports/runtime-status.json"],
         "report-performance-status.json", 0),
    ]
    for kind, extra, golden, rc in cases:
        proc = report([kind, "--json", *extra], rc)
        check(proc.stderr == b"", f"{golden}: unexpected stderr {proc.stderr!r}")
        data = json.loads(proc.stdout)
        check_report_schema(data, kind)
        check(data["diagnostics"] == [], f"{golden}: unexpected diagnostics")
        expected = (GOLDEN / golden).read_bytes()
        check(proc.stdout == expected,
              f"{golden}: JSON differs from golden snapshot\n{proc.stdout!r}")
    text = report(["proof-status", "--from",
                   "tests/cli/fixtures/reports/proof-audit.json"], 0)
    check(text.stdout == (GOLDEN / "report-proof-status.txt").read_bytes(),
          "proof-status text output differs from golden snapshot")
    check(b"status: ok" in text.stdout, "text report missing status line")
    # Performance budget failure is visible rather than fabricated as success.
    perf = json.loads(report(
        ["performance", "--json", "--from",
         "tests/cli/fixtures/reports/runtime-receipt.json"], 1).stdout)
    check(perf["ok"] is False and perf["summary"]["receipt_ok"] is True,
          f"performance failure not explicit: {perf!r}")
    check(perf["summary"]["budget_checks_ok"] is False,
          f"performance budget failure lost: {perf!r}")


def test_failure_paths() -> None:
    with tempfile.TemporaryDirectory(prefix="lang-report-errors-") as td:
        tmp = Path(td)
        missing = tmp / "missing.json"
        # Text missing artifact: E0350, exit 2, no stdout, no side effects.
        proc = report(["proof-status", "--from", str(missing)], 2)
        check(proc.stdout == b"", f"missing text wrote stdout: {proc.stdout!r}")
        check(b"E0350" in proc.stderr, f"missing artifact lacks E0350: {proc.stderr!r}")
        check(not missing.exists(), "report created missing artifact path")
        # JSON missing artifact: structured diagnostic with stable span fields.
        proc = report(["proof-status", "--json", "--from", str(missing)], 2)
        check(proc.stderr == b"", f"missing JSON wrote stderr: {proc.stderr!r}")
        data = json.loads(proc.stdout)
        check_report_schema(data, "proof-status")
        check(data["ok"] is False and len(data["diagnostics"]) == 1, data)
        diag = data["diagnostics"][0]
        check(diag["code"] == "E0350", diag)
        for key in ("message", "file", "severity"):
            check(isinstance(diag[key], str) and diag[key], diag)
        for key in ("line", "column", "end_line", "end_column"):
            check(type(diag[key]) is int and diag[key] == 0, diag)
        check(diag["file"] == str(missing), diag)

        malformed = tmp / "malformed.json"
        malformed.write_text("{not json", encoding="utf-8")
        proc = report(["proof-status", "--json", "--from", str(malformed)], 2)
        data = json.loads(proc.stdout)
        check(data["diagnostics"][0]["code"] == "E0351",
              f"malformed artifact lacks E0351: {data!r}")
        check_report_schema(data, "proof-status")

        wrong_schema = tmp / "wrong-schema.json"
        wrong_schema.write_text(json.dumps(
            {"schema_version": 2, "kind": "proof-audit-report", "ok": True}
        ), encoding="utf-8")
        proc = report(["proof-status", "--json", "--from", str(wrong_schema)], 2)
        check(json.loads(proc.stdout)["diagnostics"][0]["code"] == "E0351",
              "unsupported schema_version must be E0351")

        missing_field = tmp / "missing-field.json"
        missing_field.write_text(json.dumps(
            {"schema_version": 1, "kind": "proof-audit-report"}
        ), encoding="utf-8")
        proc = report(["proof-status", "--json", "--from", str(missing_field)], 2)
        check(json.loads(proc.stdout)["diagnostics"][0]["code"] == "E0351",
              "missing required field must be E0351")

        wrong_kind = tmp / "wrong-kind.json"
        wrong_kind.write_text(json.dumps(
            {"schema_version": 1, "kind": "runtime-bench", "ok": True}
        ), encoding="utf-8")
        proc = report(["proof-status", "--json", "--from", str(wrong_kind)], 2)
        check(json.loads(proc.stdout)["diagnostics"][0]["code"] == "E0351",
              "wrong artifact kind must be E0351")

        # Missing/malformed waivers also fail loudly with E0350/E0351.
        proc = report(["safety-status", "--json", "--from",
                       "tests/cli/fixtures/reports/safety-audit.json",
                       "--waivers", str(tmp / "nope.json")], 2)
        check(json.loads(proc.stdout)["diagnostics"][0]["code"] == "E0350",
              "missing waivers must be E0350")
        bad_waivers = tmp / "bad-waivers.json"
        bad_waivers.write_text(json.dumps({"id": 3}), encoding="utf-8")
        proc = report(["safety-status", "--json", "--from",
                       "tests/cli/fixtures/reports/safety-audit.json",
                       "--waivers", str(bad_waivers)], 2)
        check(json.loads(proc.stdout)["diagnostics"][0]["code"] == "E0351",
              "malformed waivers must be E0351")

        # A valid artifact that reports failure returns 1 with report ok=false.
        failed = tmp / "failed-proof.json"
        data = json.loads((FIXTURES / "proof-audit.json").read_text(encoding="utf-8"))
        data["ok"] = False
        data["errors"] = ["manifest theorem weakened"]
        failed.write_text(json.dumps(data), encoding="utf-8")
        proc = report(["proof-status", "--json", "--from", str(failed)], 1)
        out = json.loads(proc.stdout)
        check_report_schema(out, "proof-status")
        check(out["ok"] is False and out["summary"]["proof_ok"] is False,
              f"failed source artifact not reflected: {out!r}")
        check(out["summary"]["errors"] == ["manifest theorem weakened"], out)
        check(out["diagnostics"] == [], out)

        # Cached proof-audit reports remain compatible with proof-status and
        # expose the deterministic cache identity.
        cached = tmp / "cached-proof.json"
        cached_data = json.loads(
            (FIXTURES / "proof-audit.json").read_text(encoding="utf-8")
        )
        cached_data["proof_cache"] = {
            "format": 1,
            "key": "a" * 64,
            "key_inputs": {"proof_source_sha256": "b" * 64},
        }
        cached.write_text(json.dumps(cached_data), encoding="utf-8")
        proc = report(["proof-status", "--json", "--from", str(cached)], 0)
        out = json.loads(proc.stdout)
        check_report_schema(out, "proof-status")
        check(out["ok"] is True, out)
        check(out["summary"]["proof_cache_format"] == 1, out)
        check(out["summary"]["proof_cache_key"] == "a" * 64, out)
        bad_cache = tmp / "bad-cache-proof.json"
        bad_cache_data = json.loads(json.dumps(cached_data))
        bad_cache_data["proof_cache"]["key"] = "short"
        bad_cache.write_text(json.dumps(bad_cache_data), encoding="utf-8")
        proc = report(["proof-status", "--json", "--from", str(bad_cache)], 2)
        check(json.loads(proc.stdout)["diagnostics"][0]["code"] == "E0351",
              "malformed proof_cache key must be E0351")

        # Usage errors remain exit 2 without artifact diagnostics.
        for args in (["bogus-kind"],
                     ["proof-status", "--bogus"],
                     ["proof-status", "--waivers", "x"],
                     ["proof-status", "--from"]):
            proc = run([LANG, "report", *args])
            check(proc.returncode == 2,
                  f"usage {args}: expected rc=2 got {proc.returncode}")


def test_determinism_and_no_side_effects() -> None:
    before = tree_hashes(FIXTURES)
    args = ["compile-speed", "--json", "--from",
            "tests/cli/fixtures/reports/compile-receipt.json"]
    a = report(args, 0)
    b = report(args, 0, env={"LC_ALL": "C", "LANG": "C"})
    check(a.stdout == b.stdout, "report output differs across runs/locales")
    proc = report(["safety-status", "--json", "--from",
                   "tests/cli/fixtures/reports/safety-audit.json",
                   "--waivers", "tests/cli/fixtures/reports/waivers.json"], 0)
    commands = (
        (args, a.stdout),
        (["safety-status", "--json", "--from",
          "tests/cli/fixtures/reports/safety-audit.json",
          "--waivers", "tests/cli/fixtures/reports/waivers.json"], proc.stdout),
    )
    for _ in range(2):
        for command, expected in commands:
            again = report(command, 0)
            check(again.stdout == expected,
                  f"report output not repeatable for command {command}")
    after = tree_hashes(FIXTURES)
    check(before == after, "report mutated fixture artifacts")
    for golden in GOLDEN.glob("report-*"):
        check(golden.is_file(), f"golden disappeared: {golden}")


def semantic_check(data: dict) -> dict:
    return {
        "ok": data["ok"],
        "files_total": data["files_total"],
        "diagnostics": data["diagnostics"],
    }


def test_no_cache_determinism() -> None:
    with tempfile.TemporaryDirectory(prefix="lang-no-cache-") as td:
        tmp = Path(td)
        store = tmp / "store"
        env = {"LANG_STORE": str(store)}
        cold = run([LANG, "check", "--json", "tests/conformance/hello.lore"], env=env)
        check(cold.returncode == 0, f"cold check failed: {cold.stderr!r}")
        cold_data = json.loads(cold.stdout)
        check(cold_data["files_cached"] == 0, cold_data)
        warm = run([LANG, "check", "--json", "tests/conformance/hello.lore"], env=env)
        check(warm.returncode == 0, f"warm check failed: {warm.stderr!r}")
        warm_data = json.loads(warm.stdout)
        check(warm_data["files_cached"] == 1, warm_data)
        check(semantic_check(cold_data) == semantic_check(warm_data),
              "cache changes check semantics")

        fresh_store = tmp / "fresh-store"
        fresh_env = {"LANG_STORE": str(fresh_store)}
        nc = run([LANG, "check", "--no-cache", "--json",
                  "tests/conformance/hello.lore"], env=fresh_env)
        check(nc.returncode == 0, f"no-cache check failed: {nc.stderr!r}")
        nc_data = json.loads(nc.stdout)
        check(nc_data["files_cached"] == 0, nc_data)
        check(semantic_check(nc_data) == semantic_check(cold_data),
              "no-cache changed check semantics")
        check(not fresh_store.exists(),
              f"--no-cache created store directory {fresh_store}")
        # --no-cache must ignore an already-warm store as well.
        nc_warm = run([LANG, "check", "--no-cache", "--json",
                       "tests/conformance/hello.lore"], env=env)
        check(nc_warm.returncode == 0 and
              json.loads(nc_warm.stdout)["files_cached"] == 0,
              f"--no-cache reused warm cache: {nc_warm.stdout!r}")
        nc_repeat = run([LANG, "check", "--no-cache", "--json",
                         "tests/conformance/hello.lore"], env=fresh_env)
        check(nc_repeat.stdout == nc.stdout,
              "--no-cache check output not deterministic across repeat runs")

        src = tmp / "hello.lore"
        src.write_text(HELLO, encoding="utf-8")
        out_a = tmp / "hello-a"
        out_b = tmp / "hello-b"
        b1 = run([LANG, "build", str(src), "-o", str(out_a)], cwd=tmp)
        b2 = run([LANG, "build", "--no-cache", str(src), "-o", str(out_b)], cwd=tmp)
        check(b1.returncode == 0 and b2.returncode == 0,
              f"build failed: {b1.stderr!r} {b2.stderr!r}")
        check(out_a.read_bytes() == out_b.read_bytes(),
              "build --no-cache changed output bytes")
        check(not (tmp / ".lang").exists(),
              "build --no-cache created a .lang cache directory")
        run_a = run([out_a])
        run_b = run([out_b])
        check(run_a.returncode == 0 and run_a.stdout == b"ok\n" and
              run_a.stdout == run_b.stdout,
              f"built program mismatch: {run_a.stdout!r} {run_b.stdout!r}")


def test_shared_store_parallel_determinism() -> None:
    """Concurrent compiler processes sharing one store never corrupt it, and
    parallel builds remain byte-identical (AG-4 / store concurrency)."""
    with tempfile.TemporaryDirectory(prefix="lang-store-par-") as td:
        tmp = Path(td)
        src = tmp / "app"
        (src / "src").mkdir(parents=True)
        (src / "lang.toml").write_text(
            'name = "par"\nversion = "0.1.0"\nentry = "src/main.lore"\n',
            encoding="utf-8")
        (src / "src" / "m0.lore").write_text(
            "fn m0() -> i32 { return 1; }\n", encoding="utf-8")
        (src / "src" / "m1.lore").write_text(
            "fn m1() -> i32 { return 2; }\n", encoding="utf-8")
        (src / "src" / "main.lore").write_text(
            "fn main() -> i32 { return 1; }\n", encoding="utf-8")
        root = src
        store = tmp / "shared-store"
        env = {"LANG_STORE": str(store)}

        procs = [
            subprocess.Popen(
                [str(LANG), "check", "--json", "--jobs", "2", str(root)],
                cwd=str(tmp), env=dict(os.environ, **env),
                stdout=subprocess.PIPE, stderr=subprocess.PIPE)
            for _ in range(4)
        ]
        outs = []
        for proc in procs:
            stdout, stderr = proc.communicate(timeout=60)
            check(proc.returncode == 0,
                  f"concurrent check failed rc={proc.returncode} "
                  f"stderr={stderr!r}")
            outs.append(json.loads(stdout))
        expected = semantic_check(outs[0])
        check(expected["ok"] is True, f"concurrent check not ok: {expected}")
        for doc in outs[1:]:
            check(semantic_check(doc) == expected,
                  "concurrent shared-store check output differs")
            check(doc["files_total"] == 3 and
                  doc["files_checked"] + doc["files_cached"] == 3,
                  f"concurrent check accounting invalid: {doc}")

        warm = run([LANG, "check", "--json", "--jobs", "4", str(root)],
                   cwd=tmp, env=env)
        check(warm.returncode == 0, f"warm shared-store check failed: "
              f"{warm.stderr!r}")
        wdoc = json.loads(warm.stdout)
        check(wdoc["files_checked"] == 0 and wdoc["files_cached"] == 3,
              f"shared store not fully warm after concurrent writers: {wdoc}")
        check(semantic_check(wdoc) == expected,
              "warm shared-store output differs from cold output")

        root_src = src / "src" / "main.lore"
        out1 = tmp / "p1"
        out4 = tmp / "p4"
        r1 = run([LANG, "build", "--jobs", "1", str(root_src), "-o", str(out1)],
                 cwd=tmp)
        r4 = run([LANG, "build", "--jobs", "4", str(root_src), "-o", str(out4)],
                 cwd=tmp)
        check(r1.returncode == 0 and r4.returncode == 0,
              f"parallel build failed: {r1.stderr!r} {r4.stderr!r}")
        check(out1.read_bytes() == out4.read_bytes(),
              "parallel build output differs between --jobs 1 and --jobs 4")


def main() -> int:
    if not LANG.exists():
        fail(f"missing {LANG}; run make -s all first")
    tests = [
        test_help_snapshots,
        test_json_and_text_goldens,
        test_failure_paths,
        test_determinism_and_no_side_effects,
        test_no_cache_determinism,
        test_shared_store_parallel_determinism,
    ]
    for test in tests:
        test()
    print(f"test_reports: {len(tests)} tests, 0 failures")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
