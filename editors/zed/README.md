# Lore for Zed

Use `extension.toml` and `languages/lore/config.toml` as a minimal Zed
extension scaffold (replace the repository URL with your checkout/remote).
Zed loads the tree-sitter grammar from `grammar/tree-sitter` (including the
current highlights/locals/folds/outline queries) and launches
`lore lsp --stdio` for diagnostics, hover, definitions, completion, symbols,
formatting (respecting `lore.fmt.toml`), and code actions. Ensure `lore` is
on `PATH` or use an absolute path in `[language_server.lore-lsp].command`.
