#!/usr/bin/env python3
"""Validate spec/grammar/features/diagnostics/budgets lockstep.

Checks:
  1. Required files exist (VERSION, spec/, grammar, features, budgets).
  2. spec/diagnostics.md defines unique codes E####/R####/W####; [current]
     counts in budgets.toml match the registry exactly and stay <= [caps].
  3. Draft grammar productions stay <= caps.grammar_productions (skeleton
     counts as not-yet-frozen implemented surface = 0).
  4. spec/features.toml: every feature has an allowed status and references
     existing spec/grammar/test files (and sections exist in the spec file).
  5. Every diagnostic code in the registry is exercised by at least one
     test directive declared in spec/features.toml (conformance .lore fixture
     for source-triggerable codes, unit test file for internal-only/tool-only
     codes); directives only reference registered codes.

Exit 0 on success; prints a one-line summary. Exit 1 with reasons otherwise.
"""
from __future__ import annotations

import argparse
import os
import re
import sys
import tomllib

REQUIRED = [
    "VERSION",
    "grammar/grammar.ebnf",
    "spec/00-overview.md",
    "spec/01-lexical.md",
    "spec/02-grammar.md",
    "spec/03-types.md",
    "spec/diagnostics.md",
    "spec/features.toml",
    "spec/budgets.toml",
    "spec/version.md",
]

DIAG_RE = re.compile(r"^\|\s*`([ERW]\d{4})`\s*\|\s*`?([A-Za-z0-9_]+)`?\s*\|")
DIRECTIVE_RE = re.compile(
    r"//\s*(expect-error|expect-trap|expect-lint)\s*:\s*([ERW]\d{4})\b")
ANY_DIRECTIVE_RE = re.compile(
    r"//\s*expect(?:-exit)?\s*:|//\s*expect-(?:error|trap|lint)\s*:")
PROD_RE = re.compile(r"^([a-z_][a-z0-9_]*)\s*=")


def read_text(path: str) -> str:
  with open(path, encoding="utf-8") as fh:
    return fh.read()


def fail(errors: list[str], msg: str) -> None:
  errors.append(msg)


def section_exists(text: str, section: str) -> bool:
  if section == "diagnostics":
    return "diagnostics" in text.lower()
  return section in text


def main(argv: list[str]) -> int:
  ap = argparse.ArgumentParser()
  ap.add_argument("--root", default=os.path.dirname(
      os.path.dirname(os.path.abspath(__file__))))
  args = ap.parse_args(argv)
  root = os.path.abspath(args.root)
  errors: list[str] = []

  for rel in REQUIRED:
    if not os.path.isfile(os.path.join(root, rel)):
      fail(errors, f"missing required file: {rel}")

  if errors:
    for e in errors:
      print(f"spec-check: {e}", file=sys.stderr)
    return 1

  version = read_text(os.path.join(root, "VERSION")).strip()
  if not version:
    fail(errors, "VERSION is empty")

  # ---- budgets -----------------------------------------------------------
  with open(os.path.join(root, "spec/budgets.toml"), "rb") as fh:
    budgets = tomllib.load(fh)
  if budgets.get("schema_version") != 1:
    fail(errors, "budgets.toml schema_version must be 1")
  caps = budgets.get("caps", {})
  current = budgets.get("current", {})

  # ---- diagnostics registry ---------------------------------------------
  diag_path = os.path.join(root, "spec/diagnostics.md")
  diag_text = read_text(diag_path)
  codes: dict[str, str] = {}
  for line in diag_text.splitlines():
    m = DIAG_RE.match(line.strip())
    if m:
      code, name = m.group(1), m.group(2)
      if code in codes:
        fail(errors, f"duplicate diagnostic code {code} in diagnostics.md")
      codes[code] = name

  lexer_path = os.path.join(root, "src/frontend/lexer.c")
  keyword_count = 0
  if os.path.isfile(lexer_path):
    lexer_text = read_text(lexer_path)
    m = re.search(r"kKeywords\[\]\s*=\s*\{(.*?)\};", lexer_text, re.S)
    if m:
      keyword_count = len(re.findall(r'\{"[a-z0-9_]+"\s*,', m.group(1)))
  computed = {
      "compile_diagnostics": sum(1 for c in codes if c.startswith("E")),
      "runtime_traps": sum(1 for c in codes if c.startswith("R")),
      "lint_warnings": sum(1 for c in codes if c.startswith("W")),
      "keywords": keyword_count,
      "builtins": 0,
      "prelude_items": 0,
  }

  for key, cap in caps.items():
    if key not in current:
      fail(errors, f"budgets.current missing key '{key}'")
  for key, val in current.items():
    if key not in caps:
      fail(errors, f"budgets.current has unknown key '{key}'")
      continue
    if not isinstance(val, int) or val < 0:
      fail(errors, f"budgets.current.{key} must be a non-negative int")
      continue
    if val > caps[key]:
      fail(errors, f"budgets.current.{key}={val} exceeds caps.{key}={caps[key]}")
    if key in computed and computed[key] != val:
      fail(errors, f"budgets.current.{key}={val} but computed {computed[key]}")
  for key, val in computed.items():
    if val > caps.get(key, 0):
      fail(errors, f"computed {key}={val} exceeds caps.{key}={caps.get(key)}")

  # ---- grammar -----------------------------------------------------------
  grammar_rel = "grammar/grammar.ebnf"
  grammar_text = read_text(os.path.join(root, grammar_rel))
  draft_productions = 0
  for line in grammar_text.splitlines():
    s = line.strip()
    if not s or s.startswith("%") or s.startswith("(*"):
      continue
    if PROD_RE.match(line):
      draft_productions += 1
  if draft_productions == 0:
    fail(errors, "grammar.ebnf defines no productions")
  if draft_productions > caps.get("grammar_productions", 0):
    fail(errors, f"grammar has {draft_productions} draft productions, "
                 f"exceeds caps.grammar_productions={caps.get('grammar_productions')}")
  if current.get("grammar_productions", 0) != 0:
    fail(errors, "scaffold expects budgets.current.grammar_productions = 0 "
                 "(no frozen/implemented grammar yet)")

  # ---- features matrix ---------------------------------------------------
  with open(os.path.join(root, "spec/features.toml"), "rb") as fh:
    feat_doc = tomllib.load(fh)
  if feat_doc.get("schema_version") != 1:
    fail(errors, "features.toml schema_version must be 1")
  features = feat_doc.get("feature", [])
  if not features:
    fail(errors, "features.toml defines no features")
  seen_ids: set[str] = set()
  referenced_codes: set[str] = set()
  conformance_tests: list[str] = []

  for i, feat in enumerate(features):
    fid = feat.get("id", f"#{i}")
    for key in ("id", "status", "spec", "section", "grammar", "tests"):
      if key not in feat:
        fail(errors, f"feature {fid}: missing key '{key}'")
    if feat.get("status") not in ("accepted", "planned", "deferred"):
      fail(errors, f"feature {fid}: invalid status {feat.get('status')!r}")
    if fid in seen_ids:
      fail(errors, f"feature {fid}: duplicate id")
    seen_ids.add(fid)

    spec_rel = feat.get("spec", "")
    spec_path = os.path.join(root, spec_rel)
    if not os.path.isfile(spec_path):
      fail(errors, f"feature {fid}: spec file missing: {spec_rel}")
    else:
      text = read_text(spec_path)
      if not section_exists(text, feat.get("section", "")):
        fail(errors, f"feature {fid}: section {feat.get('section')!r} "
                     f"not found in {spec_rel}")

    gram_rel = feat.get("grammar", "")
    if not os.path.isfile(os.path.join(root, gram_rel)):
      fail(errors, f"feature {fid}: grammar file missing: {gram_rel}")

    tests = feat.get("tests", [])
    if feat.get("status") == "accepted" and not tests:
      fail(errors, f"feature {fid}: accepted feature has no tests")
    for t in tests:
      tp = os.path.join(root, t)
      if not os.path.isfile(tp):
        fail(errors, f"feature {fid}: test file missing: {t}")
        continue
      if t.endswith(".lore"):
        conformance_tests.append(t)
      content = read_text(tp)
      for line in content.splitlines():
        m = DIRECTIVE_RE.search(line)
        if m:
          code = m.group(2)
          referenced_codes.add(code)
          if code not in codes:
            fail(errors, f"{t}: directive references unregistered code {code}")

  # Every registered code must be exercised by a test directive declared in
  # features.toml (conformance fixture or unit test for internal/tool codes).
  min_tests = budgets.get("safety", {}).get("targets", {}).get(
      "min_tests_per_diagnostic", 1)
  if min_tests > 0:
    for code in sorted(codes):
      if code not in referenced_codes:
        fail(errors, f"diagnostic code {code} ({codes[code]}) has no "
                     f"covering test directive")

  if conformance_tests:
    # Every conformance .lore file must carry at least one directive.
    for t in sorted(set(conformance_tests)):
      content = read_text(os.path.join(root, t))
      if not any(ANY_DIRECTIVE_RE.search(line) for line in content.splitlines()):
        fail(errors, f"{t}: conformance test has no expect-* directive")

  if errors:
    for e in errors:
      print(f"spec-check: FAIL: {e}", file=sys.stderr)
    print(f"spec-check: FAILED ({len(errors)} errors)", file=sys.stderr)
    return 1

  print(f"spec-check: OK version={version} features={len(features)} "
        f"codes={len(codes)} (E{computed['compile_diagnostics']} "
        f"R{computed['runtime_traps']} W{computed['lint_warnings']}) "
        f"grammar_draft_productions={draft_productions}/"
        f"{caps.get('grammar_productions')} conformance_files="
        f"{len(set(conformance_tests))}")
  return 0


if __name__ == "__main__":
  raise SystemExit(main(sys.argv[1:]))
