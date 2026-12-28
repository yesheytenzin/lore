" Lore filetype + LSP wiring for Vim/Neovim (source-only minimal config).
if exists("b:did_ftplugin")
  finish
endif
let b:did_ftplugin = 1

augroup lore_filetype
  autocmd!
  autocmd BufRead,BufNewFile *.lore setfiletype lore
augroup END

augroup lore_lsp
  autocmd!
  if has('nvim')
    autocmd FileType lore lua vim.lsp.start({
      \ name = 'lore',
      \ cmd = { 'lore', 'lsp', '--stdio' },
      \ root_dir = vim.fn.getcwd(),
      \ })
  else
    autocmd FileType lore if executable('lore')
      \ | call lsp#register_server({'name': 'lore', 'cmd': {server_info -> ['lore', 'lsp', '--stdio']}, 'allowlist': ['lore']})
      \ | endif
  endif
augroup END

setlocal commentstring=//\ %s
setlocal comments=sO:*\ -,mO:*\ \ ,exO:*/,s1:/*,mb:*,ex:*/,://
setlocal formatoptions-=t formatoptions+=croql
setlocal expandtab shiftwidth=4 tabstop=4

if has('syntax') && exists('g:syntax_on')
  setlocal syntax=lore
endif
