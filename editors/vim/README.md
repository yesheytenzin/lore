# Lore for Vim / Neovim

1. Add `editors/vim` to your runtime path (it provides `ftdetect/lore.vim`,
   `ftplugin/lore.vim`, and `syntax/lore.vim`), or copy `lore.vim` into
   `ftplugin/` and `syntax/lore.vim` into `syntax/`:

   ```vim
   set runtimepath+=/path/to/lore/editors/vim
   filetype plugin indent on
   syntax on
   ```

2. Ensure `lore` is on `PATH`; `lore.vim` registers `lore lsp --stdio` for
   Neovim's `vim.lsp.start` and for vim-lsp.
3. Optional tree-sitter highlighting: point `nvim-treesitter` at
   `grammar/tree-sitter/` (the `queries/` directory provides
   `highlights.scm`, `locals.scm`, `folds.scm`, and `outline.scm`).

`syntax/lore.vim` highlights the current keywords (`const`, `loop`, `do`,
`drop`, `unchecked`, `match`, ...), built-in types (`f32`/`f64`, integer types,
concurrency handles), predeclared `Thread`/`buf`/`Option`/`Result` types,
attributes, labels, floating-point/integer literals, and bitwise/shift/
compound operators.

`lore lsp` delivers diagnostics, hover, definition/declaration, completion,
document/workspace symbols, formatting (respecting `lore.fmt.toml`), and
quick-fix code actions.
