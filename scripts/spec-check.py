#!/usr/bin/env python3
"""Validate spec/grammar/features/diagnostics/budgets lockstep.

Checks:
  1. Required files exist (VERSION, spec/, grammar, features, budgets).
  2. spec/diagnostics.md defines unique codes E####/R####/W####; [current]
     counts in budgets.toml match the registry exactly and stay <= [caps].
     Keyword, builtin, prelude-item, and grammar production counts are derived
     from their source-of-truth tables/files (lexer.c, ir.c, stdlib/prelude.lore,
     grammar.ebnf) and must match [current] and stay <= [caps].
  3. grammar/grammar.ebnf is machine-validated as EBNF: well-formed balanced
     productions, no duplicate/undefined/unreachable productions, terminals
     agree with the lexer keyword/punctuation set, and every lexer keyword is
     wired into both grammar and parser.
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
import json
import os
import re
import subprocess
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
    "spec/rule-matrix.toml",
    "spec/doc-coverage.toml",
    "proofs/lean/proof-manifest.json",
    "spec/budgets.toml",
    "spec/version.md",
]

DIAG_RE = re.compile(r"^\|\s*`([ERW]\d{4})`\s*\|\s*`?([A-Za-z0-9_]+)`?\s*\|")
DIRECTIVE_RE = re.compile(
    r"//\s*(expect-error|expect-trap|expect-lint)\s*:\s*([ERW]\d{4})\b")
ANY_DIRECTIVE_RE = re.compile(
    r"//\s*expect(?:-exit)?\s*:|//\s*expect-(?:error|trap|lint)\s*:")
EXPECT_KIND_BY_PREFIX = {"E": "expect-error", "R": "expect-trap",
                           "W": "expect-lint"}
LEAN_STATUSES = {"proved", "partial", "model-only", "unmodeled",
                 "not-safety-relevant"}
RULE_KINDS = {"syntax", "typing", "ownership", "runtime", "safety",
              "concurrency", "contracts", "tooling"}
SAFETY_RULE_KINDS = {"ownership", "runtime", "safety", "concurrency",
                     "contracts"}
EBNF_TOKEN_RE = re.compile(
    r'\s*(?:(?P<string>"[^"\\]*(?:\\.[^"\\]*)*")'
    r'|(?P<ident>[A-Za-z_][A-Za-z0-9_]*)'
    r'|(?P<op>[=;,\|{}\[\]()?*+]))')
TOKEN_CLASSES = {"IDENT", "INT", "FLOAT", "STRING"}
CONTEXTUAL_KEYWORDS = {"needs", "provide", "requires", "ensures", "invariant",
                       "decreases", "use", "spawn", "scope", "after", "timer",
                       "service", "provider", "fails"}


def read_text(path: str) -> str:
  with open(path, encoding="utf-8") as fh:
    return fh.read()


def fail(errors: list[str], msg: str) -> None:
  errors.append(msg)


def section_exists(text: str, section: str) -> bool:
  if section == "diagnostics":
    return "diagnostics" in text.lower()
  return section in text


def lexer_keywords_and_punctuation(lexer_text: str) -> tuple[set[str], set[str]]:
  m = re.search(r"kKeywords\[\]\s*=\s*\{(.*?)\};", lexer_text, re.S)
  keywords = set(re.findall(r'\{"([a-z0-9_]+)"\s*,', m.group(1))) if m else set()
  punct: set[str] = set()
  two = re.search(r"two_char_kind\([^)]*\)\s*\{(.*?)\n\}",
                  lexer_text, re.S)
  if two:
    for a, b in re.findall(
        r"a\s*==\s*'(.?)'\s*&&\s*b\s*==\s*'(.?)'", two.group(1)):
      punct.add(a + b)
  one = re.search(r"one_char_kind\([^)]*\)\s*\{(.*?)\n\}",
                  lexer_text, re.S)
  if one:
    punct.update(re.findall(r"case\s+'(.?)'\s*:", one.group(1)))
  return keywords, punct


def tokenize_ebnf(text: str, errors: list[str]) -> list[tuple[str, str, int]]:
  tokens: list[tuple[str, str, int]] = []
  i = 0
  while i < len(text):
    m = EBNF_TOKEN_RE.match(text, i)
    if not m:
      if not text[i:].strip():
        break
      line = text.count("\n", 0, i) + 1
      fail(errors, f"grammar.ebnf:{line}: unexpected character {text[i]!r}")
      return tokens
    line = text.count("\n", 0, m.start()) + 1
    if m.group("string") is not None:
      raw = m.group("string")
      tokens.append(("string", raw[1:-1], line))
    elif m.group("ident") is not None:
      tokens.append(("ident", m.group("ident"), line))
    else:
      tokens.append(("op", m.group("op"), line))
    i = m.end()
  return tokens


def parse_grammar(text: str, errors: list[str]) -> tuple[
    dict[str, list[tuple[str, str, int]]], list[str]]:
  clean = re.sub(r"\(\*.*?\*\)", " ", text, flags=re.S)
  clean = re.sub(r"(?m)^\s*%.*$", "", clean)
  tokens = tokenize_ebnf(clean, errors)
  productions: dict[str, list[tuple[str, str, int]]] = {}
  order: list[str] = []
  i = 0
  while i < len(tokens):
    kind, val, line = tokens[i]
    if kind != "ident":
      fail(errors, f"grammar.ebnf:{line}: expected production name, "
                   f"found {val!r}")
      break
    name = val
    i += 1
    if i >= len(tokens) or tokens[i][:2] != ("op", "="):
      fail(errors, f"grammar.ebnf:{line}: expected '=' after production "
                   f"'{name}'")
      break
    i += 1
    rhs: list[tuple[str, str, int]] = []
    depth = 0
    terminated = False
    while i < len(tokens):
      k, v, ln = tokens[i]
      if k == "op" and v in "([{":
        depth += 1
      elif k == "op" and v in ")]}":
        depth -= 1
        if depth < 0:
          fail(errors, f"grammar.ebnf:{ln}: unbalanced '{v}' in '{name}'")
          depth = 0
      if k == "op" and v == ";" and depth == 0:
        i += 1
        terminated = True
        break
      rhs.append(tokens[i])
      i += 1
    if not terminated:
      fail(errors, f"grammar.ebnf:{line}: production '{name}' is missing "
                   f"terminating ';'")
    if depth != 0:
      fail(errors, f"grammar.ebnf:{line}: unbalanced delimiters in "
                   f"production '{name}'")
    if not rhs:
      fail(errors, f"grammar.ebnf:{line}: production '{name}' has an empty "
                   f"right-hand side")
    if name in productions:
      fail(errors, f"grammar.ebnf:{line}: duplicate production '{name}'")
    else:
      order.append(name)
    productions[name] = rhs
  return productions, order


def validate_grammar(productions: dict[str, list[tuple[str, str, int]]],
                     order: list[str], lexer_keywords: set[str],
                     lexer_punct: set[str], parser_text: str | None,
                     errors: list[str]) -> None:
  refs: set[str] = set()
  quoted: set[str] = set()
  token_classes: set[str] = set()
  for name in order:
    rhs = productions[name]
    stack: list[tuple[str, int]] = []
    prev: tuple[str, str] | None = None
    for kind, val, line in rhs:
      if kind == "op":
        if val in "([{":
          stack.append((val, line))
        elif val in ")]}":
          pairs = {")": "(", "]": "[", "}": "{"}
          if not stack or stack[-1][0] != pairs[val]:
            fail(errors, f"grammar.ebnf:{line}: mismatched '{val}' in '{name}'")
          else:
            stack.pop()
        if val in ",|":
          if prev is None or (prev[0] == "op" and prev[1] in ",|([{"):
            fail(errors, f"grammar.ebnf:{line}: empty alternative in '{name}'")
        elif val in ")]}":
          if prev is None or (prev[0] == "op" and prev[1] in ",|(["):
            fail(errors, f"grammar.ebnf:{line}: empty group in '{name}'")
        elif val in "?*+":
          if prev is None or (prev[0] == "op" and
                              prev[1] in ",|?*+([{"):
            fail(errors, f"grammar.ebnf:{line}: quantifier without operand "
                         f"in '{name}'")
        elif val not in "([{":
          fail(errors, f"grammar.ebnf:{line}: unexpected '{val}' in "
                       f"production '{name}'")
      elif kind == "ident":
        if val[0].isupper():
          token_classes.add(val)
        else:
          refs.add(val)
      elif kind == "string":
        quoted.add(val)
      prev = (kind, val)
    if stack:
      ln = stack[-1][1]
      fail(errors, f"grammar.ebnf:{ln}: unclosed delimiter in '{name}'")
    if prev is not None and prev[0] == "op" and prev[1] in ",|":
      fail(errors, f"grammar.ebnf:{name}: trailing '{prev[1]}'")

  if "file" not in productions:
    fail(errors, "grammar.ebnf: start production 'file' is missing")
  else:
    reachable = {"file"}
    todo = ["file"]
    while todo:
      cur = todo.pop()
      for kind, val, _ in productions.get(cur, []):
        if kind == "ident" and val and val[0].islower() and \
            val not in reachable:
          reachable.add(val)
          todo.append(val)
    for name in order:
      if name not in reachable:
        fail(errors, f"grammar.ebnf: production '{name}' is unreachable "
                     f"from 'file'")

  for ref in sorted(refs - set(productions)):
    fail(errors, f"grammar.ebnf: undefined production reference '{ref}'")
  for tok in sorted(token_classes - TOKEN_CLASSES):
    fail(errors, f"grammar.ebnf: unknown token class '{tok}'")

  grammar_keywords = {s for s in quoted
                      if re.fullmatch(r"[A-Za-z][A-Za-z0-9_]*", s)}
  for s in sorted(quoted):
    if re.fullmatch(r"[A-Za-z][A-Za-z0-9_]*", s):
      if s not in lexer_keywords and s not in CONTEXTUAL_KEYWORDS:
        fail(errors, f'grammar.ebnf: keyword terminal "{s}" is not a '
                     f"recognized keyword or contextual identifier")
    elif s == "_":
      continue
    elif lexer_punct and s not in lexer_punct:
      fail(errors, f'grammar.ebnf: terminal "{s}" is not a lexer token')
  for kw in sorted(lexer_keywords - grammar_keywords):
    fail(errors, f"grammar.ebnf: lexer keyword '{kw}' has no grammar "
                 f"terminal")

  if parser_text is not None:
    parser_keywords = {
        m.lower() for m in re.findall(r"LANG_TOK_KW_([A-Z0-9_]+)",
                                      parser_text)}
    for kw in sorted(lexer_keywords - parser_keywords):
      fail(errors, f"parser.c: lexer keyword '{kw}' is not handled by the "
                   f"parser")
    for kw in sorted(parser_keywords - lexer_keywords):
      fail(errors, f"parser.c: references keyword '{kw}' missing from lexer")
    for kw in sorted((grammar_keywords - lexer_keywords) &
                     CONTEXTUAL_KEYWORDS):
      if f'"{kw}"' not in parser_text:
        fail(errors, f"parser.c: contextual keyword '{kw}' from grammar is "
                     f"not handled by the parser")


def read_directives(path: str) -> list[tuple[str, str]]:
  text = read_text(path)
  out: list[tuple[str, str]] = []
  for line in text.splitlines():
    m = DIRECTIVE_RE.search(line)
    if m:
      out.append((m.group(1), m.group(2)))
  return out


def path_category(path: str) -> str:
  if path.startswith("tests/conformance/"):
    return "conformance"
  if path.startswith("tests/ownership/"):
    return "ownership"
  return "unit"


def validate_rule_matrix(root: str, features: list[dict],
                         codes: dict[str, str],
                         errors: list[str]) -> int:
  with open(os.path.join(root, "spec/rule-matrix.toml"), "rb") as fh:
    matrix = tomllib.load(fh)
  if matrix.get("schema_version") != 1:
    fail(errors, "rule-matrix.toml schema_version must be 1")
  with open(os.path.join(root, "proofs/lean/proof-manifest.json"),
            encoding="utf-8") as fh:
    manifest = json.load(fh)
  coverage_by_feature = {c.get("feature"): c for c in manifest.get("coverage", [])}
  theorem_names = {t.get("full_name") for t in manifest.get("theorems", [])}
  if not coverage_by_feature or not theorem_names:
    fail(errors, "proof-manifest.json has empty coverage or theorems")
  # Sanity-check manifest references point at existing Lean modules.
  for cov in manifest.get("coverage", []):
    for mod in cov.get("modules", []):
      if not os.path.isfile(os.path.join(root, "proofs/lean", f"{mod}.lean")):
        fail(errors, f"proof-manifest coverage {cov.get('feature')}: "
                     f"missing module {mod}")

  rules = matrix.get("rule", [])
  mfeatures = matrix.get("feature", [])
  mdiags = matrix.get("diagnostic", [])
  if not rules or not mfeatures or not mdiags:
    fail(errors, "rule-matrix.toml must define feature, diagnostic, and rule entries")
    return 0

  rule_by_id: dict[str, dict] = {}
  referenced_rule_ids: set[str] = set()
  referenced_files: set[str] = set()
  referenced_codes: set[str] = set()
  matrix_test_fields = ("parser_checker_tests", "conformance_fixtures",
                        "unit_tests")

  # ----- rules ------------------------------------------------------------
  for i, rule in enumerate(rules):
    rid = rule.get("id", f"rule#{i}")
    for key in ("id", "title", "kind", "spec", "section", "codes",
                "parser_checker_tests", "conformance_fixtures", "unit_tests",
                "lean_status", "lean_coverage", "lean_theorems"):
      if key not in rule:
        fail(errors, f"rule-matrix rule {rid}: missing key '{key}'")
    if rid in rule_by_id:
      fail(errors, f"rule-matrix rule {rid}: duplicate id")
    rule_by_id[rid] = rule
    if not rule.get("title"):
      fail(errors, f"rule-matrix rule {rid}: empty title")
    if rule.get("kind") not in RULE_KINDS:
      fail(errors, f"rule-matrix rule {rid}: invalid kind {rule.get('kind')!r}")
    spec_rel = rule.get("spec", "")
    spec_path = os.path.join(root, spec_rel)
    if not os.path.isfile(spec_path):
      fail(errors, f"rule-matrix rule {rid}: spec file missing: {spec_rel}")
    elif not section_exists(read_text(spec_path), rule.get("section", "")):
      fail(errors, f"rule-matrix rule {rid}: section "
                   f"{rule.get('section')!r} not found in {spec_rel}")
    rcodes = rule.get("codes", [])
    if not isinstance(rcodes, list):
      fail(errors, f"rule-matrix rule {rid}: codes must be a list")
      rcodes = []
    for code in rcodes:
      if code not in codes:
        fail(errors, f"rule-matrix rule {rid}: unknown diagnostic code {code}")
      referenced_codes.add(code)
    if len(rcodes) != len(set(rcodes)):
      fail(errors, f"rule-matrix rule {rid}: duplicate code in codes")
    tests_total = 0
    for key in matrix_test_fields:
      vals = rule.get(key, [])
      if not isinstance(vals, list):
        fail(errors, f"rule-matrix rule {rid}: {key} must be a list")
        continue
      tests_total += len(vals)
      for t in vals:
        if not os.path.isfile(os.path.join(root, t)):
          fail(errors, f"rule-matrix rule {rid}: test file missing: {t}")
        else:
          referenced_files.add(t)
    if tests_total == 0:
      fail(errors, f"rule-matrix rule {rid}: has no parser/checker, fixture, "
                   f"or unit test")
    lean_status = rule.get("lean_status")
    if lean_status not in LEAN_STATUSES:
      fail(errors, f"rule-matrix rule {rid}: invalid lean_status "
                   f"{lean_status!r}")
    if rule.get("kind") in SAFETY_RULE_KINDS and \
        lean_status == "not-safety-relevant":
      fail(errors, f"rule-matrix rule {rid}: safety-relevant rule must not be "
                   f"marked not-safety-relevant")
    covs = rule.get("lean_coverage", [])
    ths = rule.get("lean_theorems", [])
    if not isinstance(covs, list) or not isinstance(ths, list):
      fail(errors, f"rule-matrix rule {rid}: lean_coverage/lean_theorems "
                   f"must be lists")
      covs, ths = [], []
    if lean_status in ("proved", "partial", "model-only"):
      if not covs:
        fail(errors, f"rule-matrix rule {rid}: lean_status={lean_status} "
                     f"requires lean_coverage")
      if not ths:
        fail(errors, f"rule-matrix rule {rid}: lean_status={lean_status} "
                     f"requires lean_theorems")
    else:
      if covs or ths:
        fail(errors, f"rule-matrix rule {rid}: lean_status={lean_status} "
                     f"must not claim coverage/theorems")
    for cname in covs:
      if cname not in coverage_by_feature:
        fail(errors, f"rule-matrix rule {rid}: unknown/stale lean_coverage "
                     f"{cname!r}")
      else:
        cstat = coverage_by_feature[cname].get("status")
        if lean_status == "partial" and cstat != "partial":
          fail(errors, f"rule-matrix rule {rid}: lean_status=partial but "
                       f"coverage {cname!r} has status {cstat!r}")
        if lean_status == "proved" and cstat != "proved":
          fail(errors, f"rule-matrix rule {rid}: lean_status=proved but "
                       f"coverage {cname!r} has status {cstat!r}")
    for thm in ths:
      if thm not in theorem_names:
        fail(errors, f"rule-matrix rule {rid}: unknown/stale Lean theorem "
                     f"{thm!r}")
  if not rule_by_id:
    fail(errors, "rule-matrix.toml defines no rules")

  # ----- features ---------------------------------------------------------
  feat_by_id = {f.get("id"): f for f in features}
  seen_feature_ids: set[str] = set()
  for i, mf in enumerate(mfeatures):
    fid = mf.get("id", f"feature#{i}")
    for key in ("id", "spec", "section", "status", "rules",
                "parser_checker_tests", "conformance_fixtures", "unit_tests",
                "lean_status", "lean_coverage", "lean_theorems"):
      if key not in mf:
        fail(errors, f"rule-matrix feature {fid}: missing key '{key}'")
    if fid in seen_feature_ids:
      fail(errors, f"rule-matrix feature {fid}: duplicate id")
    seen_feature_ids.add(fid)
    src = feat_by_id.get(fid)
    if src is None:
      fail(errors, f"rule-matrix feature {fid}: unknown/stale id not in "
                   f"features.toml")
    else:
      for key in ("spec", "section", "status"):
        if mf.get(key) != src.get(key):
          fail(errors, f"rule-matrix feature {fid}: {key} does not match "
                       f"features.toml ({mf.get(key)!r} != {src.get(key)!r})")
    frules = mf.get("rules", [])
    if not isinstance(frules, list) or not frules:
      fail(errors, f"rule-matrix feature {fid}: rules must be a non-empty list")
      frules = []
    for rid in frules:
      if rid not in rule_by_id:
        fail(errors, f"rule-matrix feature {fid}: unknown rule {rid!r}")
      else:
        referenced_rule_ids.add(rid)
    tests_total = 0
    for key in matrix_test_fields:
      vals = mf.get(key, [])
      if not isinstance(vals, list):
        fail(errors, f"rule-matrix feature {fid}: {key} must be a list")
        continue
      tests_total += len(vals)
      for t in vals:
        if not os.path.isfile(os.path.join(root, t)):
          fail(errors, f"rule-matrix feature {fid}: test file missing: {t}")
        else:
          referenced_files.add(t)
    if tests_total == 0:
      fail(errors, f"rule-matrix feature {fid}: has no parser/checker, "
                   f"fixture, or unit test")
    if mf.get("lean_status") not in LEAN_STATUSES:
      fail(errors, f"rule-matrix feature {fid}: invalid lean_status "
                   f"{mf.get('lean_status')!r}")
    mf_cov = mf.get("lean_coverage", [])
    mf_th = mf.get("lean_theorems", [])
    if mf.get("lean_status") in ("proved", "partial", "model-only"):
      if not mf_cov or not mf_th:
        fail(errors, f"rule-matrix feature {fid}: Lean status requires "
                     f"coverage and theorems")
      for cname in mf_cov:
        if cname not in coverage_by_feature:
          fail(errors, f"rule-matrix feature {fid}: unknown/stale "
                       f"lean_coverage {cname!r}")
      for thm in mf_th:
        if thm not in theorem_names:
          fail(errors, f"rule-matrix feature {fid}: unknown/stale Lean "
                       f"theorem {thm!r}")
    elif mf_cov or mf_th:
      fail(errors, f"rule-matrix feature {fid}: non-Lean status must not "
                   f"claim coverage/theorems")
  for fid in sorted(set(feat_by_id) - seen_feature_ids):
    fail(errors, f"rule-matrix: feature {fid} from features.toml is missing")
  if seen_feature_ids != set(feat_by_id):
    # unknown ids were already reported per entry
    pass

  # ----- diagnostics ------------------------------------------------------
  seen_codes: set[str] = set()
  for i, md in enumerate(mdiags):
    code = md.get("code", f"diag#{i}")
    for key in ("code", "name", "kind", "spec", "section", "rule",
                "trigger_kind", "trigger", "parser_checker_tests",
                "conformance_fixtures", "unit_tests"):
      if key not in md:
        fail(errors, f"rule-matrix diagnostic {code}: missing key '{key}'")
    if code in seen_codes:
      fail(errors, f"rule-matrix diagnostic {code}: duplicate code")
    seen_codes.add(code)
    if code not in codes:
      fail(errors, f"rule-matrix diagnostic {code}: unknown/stale code not in "
                   f"diagnostics.md")
      continue
    if md.get("name") != codes[code]:
      fail(errors, f"rule-matrix diagnostic {code}: name {md.get('name')!r} "
                   f"does not match registry {codes[code]!r}")
    want_kind = {"E": "compile", "R": "runtime", "W": "lint"}[code[0]]
    if md.get("kind") != want_kind:
      fail(errors, f"rule-matrix diagnostic {code}: kind {md.get('kind')!r} "
                   f"must be {want_kind!r}")
    spec_rel = md.get("spec", "")
    spec_path = os.path.join(root, spec_rel)
    if not os.path.isfile(spec_path):
      fail(errors, f"rule-matrix diagnostic {code}: spec file missing: "
                   f"{spec_rel}")
    elif not section_exists(read_text(spec_path), md.get("section", "")):
      fail(errors, f"rule-matrix diagnostic {code}: section "
                   f"{md.get('section')!r} not found in {spec_rel}")
    rid = md.get("rule")
    if rid not in rule_by_id:
      fail(errors, f"rule-matrix diagnostic {code}: unknown rule {rid!r}")
    else:
      referenced_rule_ids.add(rid)
    trigger = md.get("trigger", "")
    trigger_path = os.path.join(root, trigger)
    if not os.path.isfile(trigger_path):
      fail(errors, f"rule-matrix diagnostic {code}: trigger test missing: "
                   f"{trigger}")
    else:
      kind_ok = {"conformance": "conformance",
                 "ownership": "ownership",
                 "unit": "unit"}.get(md.get("trigger_kind"))
      if kind_ok is None:
        fail(errors, f"rule-matrix diagnostic {code}: invalid trigger_kind "
                     f"{md.get('trigger_kind')!r}")
      elif path_category(trigger) != kind_ok:
        fail(errors, f"rule-matrix diagnostic {code}: trigger {trigger} "
                     f"does not match trigger_kind {kind_ok}")
      want_directive = EXPECT_KIND_BY_PREFIX[code[0]]
      dirs = read_directives(trigger)
      if not any(dk == want_directive and dc == code for dk, dc in dirs):
        fail(errors, f"rule-matrix diagnostic {code}: trigger {trigger} does "
                     f"not contain a matching // {want_directive}: {code} "
                     f"directive (untested/stale trigger)")
    tests_total = 0
    all_tests: list[str] = []
    for key in matrix_test_fields:
      vals = md.get(key, [])
      if not isinstance(vals, list):
        fail(errors, f"rule-matrix diagnostic {code}: {key} must be a list")
        continue
      tests_total += len(vals)
      all_tests.extend(vals)
      for t in vals:
        if not os.path.isfile(os.path.join(root, t)):
          fail(errors, f"rule-matrix diagnostic {code}: test file missing: "
                       f"{t}")
        else:
          referenced_files.add(t)
    if tests_total == 0:
      fail(errors, f"rule-matrix diagnostic {code}: has no trigger fixture/"
                   f"unit test")
    if trigger not in all_tests:
      fail(errors, f"rule-matrix diagnostic {code}: trigger {trigger} is not "
                   f"listed in its test arrays")
    want_directive = EXPECT_KIND_BY_PREFIX[code[0]]
    covered = False
    for t in all_tests:
      if not os.path.isfile(os.path.join(root, t)):
        continue
      if any(dk == want_directive and dc == code
             for dk, dc in read_directives(t)):
        covered = True
        break
    if not covered:
      fail(errors, f"rule-matrix diagnostic {code}: no listed fixture/unit "
                   f"test carries a matching {want_directive} directive")
  for code in sorted(set(codes) - seen_codes):
    fail(errors, f"rule-matrix: diagnostic {code} ({codes[code]}) is missing")
  for rid in sorted(set(rule_by_id) - referenced_rule_ids):
    fail(errors, f"rule-matrix rule {rid}: stale/unreferenced by any feature "
                 f"or diagnostic")
  for code in sorted(set(codes) - referenced_codes):
    fail(errors, f"rule-matrix: diagnostic {code} is not mapped by any rule")

  # ----- test-fixture coverage and stale markers --------------------------
  conformance_fixtures = []
  fixture_roots = ("tests/conformance", "tests/ownership")
  for base in fixture_roots:
    for dirpath, _dirnames, filenames in os.walk(os.path.join(root, base)):
      for name in sorted(filenames):
        if name.endswith(".lore"):
          rel = os.path.relpath(os.path.join(dirpath, name), root).replace(
              os.sep, "/")
          conformance_fixtures.append(rel)
  for rel in sorted(conformance_fixtures):
    if rel not in referenced_files:
      fail(errors, f"rule-matrix: fixture {rel} is not mapped to any "
                   f"feature/diagnostic/rule")
    base = os.path.basename(rel)
    dirs = read_directives(os.path.join(root, rel))
    text = read_text(os.path.join(root, rel))
    positive = re.search(r"//\s*expect-exit\s*:\s*0\b", text) is not None
    if base.startswith(("err_", "trap_", "lint_")) and not positive:
      want = ("expect-error" if base.startswith("err_")
              else "expect-trap" if base.startswith("trap_")
              else "expect-lint")
      if not any(dk == want for dk, _dc in dirs):
        fail(errors, f"{rel}: negative fixture lacks // {want}: directive")
    for dk, dc in dirs:
      if dc not in codes:
        fail(errors, f"{rel}: directive references unregistered code {dc}")
      want = EXPECT_KIND_BY_PREFIX[dc[0]]
      if dk != want:
        fail(errors, f"{rel}: directive {dk} does not match code {dc}")

  # Scan all test trees for directives: registered codes only and every
  # directive-bearing test is mapped in the matrix.
  scanned = 0
  for base in ("tests",):
    for dirpath, dirnames, filenames in os.walk(os.path.join(root, base)):
      dirnames[:] = sorted(d for d in dirnames if d != "__pycache__")
      for name in sorted(filenames):
        path = os.path.join(dirpath, name)
        if os.path.splitext(name)[1] not in (".lore", ".c", ".py", ".sh"):
          continue
        rel = os.path.relpath(path, root).replace(os.sep, "/")
        try:
          dirs = read_directives(path)
        except (OSError, UnicodeDecodeError):
          continue
        if not dirs:
          continue
        scanned += 1
        if rel not in referenced_files:
          fail(errors, f"rule-matrix: directive-bearing test {rel} is not "
                       f"mapped to any feature/diagnostic/rule")
        for dk, dc in dirs:
          if dc not in codes:
            fail(errors, f"{rel}: directive references unregistered code {dc}")
          want = EXPECT_KIND_BY_PREFIX[dc[0]]
          if dk != want:
            fail(errors, f"{rel}: directive {dk} does not match code {dc}")
  if scanned == 0:
    fail(errors, "rule-matrix: no directive-bearing tests found under tests/")
  return len(mfeatures) + len(mdiags) + len(rules)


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
  lexer_keywords: set[str] = set()
  lexer_punct: set[str] = set()
  if os.path.isfile(lexer_path):
    lexer_keywords, lexer_punct = lexer_keywords_and_punctuation(
        read_text(lexer_path))
    keyword_count = len(lexer_keywords)

  parser_path = os.path.join(root, "src/frontend/parser.c")
  parser_text = read_text(parser_path) if os.path.isfile(parser_path) else None

  # Builtins: count entries in the shared frontend builtin signature table
  # (fallback: legacy IR table if present).
  builtin_count = 0
  ast_path = os.path.join(root, "src/frontend/ast.c")
  if os.path.isfile(ast_path):
    ast_text = read_text(ast_path)
    m = re.search(r"k_builtin_fns\[\]\s*=\s*\{(.*?)\};", ast_text, re.S)
    if m:
      builtin_count = len(re.findall(
          r'\{\s*"[A-Za-z0-9_]+"\s*,', m.group(1)))
  if builtin_count == 0:
    ir_path = os.path.join(root, "src/ir/ir.c")
    if os.path.isfile(ir_path):
      ir_text = read_text(ir_path)
      m = re.search(r"k_builtins\[LIR_B_COUNT\]\s*=\s*\{(.*?)\};",
                    ir_text, re.S)
      if m:
        builtin_count = len(re.findall(
            r'\{\s*"[A-Za-z0-9_]+"\s*,', m.group(1)))

  # Prelude items: top-level public declarations in stdlib/prelude.lore.
  prelude_count = 0
  prelude_path = os.path.join(root, "stdlib/prelude.lore")
  if os.path.isfile(prelude_path):
    prelude_text = re.sub(r"/\*.*?\*/", " ", read_text(prelude_path),
                          flags=re.S)
    prelude_text = re.sub(r"//[^\n]*", "", prelude_text)
    prelude_count = len(re.findall(
        r"(?m)^\s*pub\s+(?:fn|struct|enum|trait|type|const|global|extern|"
        r"drop|test)\b", prelude_text))

  # ---- grammar -----------------------------------------------------------
  grammar_rel = "grammar/grammar.ebnf"
  grammar_text = read_text(os.path.join(root, grammar_rel))
  grammar_productions, grammar_order = parse_grammar(grammar_text, errors)
  validate_grammar(grammar_productions, grammar_order, lexer_keywords,
                   lexer_punct, parser_text, errors)
  draft_productions = len(grammar_productions)
  if draft_productions == 0:
    fail(errors, "grammar.ebnf defines no productions")

  computed = {
      "compile_diagnostics": sum(1 for c in codes if c.startswith("E")),
      "runtime_traps": sum(1 for c in codes if c.startswith("R")),
      "lint_warnings": sum(1 for c in codes if c.startswith("W")),
      "keywords": keyword_count,
      "builtins": builtin_count,
      "prelude_items": prelude_count,
      "grammar_productions": draft_productions,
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

  # ---- rule matrix ------------------------------------------------------
  matrix_entries = validate_rule_matrix(root, features, codes, errors)

  # ---- documentation coverage manifest --------------------------------
  cov_path = os.path.join(root, "spec/doc-coverage.toml")
  if os.path.isfile(cov_path):
    with open(cov_path, "rb") as fh:
      cov_doc = tomllib.load(fh)
    if cov_doc.get("schema_version") != 1:
      fail(errors, "doc-coverage.toml schema_version must be 1")
    feat_by_id = {f.get("id"): f for f in features}
    readme_path = os.path.join(root, "docs/README.md")
    indexed: set[str] = set()
    if os.path.isfile(readme_path):
      readme_text = read_text(readme_path)
      # Drop fenced code blocks and inline code before link extraction.
      cleaned_lines: list[str] = []
      in_fence = False
      for line in readme_text.splitlines():
        stripped = line.lstrip()
        if stripped.startswith("```") or stripped.startswith("~~~"):
          in_fence = not in_fence
          cleaned_lines.append("")
          continue
        if in_fence:
          cleaned_lines.append("")
        else:
          cleaned_lines.append(re.sub(r"`[^`]*`", "", line))
      cleaned = "\n".join(cleaned_lines)
      for m in re.finditer(r"\[[^\]]*\]\(([^)\s]+)(?:\s+\"[^\"]*\")?\)",
                           cleaned):
        target = m.group(1).split("#", 1)[0]
        if not target or target.startswith(("http://", "https://",
                                            "mailto:")):
          continue
        resolved = os.path.realpath(os.path.join(root, "docs", target))
        indexed.add(resolved)
    seen_cov: set[str] = set()
    doc_test_files: dict[str, str] = {}
    for i, cov in enumerate(cov_doc.get("feature", [])):
      fid = cov.get("id", f"#{i}")
      for key in ("id", "spec", "section", "docs", "example",
                  "example_kind"):
        if key not in cov:
          fail(errors, f"doc-coverage {fid}: missing key '{key}'")
      if fid in seen_cov:
        fail(errors, f"doc-coverage {fid}: duplicate id")
      seen_cov.add(fid)
      if fid not in feat_by_id:
        fail(errors, f"doc-coverage {fid}: stale id not in features.toml")
        continue
      feat = feat_by_id[fid]
      if cov.get("spec") != feat.get("spec") or \
          cov.get("section") != feat.get("section"):
        fail(errors, f"doc-coverage {fid}: spec/section does not match "
                     f"features.toml ({feat.get('spec')} {feat.get('section')})")
      docs_rel = cov.get("docs", "")
      docs_path = os.path.join(root, docs_rel)
      if not os.path.isfile(docs_path):
        fail(errors, f"doc-coverage {fid}: docs file missing: {docs_rel}")
      elif os.path.realpath(docs_path) not in indexed:
        fail(errors, f"doc-coverage {fid}: docs file {docs_rel} is not linked "
                     f"from docs/README.md")
      ex_rel = cov.get("example", "")
      ex_path = os.path.join(root, ex_rel)
      if not os.path.isfile(ex_path):
        fail(errors, f"doc-coverage {fid}: example missing: {ex_rel}")
        continue
      kind = cov.get("example_kind")
      if kind == "doc-test":
        if not ex_rel.endswith(".lore"):
          fail(errors, f"doc-coverage {fid}: doc-test example must be .lore: "
                       f"{ex_rel}")
          continue
        body = read_text(ex_path)
        if "```lang-doc-test" not in body and "```lore-doc-test" not in body:
          fail(errors, f"doc-coverage {fid}: doc-test example {ex_rel} has no "
                       f"lang-doc-test fence")
          continue
        doc_test_files[ex_rel] = fid
      elif kind == "test":
        pass
      else:
        fail(errors, f"doc-coverage {fid}: invalid example_kind {kind!r}")
    missing_cov = sorted(set(feat_by_id) - seen_cov)
    for fid in missing_cov:
      fail(errors, f"doc-coverage: feature {fid} has no coverage entry")
    for i, area in enumerate(cov_doc.get("area", [])):
      aid = area.get("id", f"#{i}")
      for key in ("id", "spec", "section", "docs", "example",
                  "example_kind"):
        if key not in area:
          fail(errors, f"doc-coverage area {aid}: missing key '{key}'")
      spec_path = os.path.join(root, area.get("spec", ""))
      if not os.path.isfile(spec_path) or not section_exists(
          read_text(spec_path), area.get("section", "")):
        fail(errors, f"doc-coverage area {aid}: spec section missing")
      docs_path = os.path.join(root, area.get("docs", ""))
      if not os.path.isfile(docs_path):
        fail(errors, f"doc-coverage area {aid}: docs file missing")
      elif os.path.realpath(docs_path) not in indexed:
        fail(errors, f"doc-coverage area {aid}: docs file is not indexed")
      ex_rel = area.get("example", "")
      ex_path = os.path.join(root, ex_rel)
      if not os.path.isfile(ex_path):
        fail(errors, f"doc-coverage area {aid}: example missing: {ex_rel}")
      elif area.get("example_kind") == "doc-test":
        body = read_text(ex_path)
        if "```lang-doc-test" not in body:
          fail(errors, f"doc-coverage area {aid}: doc-test fence missing")
        else:
          doc_test_files[ex_rel] = aid
      elif area.get("example_kind") != "test":
        fail(errors, f"doc-coverage area {aid}: invalid example_kind")
    # Validate docs index/links/references and execute doc-tested examples.
    lang_bin = os.path.join(root, "build", "lang")
    if os.path.isdir(os.path.join(root, "docs")):
      if not os.path.isfile(lang_bin) or not os.access(lang_bin, os.X_OK):
        fail(errors, "doc-coverage: build/lang is missing; run make first")
      else:
        proc = subprocess.run(
            [lang_bin, "doc", "--check", "docs", "--json"],
            cwd=root, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            timeout=60, check=False)
        try:
          out = json.loads(proc.stdout.decode("utf-8"))
        except Exception as exc:
          fail(errors, f"docs check emitted invalid JSON ({exc})")
        else:
          if (proc.returncode != 0 or out.get("ok") is not True or
              out.get("summary", {}).get("errors", 1) != 0):
            rules = sorted({d.get("rule", "?")
                            for d in out.get("diagnostics", [])})
            fail(errors, "docs freshness check failed: "
                         + (", ".join(rules) if rules else f"rc={proc.returncode}"))
    if doc_test_files:
      if not os.path.isfile(lang_bin) or not os.access(lang_bin, os.X_OK):
        fail(errors, "doc-coverage: build/lang is missing; run make first")
      else:
        for rel, owner in sorted(doc_test_files.items()):
          proc = subprocess.run(
              [lang_bin, "doc", "--test", rel, "--json"],
              cwd=root, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
              timeout=60, check=False)
          try:
            out = json.loads(proc.stdout.decode("utf-8"))
          except Exception as exc:
            fail(errors, f"doc-coverage {owner}: doc --test {rel} emitted "
                         f"invalid JSON ({exc})")
            continue
          summary = out.get("summary", {})
          if (proc.returncode != 0 or out.get("ok") is not True or
              summary.get("failed", 1) != 0 or
              summary.get("skipped", 1) != 0 or
              summary.get("passed", 0) < 1):
            fail(errors, f"doc-coverage {owner}: doc --test {rel} failed or "
                         f"did not execute an example: {out!r}")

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
        f"{len(set(conformance_tests))} rule_matrix_entries="
        f"{matrix_entries}")
  return 0


if __name__ == "__main__":
  raise SystemExit(main(sys.argv[1:]))
