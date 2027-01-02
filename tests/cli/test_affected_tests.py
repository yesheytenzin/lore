#!/usr/bin/env python3
"""Regression tests for scripts/affected-tests.py path mapping and CLI."""
from __future__ import annotations

import importlib.util
import json
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SCRIPT = ROOT / "scripts" / "affected-tests.py"


def load():
    spec = importlib.util.spec_from_file_location("affected_tests", SCRIPT)
    assert spec and spec.loader
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def main() -> int:
    checks = 0
    mod = load()

    prep, selected = mod.commands_for(["src/ir/optimize.c"])
    assert "prepare_all" in prep, prep
    for want in ("unit", "optimizer_backends", "vectorize",
                 "reproducibility", "diff", "strict"):
        assert want in selected, (want, selected)
    checks += 1

    prep, selected = mod.commands_for(["docs/build.md"])
    assert prep == [], prep
    assert selected == ["diff", "strict"], selected
    checks += 1

    prep, selected = mod.commands_for(["src/frontend/sema.c"])
    assert "prepare_all" in prep and "unit" in selected and "tuples" in selected
    assert "parser_fuzz" in selected, selected
    checks += 1

    prep, selected = mod.commands_for(["src/ir/profile.c"])
    assert "parser_fuzz" in selected, selected
    checks += 1

    prep, selected = mod.commands_for(["tests/fuzz/run_parser_fuzz.py"])
    assert "fuzz" in selected and "parser_fuzz" in selected, selected
    checks += 1

    prep, selected = mod.commands_for(["scripts/regression-gate.py"])
    assert "regression_gate" in selected, selected
    checks += 1

    prep, selected = mod.commands_for(["proofs/lean/OptimizerProofs.lean"])
    assert "proof_audit" in selected, selected
    checks += 1

    prep, selected = mod.commands_for(["tests/conformance/hello.lore"])
    assert selected.count("conformance") == 1, selected
    checks += 1

    # Every rule references a known command and every command has coverage.
    for pat, cmds in mod.RULES:
        for c in cmds:
            assert c in mod.COMMANDS, (pat, c)
    referenced = {c for _, cmds in mod.RULES for c in cmds} | set(mod.ALWAYS)
    assert referenced <= set(mod.COMMANDS), referenced - set(mod.COMMANDS)
    checks += 1

    r = subprocess.run(
        [sys.executable, str(SCRIPT), "--dry-run", "--paths", "src/ir/optimize.c"],
        cwd=str(ROOT), text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
    )
    assert r.returncode == 0, r.stderr
    assert "run: make -s unit" in r.stdout, r.stdout
    assert "run: python3 scripts/strict-check.py" in r.stdout, r.stdout
    checks += 1

    with tempfile.TemporaryDirectory(prefix="lang_fastcheck_") as td:
        receipt = Path(td) / "receipt.json"
        r = subprocess.run(
            [sys.executable, str(SCRIPT), "--paths", "docs/build.md",
             "--no-cache", "--json", str(receipt)],
            cwd=str(ROOT), text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
        )
        assert r.returncode == 0, (r.stdout, r.stderr)
        data = json.loads(receipt.read_text(encoding="utf-8"))
        assert data["ok"] is True, data
        assert [c["command"] for c in data["commands"]] == ["diff", "strict"], data
        assert data["paths"] == ["docs/build.md"], data
    checks += 1

    print(f"test_affected_tests: {checks} checks, 0 failures")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
