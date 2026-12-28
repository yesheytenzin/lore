# Lore editor integrations

These are minimal, source-only configurations wiring the Lore tree-sitter
grammar (`grammar/tree-sitter/`) for syntax highlighting/folding/outline and
the built-in language server (`lore lsp --stdio`) for diagnostics, hover,
definition, completion, symbols, formatting, and code actions. No editor
binaries or extension binaries are committed.

| Editor | Directory | Wiring |
|---|---|---|
| Vim / Neovim | `vim/` | `lore.vim` filetype/LSP wiring + `ftdetect`/`ftplugin` + `syntax/lore.vim` highlighting; Neovim `vim.lsp.start` / vim-lsp; tree-sitter highlight queries can be registered by nvim-treesitter |
| Helix | `helix/` | `languages.toml` language + `lore-lsp` server + local tree-sitter grammar source |
| VS Code | `vscode/` | extension manifest, language configuration, TextMate fallback grammar, `lore lsp` client |
| Zed | `zed/` | extension manifest + `languages/lore/config.toml` grammar and `lore lsp` server |
| Emacs | `emacs/` | `lore-mode.el` major mode (`font-lock`, indentation, C-style comments) + Eglot `lore lsp --stdio` setup |

The syntax packages track the current language surface: keywords (`const`,
`loop`, `do`, `drop`, `unchecked`, `match`, contracts, imports), built-in
types (`f32`/`f64`, integer types, concurrency handles), predeclared
`Thread`/`buf`/`Option`/`Result` types, bitwise/shift/compound operators,
match expressions/guards, loop and general labels, `goto`/`return`, attributes (`@repr(c)`), and comments.

## Formatter configuration

`lore fmt` and the LSP formatter discover the nearest ancestor
`lore.fmt.toml` from the source file (or current directory for stdin) and
respect its `line_width` setting. The canonical style (4-space indentation,
LF, comments, wrapping rules) stays fixed; the config only overrides the
default 100-column width. `lore fmt --config <path>`, `--no-config`, and
`--line-width=N` override discovery in that order (see
[`docs/reference/cli.md`](../docs/reference/cli.md)).

```toml
schema = 1
line_width = 100
```

## Common requirements

* `lore` must be on `PATH` (or change `command` to the absolute path of your
  `build/release/lore` binary).
* The server speaks JSON-RPC 2.0 over stdio with `Content-Length` framing and
  uses UTF-16 positions. Set `LORE_LSP_LOG=/tmp/lore-lsp.log` for debugging;
  the server never writes logs to stdout.
* For tree-sitter development, run the validator/smoke checker:
  `python3 tests/tools/check_corpus.py`. It uses the `tree-sitter` CLI when
  installed (generate + parse corpus in a temporary directory) and otherwise
  falls back to Node syntax/structural checks.
