-- Minimal Neovim integration for the Lang Tree-sitter grammar.
--
-- 1. Build the parser from editors/tree-sitter-lang:
--      tree-sitter generate
--      tree-sitter build -o ~/.config/nvim/parser/lang.so
--    (or add editors/tree-sitter-lang to nvim-treesitter's parser configs).
-- 2. Put this file in ~/.config/nvim/after/ftdetect/lang.lua, or source it from
--    your init.lua.
-- 3. Symlink or copy editors/tree-sitter-lang/queries/*.scm into
--    ~/.config/nvim/queries/lang/ so highlights/locals/outline are used.
-- 4. Optional: vim.treesitter.start(0, "lang") on FileType, as below.

vim.filetype.add({
  extension = { lore = "lang" },
})

vim.api.nvim_create_autocmd("FileType", {
  pattern = "lang",
  callback = function(args)
    local ok = pcall(vim.treesitter.start, args.buf, "lang")
    if not ok then
      vim.notify("Lang tree-sitter parser not installed", vim.log.levels.WARN)
    end
  end,
})
