#ifndef LANG_FRONTEND_LEXER_H
#define LANG_FRONTEND_LEXER_H

#include "diag.h"

#include <stddef.h>
#include <stdint.h>

#define LANG_MAX_FILE_SIZE (256u * 1024u * 1024u)
#define LANG_MAX_TOKEN_LENGTH (64u * 1024u)
#define LANG_MAX_NESTING_DEPTH 512u
/* Interpolated string limits: `$"..."` nested inside holes, and holes per
 * literal (bounds the depth of the desugared concatenation chain). */
#define LANG_MAX_INTERP_DEPTH 16u
#define LANG_MAX_INTERP_HOLES 256u

typedef enum LangTokenKind {
  LANG_TOK_EOF = 0,
  LANG_TOK_IDENT,
  LANG_TOK_INT,
  LANG_TOK_FLOAT,
  LANG_TOK_STRING,

  /* Reserved keywords (spec/01-lexical.md §01.3, 35 keywords). Primitive
   * type names ("i32", "str", ...) are prelude type identifiers resolved by
   * the type checker; "needs", "requires", "ensures", "invariant", and
   * "decreases" remain contextual identifiers. */
  LANG_TOK_KW_FN,
  LANG_TOK_KW_STRUCT,
  LANG_TOK_KW_ENUM,
  LANG_TOK_KW_TRAIT,
  LANG_TOK_KW_IMPL,
  LANG_TOK_KW_TYPE,
  LANG_TOK_KW_CONST,
  LANG_TOK_KW_GLOBAL,
  LANG_TOK_KW_IMPORT,
  LANG_TOK_KW_PUB,
  LANG_TOK_KW_RETURN,
  LANG_TOK_KW_IF,
  LANG_TOK_KW_ELSE,
  LANG_TOK_KW_MATCH,
  LANG_TOK_KW_WHILE,
  LANG_TOK_KW_FOR,
  LANG_TOK_KW_LOOP,
  LANG_TOK_KW_BREAK,
  LANG_TOK_KW_CONTINUE,
  LANG_TOK_KW_DEFER,
  LANG_TOK_KW_ERRDEFER,
  LANG_TOK_KW_DROP,
  LANG_TOK_KW_UNCHECKED,
  LANG_TOK_KW_IN,
  LANG_TOK_KW_EXTERN,
  LANG_TOK_KW_TEST,
  LANG_TOK_KW_TRUE,
  LANG_TOK_KW_FALSE,
  LANG_TOK_KW_VIEW,
  LANG_TOK_KW_MUT,
  LANG_TOK_KW_MOVE,
  LANG_TOK_KW_LINEAR,
  LANG_TOK_KW_COPY,
  LANG_TOK_KW_AS,
  LANG_TOK_KW_WHERE,

  /* Punctuation and operators. */
  LANG_TOK_LPAREN,
  LANG_TOK_RPAREN,
  LANG_TOK_LBRACE,
  LANG_TOK_RBRACE,
  LANG_TOK_LBRACKET,
  LANG_TOK_RBRACKET,
  LANG_TOK_COMMA,
  LANG_TOK_SEMI,
  LANG_TOK_COLON,
  LANG_TOK_COLONCOLON,
  LANG_TOK_DOT,
  LANG_TOK_DOTDOT,
  LANG_TOK_ARROW,
  LANG_TOK_FATARROW,
  LANG_TOK_PLUS,
  LANG_TOK_MINUS,
  LANG_TOK_STAR,
  LANG_TOK_SLASH,
  LANG_TOK_PERCENT,
  LANG_TOK_AMP,
  LANG_TOK_AMPAMP,
  LANG_TOK_PIPE,
  LANG_TOK_PIPEPIPE,
  LANG_TOK_CARET,
  LANG_TOK_TILDE,
  LANG_TOK_BANG,
  LANG_TOK_LT,
  LANG_TOK_GT,
  LANG_TOK_LE,
  LANG_TOK_GE,
  LANG_TOK_EQEQ,
  LANG_TOK_NE,
  LANG_TOK_SHL,
  LANG_TOK_SHR,
  LANG_TOK_EQ,
  LANG_TOK_PLUSEQ,
  LANG_TOK_MINUSEQ,
  LANG_TOK_STAREQ,
  LANG_TOK_SLASHEQ,
  LANG_TOK_PERCENTEQ,
  LANG_TOK_QUESTION,
  LANG_TOK_QUESTIONQUESTION,
  LANG_TOK_AT,
  LANG_TOK_HASH
} LangTokenKind;

typedef enum LangIntSuffix {
  LANG_INT_SUFFIX_NONE = 0,
  LANG_INT_SUFFIX_I8,
  LANG_INT_SUFFIX_I16,
  LANG_INT_SUFFIX_I32,
  LANG_INT_SUFFIX_I64,
  LANG_INT_SUFFIX_U8,
  LANG_INT_SUFFIX_U16,
  LANG_INT_SUFFIX_U32,
  LANG_INT_SUFFIX_U64,
  LANG_INT_SUFFIX_ISIZE,
  LANG_INT_SUFFIX_USIZE
} LangIntSuffix;

typedef enum LangFloatSuffix {
  LANG_FLOAT_SUFFIX_NONE = 0,
  LANG_FLOAT_SUFFIX_F32,
  LANG_FLOAT_SUFFIX_F64
} LangFloatSuffix;

typedef struct LangToken {
  LangTokenKind kind;
  uint32_t line;
  uint32_t column;
  uint32_t end_line;
  uint32_t end_column;
  uint32_t offset;
  uint32_t length;
  uint64_t int_value; /* INT tokens only */
  LangIntSuffix int_suffix;
  LangFloatSuffix float_suffix;
  unsigned char is_byte_string;
  unsigned char is_interpolated; /* STRING tokens spelled `$"..."` */
} LangToken;

/* Lex the whole buffer. Produces a token array terminated by LANG_TOK_EOF.
 * Returns 0 on success, 1 on a diagnostic (stored in out_diag). Caller frees
 * *out_tokens with lang_tokens_free. */
int lang_lex_buffer(const char *src, size_t len, const char *path,
                    LangToken **out_tokens, size_t *out_count,
                    LangDiag *out_diag);

/* Lex one interpolation hole. `src[start]` is the opening '{' at line/column
 * inside an already lexed `$"..."` token and `limit` bounds the scan (the
 * offset of the closing quote). On success *out_end is the offset just past
 * the matching '}' and the hole's tokens (EOF-terminated, with spans relative
 * to the whole buffer) are returned; free them with lang_tokens_free. */
int lang_lex_interp_hole(const char *src, size_t start, size_t limit,
                         uint32_t line, uint32_t column, const char *path,
                         size_t *out_end, LangToken **out_tokens,
                         size_t *out_count, LangDiag *diag);

void lang_tokens_free(LangToken *tokens);
const char *lang_token_kind_name(LangTokenKind kind);
const char *lang_int_suffix_name(LangIntSuffix suffix);
const char *lang_float_suffix_name(LangFloatSuffix suffix);

#endif /* LANG_FRONTEND_LEXER_H */
