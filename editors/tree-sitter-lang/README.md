# tree-sitter-lang

Self-contained Tree-sitter grammar and editor integration files for the Lang
programming language (`.lore` files).

The grammar mirrors the 35 reserved keywords in `src/frontend/lexer.c`
(`kKeywords[]`) and the core surface syntax in `grammar/grammar.ebnf`:
functions, parameters/type parameters, `needs` and contract clauses, structs,
enums, traits, impls, type aliases, constants/globals, extern declarations,
drop declarations, tests, statements, match arms, patterns, expressions,
calls/method calls, indexing, casts, strings, numbers, comments, views,
ownership modifiers, and raw pointer types.

## Layout

```
editors/tree-sitter-lang/
  grammar.js               Tree-sitter grammar (JS DSL)
  package.json             npm metadata + tree-sitter parser config
  tree-sitter.json         CLI metadata (scope source.lang, .lore files)
  queries/
    highlights.scm         syntax highlighting captures
    locals.scm             scope/definition/reference captures
    outline.scm            document symbol/outline captures
  editors/
    neovim/lang.lua        filetype registration + parser startup snippet
    vscode/                minimal VSCode language extension (TextMate)
  test/corpus/basic.txt    Tree-sitter corpus test
  src/                     generated parser.c/grammar.json/node-types.json
```

The parser under `src/` is generated from `grammar.js` with `tree-sitter
generate`. Regenerate it after editing `grammar.js`:

```sh
cd editors/tree-sitter-lang
tree-sitter generate
tree-sitter test
```

## Validation

From the repository root:

```sh
python3 scripts/check-tree-sitter.py --root .
python3 tests/editors/test_tree_sitter.py
```

The validator checks that `grammar.js` parses as JavaScript when `node` is
available, that `RESERVED_KEYWORDS` exactly matches `kKeywords[]` in
`src/frontend/lexer.c` (35 keywords), that every reserved keyword is used in
the grammar rules, and that the package metadata and query files exist. It is
also wired into `scripts/gate.sh` and `make python-tests`.

## Neovim

Neovim uses the Tree-sitter parser plus the query files in `queries/`.

1. Build the parser from this directory:

   ```sh
   tree-sitter generate
   tree-sitter build -o ~/.config/nvim/parser/lang.so
   ```

   Alternatively point `nvim-treesitter` at this directory as a custom parser
   named `lang`.

2. Copy or symlink the queries so Neovim finds them:

   ```sh
   mkdir -p ~/.config/nvim/queries/lang
   ln -sf "$PWD"/queries/*.scm ~/.config/nvim/queries/lang/
   ```

3. Put `editors/neovim/lang.lua` in `~/.config/nvim/after/ftdetect/lang.lua`
   (or source it from `init.lua`). It registers `.lore` as filetype `lang` and
   starts Tree-sitter highlighting when the parser is installed.

`queries/highlights.scm` uses standard capture names supported by Neovim's
built-in highlighter (`@keyword`, `@function`, `@type`, `@variable`,
`@property`, `@string`, `@number`, `@operator`, punctuation, etc.).
`queries/locals.scm` supports local variable resolution and
`queries/outline.scm` supports outline/aerial-style symbol views with `@item`
and `@name` captures.

## VSCode

`editors/vscode/` is a minimal language extension that highlights `.lore`
files without requiring a Tree-sitter parser build:

- `package.json` registers the `lang` language, `.lore` extension, and the
  TextMate grammar.
- `language-configuration.json` defines comments, brackets, and word pattern.
- `syntaxes/lang.tmLanguage.json` highlights the same 35 reserved keywords
  plus literals, comments, strings, numbers, types, functions, and operators.

To try it locally, copy or symlink `editors/vscode/` into
`~/.vscode/extensions/lang-lore-0.0.1-scaffold/` and reload VSCode, or package
it with `vsce`. For Tree-sitter-based highlighting, point a Tree-sitter
extension at this grammar and the `queries/` files.

## Notes and limitations

- `needs` and contract clause names (`requires`, `ensures`, `invariant`,
  `decreases`) are contextual in Lang. The grammar recognizes them in clause
  position while still allowing them as ordinary identifiers where the parser
  does.
- The grammar's block-comment pattern handles one level of Lang's nested
  `/* ... /* ... */ ... */` comments; deeply nested comments may need an
  external scanner.
- Generic call type arguments such as `id[i64](42)` parse as an index
  expression followed by a call. This keeps indexing (`arr[i]`) unambiguous in
  the editor grammar without changing highlighting of the call itself.
