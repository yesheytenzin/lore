; Lang syntax highlighting queries for tree-sitter.
; Compatible with Neovim's built-in tree-sitter highlighting and
; nvim-treesitter's query conventions.

; ---- Comments ----------------------------------------------------------

(line_comment) @comment
(block_comment) @comment
((line_comment) @comment.documentation
  (#match? @comment.documentation "^///"))

; ---- Literals ----------------------------------------------------------

(string_literal) @string
(integer_literal) @number
(float_literal) @number
["true" "false"] @constant.builtin

; ---- Keywords ----------------------------------------------------------

[
  "fn"
  "struct"
  "enum"
  "trait"
  "impl"
  "type"
  "const"
  "global"
  "import"
  "pub"
  "extern"
  "drop"
  "test"
  "as"
  "where"
] @keyword

[
  "if"
  "else"
  "match"
  "while"
  "for"
  "in"
  "loop"
  "break"
  "continue"
  "return"
] @keyword.control

["defer" "errdefer" "unchecked"] @keyword
["view" "mut" "move" "linear" "copy"] @storage.modifier

; Default identifier captures; more specific captures below take precedence.
(identifier) @variable
(path (identifier) @namespace)

; ---- Declarations and types -------------------------------------------

(function_item name: (identifier) @function)
(function_signature name: (identifier) @function)
(extern_item name: (identifier) @function)
(struct_item name: (identifier) @type)
(enum_item name: (identifier) @type)
(trait_item name: (identifier) @type)
(type_item name: (identifier) @type)
(type_parameter name: (identifier) @type.parameter)
(const_item name: (identifier) @constant)
(global_item name: (identifier) @variable.global)
(test_item name: (string_literal) @string.special)
(field_declaration name: (identifier) @property)
(enum_variant name: (identifier) @constructor)

; Type references, including qualified module paths.
(type (identifier) @type)
(type (path (identifier) @type))
((identifier) @type.builtin
  (#match? @type.builtin "^(void|bool|str|i8|i16|i32|i64|u8|u16|u32|u64|isize|usize|f32|f64)$"))

; ---- Variables and parameters -----------------------------------------

(parameter name: (identifier) @variable.parameter)
(local_declaration name: (identifier) @variable)
(for_statement variable: (identifier) @variable)
(impl_item trait: (identifier) @type)
(impl_item trait: (path (identifier) @type))

; Calls and method/field access.
(call_expression function: (expression (identifier) @function.call))
(call_expression function: (expression (path (identifier) @function.call)))
(call_expression function: (expression (field_expression field: (identifier) @function.method)))
(field_expression field: (identifier) @property)

; ---- Clause and pattern helpers ---------------------------------------

(needs_clause keyword: (needs_keyword) @keyword)
(contract_clause keyword: (contract_keyword) @keyword)
(wildcard_pattern) @variable.builtin

; ---- Operators and punctuation ----------------------------------------

[
  "+"
  "-"
  "*"
  "/"
  "%"
  "&"
  "|"
  "^"
  "<<"
  ">>"
  "=="
  "!="
  "<"
  "<="
  ">"
  ">="
  "&&"
  "||"
  "="
  "!"
  "~"
  "->"
  "=>"
] @operator

["(" ")" "[" "]" "{" "}"] @punctuation.bracket
[";" ":" "," "::" "."] @punctuation.delimiter
