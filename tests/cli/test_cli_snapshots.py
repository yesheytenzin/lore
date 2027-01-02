#!/usr/bin/env python3
"""Deterministic --help snapshots and JSON schema goldens for legacy CLI commands.

Covers `lang --help`, `lang <command> --help` for every command surface
(including delegated `report`), `lang help <command>`, and normalized
schema_version 1 JSON goldens for version/check/own/verify/fmt/lint/fix/pkg/
doc/audit/test/qe-demo outputs.

Run from the repository root after `make -s all`:
    python3 tests/cli/test_cli_snapshots.py
"""
from __future__ import annotations

import json
import shutil
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
LANG = ROOT / "build" / "lang"
HELP_GOLDEN = ROOT / "tests" / "cli" / "golden" / "help"
JSON_GOLDEN = ROOT / "tests" / "cli" / "golden" / "json"

COMMANDS = (
    "version", "check", "own", "run", "build", "link", "verify", "fmt",
    "lint", "fix", "pkg", "lsp", "doc", "audit", "report", "bench", "test",
    "stdlib-cache", "qe-demo", "help",
)

JSON_CASES = (
    ("version", ["version", "--json"], 0),
    ("check-ok", ["check", "--no-cache", "--json",
                  "tests/conformance/hello.lore"], 0),
    ("check-error", ["check", "--no-cache", "--json",
                     "tests/conformance/err_type_mismatch.lore"], 1),
    ("own-ok", ["own", "--json", "tests/ownership/valid_linear.lore"], 0),
    ("own-error", ["own", "--json",
                   "tests/ownership/err_use_after_move.lore"], 1),
    ("verify-proved", ["verify", "--json", "tests/verify/proved.lore"], 0),
    ("verify-failed", ["verify", "--json", "tests/verify/failed.lore"], 1),
    ("verify-linear", ["verify", "--json",
                       "tests/verify/linear_solver.lore"], 0),
    ("verify-waived", ["verify", "--json", "--waivers",
                       "tests/verify/waivers.json",
                       "tests/verify/failed.lore"], 0),
    ("fmt", ["fmt", "--json", "tests/tools/formatted.lore"], 0),
    ("lint", ["lint", "--json",
              "tests/conformance/lint_unused_value.lore"], 1),
    ("lint-self-assignment", ["lint", "--json",
                              "tests/tools/lint_self_assignment.lore"], 1),
    ("fix", ["fix", "--json", "--check", "tests/tools/lint_unused.lore"], 1),
    ("fix-self-assignment", ["fix", "--json", "--check", "--rule",
                             "self-assignment",
                             "tests/tools/lint_self_assignment.lore"], 1),
    ("pkg-tree", ["pkg", "tree", "tests/pkg/fixtures/basic/root", "--json"],
     0),
    ("doc-file", ["doc", "tests/tools/doc/documented.lore", "--json"], 0),
    ("doc-check-file", ["doc", "--check",
                        "tests/tools/doc/documented.lore", "--json"], 0),
    ("doc-check-docs", ["doc", "--check", "docs", "--json"], 0),
    ("doc-test-examples", ["doc", "--test", "docs/examples", "--json"], 0),
    ("audit", ["audit", "--json", "tests/tools/doc/audit_justified.lore"],
     0),
    ("test", ["test", "--json", "tests/tools/doc/documented.lore"], 0),
    ("qe-demo", ["qe-demo", "--json"], 0),
)

TIMESTAMP_KEYS = ("timestamp", "created_utc", "date_time", "time")


def fail(message: str) -> None:
    raise AssertionError(message)


def check(cond: bool, message: str) -> None:
    if not cond:
        fail(message)


def normalize(data: bytes) -> bytes:
    text = data.decode("utf-8")
    text = text.replace(str(ROOT), "<ROOT>")
    text = text.replace(str(Path(__file__).resolve().parents[2]), "<ROOT>")
    return text.encode("utf-8")


def run(args: list[str], env_extra: dict[str, str] | None = None,
        cwd: Path = ROOT) -> subprocess.CompletedProcess[bytes]:
    env = os.environ.copy()
    env.setdefault("LC_ALL", "C")
    env.setdefault("LANG", "C")
    env.setdefault("TZ", "UTC")
    if env_extra:
        env.update(env_extra)
    return subprocess.run(
        [str(LANG), *args], cwd=str(cwd), env=env,
        stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=60,
    )


def check_no_timestamps(value: object, where: str) -> None:
    if isinstance(value, dict):
        for key, item in value.items():
            check(key not in TIMESTAMP_KEYS,
                  f"{where}: forbidden timestamp key {key!r}")
            check_no_timestamps(item, f"{where}.{key}")
    elif isinstance(value, list):
        for i, item in enumerate(value):
            check_no_timestamps(item, f"{where}[{i}]")


def test_help_snapshots() -> None:
    top = run(["--help"])
    check(top.returncode == 0 and top.stderr == b"",
          f"lang --help failed: {top.stderr!r}")
    expected = (HELP_GOLDEN / "lang.txt").read_bytes()
    check(top.stdout == expected,
          f"lang --help differs from snapshot:\n{top.stdout!r}\nvs\n{expected!r}")
    for cmd in COMMANDS:
        proc = run([cmd, "--help"])
        check(proc.returncode == 0,
              f"{cmd} --help: rc={proc.returncode} stderr={proc.stderr!r}")
        check(proc.stderr == b"",
              f"{cmd} --help wrote stderr: {proc.stderr!r}")
        golden = (HELP_GOLDEN / f"{cmd}.txt").read_bytes()
        check(proc.stdout == golden,
              f"{cmd} --help differs from snapshot:\n{proc.stdout!r}\nvs\n{golden!r}")
        short = run([cmd, "-h"])
        check(short.returncode == 0 and short.stdout == golden and
              short.stderr == b"",
              f"{cmd} -h differs from --help snapshot")
        via_help = run(["help", cmd])
        check(via_help.returncode == 0 and via_help.stdout == golden and
              via_help.stderr == b"",
              f"lang help {cmd} differs from --help snapshot")
    # Help output is independent of cwd and locale.
    with tempfile.TemporaryDirectory(prefix="lang-help-cwd-") as td:
        other = run(["--help"], env_extra={"LC_ALL": "C"}, cwd=Path(td))
        check(other.returncode == 0 and other.stdout == expected,
              "lang --help depends on cwd/locale")


def test_json_goldens() -> None:
    with tempfile.TemporaryDirectory(prefix="lang-json-golden-") as td:
        store = Path(td) / "store"
        test_cache = Path(td) / "test-cache"
        env = {"LANG_STORE": str(store), "LANG_TEST_CACHE": str(test_cache)}
        for name, args, rc in JSON_CASES:
            # Reset the test-receipt cache before each invocation so the
            # stateful `changed` field is deterministic for a fresh cache.
            shutil.rmtree(test_cache, ignore_errors=True)
            first = run(args, env_extra=env)
            check(first.returncode == rc,
                  f"{name}: expected rc={rc}, got {first.returncode}, "
                  f"stderr={first.stderr!r}")
            check(first.stderr == b"",
                  f"{name}: unexpected stderr {first.stderr!r}")
            shutil.rmtree(test_cache, ignore_errors=True)
            second = run(args, env_extra={**env, "LC_ALL": "C"})
            check(second.returncode == rc and
                  normalize(second.stdout) == normalize(first.stdout),
                  f"{name}: output is not deterministic")
            data = json.loads(first.stdout)
            check(data.get("schema_version") == 1,
                  f"{name}: missing schema_version 1: {data!r}")
            check_no_timestamps(data, name)
            golden = (JSON_GOLDEN / f"{name}.json").read_bytes()
            check(normalize(first.stdout) == golden,
                  f"{name}: JSON differs from golden snapshot:\n"
                  f"{normalize(first.stdout)!r}\nvs\n{golden!r}")
            check(b"\n" in first.stdout and first.stdout.endswith(b"\n"),
                  f"{name}: JSON must end with newline")


def test_exit_codes_and_side_effects() -> None:
    """Exit-code, JSON error-path, and side-effect contracts for lint/fix/doc."""
    with tempfile.TemporaryDirectory(prefix="lang-cli-side-effect-") as td:
        tmp = Path(td)
        src = tmp / "self.lore"
        original = (
            "fn main() -> i32 {\n"
            "    i32 x = 4;\n"
            "    x = x;\n"
            "    return x;\n"
            "}\n"
        )
        src.write_text(original, encoding="utf-8")
        env = {"LANG_STORE": str(tmp / "store")}
        # --check reports change (exit 1), emits JSON, and never writes.
        chk = run(["fix", "--json", "--check", "--rule", "self-assignment",
                   str(src)], env_extra=env)
        check(chk.returncode == 1 and chk.stderr == b"",
              f"fix --check rc/stderr: {chk.returncode} {chk.stderr!r}")
        data = json.loads(chk.stdout)
        check(data["schema_version"] == 1 and data["changed"] is True and
              data["rule"] == "self-assignment" and
              data["files"][0]["path"] == str(src),
              f"fix --check JSON: {data!r}")
        check(src.read_text(encoding="utf-8") == original,
              "fix --check modified the source file")
        # Apply once: exit 0, changed true, exact rewritten bytes.
        wr = run(["fix", "--json", "--rule", "self-assignment", "--write",
                  str(src)], env_extra=env)
        check(wr.returncode == 0 and wr.stderr == b"",
              f"fix --write rc/stderr: {wr.returncode} {wr.stderr!r}")
        wdata = json.loads(wr.stdout)
        check(wdata["ok"] is True and wdata["changed"] is True,
              f"fix --write JSON: {wdata!r}")
        expected = original.replace("    x = x;\n", "")
        check(src.read_text(encoding="utf-8") == expected,
              f"fix --write content: {src.read_text()!r}")
        # Second apply is a no-op with changed false and identical bytes.
        wr2 = run(["fix", "--json", "--rule", "self-assignment", "--write",
                   str(src)], env_extra=env)
        check(wr2.returncode == 0 and json.loads(wr2.stdout)["changed"] is False,
              f"fix second write: {wr2.stdout!r} rc={wr2.returncode}")
        check(src.read_text(encoding="utf-8") == expected,
              "second fix --write changed bytes")
        # Usage errors exit 2 with empty stdout and diagnostic on stderr.
        bad = run(["lint", "--no-such" + "-flag", str(src)])
        check(bad.returncode == 2 and bad.stdout == b"" and
              b"unknown option" in bad.stderr,
              f"lint bad flag: rc={bad.returncode} out={bad.stdout!r} "
              f"err={bad.stderr!r}")
        bad_fix = run(["fix", "--rule", "no-such-rule", str(src)])
        check(bad_fix.returncode == 2 and bad_fix.stdout == b"" and
              b"unknown fix rule" in bad_fix.stderr,
              f"fix bad rule: rc={bad_fix.returncode} err={bad_fix.stderr!r}")
        # doc --check anchor failure: E0354, exit 1, no file mutations.
        docs = tmp / "docs"
        docs.mkdir()
        for name in ("spec", "src", "scripts", "benchmarks", "tests",
                     "stdlib", "Makefile"):
            (tmp / name).symlink_to(ROOT / name)
        readme = docs / "README.md"
        old = docs / "old.md"
        readme_text = ("# Index\n\n[Old](old.md) [Bad](#missing-heading)\n")
        old_text = ("# Old\n\n## Section\n\n[Bad](README.md#missing-anchor)\n"
                    "[Good](#section)\n")
        readme.write_text(readme_text, encoding="utf-8")
        old.write_text(old_text, encoding="utf-8")
        dchk = run(["doc", "--check", str(tmp), "--json"])
        check(dchk.returncode == 1 and dchk.stderr == b"",
              f"doc anchor check rc={dchk.returncode} err={dchk.stderr!r}")
        ddata = json.loads(dchk.stdout)
        codes = [d["code"] for d in ddata["diagnostics"]]
        check(ddata["ok"] is False and "E0354" in codes and
              codes.count("E0354") == 2,
              f"doc anchor diagnostics: {ddata!r}")
        check(readme.read_text(encoding="utf-8") == readme_text and
              old.read_text(encoding="utf-8") == old_text,
              "doc --check mutated docs")


def main() -> int:
    if not LANG.exists():
        fail(f"missing {LANG}; run make -s all first")
    test_help_snapshots()
    test_json_goldens()
    test_exit_codes_and_side_effects()
    print("test_cli_snapshots: help snapshots and JSON schema goldens OK")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
