#!/usr/bin/env python3
"""Tests for the editors/tree-sitter-lang package (stdlib only)."""

import importlib.util
import json
import os
import re
import shutil
import subprocess
import sys
import unittest

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
SCRIPT = os.path.join(ROOT, "scripts", "check-tree-sitter.py")
GRAMMAR = os.path.join(ROOT, "editors", "tree-sitter-lang", "grammar.js")
PACKAGE = os.path.join(ROOT, "editors", "tree-sitter-lang")


def load_checker():
    spec = importlib.util.spec_from_file_location("check_tree_sitter", SCRIPT)
    mod = importlib.util.module_from_spec(spec)
    assert spec.loader is not None
    spec.loader.exec_module(mod)
    return mod


class TreeSitterPackageTests(unittest.TestCase):
    def test_validation_script_passes(self):
        res = subprocess.run(
            [sys.executable, SCRIPT, "--root", ROOT],
            capture_output=True,
            text=True,
        )
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
        self.assertIn("OK", res.stdout)
        self.assertIn("35 keywords matched", res.stdout)

    def test_reserved_keywords_match_lexer(self):
        checker = load_checker()
        lexer = checker.extract_lexer_keywords(ROOT)
        grammar = checker.read_text(GRAMMAR)
        grammar_keywords, grammar_body = checker.extract_grammar_keywords(grammar)
        self.assertEqual(len(lexer), 35)
        self.assertEqual(set(lexer), set(grammar_keywords))
        self.assertEqual(len(grammar_keywords), len(set(grammar_keywords)))
        for kw in lexer:
            self.assertRegex(grammar_body, r"""['"]%s['"]""" % kw)

    def test_grammar_js_parses(self):
        node = shutil.which("node")
        self.assertIsNotNone(node, "node is required to validate grammar JS (no skip policy)")
        res = subprocess.run(
            [node, "--check", GRAMMAR], capture_output=True, text=True
        )
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)

    def test_package_metadata_and_queries(self):
        with open(
            os.path.join(PACKAGE, "package.json"), encoding="utf-8"
        ) as fh:
            pkg = json.load(fh)
        self.assertEqual(pkg["name"], "tree-sitter-lang")
        self.assertEqual(pkg["version"], "0.0.1-scaffold")
        with open(
            os.path.join(PACKAGE, "tree-sitter.json"), encoding="utf-8"
        ) as fh:
            ts = json.load(fh)
        grammar = ts["grammars"][0]
        self.assertEqual(grammar["scope"], "source.lang")
        self.assertIn("lore", grammar["file-types"])
        for key in ("highlights", "locals", "outline"):
            path = os.path.join(PACKAGE, grammar[key])
            self.assertTrue(os.path.isfile(path), path)
        with open(
            os.path.join(PACKAGE, "queries", "highlights.scm"),
            encoding="utf-8",
        ) as fh:
            highlights = fh.read()
        for capture in (
            "@keyword",
            "@function",
            "@type",
            "@variable",
            "@string",
            "@number",
            "@comment",
        ):
            self.assertIn(capture, highlights)
        for name in ("locals.scm", "outline.scm"):
            with open(
                os.path.join(PACKAGE, "queries", name), encoding="utf-8"
            ) as fh:
                text = fh.read()
            self.assertTrue(text.strip(), name)

    def test_vscode_keywords_cover_lexer(self):
        checker = load_checker()
        lexer = set(checker.extract_lexer_keywords(ROOT))
        tm_path = os.path.join(
            PACKAGE, "editors", "vscode", "syntaxes", "lang.tmLanguage.json"
        )
        with open(tm_path, encoding="utf-8") as fh:
            tm = json.load(fh)
        covered = set()
        for pattern in tm["repository"]["keywords"]["patterns"]:
            match = pattern["match"]
            body = re.sub(r"^\\b\(|\)\\b$", "", match)
            covered.update(body.split("|"))
        self.assertEqual(covered, lexer)

    def test_editor_integration_files_exist(self):
        for rel in (
            "editors/neovim/lang.lua",
            "editors/vscode/package.json",
            "editors/vscode/language-configuration.json",
            "editors/vscode/syntaxes/lang.tmLanguage.json",
            "test/corpus/basic.txt",
        ):
            self.assertTrue(os.path.isfile(os.path.join(PACKAGE, rel)), rel)


if __name__ == "__main__":
    unittest.main()
