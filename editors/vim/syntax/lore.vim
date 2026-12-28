" Lore syntax highlighting (source-only minimal config).
if exists("b:current_syntax")
  finish
endif

syn case match

syn keyword loreKeyword import const struct enum extern if else while for loop do match return break continue spawn async scope select as mut requires ensures invariant decreases drop unchecked goto trait impl fn throw try catch pub
syn keyword loreType void bool i8 i32 i64 u8 u32 u64 f32 f64 str chan mutex atomic
syn keyword lorePredeclaredType Thread buf Option Result
syn keyword loreBoolean true false

syn match loreFloat "\<[0-9]\%(_\?[0-9]\)*\%(\.[0-9]\%(_\?[0-9]\)*\%([eE][+-]\?[0-9]\%(_\?[0-9]\)*\)\=\|[eE][+-]\?[0-9]\%(_\?[0-9]\)*\)\>"
syn match loreInteger "\<[0-9]\%(_\?[0-9]\)*\>"

syn match loreAttribute +@[A-Za-z_][A-Za-z0-9_]*+
syn match loreLabel +\<[A-Za-z_][A-Za-z0-9_]*\ze\s*:\s*\%(while\|for\|loop\|do\|goto\)\>+
syn match loreLabel +^\s*\zs[A-Za-z_][A-Za-z0-9_]*\ze\s*:+
syn match loreFunction +\<[A-Za-z_][A-Za-z0-9_]*\ze\s*(+
syn match loreOperator "<<=\|>>=\|->\|<<\|>>\|<=\|>=\|==\|!=\|&&\|||\|+=\|-=\|\*=\|/=\|%=\|&=\||=\|\^=\|=>\|[+\-*/%&|^~!<>=?:@]"

syn region loreString start=+"+ skip=+\\\\\|\\"+ end=+"+ contains=loreEscape
syn match loreEscape +\\[ntr\\"0]+ contained

syn keyword loreTodo TODO FIXME XXX contained
syn match loreLineComment +//.*$+ contains=loreTodo,@Spell
syn region loreBlockComment start=+/\*+ end=+\*/+ contains=loreTodo,@Spell

hi def link loreKeyword Keyword
hi def link loreType Type
hi def link lorePredeclaredType Type
hi def link loreBoolean Boolean
hi def link loreLineComment Comment
hi def link loreBlockComment Comment
hi def link loreTodo Todo
hi def link loreString String
hi def link loreEscape SpecialChar
hi def link loreFloat Float
hi def link loreInteger Number
hi def link loreAttribute PreProc
hi def link loreLabel Label
hi def link loreFunction Function
hi def link loreOperator Operator

let b:current_syntax = "lore"
