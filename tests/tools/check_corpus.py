#!/usr/bin/env python3
"""Validate tree-sitter grammar/queries/corpus and editor configs."""
from __future__ import annotations
import json
import pathlib
import re
import shutil
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parents[2]
TS = ROOT / "grammar/tree-sitter"
errors: list[str] = []


def req(path: pathlib.Path, needles: list[str] = ()) -> str:
    if not path.is_file():
        errors.append(f"missing {path.relative_to(ROOT)}")
        return ""
    text = path.read_text(encoding="utf-8", errors="replace")
    for n in needles:
        if n not in text:
            errors.append(f"{path.relative_to(ROOT)} missing {n!r}")
    return text


grammar = req(TS / "grammar.js", [
    "source_file", "import_decl", "generic_params", "type_args",
    "struct_decl", "enum_decl", "function_decl", "extern_decl",
    "for_stmt", "array_literal", "call_expr", "variant_expr",
    "struct_lit", "spawn_expr", "match_stmt", "match_expr",
    "match_expr_arm", "contract_clause", "loop_clause", "loop_stmt",
    "do_stmt", "loop_label", "const_decl", "drop_decl",
    "unchecked_stmt", "attribute", "postfix_expr", "float_literal",
    "defer_stmt", "string_literal", "interpolated_string",
    "interpolation", "format_spec", "goto_stmt", "labeled_stmt",
    "trait_decl", "impl_decl", "bound_list", "method_call", "line_comment",
    "function_type", "lambda_expr", "throw_stmt", "try_stmt",
    "assoc_type_decl", "assoc_type_binding",
])
for q in ("highlights.scm", "locals.scm", "folds.scm", "outline.scm"):
    qt = req(TS / "queries" / q, ["@"])
    if qt.count("(") != qt.count(")"):
        errors.append(f"queries/{q}: unbalanced parentheses")
highlights = (TS / "queries/highlights.scm").read_text(encoding="utf-8",
                                                      errors="replace")
for token in ("const", "loop", "do", "match", "unchecked", "drop",
              "goto", "@operator", "builtin_type"):
    if token not in highlights:
        errors.append(f"queries/highlights.scm missing {token!r}")
corpus = sorted((TS / "test/corpus").glob("*.txt"))
if len(corpus) < 2:
    errors.append("tree-sitter corpus needs at least basic.txt and m4.txt")
corpus_text = "\n".join(p.read_text(encoding="utf-8") for p in corpus)
for construct in ("import", "struct", "enum", "for (", "requires",
                  "[1, 2, 3]", "match", "const", "f32", "unchecked",
                  "drop", "match_expr", "loop_stmt", "do_stmt", "goto_stmt",
                  "labeled_stmt", "trait_decl", "impl_decl", "bound_list",
                  "method_call", "fn(", "throw", "try {", "catch (",
                  "type Item;", "type Item = i32;", "F[_]", "Self::Item",
                  "impl Box[i32]"):
    if construct not in corpus_text:
        errors.append(f"tree-sitter corpus missing construct {construct!r}")

# Editor configs must exist and wire `lore lsp` and tree-sitter/lore files.
editor_files = {
    "editors/README.md": ["lore lsp", "tree-sitter", "vim", "helix",
                          "vscode", "zed", "emacs", "lore.fmt.toml"],
    "editors/vim/lore.vim": ["'lore', 'lsp'", "lore", "syntax"],
    "editors/vim/ftdetect/lore.vim": ["setfiletype lore"],
    "editors/vim/ftplugin/lore.vim": ["lore.vim"],
    "editors/vim/syntax/lore.vim": ["const", "f32", "f64", "loop", "do",
                                     "match", "unchecked", "drop", "goto",
                                     "<<=", ">>=", "=>", "->", "fn",
                                     "throw", "try", "catch"],
    "editors/vim/README.md": ["lore lsp", "tree-sitter", "syntax/lore.vim"],
    "editors/helix/languages.toml": ["name = \"lore\"", "command = \"lore\"", "lsp"],
    "editors/helix/README.md": ["lore lsp", "tree-sitter"],
    "editors/vscode/package.json": ["lore", "lore", "language-server",
                                    "lore.serverPath"],
    "editors/vscode/README.md": ["lore lsp", "tree-sitter"],
    "editors/vscode/syntaxes/lore.tmLanguage.json": [
        "const", "f32", "f64", "loop", "do", "match", "unchecked", "drop",
        "goto", "<<=", ">>=", "=>", "->", "fn", "throw", "try", "catch",
    ],
    "editors/zed/extension.toml": ["lore"],
    "editors/zed/languages/lore/config.toml": ["command = \"lore\"", "lsp"],
    "editors/zed/README.md": ["lore lsp", "tree-sitter"],
    "editors/emacs/lore-mode.el": ["const", "f32", "f64", "loop", "do",
                                    "match", "unchecked", "drop", "goto",
                                    "<<=", ">>=", "=>", "->", "fn",
                                    "throw", "try", "catch", "lore lsp"],
    "editors/emacs/README.md": ["lore lsp", "Eglot", "lore.fmt.toml"],
}
for rel, needles in editor_files.items():
    req(ROOT / rel, needles)

# Editor JSON manifests/grammars must parse and expose the current surface.
for rel in ("editors/vscode/package.json",
            "editors/vscode/language-configuration.json",
            "editors/vscode/syntaxes/lore.tmLanguage.json"):
    p = ROOT / rel
    if not p.is_file():
        errors.append(f"missing {rel}")
        continue
    try:
        data = json.loads(p.read_text(encoding="utf-8"))
    except Exception as exc:
        errors.append(f"{rel}: invalid JSON: {exc}")
        continue
    if rel.endswith("lore.tmLanguage.json"):
        text = json.dumps(data)
        for token in ("const", "f32", "f64", "loop", "do", "match",
                      "unchecked", "drop", "goto", "<<=", ">>=", "=>"):
            if token not in text:
                errors.append(f"{rel}: grammar missing {token!r}")

# If the tree-sitter CLI is installed, generate in a temp copy and parse the
# corpus fixtures. Otherwise perform a Node syntax check if available, else
# rely on the structural checks above (documented skip policy).
node = shutil.which("node")
if node and grammar:
    r = subprocess.run([node, "--check", str(TS / "grammar.js")],
                       stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    if r.returncode != 0:
        errors.append(f"node --check grammar.js failed: {r.stderr.strip()}")
tree_sitter = shutil.which("tree-sitter")
if tree_sitter:
    import tempfile
    with tempfile.TemporaryDirectory(prefix="lore-ts-") as td:
        dst = pathlib.Path(td) / "ts"
        shutil.copytree(TS, dst)
        r = subprocess.run([tree_sitter, "generate"], cwd=dst,
                           stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                           text=True, timeout=120)
        if r.returncode != 0:
            errors.append(f"tree-sitter generate failed: {r.stderr.strip()[:300]}")
        else:
            parse_targets = [
                ROOT / "examples/tour/m4_tour.lore",
                ROOT / "examples/tour/m1_tour.lore",
                ROOT / "examples/tour/m3_tour.lore",
                ROOT / "examples/patterns/ffi.lore",
                ROOT / "tests/conformance/m4/generics_option_result.lore",
                ROOT / "tests/conformance/semantics/string_index.lore",
                ROOT / "tests/conformance/semantics/string_ordering.lore",
                ROOT / "tests/conformance/syntax/loop_stmt.lore",
                ROOT / "tests/conformance/syntax/do_while.lore",
                ROOT / "tests/conformance/safety/unchecked_block.lore",
                ROOT / "tests/conformance/m5/constants_basic.lore",
                ROOT / "tests/conformance/syntax/defer_stmt.lore",
                ROOT / "tests/conformance/contracts/for_continue_contracts.lore",
                ROOT / "tests/conformance/types/recursive_aggregates.lore",
                ROOT / "tests/conformance/types/recursive_generic.lore",
                ROOT / "tests/conformance/semantics/string_format_specifiers.lore",
                ROOT / "tests/conformance/semantics/goto_basic.lore",
                ROOT / "tests/conformance/semantics/goto_cleanup.lore",
                ROOT / "tests/conformance/semantics/traits_basic.lore",
                ROOT / "tests/conformance/semantics/associated_types.lore",
                ROOT / "tests/conformance/semantics/generic_traits.lore",
                ROOT / "tests/conformance/semantics/higher_kinded_generics.lore",
                ROOT / "tests/conformance/semantics/inherent_methods.lore",
                ROOT / "tests/conformance/semantics/associated_types_supertraits.lore",
                ROOT / "tests/conformance/semantics/higher_kinded_trait_params.lore",
                ROOT / "tests/conformance/memory/reference_storage.lore",
                ROOT / "tests/conformance/memory/reference_storage_move.lore",
                ROOT / "tests/conformance/errors/throw_try.lore",
                ROOT / "tests/conformance/m5/combinators.lore",
                ROOT / "tests/conformance/m5/function_values.lore",
                ROOT / "tests/conformance/errors/try_from_conversion.lore",
                ROOT / "tests/conformance/semantics/generic_traits.lore",
            ]
            for f in parse_targets:
                r = subprocess.run([tree_sitter, "parse", str(f)], cwd=dst,
                                   stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                   text=True, timeout=60)
                if r.returncode != 0 or "ERROR" in r.stdout or "MISSING" in r.stdout:
                    errors.append(f"tree-sitter parse failed for {f.relative_to(ROOT)}: {r.stdout[:300]}")
            r = subprocess.run([tree_sitter, "test"], cwd=dst,
                               stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                               text=True, timeout=60)
            if r.returncode != 0:
                errors.append(f"tree-sitter test failed: {(r.stdout + r.stderr)[:400]}")

if errors:
    for e in errors:
        print(f"corpus: FAIL: {e}", file=sys.stderr)
    sys.exit(1)
print("corpus: OK (tree-sitter grammar/queries/editors)")
