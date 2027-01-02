#!/usr/bin/env python3
"""Enforce Lore strict-engineering policy.

Checks source/tests/scripts for forbidden placeholders, skipped-test APIs,
monkeypatch escapes, duplicate source files, proof placeholders, and the
tracked legacy skip-branch baseline. Used by `make strict-check` and the gate.
"""
from __future__ import annotations

import ast
import hashlib
import json
import os
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SCAN_DIRS = ("src", "stdlib", "bootstrap", "tests", "scripts", "benchmarks", "proofs/lean")
CODE_EXTS = {".c", ".h", ".py", ".sh", ".lore", ".lean", ".S", ".s"}
SKIP_EXTS = {".py"}
PLACEHOLDER_RE = re.compile(r"\b(TODO|FIXME|XXX|HACK|unimplemented!|todo!)\b")
LEAN_PLACEHOLDER_RE = re.compile(r"\b(sorry|admit|axiom)\b")
SKIP_PRINT_RE = re.compile(r"print\(\s*[\"'](?:skip|SKIP)")
BASELINE = ROOT / "scripts" / "strict-skip-baseline.json"


def rel(p: Path) -> str:
    return p.relative_to(ROOT).as_posix()


def walk_files() -> list[Path]:
    out: list[Path] = []
    for d in SCAN_DIRS:
        base = ROOT / d
        if not base.exists():
            continue
        for dirpath, dirnames, filenames in os.walk(base):
            dirnames[:] = sorted(
                x for x in dirnames
                if x != "__pycache__" and not (
                    Path(dirpath) == ROOT and
                    x in {"build", "dist", ".lang", ".lang-cache", ".git"}
                )
            )
            for name in sorted(filenames):
                p = Path(dirpath) / name
                if p.suffix in CODE_EXTS or name in {"Makefile"}:
                    out.append(p)
    return out


def full_name(node: ast.AST) -> str:
    if isinstance(node, ast.Name):
        return node.id
    if isinstance(node, ast.Attribute):
        base = full_name(node.value)
        return f"{base}.{node.attr}" if base else node.attr
    if isinstance(node, ast.Call):
        return full_name(node.func)
    return ""


class SkipVisitor(ast.NodeVisitor):
    def __init__(self, path: Path, violations: list[dict]):
        self.path = path
        self.violations = violations

    def add(self, msg: str, node: ast.AST) -> None:
        self.violations.append({
            "rule": "no_skip_or_monkeypatch",
            "file": rel(self.path),
            "line": getattr(node, "lineno", 0),
            "message": msg,
        })

    def visit_Import(self, node: ast.Import) -> None:
        for alias in node.names:
            if alias.name in {"unittest.mock", "mock"} or alias.name.startswith("unittest.mock."):
                self.add(f"forbidden monkeypatch import: {alias.name}", node)
            if alias.name == "pytest":
                self.add("pytest import is allowed, but skip/xfail/monkeypatch APIs are forbidden", node) if False else None
        self.generic_visit(node)

    def visit_ImportFrom(self, node: ast.ImportFrom) -> None:
        mod = node.module or ""
        if mod in {"unittest.mock", "mock"} or mod.startswith("unittest.mock."):
            self.add(f"forbidden monkeypatch import: {mod}", node)
        if mod == "pytest":
            for alias in node.names:
                if alias.name in {"skip", "xfail", "importorskip", "mark"}:
                    self.add(f"forbidden pytest API import: {alias.name}", node)
        self.generic_visit(node)

    def visit_ClassDef(self, node: ast.ClassDef) -> None:
        self._check_decorators(node.decorator_list)
        self.generic_visit(node)

    def visit_FunctionDef(self, node: ast.FunctionDef) -> None:
        self._check_decorators(node.decorator_list)
        self.generic_visit(node)

    def visit_AsyncFunctionDef(self, node: ast.AsyncFunctionDef) -> None:
        self._check_decorators(node.decorator_list)
        self.generic_visit(node)

    def _check_decorators(self, decorators: list[ast.expr]) -> None:
        for dec in decorators:
            name = full_name(dec)
            leaf = name.rsplit(".", 1)[-1]
            if leaf in {"skip", "skipIf", "skipUnless", "skipif", "skip_if",
                        "xfail", "expectedFailure", "expected_failure"} or leaf.startswith("skip"):
                self.add(f"forbidden skip/xfail decorator: {name}", dec)

    def visit_Call(self, node: ast.Call) -> None:
        name = full_name(node.func)
        leaf = name.rsplit(".", 1)[-1]
        if name in {"pytest.skip", "pytest.xfail", "pytest.importorskip",
                    "unittest.SkipTest", "self.skipTest", "skipTest"} or \
           leaf in {"skipTest", "skip_test"}:
            self.add(f"forbidden skip call: {name}", node)
        if name.startswith("monkeypatch.") or name == "monkeypatch":
            self.add(f"forbidden monkeypatch use: {name}", node)
        self.generic_visit(node)

    def visit_Raise(self, node: ast.Raise) -> None:
        name = full_name(node.exc) if node.exc is not None else ""
        if name.rsplit(".", 1)[-1] in {"SkipTest", "XFailed"}:
            self.add(f"forbidden skip exception: {name}", node)
        self.generic_visit(node)

    def visit_Assign(self, node: ast.Assign) -> None:
        for t in node.targets:
            if isinstance(t, ast.Subscript):
                base = full_name(t.value)
                if base == "sys.modules":
                    self.add("forbidden monkeypatch of sys.modules", node)
        self.generic_visit(node)


def main() -> int:
    violations: list[dict] = []
    files = walk_files()
    for p in files:
        try:
            text = p.read_text(encoding="utf-8", errors="replace")
        except OSError as exc:
            violations.append({"rule": "readable", "file": rel(p),
                               "line": 0, "message": f"cannot read: {exc}"})
            continue
        # Trim enforcement scripts that contain the forbidden-token patterns
        # as grep data rather than implementation.
        if p.name == "test_lean_interp.py":
            pass
        if p in {ROOT / "scripts/strict-check.py"}:
            continue
        for i, line in enumerate(text.splitlines(), 1):
            if p.suffix == ".lean":
                if LEAN_PLACEHOLDER_RE.search(line):
                    violations.append({"rule": "no_unproved_lean",
                                       "file": rel(p), "line": i,
                                       "message": "forbidden Lean proof placeholder (sorry/admit/axiom)"})
                continue
            # Shell proof-check scripts contain grep regexes for Lean tokens.
            if p.suffix == ".sh" and (p.name.startswith("test_") or p.name == "gate.sh"):
                continue
            m = PLACEHOLDER_RE.search(line)
            if m:
                violations.append({"rule": "no_placeholders",
                                   "file": rel(p), "line": i,
                                   "message": f"forbidden placeholder token {m.group(1)!r}"})
        if p.suffix == ".py":
            try:
                tree = ast.parse(text, filename=str(p))
            except SyntaxError as exc:
                violations.append({"rule": "python_syntax", "file": rel(p),
                                   "line": exc.lineno or 0,
                                   "message": f"syntax error: {exc.msg}"})
                continue
            SkipVisitor(p, violations).visit(tree)

    # Tracked legacy runtime skip-print baseline: no new skips, no stale entries.
    actual: dict[str, int] = {}
    for p in files:
        if p.suffix not in SKIP_EXTS:
            continue
        c = len(SKIP_PRINT_RE.findall(p.read_text(encoding="utf-8", errors="replace")))
        if c:
            actual[rel(p)] = c
    try:
        baseline = json.loads(BASELINE.read_text())["skip_print_counts"]
    except Exception as exc:
        violations.append({"rule": "skip_baseline", "file": rel(BASELINE),
                           "line": 0, "message": f"invalid baseline: {exc}"})
        baseline = {}
    for path in sorted(set(actual) | set(baseline)):
        a = actual.get(path, 0)
        b = int(baseline.get(path, 0))
        if a > b:
            violations.append({"rule": "no_new_skip", "file": path, "line": 0,
                               "message": f"new runtime skip branch ({a} > baseline {b}); make prerequisite mandatory instead"})
        elif a < b:
            violations.append({"rule": "stale_skip_baseline", "file": path,
                               "line": 0,
                               "message": f"baseline count {b} exceeds actual {a}; shrink scripts/strict-skip-baseline.json"})

    # Reuse/no-duplication: identical non-trivial source files are forbidden.
    hashes: dict[str, list[str]] = {}
    dup_roots = {"src", "stdlib", "scripts", "proofs/lean"}
    for p in files:
        if p.suffix not in CODE_EXTS or p.stat().st_size <= 200:
            continue
        if rel(p).split("/", 1)[0] not in dup_roots:
            continue
        h = hashlib.sha256(p.read_bytes()).hexdigest()
        hashes.setdefault(h, []).append(rel(p))
    for paths in hashes.values():
        if len(paths) > 1:
            violations.append({"rule": "no_duplicate_files", "file": paths[0],
                               "line": 0,
                               "message": "duplicate source files: " + ", ".join(paths)})

    # README language naming contract.
    readme = ROOT / "README.md"
    if readme.exists():
        txt = readme.read_text(encoding="utf-8", errors="replace")
        if not txt.startswith("# Lore\n"):
            violations.append({"rule": "readme_name", "file": "README.md",
                               "line": 1,
                               "message": "README must start with '# Lore'"})
        if re.search(r"\bLang\b", txt):
            violations.append({"rule": "readme_name", "file": "README.md",
                               "line": 0,
                               "message": "README prose must use Lore, not Lang (CLI command lang stays lowercase)"})

    if violations:
        for v in violations:
            loc = f"{v['file']}:{v['line']}" if v.get("line") else v["file"]
            print(f"strict-check: {loc}: [{v['rule']}] {v['message']}", file=sys.stderr)
        print(f"strict-check: FAILED ({len(violations)} violations)", file=sys.stderr)
        return 1
    print(f"strict-check: OK ({len(files)} files scanned; no placeholders, skips, duplicate sources, or forbidden patches)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
