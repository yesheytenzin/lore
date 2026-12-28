#!/usr/bin/env python3
"""Validate the editors/tree-sitter-lang package.

Checks:
  1. editors/tree-sitter-lang/grammar.js parses as JavaScript when `node` is
     available (`node --check`), and is skipped cleanly when node is absent.
  2. RESERVED_KEYWORDS in grammar.js exactly matches kKeywords[] in
     src/frontend/lexer.c (the 35 reserved Lang keywords), and every keyword
     appears as a literal in the grammar rules (not only in the metadata list).
  3. The package files exist: package.json, tree-sitter.json, grammar.js,
     queries/highlights.scm, queries/locals.scm, queries/outline.scm, and the
     JSON metadata parses.

Exit 0 on success; prints a one-line summary. Exit 1 with reasons otherwise.
"""
from __future__ import annotations

import argparse
import json
import os
import re
import shutil
import subprocess
import sys

REQUIRED_PACKAGE_FILES = [
    "editors/tree-sitter-lang/grammar.js",
    "editors/tree-sitter-lang/package.json",
    "editors/tree-sitter-lang/tree-sitter.json",
    "editors/tree-sitter-lang/queries/highlights.scm",
    "editors/tree-sitter-lang/queries/locals.scm",
    "editors/tree-sitter-lang/queries/outline.scm",
    "editors/tree-sitter-lang/README.md",
]

KEYWORDS_BLOCK_RE = re.compile(
    r"static\s+const\s+KeywordEntry\s+kKeywords\[\]\s*=\s*\{(.*?)\};",
    re.S,
)
LEXER_KEYWORD_RE = re.compile(r'\{\s*"([a-z0-9_]+)"\s*,\s*LANG_TOK_KW_[A-Z0-9_]+\s*\}')
GRAMMAR_KEYWORDS_RE = re.compile(
    r"const\s+RESERVED_KEYWORDS\s*=\s*\[(.*?)\];", re.S
)
JS_STRING_RE = re.compile(r"""['"]([^'"]+)['"]""")


def read_text(path: str) -> str:
    with open(path, encoding="utf-8") as fh:
        return fh.read()


def extract_lexer_keywords(root: str) -> list[str]:
    path = os.path.join(root, "src/frontend/lexer.c")
    if not os.path.isfile(path):
        raise ValueError(f"missing lexer source: {path}")
    text = read_text(path)
    block = KEYWORDS_BLOCK_RE.search(text)
    if not block:
        raise ValueError("kKeywords[] table not found in src/frontend/lexer.c")
    return LEXER_KEYWORD_RE.findall(block.group(1))


def extract_grammar_keywords(grammar: str) -> tuple[list[str], str]:
    """Return (RESERVED_KEYWORDS list, grammar text without that declaration)."""
    match = GRAMMAR_KEYWORDS_RE.search(grammar)
    if not match:
        raise ValueError("RESERVED_KEYWORDS array not found in grammar.js")
    keywords = JS_STRING_RE.findall(match.group(1))
    rest = grammar[:match.start()] + grammar[match.end():]
    return keywords, rest


def check_node_syntax(grammar_path: str, errors: list[str]) -> str:
    node = shutil.which("node")
    if node is None:
        return "node unavailable (syntax check skipped)"
    res = subprocess.run(
        [node, "--check", grammar_path],
        capture_output=True,
        text=True,
    )
    if res.returncode != 0:
        detail = (res.stderr or res.stdout).strip().splitlines()
        msg = detail[0] if detail else f"node --check exited {res.returncode}"
        errors.append(f"grammar.js failed JS parse: {msg}")
    return "node syntax check ok"


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument(
        "--root",
        default=os.path.dirname(os.path.dirname(os.path.abspath(__file__))),
    )
    args = parser.parse_args(argv)
    root = os.path.abspath(args.root)
    errors: list[str] = []

    for rel in REQUIRED_PACKAGE_FILES:
        if not os.path.isfile(os.path.join(root, rel)):
            errors.append(f"missing required file: {rel}")

    for rel in (
        "editors/tree-sitter-lang/package.json",
        "editors/tree-sitter-lang/tree-sitter.json",
    ):
        path = os.path.join(root, rel)
        if os.path.isfile(path):
            try:
                json.loads(read_text(path))
            except json.JSONDecodeError as exc:
                errors.append(f"{rel}: invalid JSON: {exc}")

    lexer_keywords: list[str] = []
    grammar_keywords: list[str] = []
    grammar_path = os.path.join(root, "editors/tree-sitter-lang/grammar.js")
    if os.path.isfile(grammar_path):
        try:
            lexer_keywords = extract_lexer_keywords(root)
        except ValueError as exc:
            errors.append(str(exc))
        try:
            grammar = read_text(grammar_path)
            grammar_keywords, grammar_body = extract_grammar_keywords(grammar)
            for kw in grammar_keywords:
                # Must be used in the rules, not just listed in metadata.
                if not re.search(r"""['"]%s['"]""" % re.escape(kw), grammar_body):
                    errors.append(
                        f"keyword {kw!r} is listed but unused in grammar rules"
                    )
        except ValueError as exc:
            errors.append(str(exc))

        if lexer_keywords:
            missing = sorted(set(lexer_keywords) - set(grammar_keywords))
            extra = sorted(set(grammar_keywords) - set(lexer_keywords))
            if missing:
                errors.append(
                    "grammar.js missing lexer keywords: " + ", ".join(missing)
                )
            if extra:
                errors.append(
                    "grammar.js reserves unknown keywords: " + ", ".join(extra)
                )
            if len(set(grammar_keywords)) != len(grammar_keywords):
                errors.append("grammar.js RESERVED_KEYWORDS has duplicates")

    node_status = "node unavailable (syntax check skipped)"
    if os.path.isfile(grammar_path):
        node_status = check_node_syntax(grammar_path, errors)

    if errors:
        for err in errors:
            print(f"check-tree-sitter: {err}", file=sys.stderr)
        return 1

    print(
        "check-tree-sitter: OK "
        f"({len(lexer_keywords)} keywords matched, {node_status})"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
