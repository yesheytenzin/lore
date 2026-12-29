/**
 * Tree-sitter grammar for Lang.
 *
 * Mirrors the 35 reserved keywords in src/frontend/lexer.c (kKeywords[]) and
 * the core surface syntax in grammar/grammar.ebnf. The keyword list below is
 * intentionally machine-checked against the lexer by
 * scripts/check-tree-sitter.py.
 */

const RESERVED_KEYWORDS = [
  'fn',
  'struct',
  'enum',
  'trait',
  'impl',
  'type',
  'const',
  'global',
  'import',
  'pub',
  'extern',
  'return',
  'if',
  'else',
  'match',
  'while',
  'for',
  'in',
  'loop',
  'break',
  'continue',
  'defer',
  'errdefer',
  'drop',
  'unchecked',
  'test',
  'true',
  'false',
  'view',
  'mut',
  'move',
  'linear',
  'copy',
  'as',
  'where',
];

const PREC = {
  assignment: 1,
  logical_or: 2,
  logical_and: 3,
  bit_or: 4,
  bit_xor: 5,
  bit_and: 6,
  equality: 7,
  comparison: 8,
  shift: 9,
  additive: 10,
  multiplicative: 11,
  unary: 12,
  cast: 13,
  postfix: 14,
  primary: 15,
};

const BINARY_OPERATORS = [
  ['||', PREC.logical_or],
  ['&&', PREC.logical_and],
  ['|', PREC.bit_or],
  ['^', PREC.bit_xor],
  ['&', PREC.bit_and],
  ['==', PREC.equality],
  ['!=', PREC.equality],
  ['<', PREC.comparison],
  ['<=', PREC.comparison],
  ['>', PREC.comparison],
  ['>=', PREC.comparison],
  ['<<', PREC.shift],
  ['>>', PREC.shift],
  ['+', PREC.additive],
  ['-', PREC.additive],
  ['*', PREC.multiplicative],
  ['/', PREC.multiplicative],
  ['%', PREC.multiplicative],
];

function commaSep1(rule) {
  return seq(rule, repeat(seq(',', rule)));
}

function commaSep(rule) {
  return optional(commaSep1(rule));
}

module.exports = grammar({
  name: 'lang',

  word: $ => $.identifier,

  extras: $ => [
    /\s/,
    $.line_comment,
    $.block_comment,
  ],

  conflicts: $ => [
    [$.type, $.expression],
    [$.unary_expression],
  ],

  rules: {
    source_file: $ => seq(
      repeat($.import_declaration),
      repeat($.item),
    ),

    import_declaration: $ => seq(
      'import',
      choice($.path, $.identifier),
      ';',
    ),

    path: $ => seq(
      $.identifier,
      repeat1(seq('::', $.identifier)),
    ),

    // ---- items ---------------------------------------------------------

    item: $ => seq(
      repeat(choice('pub', 'linear', 'copy')),
      choice(
        $.function_item,
        $.struct_item,
        $.enum_item,
        $.trait_item,
        $.impl_item,
        $.type_item,
        $.const_item,
        $.global_item,
        $.extern_item,
        $.drop_item,
        $.test_item,
      ),
    ),

    function_item: $ => seq(
      'fn',
      field('name', $.identifier),
      optional($.type_parameters),
      field('parameters', $.parameters),
      optional(seq('->', field('return_type', $.type))),
      optional($.needs_clause),
      repeat($.contract_clause),
      field('body', $.block),
    ),

    function_signature: $ => seq(
      'fn',
      field('name', $.identifier),
      optional($.type_parameters),
      field('parameters', $.parameters),
      optional(seq('->', field('return_type', $.type))),
      optional($.needs_clause),
      repeat($.contract_clause),
      ';',
    ),

    type_parameters: $ => seq(
      '[',
      commaSep1($.type_parameter),
      optional(','),
      ']',
    ),

    type_parameter: $ => seq(
      field('name', $.identifier),
      optional(seq(':', $._type_bound, repeat(seq('+', $._type_bound)))),
    ),

    _type_bound: $ => choice($.path, $.identifier),

    parameters: $ => seq(
      '(',
      commaSep($.parameter),
      optional(','),
      ')',
    ),

    parameter: $ => seq(
      optional(choice('mut', 'move')),
      field('name', $.identifier),
      ':',
      field('type', $.type),
    ),

    needs_clause: $ => seq(
      field('keyword', alias($._contextual_needs, $.needs_keyword)),
      '{',
      commaSep(choice($.path, $.identifier)),
      optional(','),
      '}',
    ),

    _contextual_needs: $ => token(prec(1, 'needs')),

    contract_clause: $ => seq(
      field('keyword', alias($.identifier, $.contract_keyword)),
      field('condition', $.expression),
    ),

    struct_item: $ => seq(
      'struct',
      field('name', $.identifier),
      optional($.type_parameters),
      '{',
      commaSep($.field_declaration),
      optional(','),
      '}',
    ),

    field_declaration: $ => seq(
      field('name', $.identifier),
      ':',
      field('type', $.type),
    ),

    enum_item: $ => seq(
      'enum',
      field('name', $.identifier),
      optional($.type_parameters),
      '{',
      repeat(seq($.enum_variant, optional(','))),
      '}',
    ),

    enum_variant: $ => seq(
      field('name', $.identifier),
      optional(seq(
        '(',
        commaSep($.type),
        optional(','),
        ')',
      )),
    ),

    trait_item: $ => seq(
      'trait',
      field('name', $.identifier),
      optional($.type_parameters),
      '{',
      repeat(seq(optional('pub'), $.function_signature)),
      '}',
    ),

    impl_item: $ => seq(
      'impl',
      optional($.type_parameters),
      field('trait', choice($.path, $.identifier)),
      'for',
      field('type', $.type),
      '{',
      repeat(seq(optional('pub'), $.function_item)),
      '}',
    ),

    type_item: $ => seq(
      'type',
      field('name', $.identifier),
      '=',
      field('type', $.type),
      optional(seq('where', field('condition', $.expression))),
      ';',
    ),

    const_item: $ => seq(
      'const',
      field('name', $.identifier),
      ':',
      field('type', $.type),
      '=',
      field('value', $.expression),
      ';',
    ),

    global_item: $ => seq(
      'global',
      field('name', $.identifier),
      ':',
      field('type', $.type),
      '=',
      field('value', $.expression),
      ';',
    ),

    extern_item: $ => seq(
      'extern',
      field('abi', $.string_literal),
      'fn',
      field('name', $.identifier),
      field('parameters', $.parameters),
      optional(seq('->', field('return_type', $.type))),
      ';',
    ),

    drop_item: $ => seq(
      'drop',
      field('type', $.type),
      field('body', $.block),
    ),

    test_item: $ => seq(
      'test',
      field('name', $.string_literal),
      optional(field('parameters', $.parameters)),
      field('body', $.block),
    ),

    // ---- types ---------------------------------------------------------

    type: $ => prec.left(seq(
      repeat(choice('linear', 'copy')),
      optional(seq('view', optional('mut'))),
      choice(
        $.function_type,
        $.pointer_type,
        seq('[', field('element', $.type), ']'),
        $.path,
        $.identifier,
      ),
      repeat($.type_suffix),
    )),

    pointer_type: $ => prec.left(seq(
      '*',
      optional('mut'),
      $.type,
    )),

    function_type: $ => seq(
      'fn',
      '(',
      commaSep($.type),
      optional(','),
      ')',
      optional(seq('->', field('return_type', $.type))),
    ),

    type_suffix: $ => choice(
      seq('[', ']'),
      seq('[', field('length', $.integer_literal), ']'),
      seq(
        '[',
        commaSep1($.type),
        optional(','),
        ']',
      ),
    ),

    // ---- statements ----------------------------------------------------

    block: $ => seq(
      '{',
      repeat($.statement),
      '}',
    ),

    statement: $ => choice(
      $.local_declaration,
      $.expression_statement,
      $.if_statement,
      $.match_statement,
      $.while_statement,
      $.for_statement,
      $.loop_statement,
      $.return_statement,
      $.break_statement,
      $.continue_statement,
      $.defer_statement,
      $.errdefer_statement,
      $.unchecked_statement,
    ),

    local_declaration: $ => seq(
      field('type', $.type),
      field('name', $.identifier),
      optional(seq('=', field('value', $.expression))),
      ';',
    ),

    expression_statement: $ => seq(
      $.expression,
      ';',
    ),

    if_statement: $ => prec.right(seq(
      'if',
      field('condition', $.expression),
      field('then', $.block),
      optional(seq('else', choice($.if_statement, $.block))),
    )),

    match_statement: $ => seq(
      'match',
      field('scrutinee', $.expression),
      '{',
      repeat($.match_arm),
      '}',
    ),

    match_arm: $ => seq(
      field('pattern', $.pattern),
      optional(seq('if', field('guard', $.expression))),
      '=>',
      field('value', $.expression),
      optional(','),
    ),

    pattern: $ => choice(
      $.wildcard_pattern,
      $.variant_pattern,
      $.identifier,
      $.integer_literal,
      $.string_literal,
      'true',
      'false',
    ),

    variant_pattern: $ => seq(
      $.path,
      optional(seq('(', optional($.pattern_list), ')')),
    ),

    pattern_list: $ => seq(
      $.pattern,
      repeat(seq(',', $.pattern)),
      optional(','),
    ),

    wildcard_pattern: $ => token(prec(1, '_')),

    while_statement: $ => seq(
      'while',
      field('condition', $.expression),
      field('body', $.block),
    ),

    for_statement: $ => seq(
      'for',
      field('variable', $.identifier),
      'in',
      field('iterable', $.expression),
      field('body', $.block),
    ),

    loop_statement: $ => seq(
      'loop',
      field('body', $.block),
    ),

    return_statement: $ => seq(
      'return',
      optional($.expression),
      ';',
    ),

    break_statement: $ => seq(
      'break',
      optional(field('label', $.identifier)),
      ';',
    ),

    continue_statement: $ => seq(
      'continue',
      optional(field('label', $.identifier)),
      ';',
    ),

    defer_statement: $ => seq(
      'defer',
      field('body', $.block),
    ),

    errdefer_statement: $ => seq(
      'errdefer',
      field('body', $.block),
    ),

    unchecked_statement: $ => seq(
      'unchecked',
      optional(field('reason', $.string_literal)),
      field('body', $.block),
    ),

    // ---- expressions ---------------------------------------------------

    expression: $ => choice(
      $.assignment_expression,
      $.binary_expression,
      $.cast_expression,
      $.unary_expression,
      $.call_expression,
      $.index_expression,
      $.field_expression,
      $.path,
      $.identifier,
      $.integer_literal,
      $.float_literal,
      $.string_literal,
      'true',
      'false',
      $.array_expression,
      $.parenthesized_expression,
      $.block,
    ),

    assignment_expression: $ => prec.right(
      PREC.assignment,
      seq(
        field('target', $.expression),
        '=',
        field('value', $.expression),
      ),
    ),

    binary_expression: $ => choice(
      ...BINARY_OPERATORS.map(([op, priority]) =>
        prec.left(
          priority,
          seq(
            field('left', $.expression),
            op,
            field('right', $.expression),
          ),
        ),
      ),
    ),

    cast_expression: $ => prec.left(
      PREC.cast,
      seq(
        field('value', $.expression),
        'as',
        field('type', $.type),
      ),
    ),

    unary_expression: $ => prec(
      PREC.unary,
      seq(
        choice('-', '!', '~', '&', seq('&', 'mut'), '*', 'mut', 'move'),
        field('operand', $.expression),
      ),
    ),

    call_expression: $ => prec(
      PREC.postfix,
      seq(
        field('function', $.expression),
        field('arguments', $.arguments),
      ),
    ),

    arguments: $ => seq(
      '(',
      commaSep($.expression),
      optional(','),
      ')',
    ),

    index_expression: $ => prec(
      PREC.postfix,
      seq(
        field('object', $.expression),
        '[',
        field('index', $.expression),
        ']',
      ),
    ),

    field_expression: $ => prec(
      PREC.postfix,
      seq(
        field('object', $.expression),
        '.',
        field('field', $.identifier),
      ),
    ),

    array_expression: $ => seq(
      '[',
      commaSep($.expression),
      optional(','),
      ']',
    ),

    parenthesized_expression: $ => seq(
      '(',
      field('expression', $.expression),
      ')',
    ),

    // ---- literals and lexical tokens -----------------------------------

    identifier: $ => /[A-Za-z_][A-Za-z0-9_]*/,

    integer_literal: $ => token(choice(
      /0[xX][0-9a-fA-F](?:_?[0-9a-fA-F])*(?:i8|i16|i32|i64|u8|u16|u32|u64|isize|usize)?/,
      /0[bB][01](?:_?[01])*(?:i8|i16|i32|i64|u8|u16|u32|u64|isize|usize)?/,
      /0[oO][0-7](?:_?[0-7])*(?:i8|i16|i32|i64|u8|u16|u32|u64|isize|usize)?/,
      /[0-9](?:_?[0-9])*(?:i8|i16|i32|i64|u8|u16|u32|u64|isize|usize)?/,
    )),

    float_literal: $ => token(choice(
      /[0-9](?:_?[0-9])*\.(?:[0-9](?:_?[0-9])*)(?:[eE][+-]?[0-9](?:_?[0-9])*)?(?:f32|f64)?/,
      /[0-9](?:_?[0-9])*[eE][+-]?[0-9](?:_?[0-9])*(?:f32|f64)?/,
    )),

    string_literal: $ => token(
      /b?"(?:[^"\\\n\r]|\\(?:\\|"|n|r|t|0|x[0-9a-fA-F]{2}|u\{[0-9a-fA-F]{1,6}\}))*"/,
    ),

    line_comment: $ => token(seq('//', /[^\n\r]*/)),

    // Nested block comments are accepted one level deep; the Lang lexer
    // allows arbitrary nesting up to its configured depth limit.
    block_comment: $ => token(seq(
      '/*',
      /(?:[^*]|\*+[^*/]|\/\*(?:[^*]|\*+[^*/])*\*+\/)*\*+\//,
    )),
  },
});
