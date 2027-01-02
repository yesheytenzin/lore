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

/* Cooperative cancellation callback: non-zero requests cancellation. */
typedef int (*LangCancelFn)(void *ud);

/* Same as lang_lex_buffer, polling `cancel` periodically. Returns 0 on
 * success, 1 on a diagnostic, and 2 when cancelled (with *out_cancelled set,
 * no diagnostic, and no output tokens). `cancel` may be NULL. */
int lang_lex_buffer_cancellable(const char *src, size_t len, const char *path,
                                LangToken **out_tokens, size_t *out_count,
                                LangDiag *out_diag,
                                LangCancelFn cancel, void *cancel_ud,
                                int *out_cancelled);

/* Lex one interpolation hole. `src[start]` is the opening '{' at line/column
 * inside an already lexed `$"..."` token and `limit` bounds the scan (the
 * offset of the closing quote). On success *out_end is the offset just past
 * the matching '}' and the hole's tokens (EOF-terminated, with spans relative
 * to the whole buffer) are returned; free them with lang_tokens_free. */
int lang_lex_interp_hole(const char *src, size_t start, size_t limit,
                         uint32_t line, uint32_t column, const char *path,
                         size_t *out_end, LangToken **out_tokens,
                         size_t *out_count, LangDiag *diag);

/* Deterministic scan-path selection for the lexer's ASCII whitespace,
 * identifier, decimal/hex/base digit, and line-comment fast paths.
 *
 * AUTO selects AVX2 when the x86-64 host reports support at runtime, SSE2 on
 * x86-64 builds, and the portable scalar path everywhere else. Explicit
 * selection is fail-loud: requesting an ISA the build/host cannot run returns
 * -1 and leaves the previous selection unchanged. Selection only changes how
 * bytes are classified, never token values, diagnostics, or spans. */
typedef enum LangLexIsa {
  LANG_LEX_ISA_AUTO = 0,
  LANG_LEX_ISA_SCALAR = 1,
  LANG_LEX_ISA_SSE2 = 2,
  LANG_LEX_ISA_AVX2 = 3
} LangLexIsa;

int lang_lex_set_isa(LangLexIsa isa);
/* Effective ISA for the next lex call (AUTO resolved to SCALAR/SSE2/AVX2). */
LangLexIsa lang_lex_active_isa(void);
const char *lang_lex_isa_name(LangLexIsa isa);

/* Cumulative lexer scan receipts. All counters are deterministic for a fixed
 * input/ISA sequence and thread-safe (atomic accumulation per buffer). */
typedef struct LangLexStats {
  uint64_t buffers;              /* top-level lang_lex_buffer calls */
  uint64_t input_bytes;          /* bytes supplied to those calls */
  uint64_t tokens;               /* push_token writes (incl. EOF, error prefixes) */
  uint64_t scan_bytes;           /* bytes consumed by accelerated scanners */
  uint64_t simd_bytes;           /* scan_bytes classified by SIMD vectors */
  uint64_t scalar_bytes;         /* scan_bytes classified by scalar loops */
  uint64_t ident_scan_bytes;     /* identifier body bytes */
  uint64_t number_scan_bytes;    /* integer/float digit-run bytes */
  uint64_t whitespace_scan_bytes;/* horizontal space/tab run bytes */
  uint64_t comment_scan_bytes;   /* line-comment ASCII run bytes */
  uint64_t simd_blocks_sse2;     /* full 16-byte SSE2 vector blocks */
  uint64_t simd_blocks_avx2;     /* full 32-byte AVX2 vector blocks */
} LangLexStats;

void lang_lex_stats(LangLexStats *out);
void lang_lex_stats_reset(void);

void lang_tokens_free(LangToken *tokens);
const char *lang_token_kind_name(LangTokenKind kind);
const char *lang_int_suffix_name(LangIntSuffix suffix);
const char *lang_float_suffix_name(LangFloatSuffix suffix);

#endif /* LANG_FRONTEND_LEXER_H */
