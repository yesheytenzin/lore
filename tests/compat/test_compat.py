#!/usr/bin/env python3
"""Compatibility corpus and stability-metadata checks (stdlib only).

Run from the repository root after `make -s all`:

    python3 tests/compat/test_compat.py
"""
from __future__ import annotations

import json
import os
import shutil
import subprocess
import sys
import tempfile
import tomllib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
LANG = ROOT / "build" / "lang"
CORPUS = ROOT / "tests" / "compat"


def run(args, cwd=None):
    return subprocess.run(
        [str(a) for a in args],
        cwd=str(cwd or ROOT),
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        timeout=60,
    )


def fail(msg):
    raise AssertionError(msg)


def parse_json(proc, label):
    try:
        return json.loads(proc.stdout)
    except Exception as exc:
        fail(f"{label}: invalid JSON stdout ({exc}): {proc.stdout!r} "
             f"stderr={proc.stderr!r}")


def check_lint_clean(path):
    p1 = run([LANG, "lint", "--json", path])
    p2 = run([LANG, "lint", "--json", path])
    if p1.returncode != 0:
        fail(f"lint failed for {path}: rc={p1.returncode} "
             f"stdout={p1.stdout} stderr={p1.stderr}")
    doc = parse_json(p1, f"lint {path}")
    if doc.get("schema_version") != 1 or doc.get("diagnostics") != []:
        fail(f"lint not clean for {path}: {doc}")
    if p1.stdout != p2.stdout:
        fail(f"lint output nondeterministic for {path}")


def check_semantics_clean(path):
    p = run([LANG, "check", "--json", path])
    if p.returncode != 0:
        fail(f"check failed for {path}: rc={p.returncode} "
             f"stdout={p.stdout} stderr={p.stderr}")
    doc = parse_json(p, f"check {path}")
    if doc.get("schema_version") != 1 or not doc.get("ok"):
        fail(f"check not ok for {path}: {doc}")


def test_stability_metadata():
    stab_path = ROOT / "spec" / "stability.toml"
    if not stab_path.is_file():
        fail("missing spec/stability.toml")
    with stab_path.open("rb") as fh:
        meta = tomllib.load(fh)
    if meta.get("schema_version") != 1:
        fail("stability.toml schema_version must be 1")
    version = (ROOT / "VERSION").read_text(encoding="utf-8").strip()
    if meta.get("version") != version:
        fail(f"stability.toml version {meta.get('version')!r} != VERSION {version!r}")
    tiers = meta.get("tiers", [])
    names = [t.get("name") for t in tiers]
    for required in ("experimental", "preview", "stable", "deprecated"):
        if required not in names:
            fail(f"stability tiers missing {required!r}: {names}")
    if meta.get("current_tier") not in names:
        fail(f"current_tier {meta.get('current_tier')!r} not in tiers")
    dep = meta.get("deprecation", {})
    for key in ("minimum_releases", "minimum_days",
                "migration_required", "warning_code"):
        if key not in dep:
            fail(f"stability.toml deprecation missing {key!r}")
    if dep.get("warning_code") != "W0200":
        fail("deprecation warning code must be W0200")
    for doc in ("docs/migration.md", "docs/stability.md"):
        if not (ROOT / doc).is_file():
            fail(f"missing stability document {doc}")


def test_corpus():
    manifest = json.loads((CORPUS / "manifest.json").read_text(encoding="utf-8"))
    if manifest.get("schema_version") != 1:
        fail("compat manifest schema_version must be 1")

    for rel in manifest["positive"]:
        path = CORPUS / rel
        if not path.is_file():
            fail(f"missing positive fixture {rel}")
        check_semantics_clean(path)
        check_lint_clean(path)

    for case in manifest["negative"]:
        path = CORPUS / case["path"]
        if not path.is_file():
            fail(f"missing negative fixture {case['path']}")
        p1 = run([LANG, "lint", "--json", path])
        p2 = run([LANG, "lint", "--json", path])
        if p1.returncode != 1:
            fail(f"negative fixture {case['path']} expected lint exit 1, "
                 f"got {p1.returncode}: {p1.stdout} {p1.stderr}")
        doc = parse_json(p1, f"negative {case['path']}")
        codes = [d.get("code") for d in doc.get("diagnostics", [])]
        if case["code"] not in codes:
            fail(f"negative fixture {case['path']} missing {case['code']}: {codes}")
        if p1.stdout != p2.stdout:
            fail(f"negative lint output nondeterministic for {case['path']}")

    for case in manifest["migrations"]:
        with tempfile.TemporaryDirectory(prefix="lore-compat-") as td:
            work = Path(td)
            input_dir = CORPUS / case["input_dir"]
            expected_dir = CORPUS / case["expected_dir"]
            for name in case["files"]:
                src = input_dir / name
                if not src.is_file():
                    fail(f"missing migration input {case['input_dir']}/{name}")
                shutil.copyfile(src, work / name)
            before = {name: (work / name).read_bytes()
                      for name in case["files"]}
            targets = [work / name for name in case["check_files"]]
            check = run([LANG, "fix", "--check", "--rule", case["rule"], *targets])
            if check.returncode != 1:
                fail(f"migration {case['name']} --check expected 1, "
                     f"got {check.returncode}: {check.stdout} {check.stderr}")
            for name in case["files"]:
                if (work / name).read_bytes() != before[name]:
                    fail(f"migration {case['name']} --check modified {name}")
            applied = run([LANG, "fix", "--apply", "--rule", case["rule"],
                           *targets])
            if applied.returncode != 0:
                fail(f"migration {case['name']} apply failed rc="
                     f"{applied.returncode}: {applied.stdout} {applied.stderr}")
            for name in case["files"]:
                exp = expected_dir / name
                if not exp.is_file():
                    fail(f"missing migration expected {case['expected_dir']}/{name}")
                got = (work / name).read_bytes()
                if got != exp.read_bytes():
                    fail(f"migration {case['name']} mismatch for {name}:\n"
                         f"--- got ---\n{got.decode()}\n--- expected ---\n"
                         f"{exp.read_text(encoding='utf-8')}")
                if name in case["expected_unchanged"]:
                    if got != before[name]:
                        fail(f"migration {case['name']} unexpectedly changed {name}")
            for name in case["expected_changed"]:
                if (work / name).read_bytes() == before[name]:
                    fail(f"migration {case['name']} did not change {name}")
            for target in targets:
                again = run([LANG, "fix", "--check", "--rule", case["rule"],
                             target])
                if again.returncode != 0:
                    fail(f"migration {case['name']} not idempotent for {target}: "
                         f"rc={again.returncode} {again.stdout} {again.stderr}")
                check_lint_clean(target)
                check_semantics_clean(target)

    # Removed C backend is a loud usage error, never a silent fallback.
    removed = run([LANG, "build", "--backend=c",
                   CORPUS / "positive" / "current.lore", "-o",
                   Path(tempfile.gettempdir()) / "lore_compat_never_c"])
    if removed.returncode != 2:
        fail(f"removed --backend=c expected exit 2, got {removed.returncode}: "
             f"{removed.stdout} {removed.stderr}")
    if "unknown backend 'c'" not in removed.stderr:
        fail(f"removed --backend=c diagnostic changed: {removed.stderr!r}")


def main():
    if not LANG.is_file():
        fail(f"missing compiler binary {LANG}; run `make -s all` first")
    test_stability_metadata()
    test_corpus()
    print("compat tests: OK")


if __name__ == "__main__":
    try:
        main()
    except AssertionError as exc:
        print(f"compat tests: FAIL: {exc}", file=sys.stderr)
        raise SystemExit(1)
