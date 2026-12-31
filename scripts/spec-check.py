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
EBNF_TOKEN_RE = re.compile(
    r'\s*(?:(?P<string>"[^"\\]*(?:\\.[^"\\]*)*")'
    r'|(?P<ident>[A-Za-z_][A-Za-z0-9_]*)'
    r'|(?P<op>[=;,\|{}\[\]()?*+]))')
TOKEN_CLASSES = {"IDENT", "INT", "FLOAT", "STRING"}
CONTEXTUAL_KEYWORDS = {"needs", "provide", "requires", "ensures", "invariant",
                       "decreases", "use", "spawn", "scope"}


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
