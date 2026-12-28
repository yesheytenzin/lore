" Lore filetype detection (source-only minimal config).
augroup lore_ftdetect
  autocmd!
  autocmd BufRead,BufNewFile *.lore setfiletype lore
augroup END
