#!/usr/bin/env python3
"""Self-tests for the deterministic fuzz/property harnesses.

Covers mutation determinism, generator determinism/reference semantics,
shrinker minimality, receipt reproducibility, and the loud failure path with
a shrunk counterexample artifact.
"""
from __future__ import annotations

import json
import random
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
LANG = ROOT / "build" / "lang"
FUZZ_DIR = ROOT / "tests" / "fuzz"
sys.path.insert(0, str(FUZZ_DIR))

import run_fuzz  # noqa: E402
import run_parser_fuzz  # noqa: E402
import run_properties  # noqa: E402


def run(cmd: list[str]) -> subprocess.CompletedProcess[str]:
    return subprocess.run([str(c) for c in cmd], capture_output=True,
                          text=True, timeout=180)


def must_ok(cmd: list[str]) -> subprocess.CompletedProcess[str]:
    res = run(cmd)
    if res.returncode != 0:
        raise AssertionError(
            f"command failed ({res.returncode}): {cmd}\n"
            f"stdout:\n{res.stdout}\nstderr:\n{res.stderr}")
    return res


def test_mutation_determinism() -> None:
    seed = b"fn main() -> i32 { return 0; }\n"
    first = run_fuzz.mutate(seed, random.Random(7))
    second = run_fuzz.mutate(seed, random.Random(7))
    assert first == second, "mutation is not deterministic for fixed seed"
    assert first != seed, "mutation did not change the seed"


def test_generator_and_evaluator() -> None:
    p1 = run_properties.gen_program(random.Random(11), 3)
    p2 = run_properties.gen_program(random.Random(11), 3)
    assert p1 == p2, "program generator is not deterministic for fixed seed"
    src = run_properties.emit_source(p1)
    assert src.startswith("fn main() -> i32 {")
    assert "i64" in src
    expected = run_properties.eval_program(p1)
    assert isinstance(expected, int)


def test_shrinker_minimizes_counterexample() -> None:
    program = {
        "decls": [{"name": "v0", "init": {"k": "const", "v": 10}}],
        "body": [{"k": "set", "name": "v0",
                  "e": {"k": "bin", "op": "+",
                        "l": {"k": "var", "name": "v0"},
                        "r": {"k": "const", "v": 2}}}],
        "result": {"k": "const", "v": 10},
    }
    predicate = lambda p: run_properties.eval_program(p) > 5  # noqa: E731
    shrunk, tested = run_properties.shrink(program, predicate)
    assert tested > 0
    assert predicate(shrunk), "shrunk program no longer triggers failure"
    assert shrunk != program, "shrinker made no progress"
    assert run_properties.eval_program(shrunk) == 6, \
        "shrinker did not minimize the constant value to 6"
    assert not shrunk["decls"] and not shrunk["body"], \
        "shrinker did not remove unused declarations/statements"


def test_cli_receipts_reproducible() -> None:
    with tempfile.TemporaryDirectory(prefix="lang-fuzz-test-") as td:
        tdp = Path(td)
        for script, extra, kind in (
            ("run_fuzz.py", ["--iterations", "4", "--seed", "5"],
             "frontend-mutation-fuzz"),
            ("run_properties.py", ["--iterations", "2", "--seed", "5"],
             "property-generator-shrinker"),
        ):
            r1 = tdp / f"{kind}-1.json"
            r2 = tdp / f"{kind}-2.json"
            must_ok([sys.executable, FUZZ_DIR / script, "--bin", LANG,
                     *extra, "--receipt", r1])
            must_ok([sys.executable, FUZZ_DIR / script, "--bin", LANG,
                     *extra, "--receipt", r2])
            b1 = r1.read_bytes()
            b2 = r2.read_bytes()
            assert b1 == b2, f"{script} receipt is not reproducible"
            doc = json.loads(b1)
            assert doc["schema_version"] == 1, doc
            assert doc["kind"] == kind, doc
            assert doc["seed"] == 5 and doc["iterations"] > 0, doc
            assert doc["ok"] is True and doc["failures"] == [], doc
            if kind == "frontend-mutation-fuzz":
                assert len(doc["seed_corpus_sha256"]) == 64
                assert len(doc["case_corpus_sha256"]) == 64
            else:
                assert len(doc["corpus_sha256"]) == 64
                assert len(doc["cases"]) == doc["iterations"]


def test_failure_path_shrinks_and_reports() -> None:
    with tempfile.TemporaryDirectory(prefix="lang-fuzz-fail-") as td:
        tdp = Path(td)
        bogus = tdp / "failing-lang.py"
        bogus.write_text(f"#!{sys.executable}\nraise SystemExit(2)\n",
                         encoding="utf-8")
        bogus.chmod(0o755)
        receipt = tdp / "failure.json"
        res = run([sys.executable, FUZZ_DIR / "run_properties.py",
                   "--bin", bogus, "--iterations", "1", "--seed", "3",
                   "--receipt", receipt])
        assert res.returncode == 1, \
            f"failure path should exit 1, got {res.returncode}: {res.stderr}"
        doc = json.loads(receipt.read_text(encoding="utf-8"))
        assert doc["ok"] is False, doc
        assert len(doc["failures"]) == 1, doc
        failure = doc["failures"][0]
        assert failure["shrink_candidates_tested"] > 0, failure
        assert "fn main() -> i32 {" in failure["shrunk_source"], failure
        assert failure["detail"], failure
        mutated_receipt = tdp / "mutation-failure.json"
        res = run([sys.executable, FUZZ_DIR / "run_fuzz.py", "--bin", bogus,
                   "--iterations", "1", "--seed", "3",
                   "--receipt", mutated_receipt])
        assert res.returncode == 1, \
            f"mutation failure path should exit 1, got {res.returncode}"
        mdoc = json.loads(mutated_receipt.read_text(encoding="utf-8"))
        assert mdoc["ok"] is False and len(mdoc["failures"]) == 1, mdoc
        assert mdoc["failures"][0]["reason"].startswith("crash rc="), mdoc


def test_parser_mutation_determinism() -> None:
    seed = b'{"a": [1, 2, 3]}'
    a = run_parser_fuzz.mutate_bytes(seed, random.Random(9), [seed])
    b = run_parser_fuzz.mutate_bytes(seed, random.Random(9), [seed])
    assert a == b, "parser byte mutation is not deterministic"
    assert a != seed, "parser byte mutation did not change the seed"
    argv = ["check", "tests/conformance/hello.lore", "--json"]
    a = run_parser_fuzz.mutate_args(argv, random.Random(4), [argv])
    b = run_parser_fuzz.mutate_args(argv, random.Random(4), [argv])
    assert a == b, "parser CLI mutation is not deterministic"


def test_parser_corpus_expectations() -> None:
    expect = run_parser_fuzz.read_expectations()
    for target in run_parser_fuzz.ALL_TARGETS:
        if target in run_parser_fuzz.CLI_TARGETS:
            continue
        files = run_parser_fuzz.corpus_files(target)
        entries = expect.get(target)
        assert isinstance(entries, dict), target
        names = {p.name for p in files}
        assert names == set(entries), (target, names ^ set(entries))
        for name in names:
            want = entries[name]
            if target in run_parser_fuzz.STDLIB_TARGETS:
                assert want == run_parser_fuzz.STDLIB_OK, (target, name, want)
            else:
                assert want in ("accept", "reject"), (target, name, want)
    cli_seeds = json.loads(
        (run_parser_fuzz.CORPUS_DIR / "cli" / "args.json").read_text(
            encoding="utf-8"))
    assert isinstance(cli_seeds, list) and cli_seeds
    for item in cli_seeds:
        assert isinstance(item, list) and all(
            isinstance(x, str) for x in item), item


def test_parser_runner_receipts_reproducible() -> None:
    with tempfile.TemporaryDirectory(prefix="lang-parser-fuzz-test-") as td:
        tdp = Path(td)
        r1 = tdp / "parser-1.json"
        r2 = tdp / "parser-2.json"
        for receipt in (r1, r2):
            must_ok([sys.executable, FUZZ_DIR / "run_parser_fuzz.py",
                     "--bin", LANG, "--targets", "json",
                     "--iterations", "1", "--seed", "5",
                     "--timeout", "10", "--receipt", receipt])
        b1 = r1.read_bytes()
        b2 = r2.read_bytes()
        assert b1 == b2, "parser fuzz receipt is not reproducible"
        doc = json.loads(b1)
        assert doc["schema_version"] == 1 and doc["kind"] == "parser-fuzz"
        assert doc["ok"] is True and doc["failures"] == []
        assert doc["seed"] == 5 and doc["iterations"] == 1
        assert doc["targets"] == ["json"]
        assert doc["properties"] and all(
            len(p["corpus_sha256"]) == 64 for p in doc["properties"])


def test_parser_runner_failure_path() -> None:
    with tempfile.TemporaryDirectory(prefix="lang-parser-fuzz-fail-") as td:
        tdp = Path(td)
        bogus = tdp / "bogus-harness.py"
        bogus.write_text(f"#!{sys.executable}\nprint('broken')\n",
                         encoding="utf-8")
        bogus.chmod(0o755)
        receipt = tdp / "failure.json"
        res = run([sys.executable, FUZZ_DIR / "run_parser_fuzz.py",
                   "--bin", LANG, "--targets", "json", "--iterations", "0",
                   "--seed", "3", "--no-sanitize", "--harness", bogus,
                   "--timeout", "10", "--receipt", receipt])
        assert res.returncode == 1, (res.returncode, res.stderr)
        doc = json.loads(receipt.read_text(encoding="utf-8"))
        assert doc["ok"] is False and doc["failures"], doc
        assert any(f["reason"] == "crash_or_timeout" for f in doc["failures"])


def test_parser_runner_fails_loud_missing_tools() -> None:
    with tempfile.TemporaryDirectory(prefix="lang-parser-fuzz-tools-") as td:
        tdp = Path(td)
        res = run([sys.executable, FUZZ_DIR / "run_parser_fuzz.py",
                   "--bin", LANG, "--targets", "json", "--iterations", "0",
                   "--cc", "/bin/false", "--build-dir", str(tdp / "b"),
                   "--timeout", "10"])
        assert res.returncode == 2, (res.returncode, res.stderr)
        assert "no usable C compiler" in res.stderr, res.stderr
        res = run([sys.executable, FUZZ_DIR / "run_parser_fuzz.py",
                   "--bin", LANG, "--targets", "ir-json", "--iterations", "0",
                   "--lean", str(tdp / "missing-lean"), "--build-dir",
                   str(tdp / "b"), "--timeout", "10"])
        assert res.returncode == 2, (res.returncode, res.stderr)
        assert "Lean binary not found" in res.stderr, res.stderr


def main() -> int:
    if not LANG.is_file():
        raise SystemExit(f"missing {LANG}")
    test_mutation_determinism()
    test_generator_and_evaluator()
    test_shrinker_minimizes_counterexample()
    test_cli_receipts_reproducible()
    test_failure_path_shrinks_and_reports()
    test_parser_mutation_determinism()
    test_parser_corpus_expectations()
    test_parser_runner_receipts_reproducible()
    test_parser_runner_failure_path()
    test_parser_runner_fails_loud_missing_tools()
    print("fuzz self-tests: OK")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
