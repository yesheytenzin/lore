#include "lexer.h"

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#if defined(__x86_64__) && defined(__SSE2__) && \
    (defined(__GNUC__) || defined(__clang__))
#define LANG_LEX_X86_64 1
#include <emmintrin.h>
#include <immintrin.h>
#endif

typedef struct LexerLocalStats {
  uint64_t buffers;
  uint64_t input_bytes;
  uint64_t tokens;
  uint64_t scan_bytes;
  uint64_t simd_bytes;
  uint64_t scalar_bytes;
  uint64_t ident_scan_bytes;
  uint64_t number_scan_bytes;
  uint64_t whitespace_scan_bytes;
  uint64_t comment_scan_bytes;
  uint64_t simd_blocks_sse2;
  uint64_t simd_blocks_avx2;
} LexerLocalStats;

typedef struct Lexer {
  const char *src;
  size_t len;
  size_t pos;
  uint32_t line;
  uint32_t column;
  const char *path;
  LangDiag *diag;
  LangToken *tokens;
  size_t count;
  size_t cap;
  LangLexIsa isa;
  LexerLocalStats stats;
  LangCancelFn cancel;
  void *cancel_ud;
  int cancelled;
} Lexer;

static _Atomic int g_lex_isa = LANG_LEX_ISA_AUTO;
static _Atomic int g_lex_avx2_probe = -1;
static _Atomic uint64_t g_lex_buffers;
static _Atomic uint64_t g_lex_input_bytes;
static _Atomic uint64_t g_lex_tokens;
static _Atomic uint64_t g_lex_scan_bytes;
static _Atomic uint64_t g_lex_simd_bytes;
static _Atomic uint64_t g_lex_scalar_bytes;
static _Atomic uint64_t g_lex_ident_scan_bytes;
static _Atomic uint64_t g_lex_number_scan_bytes;
static _Atomic uint64_t g_lex_whitespace_scan_bytes;
static _Atomic uint64_t g_lex_comment_scan_bytes;
static _Atomic uint64_t g_lex_blocks_sse2;
static _Atomic uint64_t g_lex_blocks_avx2;

#ifdef LANG_LEX_X86_64
static int lex_cpu_has_avx2(void) {
  int cached = atomic_load_explicit(&g_lex_avx2_probe, memory_order_acquire);
  if (cached >= 0) {
    return cached;
  }
  __builtin_cpu_init();
  int has = __builtin_cpu_supports("avx2") ? 1 : 0;
  atomic_store_explicit(&g_lex_avx2_probe, has, memory_order_release);
  return has;
}
#endif

static LangLexIsa lex_resolve_isa(int selected) {
#ifdef LANG_LEX_X86_64
  if (selected == LANG_LEX_ISA_SCALAR) {
    return LANG_LEX_ISA_SCALAR;
  }
  if (selected == LANG_LEX_ISA_SSE2) {
    return LANG_LEX_ISA_SSE2;
  }
  if (selected == LANG_LEX_ISA_AVX2) {
    return LANG_LEX_ISA_AVX2;
  }
  return lex_cpu_has_avx2() ? LANG_LEX_ISA_AVX2 : LANG_LEX_ISA_SSE2;
#else
  (void)selected;
  return LANG_LEX_ISA_SCALAR;
#endif
}

int lang_lex_set_isa(LangLexIsa isa) {
  if (isa != LANG_LEX_ISA_AUTO && isa != LANG_LEX_ISA_SCALAR &&
      isa != LANG_LEX_ISA_SSE2 && isa != LANG_LEX_ISA_AVX2) {
    return -1;
  }
#ifdef LANG_LEX_X86_64
  if (isa == LANG_LEX_ISA_AVX2 && !lex_cpu_has_avx2()) {
    return -1;
  }
#else
  if (isa == LANG_LEX_ISA_SSE2 || isa == LANG_LEX_ISA_AVX2) {
    return -1;
  }
#endif
  atomic_store_explicit(&g_lex_isa, (int)isa, memory_order_release);
  return 0;
}

LangLexIsa lang_lex_active_isa(void) {
  int selected = atomic_load_explicit(&g_lex_isa, memory_order_acquire);
  return lex_resolve_isa(selected);
}

const char *lang_lex_isa_name(LangLexIsa isa) {
  switch (isa) {
    case LANG_LEX_ISA_AUTO:
      return "auto";
    case LANG_LEX_ISA_SCALAR:
      return "scalar";
    case LANG_LEX_ISA_SSE2:
      return "sse2";
    case LANG_LEX_ISA_AVX2:
      return "avx2";
  }
  return "scalar";
}

void lang_lex_stats(LangLexStats *out) {
  if (out == NULL) {
    return;
  }
  memset(out, 0, sizeof(*out));
  out->buffers =
      atomic_load_explicit(&g_lex_buffers, memory_order_relaxed);
  out->input_bytes =
      atomic_load_explicit(&g_lex_input_bytes, memory_order_relaxed);
  out->tokens = atomic_load_explicit(&g_lex_tokens, memory_order_relaxed);
  out->scan_bytes =
      atomic_load_explicit(&g_lex_scan_bytes, memory_order_relaxed);
  out->simd_bytes =
      atomic_load_explicit(&g_lex_simd_bytes, memory_order_relaxed);
  out->scalar_bytes =
      atomic_load_explicit(&g_lex_scalar_bytes, memory_order_relaxed);
  out->ident_scan_bytes =
      atomic_load_explicit(&g_lex_ident_scan_bytes, memory_order_relaxed);
  out->number_scan_bytes =
      atomic_load_explicit(&g_lex_number_scan_bytes, memory_order_relaxed);
  out->whitespace_scan_bytes = atomic_load_explicit(
      &g_lex_whitespace_scan_bytes, memory_order_relaxed);
  out->comment_scan_bytes =
      atomic_load_explicit(&g_lex_comment_scan_bytes, memory_order_relaxed);
  out->simd_blocks_sse2 =
      atomic_load_explicit(&g_lex_blocks_sse2, memory_order_relaxed);
  out->simd_blocks_avx2 =
      atomic_load_explicit(&g_lex_blocks_avx2, memory_order_relaxed);
}

void lang_lex_stats_reset(void) {
  atomic_store_explicit(&g_lex_buffers, 0, memory_order_relaxed);
  atomic_store_explicit(&g_lex_input_bytes, 0, memory_order_relaxed);
  atomic_store_explicit(&g_lex_tokens, 0, memory_order_relaxed);
  atomic_store_explicit(&g_lex_scan_bytes, 0, memory_order_relaxed);
  atomic_store_explicit(&g_lex_simd_bytes, 0, memory_order_relaxed);
  atomic_store_explicit(&g_lex_scalar_bytes, 0, memory_order_relaxed);
  atomic_store_explicit(&g_lex_ident_scan_bytes, 0, memory_order_relaxed);
  atomic_store_explicit(&g_lex_number_scan_bytes, 0, memory_order_relaxed);
  atomic_store_explicit(&g_lex_whitespace_scan_bytes, 0,
                        memory_order_relaxed);
  atomic_store_explicit(&g_lex_comment_scan_bytes, 0, memory_order_relaxed);
  atomic_store_explicit(&g_lex_blocks_sse2, 0, memory_order_relaxed);
  atomic_store_explicit(&g_lex_blocks_avx2, 0, memory_order_relaxed);
}

/* Apply an optional LANG_LEX_ISA override (auto|scalar|sse2|avx2). Invalid
 * names and ISAs unavailable on this build/host fail closed (return -1) so
 * callers can report an explicit E0000 instead of silently falling back. */
static int lex_apply_env_isa(void) {
  const char *env = getenv("LANG_LEX_ISA");
  if (env == NULL || env[0] == '\0') {
    return 0;
  }
  LangLexIsa isa;
  if (strcmp(env, "auto") == 0) {
    isa = LANG_LEX_ISA_AUTO;
  } else if (strcmp(env, "scalar") == 0) {
    isa = LANG_LEX_ISA_SCALAR;
  } else if (strcmp(env, "sse2") == 0) {
    isa = LANG_LEX_ISA_SSE2;
  } else if (strcmp(env, "avx2") == 0) {
    isa = LANG_LEX_ISA_AVX2;
  } else {
    return -1;
  }
  return lang_lex_set_isa(isa) == 0 ? 0 : -1;
}

static void lex_stats_add(_Atomic uint64_t *dst, uint64_t value) {
  if (value != 0) {
    atomic_fetch_add_explicit(dst, value, memory_order_relaxed);
  }
}

static void lex_stats_commit(const Lexer *lx) {
  lex_stats_add(&g_lex_buffers, lx->stats.buffers);
  lex_stats_add(&g_lex_input_bytes, lx->stats.input_bytes);
  lex_stats_add(&g_lex_tokens, lx->stats.tokens);
  lex_stats_add(&g_lex_scan_bytes, lx->stats.scan_bytes);
  lex_stats_add(&g_lex_simd_bytes, lx->stats.simd_bytes);
  lex_stats_add(&g_lex_scalar_bytes, lx->stats.scalar_bytes);
  lex_stats_add(&g_lex_ident_scan_bytes, lx->stats.ident_scan_bytes);
  lex_stats_add(&g_lex_number_scan_bytes, lx->stats.number_scan_bytes);
  lex_stats_add(&g_lex_whitespace_scan_bytes, lx->stats.whitespace_scan_bytes);
  lex_stats_add(&g_lex_comment_scan_bytes, lx->stats.comment_scan_bytes);
  lex_stats_add(&g_lex_blocks_sse2, lx->stats.simd_blocks_sse2);
  lex_stats_add(&g_lex_blocks_avx2, lx->stats.simd_blocks_avx2);
}

typedef struct KeywordEntry {
  const char *name;
  LangTokenKind kind;
  unsigned char len;
} KeywordEntry;

static const KeywordEntry kKeywords[] = {
    {"as", LANG_TOK_KW_AS, 2u},
    {"break", LANG_TOK_KW_BREAK, 5u},
    {"const", LANG_TOK_KW_CONST, 5u},
    {"continue", LANG_TOK_KW_CONTINUE, 8u},
    {"copy", LANG_TOK_KW_COPY, 4u},
    {"defer", LANG_TOK_KW_DEFER, 5u},
    {"drop", LANG_TOK_KW_DROP, 4u},
    {"else", LANG_TOK_KW_ELSE, 4u},
    {"enum", LANG_TOK_KW_ENUM, 4u},
    {"errdefer", LANG_TOK_KW_ERRDEFER, 8u},
    {"extern", LANG_TOK_KW_EXTERN, 6u},
    {"false", LANG_TOK_KW_FALSE, 5u},
    {"fn", LANG_TOK_KW_FN, 2u},
    {"for", LANG_TOK_KW_FOR, 3u},
    {"global", LANG_TOK_KW_GLOBAL, 6u},
    {"if", LANG_TOK_KW_IF, 2u},
    {"impl", LANG_TOK_KW_IMPL, 4u},
    {"import", LANG_TOK_KW_IMPORT, 6u},
    {"in", LANG_TOK_KW_IN, 2u},
    {"linear", LANG_TOK_KW_LINEAR, 6u},
    {"loop", LANG_TOK_KW_LOOP, 4u},
    {"match", LANG_TOK_KW_MATCH, 5u},
    {"move", LANG_TOK_KW_MOVE, 4u},
    {"mut", LANG_TOK_KW_MUT, 3u},
    {"pub", LANG_TOK_KW_PUB, 3u},
    {"return", LANG_TOK_KW_RETURN, 6u},
    {"struct", LANG_TOK_KW_STRUCT, 6u},
    {"test", LANG_TOK_KW_TEST, 4u},
    {"trait", LANG_TOK_KW_TRAIT, 5u},
    {"true", LANG_TOK_KW_TRUE, 4u},
    {"type", LANG_TOK_KW_TYPE, 4u},
    {"unchecked", LANG_TOK_KW_UNCHECKED, 9u},
    {"view", LANG_TOK_KW_VIEW, 4u},
    {"where", LANG_TOK_KW_WHERE, 5u},
    {"while", LANG_TOK_KW_WHILE, 5u},
};

static int is_digit(unsigned char c) { return c >= '0' && c <= '9'; }

static int is_hex_digit(unsigned char c) {
  return is_digit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

static int is_ident_start(unsigned char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

static int is_ident_cont(unsigned char c) {
  return is_ident_start(c) || is_digit(c);
}

static uint64_t hex_value(unsigned char c) {
  if (c >= '0' && c <= '9') {
    return (uint64_t)(c - '0');
  }
  if (c >= 'a' && c <= 'f') {
    return (uint64_t)(c - 'a') + 10u;
  }
  return (uint64_t)(c - 'A') + 10u;
}

/* Returns 0 (failure) after storing the first diagnostic, matching the
 * lexer's 1 = success / 0 = failure convention. */
static int lex_diag_set(Lexer *lx, const char *code, LangSpan span,
                        const char *msg) {
  (void)lang_diag_set(lx->diag, code, lx->path, span, "%s", msg);
  return 0;
}

static LangSpan span_from(Lexer *lx, size_t start_pos, uint32_t start_line,
                          uint32_t start_col) {
  LangSpan span;
  span.line = start_line;
  span.column = start_col;
  span.offset = (uint32_t)start_pos;
  span.end_line = lx->line;
  span.end_column = lx->column;
  span.length = (uint32_t)(lx->pos - start_pos);
  if (span.length == 0) {
    span.end_line = start_line;
    span.end_column = start_col + 1u;
  }
  return span;
}

/* Consume one UTF-8 scalar or one normalized line break. Source is already
 * validated UTF-8, so a leading byte determines the scalar width. */
static void lex_advance(Lexer *lx) {
  if (lx->pos >= lx->len) {
    return;
  }
  unsigned char c = (unsigned char)lx->src[lx->pos];
  if (c == '\r') {
    lx->pos++;
    if (lx->pos < lx->len && lx->src[lx->pos] == '\n') {
      lx->pos++;
    }
    lx->line++;
    lx->column = 1;
    return;
  }
  if (c == '\n') {
    lx->pos++;
    lx->line++;
    lx->column = 1;
    return;
  }
  size_t width = 1;
  if ((c & 0xE0u) == 0xC0u) {
    width = 2;
  } else if ((c & 0xF0u) == 0xE0u) {
    width = 3;
  } else if ((c & 0xF8u) == 0xF0u) {
    width = 4;
  }
  if (lx->pos + width > lx->len) {
    width = lx->len - lx->pos;
  }
  lx->pos += width;
  lx->column++;
}

static int is_base_digit(unsigned char c, int base) {
  if (base == 16) {
    return is_hex_digit(c);
  }
  if (base == 10) {
    return is_digit(c);
  }
  if (base == 8) {
    return c >= '0' && c <= '7';
  }
  return c == '0' || c == '1';
}

/* ASCII fast-path scanners. Each prefix helper consumes only complete
 * SIMD-width blocks plus, at most, the leading matching bytes of the final
 * SIMD block; the caller finishes the remaining scalar bytes. All helpers are
 * byte-exact predicates: they never read past `n` bytes and never classify a
 * non-ASCII byte as whitespace, identifier, digit, or plain comment text. */
#ifdef LANG_LEX_X86_64
static __m128i lex_sse_range(__m128i v, unsigned char lo, unsigned char hi) {
  __m128i bias = _mm_sub_epi8(v, _mm_set1_epi8((char)lo));
  __m128i span = _mm_set1_epi8((char)(unsigned char)(hi - lo));
  return _mm_cmpeq_epi8(_mm_min_epu8(bias, span), bias);
}

static size_t lex_ident_prefix_sse2(const unsigned char *p, size_t n) {
  size_t i = 0;
  __m128i underscore = _mm_set1_epi8('_');
  while (n - i >= 16u) {
    __m128i v = _mm_loadu_si128(
        (const __m128i *)(const void *)(p + i));
    __m128i m = _mm_or_si128(
        _mm_or_si128(lex_sse_range(v, 'a', 'z'),
                     lex_sse_range(v, 'A', 'Z')),
        _mm_or_si128(lex_sse_range(v, '0', '9'),
                     _mm_cmpeq_epi8(v, underscore)));
    unsigned mask = (unsigned)_mm_movemask_epi8(m) & 0xFFFFu;
    if (mask == 0xFFFFu) {
      i += 16u;
      continue;
    }
    i += (size_t)__builtin_ctz((~mask) & 0xFFFFu);
    return i;
  }
  return i;
}

static size_t lex_hspace_prefix_sse2(const unsigned char *p, size_t n) {
  size_t i = 0;
  __m128i space = _mm_set1_epi8(' ');
  __m128i tab = _mm_set1_epi8('\t');
  while (n - i >= 16u) {
    __m128i v = _mm_loadu_si128(
        (const __m128i *)(const void *)(p + i));
    __m128i m = _mm_or_si128(_mm_cmpeq_epi8(v, space),
                             _mm_cmpeq_epi8(v, tab));
    unsigned mask = (unsigned)_mm_movemask_epi8(m) & 0xFFFFu;
    if (mask == 0xFFFFu) {
      i += 16u;
      continue;
    }
    i += (size_t)__builtin_ctz((~mask) & 0xFFFFu);
    return i;
  }
  return i;
}

static size_t lex_line_ascii_prefix_sse2(const unsigned char *p, size_t n) {
  size_t i = 0;
  __m128i cr = _mm_set1_epi8('\r');
  __m128i lf = _mm_set1_epi8('\n');
  while (n - i >= 16u) {
    __m128i v = _mm_loadu_si128(
        (const __m128i *)(const void *)(p + i));
    unsigned bad = (unsigned)_mm_movemask_epi8(v) |
                   ((unsigned)_mm_movemask_epi8(_mm_cmpeq_epi8(v, cr)) &
                    0xFFFFu) |
                   ((unsigned)_mm_movemask_epi8(_mm_cmpeq_epi8(v, lf)) &
                    0xFFFFu);
    bad &= 0xFFFFu;
    if (bad == 0u) {
      i += 16u;
      continue;
    }
    i += (size_t)__builtin_ctz(bad);
    return i;
  }
  return i;
}

static size_t lex_digits_prefix_sse2(const unsigned char *p, size_t n,
                                     int base) {
  size_t i = 0;
  while (n - i >= 16u) {
    __m128i v = _mm_loadu_si128(
        (const __m128i *)(const void *)(p + i));
    __m128i m;
    if (base == 16) {
      m = _mm_or_si128(
          _mm_or_si128(lex_sse_range(v, '0', '9'),
                       lex_sse_range(v, 'a', 'f')),
          lex_sse_range(v, 'A', 'F'));
    } else {
      m = lex_sse_range(v, '0', (unsigned char)('0' + base - 1));
    }
    unsigned mask = (unsigned)_mm_movemask_epi8(m) & 0xFFFFu;
    if (mask == 0xFFFFu) {
      i += 16u;
      continue;
    }
    i += (size_t)__builtin_ctz((~mask) & 0xFFFFu);
    return i;
  }
  return i;
}

__attribute__((target("avx2")))
static __m256i lex_avx_range(__m256i v, unsigned char lo,
                             unsigned char hi) {
  __m256i bias = _mm256_sub_epi8(v, _mm256_set1_epi8((char)lo));
  __m256i span = _mm256_set1_epi8((char)(unsigned char)(hi - lo));
  return _mm256_cmpeq_epi8(_mm256_min_epu8(bias, span), bias);
}

__attribute__((target("avx2")))
static size_t lex_ident_prefix_avx2(const unsigned char *p, size_t n) {
  size_t i = 0;
  __m256i underscore = _mm256_set1_epi8('_');
  while (n - i >= 32u) {
    __m256i v = _mm256_loadu_si256(
        (const __m256i *)(const void *)(p + i));
    __m256i m = _mm256_or_si256(
        _mm256_or_si256(lex_avx_range(v, 'a', 'z'),
                        lex_avx_range(v, 'A', 'Z')),
        _mm256_or_si256(lex_avx_range(v, '0', '9'),
                        _mm256_cmpeq_epi8(v, underscore)));
    unsigned mask = (unsigned)_mm256_movemask_epi8(m);
    if (mask == 0xFFFFFFFFu) {
      i += 32u;
      continue;
    }
    i += (size_t)__builtin_ctz(~mask);
    return i;
  }
  return i;
}

__attribute__((target("avx2")))
static size_t lex_hspace_prefix_avx2(const unsigned char *p, size_t n) {
  size_t i = 0;
  __m256i space = _mm256_set1_epi8(' ');
  __m256i tab = _mm256_set1_epi8('\t');
  while (n - i >= 32u) {
    __m256i v = _mm256_loadu_si256(
        (const __m256i *)(const void *)(p + i));
    __m256i m = _mm256_or_si256(_mm256_cmpeq_epi8(v, space),
                                _mm256_cmpeq_epi8(v, tab));
    unsigned mask = (unsigned)_mm256_movemask_epi8(m);
    if (mask == 0xFFFFFFFFu) {
      i += 32u;
      continue;
    }
    i += (size_t)__builtin_ctz(~mask);
    return i;
  }
  return i;
}

__attribute__((target("avx2")))
static size_t lex_line_ascii_prefix_avx2(const unsigned char *p, size_t n) {
  size_t i = 0;
  __m256i cr = _mm256_set1_epi8('\r');
  __m256i lf = _mm256_set1_epi8('\n');
  while (n - i >= 32u) {
    __m256i v = _mm256_loadu_si256(
        (const __m256i *)(const void *)(p + i));
    unsigned bad = (unsigned)_mm256_movemask_epi8(v) |
                   (unsigned)_mm256_movemask_epi8(_mm256_cmpeq_epi8(v, cr)) |
                   (unsigned)_mm256_movemask_epi8(_mm256_cmpeq_epi8(v, lf));
    if (bad == 0u) {
      i += 32u;
      continue;
    }
    i += (size_t)__builtin_ctz(bad);
    return i;
  }
  return i;
}

__attribute__((target("avx2")))
static size_t lex_digits_prefix_avx2(const unsigned char *p, size_t n,
                                     int base) {
  size_t i = 0;
  while (n - i >= 32u) {
    __m256i v = _mm256_loadu_si256(
        (const __m256i *)(const void *)(p + i));
    __m256i m;
    if (base == 16) {
      m = _mm256_or_si256(
          _mm256_or_si256(lex_avx_range(v, '0', '9'),
                          lex_avx_range(v, 'a', 'f')),
          lex_avx_range(v, 'A', 'F'));
    } else {
      m = lex_avx_range(v, '0', (unsigned char)('0' + base - 1));
    }
    unsigned mask = (unsigned)_mm256_movemask_epi8(m);
    if (mask == 0xFFFFFFFFu) {
      i += 32u;
      continue;
    }
    i += (size_t)__builtin_ctz(~mask);
    return i;
  }
  return i;
}
#endif

typedef enum LexScanKind {
  LEX_SCAN_IDENT = 0,
  LEX_SCAN_NUMBER,
  LEX_SCAN_SPACE,
  LEX_SCAN_COMMENT
} LexScanKind;

static void lex_record_scan(Lexer *lx, LexScanKind kind, size_t simd_n,
                            size_t scalar_n) {
  uint64_t total = (uint64_t)simd_n + (uint64_t)scalar_n;
  lx->stats.scan_bytes += total;
  lx->stats.simd_bytes += (uint64_t)simd_n;
  lx->stats.scalar_bytes += (uint64_t)scalar_n;
  switch (kind) {
    case LEX_SCAN_IDENT:
      lx->stats.ident_scan_bytes += total;
      break;
    case LEX_SCAN_NUMBER:
      lx->stats.number_scan_bytes += total;
      break;
    case LEX_SCAN_SPACE:
      lx->stats.whitespace_scan_bytes += total;
      break;
    case LEX_SCAN_COMMENT:
      lx->stats.comment_scan_bytes += total;
      break;
  }
  if (simd_n != 0) {
    if (lx->isa == LANG_LEX_ISA_AVX2) {
      lx->stats.simd_blocks_avx2 += (uint64_t)(simd_n / 32u);
    } else if (lx->isa == LANG_LEX_ISA_SSE2) {
      lx->stats.simd_blocks_sse2 += (uint64_t)(simd_n / 16u);
    }
  }
}

static void lex_consume_hspace(Lexer *lx) {
  size_t simd_n = 0;
#ifdef LANG_LEX_X86_64
  if (lx->isa != LANG_LEX_ISA_SCALAR && lx->pos < lx->len) {
    const unsigned char *p =
        (const unsigned char *)lx->src + lx->pos;
    size_t n = lx->len - lx->pos;
    if (lx->isa == LANG_LEX_ISA_AVX2) {
      simd_n = lex_hspace_prefix_avx2(p, n);
    } else {
      simd_n = lex_hspace_prefix_sse2(p, n);
    }
    if (simd_n != 0) {
      lx->pos += simd_n;
      lx->column += (uint32_t)simd_n;
    }
  }
#endif
  size_t scalar_n = 0;
  while (lx->pos < lx->len) {
    unsigned char c = (unsigned char)lx->src[lx->pos];
    if (c != ' ' && c != '\t') {
      break;
    }
    lx->pos++;
    lx->column++;
    scalar_n++;
  }
  lex_record_scan(lx, LEX_SCAN_SPACE, simd_n, scalar_n);
}

static void lex_consume_ident_cont(Lexer *lx) {
  size_t simd_n = 0;
#ifdef LANG_LEX_X86_64
  if (lx->isa != LANG_LEX_ISA_SCALAR && lx->pos < lx->len) {
    const unsigned char *p =
        (const unsigned char *)lx->src + lx->pos;
    size_t n = lx->len - lx->pos;
    if (lx->isa == LANG_LEX_ISA_AVX2) {
      simd_n = lex_ident_prefix_avx2(p, n);
    } else {
      simd_n = lex_ident_prefix_sse2(p, n);
    }
    if (simd_n != 0) {
      lx->pos += simd_n;
      lx->column += (uint32_t)simd_n;
    }
  }
#endif
  size_t scalar_n = 0;
  while (lx->pos < lx->len &&
         is_ident_cont((unsigned char)lx->src[lx->pos])) {
    lx->pos++;
    lx->column++;
    scalar_n++;
  }
  lex_record_scan(lx, LEX_SCAN_IDENT, simd_n, scalar_n);
}

static size_t lex_consume_digits(Lexer *lx, int base) {
  size_t start = lx->pos;
  size_t simd_n = 0;
#ifdef LANG_LEX_X86_64
  if (lx->isa != LANG_LEX_ISA_SCALAR && lx->pos < lx->len) {
    const unsigned char *p =
        (const unsigned char *)lx->src + lx->pos;
    size_t n = lx->len - lx->pos;
    if (lx->isa == LANG_LEX_ISA_AVX2) {
      simd_n = lex_digits_prefix_avx2(p, n, base);
    } else {
      simd_n = lex_digits_prefix_sse2(p, n, base);
    }
    if (simd_n != 0) {
      lx->pos += simd_n;
      lx->column += (uint32_t)simd_n;
    }
  }
#else
  (void)base;
#endif
  size_t scalar_n = 0;
  while (lx->pos < lx->len &&
         is_base_digit((unsigned char)lx->src[lx->pos], base)) {
    lx->pos++;
    lx->column++;
    scalar_n++;
  }
  lex_record_scan(lx, LEX_SCAN_NUMBER, simd_n, scalar_n);
  return lx->pos - start;
}

static void lex_consume_line_ascii(Lexer *lx) {
  size_t simd_n = 0;
#ifdef LANG_LEX_X86_64
  if (lx->isa != LANG_LEX_ISA_SCALAR && lx->pos < lx->len) {
    const unsigned char *p =
        (const unsigned char *)lx->src + lx->pos;
    size_t n = lx->len - lx->pos;
    if (lx->isa == LANG_LEX_ISA_AVX2) {
      simd_n = lex_line_ascii_prefix_avx2(p, n);
    } else {
      simd_n = lex_line_ascii_prefix_sse2(p, n);
    }
    if (simd_n != 0) {
      lx->pos += simd_n;
      lx->column += (uint32_t)simd_n;
    }
  }
#endif
  size_t scalar_n = 0;
  while (lx->pos < lx->len) {
    unsigned char c = (unsigned char)lx->src[lx->pos];
    if (c >= 0x80u || c == '\n' || c == '\r') {
      break;
    }
    lx->pos++;
    lx->column++;
    scalar_n++;
  }
  lex_record_scan(lx, LEX_SCAN_COMMENT, simd_n, scalar_n);
}

static int ascii_utf8_diag(Lexer *lx, size_t off, uint32_t line,
                           uint32_t col, const char *msg) {
  LangSpan span;
  span.line = line;
  span.column = col;
  span.end_line = line;
  span.end_column = col + 1u;
  span.offset = (uint32_t)off;
  span.length = 1;
  return lex_diag_set(lx, "E0001", span, msg);
}

/* Validate UTF-8, reject NUL, and reject oversized input. Tracks line/column
 * so the diagnostic points at the first invalid byte. */
static int lex_cancelled_check(Lexer *lx) {
  if (lx->cancel != NULL && lx->cancel(lx->cancel_ud)) {
    lx->cancelled = 1;
    return 1;
  }
  return 0;
}

static int validate_source(Lexer *lx) {
  size_t i = 0;
  uint32_t line = 1;
  uint32_t col = 1;
  if (lx->len >= 3 && (unsigned char)lx->src[0] == 0xEFu &&
      (unsigned char)lx->src[1] == 0xBBu &&
      (unsigned char)lx->src[2] == 0xBFu) {
    i = 3;
  }
  while (i < lx->len) {
    if ((i & 0xFFFu) == 0u && lex_cancelled_check(lx)) {
      return 0;
    }
    unsigned char c = (unsigned char)lx->src[i];
    if (c == 0) {
      return ascii_utf8_diag(lx, i, line, col, "NUL byte in source");
    }
    if (c < 0x80u) {
      if (c == '\r') {
        i++;
        if (i < lx->len && lx->src[i] == '\n') {
          i++;
        }
        line++;
        col = 1;
      } else if (c == '\n') {
        i++;
        line++;
        col = 1;
      } else {
        i++;
        col++;
      }
      continue;
    }
    size_t need = 0;
    unsigned char lo = 0x80u;
    unsigned char hi = 0xBFu;
    if (c >= 0xC2u && c <= 0xDFu) {
      need = 2;
    } else if (c == 0xE0u) {
      need = 3;
      lo = 0xA0u;
    } else if ((c >= 0xE1u && c <= 0xECu) || (c >= 0xEEu && c <= 0xEFu)) {
      need = 3;
    } else if (c == 0xEDu) {
      need = 3;
      hi = 0x9Fu;
    } else if (c == 0xF0u) {
      need = 4;
      lo = 0x90u;
    } else if (c >= 0xF1u && c <= 0xF3u) {
      need = 4;
    } else if (c == 0xF4u) {
      need = 4;
      hi = 0x8Fu;
    } else {
      return ascii_utf8_diag(lx, i, line, col, "invalid UTF-8 sequence");
    }
    if (i + need > lx->len) {
      return ascii_utf8_diag(lx, i, line, col, "truncated UTF-8 sequence");
    }
    unsigned char c1 = (unsigned char)lx->src[i + 1];
    if (c1 < lo || c1 > hi) {
      return ascii_utf8_diag(lx, i, line, col, "invalid UTF-8 sequence");
    }
    for (size_t k = 2; k < need; k++) {
      unsigned char ck = (unsigned char)lx->src[i + k];
      if (ck < 0x80u || ck > 0xBFu) {
        return ascii_utf8_diag(lx, i, line, col, "invalid UTF-8 sequence");
      }
    }
    i += need;
    col++;
  }
  return 1;
}

static int push_token(Lexer *lx, LangToken tok) {
  if (lx->count == lx->cap) {
    size_t new_cap = lx->cap == 0 ? 64 : lx->cap * 2;
    if (new_cap < lx->cap) {
      LangSpan sp = span_from(lx, lx->pos, lx->line, lx->column);
      return lex_diag_set(lx, "E0001", sp, "out of memory");
    }
    LangToken *grown =
        (LangToken *)realloc(lx->tokens, new_cap * sizeof(LangToken));
    if (grown == NULL) {
      LangSpan sp = span_from(lx, lx->pos, lx->line, lx->column);
      return lex_diag_set(lx, "E0001", sp, "out of memory");
    }
    lx->tokens = grown;
    lx->cap = new_cap;
  }
  lx->tokens[lx->count++] = tok;
  lx->stats.tokens++;
  return 1;
}

static int skip_trivia(Lexer *lx) {
  for (;;) {
    if (lx->pos >= lx->len) {
      return 1;
    }
    unsigned char c = (unsigned char)lx->src[lx->pos];
    if (c == ' ' || c == '\t') {
      lex_consume_hspace(lx);
      continue;
    }
    if (c == '\r' || c == '\n') {
      lex_advance(lx);
      continue;
    }
    if (c == '/' && lx->pos + 1 < lx->len) {
      unsigned char n = (unsigned char)lx->src[lx->pos + 1];
      if (n == '/') {
        lex_advance(lx);
        lex_advance(lx);
        while (lx->pos < lx->len) {
          unsigned char d = (unsigned char)lx->src[lx->pos];
          if (d == '\n' || d == '\r') {
            break;
          }
          if (d < 0x80u) {
            lex_consume_line_ascii(lx);
          } else {
            lex_advance(lx);
          }
        }
        continue;
      }
      if (n == '*') {
        size_t start = lx->pos;
        uint32_t sl = lx->line;
        uint32_t sc = lx->column;
        lex_advance(lx);
        lex_advance(lx);
        unsigned depth = 1;
        while (lx->pos < lx->len && depth > 0) {
          unsigned char d = (unsigned char)lx->src[lx->pos];
          if (d == '/' && lx->pos + 1 < lx->len &&
              lx->src[lx->pos + 1] == '*') {
            depth++;
            if (depth > LANG_MAX_NESTING_DEPTH) {
              LangSpan sp = span_from(lx, start, sl, sc);
              return lex_diag_set(lx, "E0001", sp,
                                  "block comment nesting exceeds limit");
            }
            lex_advance(lx);
            lex_advance(lx);
          } else if (d == '*' && lx->pos + 1 < lx->len &&
                     lx->src[lx->pos + 1] == '/') {
            depth--;
            lex_advance(lx);
            lex_advance(lx);
          } else {
            lex_advance(lx);
          }
        }
        if (depth > 0) {
          LangSpan sp = span_from(lx, start, sl, sc);
          return lex_diag_set(lx, "E0001", sp, "unterminated block comment");
        }
        continue;
      }
    }
    return 1;
  }
}

static LangTokenKind keyword_kind(const char *s, size_t n) {
  size_t count = sizeof(kKeywords) / sizeof(kKeywords[0]);
  size_t lo = 0;
  size_t hi = count;
  while (lo < hi) {
    size_t mid = lo + (hi - lo) / 2u;
    const KeywordEntry *e = &kKeywords[mid];
    size_t elen = (size_t)e->len;
    size_t m = n < elen ? n : elen;
    int cmp = memcmp(s, e->name, m);
    if (cmp == 0) {
      if (n < elen) {
        cmp = -1;
      } else if (n > elen) {
        cmp = 1;
      }
    }
    if (cmp == 0) {
      return e->kind;
    }
    if (cmp < 0) {
      hi = mid;
    } else {
      lo = mid + 1u;
    }
  }
  return LANG_TOK_IDENT;
}

static int suffix_eq(const char *s, size_t n, const char *lit) {
  size_t m = strlen(lit);
  return n == m && memcmp(s, lit, n) == 0;
}

static int match_int_suffix(const char *s, size_t n, LangIntSuffix *out) {
  if (suffix_eq(s, n, "i8")) {
    *out = LANG_INT_SUFFIX_I8;
  } else if (suffix_eq(s, n, "i16")) {
    *out = LANG_INT_SUFFIX_I16;
  } else if (suffix_eq(s, n, "i32")) {
    *out = LANG_INT_SUFFIX_I32;
  } else if (suffix_eq(s, n, "i64")) {
    *out = LANG_INT_SUFFIX_I64;
  } else if (suffix_eq(s, n, "u8")) {
    *out = LANG_INT_SUFFIX_U8;
  } else if (suffix_eq(s, n, "u16")) {
    *out = LANG_INT_SUFFIX_U16;
  } else if (suffix_eq(s, n, "u32")) {
    *out = LANG_INT_SUFFIX_U32;
  } else if (suffix_eq(s, n, "u64")) {
    *out = LANG_INT_SUFFIX_U64;
  } else if (suffix_eq(s, n, "isize")) {
    *out = LANG_INT_SUFFIX_ISIZE;
  } else if (suffix_eq(s, n, "usize")) {
    *out = LANG_INT_SUFFIX_USIZE;
  } else {
    return 0;
  }
  return 1;
}

static int match_float_suffix(const char *s, size_t n, LangFloatSuffix *out) {
  if (suffix_eq(s, n, "f32")) {
    *out = LANG_FLOAT_SUFFIX_F32;
  } else if (suffix_eq(s, n, "f64")) {
    *out = LANG_FLOAT_SUFFIX_F64;
  } else {
    return 0;
  }
  return 1;
}

static int scan_identifier(Lexer *lx) {
  size_t start = lx->pos;
  uint32_t sl = lx->line;
  uint32_t sc = lx->column;
  lex_consume_ident_cont(lx);
  size_t n = lx->pos - start;
  if (n > LANG_MAX_TOKEN_LENGTH) {
    LangSpan sp = span_from(lx, start, sl, sc);
    return lex_diag_set(lx, "E0001", sp, "identifier exceeds maximum length");
  }
  LangToken tok;
  memset(&tok, 0, sizeof(tok));
  tok.kind = keyword_kind(lx->src + start, n);
  tok.line = sl;
  tok.column = sc;
  tok.end_line = lx->line;
  tok.end_column = lx->column;
  tok.offset = (uint32_t)start;
  tok.length = (uint32_t)n;
  return push_token(lx, tok);
}

static int scan_number(Lexer *lx) {
  size_t start = lx->pos;
  uint32_t sl = lx->line;
  uint32_t sc = lx->column;
  int base = 10;
  size_t digits_start = lx->pos;
  if (lx->pos + 1 < lx->len && lx->src[lx->pos] == '0') {
    char n = lx->src[lx->pos + 1];
    if (n == 'x' || n == 'X') {
      base = 16;
    } else if (n == 'b' || n == 'B') {
      base = 2;
    } else if (n == 'o' || n == 'O') {
      base = 8;
    }
    if (base != 10) {
      lex_advance(lx);
      lex_advance(lx);
      digits_start = lx->pos;
    }
  }
  int ndigits = 0;
  int last_us = 0;
  while (lx->pos < lx->len) {
    unsigned char c = (unsigned char)lx->src[lx->pos];
    if (is_base_digit(c, base)) {
      size_t run = lex_consume_digits(lx, base);
      ndigits += (int)run;
      last_us = 0;
    } else if (c == '_') {
      if (ndigits == 0 || last_us) {
        LangSpan sp = span_from(lx, start, sl, sc);
        return lex_diag_set(lx, "E0001", sp,
                            "invalid underscore in integer literal");
      }
      last_us = 1;
      lex_advance(lx);
    } else {
      break;
    }
  }
  if (ndigits == 0) {
    LangSpan sp = span_from(lx, start, sl, sc);
    return lex_diag_set(lx, "E0001", sp, "invalid integer literal");
  }
  if (last_us) {
    LangSpan sp = span_from(lx, start, sl, sc);
    return lex_diag_set(lx, "E0001", sp,
                        "trailing underscore in integer literal");
  }
  size_t digits_end = lx->pos;

  if (base == 10) {
    int is_float = 0;
    if (lx->pos < lx->len && lx->src[lx->pos] == '.' &&
        lx->pos + 1 < lx->len &&
        is_digit((unsigned char)lx->src[lx->pos + 1])) {
      is_float = 1;
    } else if (lx->pos < lx->len &&
               (lx->src[lx->pos] == 'e' || lx->src[lx->pos] == 'E')) {
      size_t p = lx->pos + 1;
      if (p < lx->len && (lx->src[p] == '+' || lx->src[p] == '-')) {
        p++;
      }
      if (p < lx->len && is_digit((unsigned char)lx->src[p])) {
        is_float = 1;
      }
    }
    if (is_float) {
      if (lx->src[lx->pos] == '.') {
        lex_advance(lx);
        int fdig = 0;
        int flast = 0;
        while (lx->pos < lx->len) {
          unsigned char c = (unsigned char)lx->src[lx->pos];
          if (is_digit(c)) {
            size_t run = lex_consume_digits(lx, 10);
            fdig += (int)run;
            flast = 0;
          } else if (c == '_') {
            if (fdig == 0 || flast) {
              LangSpan sp = span_from(lx, start, sl, sc);
              return lex_diag_set(lx, "E0001", sp,
                                  "invalid underscore in float literal");
            }
            flast = 1;
            lex_advance(lx);
          } else {
            break;
          }
        }
        if (fdig == 0 || flast) {
          LangSpan sp = span_from(lx, start, sl, sc);
          return lex_diag_set(lx, "E0001", sp, "invalid float literal");
        }
      }
      if (lx->pos < lx->len &&
          (lx->src[lx->pos] == 'e' || lx->src[lx->pos] == 'E')) {
        lex_advance(lx);
        if (lx->pos < lx->len &&
            (lx->src[lx->pos] == '+' || lx->src[lx->pos] == '-')) {
          lex_advance(lx);
        }
        int edig = 0;
        int elast = 0;
        while (lx->pos < lx->len) {
          unsigned char c = (unsigned char)lx->src[lx->pos];
          if (is_digit(c)) {
            size_t run = lex_consume_digits(lx, 10);
            edig += (int)run;
            elast = 0;
          } else if (c == '_') {
            if (edig == 0 || elast) {
              LangSpan sp = span_from(lx, start, sl, sc);
              return lex_diag_set(lx, "E0001", sp,
                                  "invalid underscore in float literal");
            }
            elast = 1;
            lex_advance(lx);
          } else {
            break;
          }
        }
        if (edig == 0 || elast) {
          LangSpan sp = span_from(lx, start, sl, sc);
          return lex_diag_set(lx, "E0001", sp, "invalid float literal");
        }
      }
      LangFloatSuffix fsuf = LANG_FLOAT_SUFFIX_NONE;
      if (lx->pos < lx->len) {
        unsigned char c = (unsigned char)lx->src[lx->pos];
        if (is_ident_start(c) || is_digit(c)) {
          size_t sstart = lx->pos;
          while (lx->pos < lx->len &&
                 is_ident_cont((unsigned char)lx->src[lx->pos])) {
            lex_advance(lx);
          }
          size_t sn = lx->pos - sstart;
          if (!match_float_suffix(lx->src + sstart, sn, &fsuf)) {
            LangSpan sp = span_from(lx, start, sl, sc);
            return lex_diag_set(lx, "E0001", sp,
                                "invalid float literal suffix");
          }
        }
      }
      LangSpan sp = span_from(lx, start, sl, sc);
      if (sp.length > LANG_MAX_TOKEN_LENGTH) {
        return lex_diag_set(lx, "E0001", sp,
                            "literal exceeds maximum length");
      }
      LangToken tok;
      memset(&tok, 0, sizeof(tok));
      tok.kind = LANG_TOK_FLOAT;
      tok.line = sl;
      tok.column = sc;
      tok.end_line = lx->line;
      tok.end_column = lx->column;
      tok.offset = (uint32_t)start;
      tok.length = sp.length;
      tok.float_suffix = fsuf;
      return push_token(lx, tok);
    }
  }

  uint64_t value = 0;
  for (size_t i = digits_start; i < digits_end; i++) {
    unsigned char c = (unsigned char)lx->src[i];
    if (c == '_') {
      continue;
    }
    uint64_t d;
    if (base == 16) {
      d = hex_value(c);
    } else {
      d = (uint64_t)(c - '0');
    }
    if (value > (UINT64_MAX - d) / (uint64_t)base) {
      LangSpan sp = span_from(lx, start, sl, sc);
      return lex_diag_set(lx, "E0001", sp, "integer literal out of range");
    }
    value = value * (uint64_t)base + d;
  }

  LangIntSuffix isuf = LANG_INT_SUFFIX_NONE;
  if (lx->pos < lx->len) {
    unsigned char c = (unsigned char)lx->src[lx->pos];
    if (is_ident_start(c) || is_digit(c)) {
      size_t sstart = lx->pos;
      while (lx->pos < lx->len) {
        unsigned char d = (unsigned char)lx->src[lx->pos];
        if (is_ident_cont(d) || d == '_') {
          lex_advance(lx);
        } else {
          break;
        }
      }
      size_t sn = lx->pos - sstart;
      if (!match_int_suffix(lx->src + sstart, sn, &isuf)) {
        LangSpan sp = span_from(lx, start, sl, sc);
        return lex_diag_set(lx, "E0001", sp,
                            "invalid integer literal suffix");
      }
    }
  }
  LangSpan sp = span_from(lx, start, sl, sc);
  if (sp.length > LANG_MAX_TOKEN_LENGTH) {
    return lex_diag_set(lx, "E0001", sp, "literal exceeds maximum length");
  }
  LangToken tok;
  memset(&tok, 0, sizeof(tok));
  tok.kind = LANG_TOK_INT;
  tok.line = sl;
  tok.column = sc;
  tok.end_line = lx->line;
  tok.end_column = lx->column;
  tok.offset = (uint32_t)start;
  tok.length = sp.length;
  tok.int_value = value;
  tok.int_suffix = isuf;
  return push_token(lx, tok);
}

static int scan_interp_hole(Lexer *lx, unsigned depth);

static int at_line_break(const Lexer *lx) {
  return lx->pos < lx->len &&
         (lx->src[lx->pos] == '\n' || lx->src[lx->pos] == '\r');
}

/* Skip a string literal nested in an interpolation hole. Only its extent
 * matters here: the hole is lexed again (with full escape validation) when
 * the parser desugars the enclosing literal. */
static int skip_nested_string(Lexer *lx, unsigned depth) {
  size_t start = lx->pos;
  uint32_t sl = lx->line;
  uint32_t sc = lx->column;
  int is_interp = lx->src[lx->pos] == '$';
  if (is_interp) {
    lex_advance(lx);
  }
  lex_advance(lx); /* opening quote */
  while (lx->pos < lx->len && !at_line_break(lx)) {
    char c = lx->src[lx->pos];
    if (c == '"') {
      lex_advance(lx);
      return 1;
    }
    if (c == '\\') {
      lex_advance(lx);
      if (lx->pos < lx->len && !at_line_break(lx)) {
        lex_advance(lx);
      }
      continue;
    }
    if (is_interp && c == '{') {
      if (lx->pos + 1u < lx->len && lx->src[lx->pos + 1u] == '{') {
        lex_advance(lx);
        lex_advance(lx);
        continue;
      }
      if (!scan_interp_hole(lx, depth + 1u)) {
        return 0;
      }
      continue;
    }
    lex_advance(lx);
  }
  LangSpan sp = span_from(lx, start, sl, sc);
  return lex_diag_set(lx, "E0001", sp, "unterminated string literal");
}

/* Skip a character literal nested in a hole so `'}'` and `'"'` are not taken
 * as delimiters. A lone label sigil advances past the quote only. */
static void skip_nested_char(Lexer *lx) {
  lex_advance(lx); /* opening quote */
  if (lx->pos >= lx->len || at_line_break(lx)) {
    return;
  }
  Lexer probe = *lx;
  if (probe.src[probe.pos] == '\\') {
    lex_advance(&probe);
    if (probe.pos < probe.len && !at_line_break(&probe)) {
      lex_advance(&probe);
    }
    while (probe.pos < probe.len && !at_line_break(&probe) &&
           probe.src[probe.pos] != '\'') {
      lex_advance(&probe);
    }
  } else {
    lex_advance(&probe);
  }
  if (probe.pos < probe.len && probe.src[probe.pos] == '\'') {
    lex_advance(&probe);
    lx->pos = probe.pos;
    lx->line = probe.line;
    lx->column = probe.column;
  }
}

/* Advance from the '{' of an interpolation hole past its matching '}'. */
static int scan_interp_hole(Lexer *lx, unsigned depth) {
  size_t start = lx->pos;
  uint32_t sl = lx->line;
  uint32_t sc = lx->column;
  if (depth > LANG_MAX_INTERP_DEPTH) {
    LangSpan sp = span_from(lx, start, sl, sc);
    return lex_diag_set(lx, "E0001", sp,
                        "interpolated string nesting exceeds limit");
  }
  lex_advance(lx); /* '{' */
  size_t braces = 1;
  while (lx->pos < lx->len && !at_line_break(lx)) {
    char c = lx->src[lx->pos];
    int next = lx->pos + 1u < lx->len ? lx->src[lx->pos + 1u] : 0;
    if (c == '"' || (c == '$' && next == '"')) {
      if (!skip_nested_string(lx, depth)) {
        return 0;
      }
      continue;
    }
    if (c == '\'') {
      skip_nested_char(lx);
      continue;
    }
    if (c == '/' && (next == '/' || next == '*')) {
      LangSpan sp = span_from(lx, lx->pos, lx->line, lx->column);
      return lex_diag_set(lx, "E0001", sp,
                          "comments are not allowed in interpolated strings");
    }
    lex_advance(lx);
    if (c == '{') {
      braces++;
    } else if (c == '}') {
      braces--;
      if (braces == 0) {
        return 1;
      }
    }
  }
  LangSpan sp = span_from(lx, start, sl, sc);
  return lex_diag_set(lx, "E0001", sp,
                      "unterminated '{' in interpolated string");
}

static int scan_string(Lexer *lx) {
  size_t start = lx->pos;
  uint32_t sl = lx->line;
  uint32_t sc = lx->column;
  int is_bytes = 0;
  int is_interp = 0;
  if (lx->src[lx->pos] == 'b') {
    is_bytes = 1;
    lex_advance(lx);
  } else if (lx->src[lx->pos] == '$') {
    is_interp = 1;
    lex_advance(lx);
  }
  /* current byte is the opening quote */
  lex_advance(lx);
  int closed = 0;
  while (lx->pos < lx->len) {
    if (lx->pos - start > LANG_MAX_TOKEN_LENGTH) {
      LangSpan sp = span_from(lx, start, sl, sc);
      return lex_diag_set(lx, "E0001", sp,
                          "string literal exceeds maximum length");
    }
    unsigned char c = (unsigned char)lx->src[lx->pos];
    if (c == '"') {
      lex_advance(lx);
      closed = 1;
      break;
    }
    if (c == '\n' || c == '\r') {
      break;
    }
    if (is_interp && (c == '{' || c == '}')) {
      if (lx->pos + 1u < lx->len &&
          (unsigned char)lx->src[lx->pos + 1u] == c) {
        lex_advance(lx);
        lex_advance(lx);
      } else if (c == '}') {
        LangSpan sp = span_from(lx, lx->pos, lx->line, lx->column);
        return lex_diag_set(lx, "E0001", sp,
                            "unmatched '}' in interpolated string; write "
                            "'}}' for a literal brace");
      } else if (!scan_interp_hole(lx, 1u)) {
        return 0;
      }
      continue;
    }
    if (c == '\\') {
      size_t esc_pos = lx->pos;
      uint32_t esc_line = lx->line;
      uint32_t esc_col = lx->column;
      lex_advance(lx);
      if (lx->pos >= lx->len) {
        break;
      }
      unsigned char e = (unsigned char)lx->src[lx->pos];
      if (e == '\\' || e == '"' || e == 'n' || e == 'r' || e == 't' ||
          e == '0') {
        lex_advance(lx);
      } else if (e == 'x') {
        lex_advance(lx);
        for (int k = 0; k < 2; k++) {
          if (lx->pos >= lx->len ||
              !is_hex_digit((unsigned char)lx->src[lx->pos])) {
            LangSpan sp = span_from(lx, esc_pos, esc_line, esc_col);
            return lex_diag_set(lx, "E0001", sp,
                                "invalid escape sequence in string literal");
          }
          lex_advance(lx);
        }
      } else if (e == 'u') {
        lex_advance(lx);
        if (lx->pos >= lx->len || lx->src[lx->pos] != '{') {
          LangSpan sp = span_from(lx, esc_pos, esc_line, esc_col);
          return lex_diag_set(lx, "E0001", sp,
                              "invalid unicode escape in string literal");
        }
        lex_advance(lx);
        uint32_t cp = 0;
        int ndig = 0;
        while (lx->pos < lx->len && lx->src[lx->pos] != '}') {
          unsigned char d = (unsigned char)lx->src[lx->pos];
          if (!is_hex_digit(d) || ndig >= 6) {
            LangSpan sp = span_from(lx, esc_pos, esc_line, esc_col);
            return lex_diag_set(lx, "E0001", sp,
                                "invalid unicode escape in string literal");
          }
          cp = cp * 16u + (uint32_t)hex_value(d);
          ndig++;
          lex_advance(lx);
        }
        if (ndig == 0 || lx->pos >= lx->len || lx->src[lx->pos] != '}' ||
            cp > 0x10FFFFu || (cp >= 0xD800u && cp <= 0xDFFFu)) {
          LangSpan sp = span_from(lx, esc_pos, esc_line, esc_col);
          return lex_diag_set(lx, "E0001", sp,
                              "invalid unicode escape in string literal");
        }
        lex_advance(lx);
      } else {
        LangSpan sp = span_from(lx, esc_pos, esc_line, esc_col);
        return lex_diag_set(lx, "E0001", sp,
                            "invalid escape sequence in string literal");
      }
    } else {
      lex_advance(lx);
    }
  }
  if (!closed) {
    LangSpan sp = span_from(lx, start, sl, sc);
    return lex_diag_set(lx, "E0001", sp, "unterminated string literal");
  }
  LangSpan sp = span_from(lx, start, sl, sc);
  if (sp.length > LANG_MAX_TOKEN_LENGTH) {
    return lex_diag_set(lx, "E0001", sp,
                        "string literal exceeds maximum length");
  }
  LangToken tok;
  memset(&tok, 0, sizeof(tok));
  tok.kind = LANG_TOK_STRING;
  tok.line = sl;
  tok.column = sc;
  tok.end_line = lx->line;
  tok.end_column = lx->column;
  tok.offset = (uint32_t)start;
  tok.length = sp.length;
  tok.is_byte_string = (unsigned char)is_bytes;
  tok.is_interpolated = (unsigned char)is_interp;
  return push_token(lx, tok);
}

/* Parse one escape sequence body starting at the backslash (lx->pos points
 * at '\\'). On success the cursor sits past the sequence and *out receives
 * the code point; on failure a diagnostic is stored and 0 is returned. */
static int scan_char_escape(Lexer *lx, uint32_t *out) {
  size_t esc_pos = lx->pos;
  uint32_t esc_line = lx->line;
  uint32_t esc_col = lx->column;
  LangSpan sp = span_from(lx, esc_pos, esc_line, esc_col);
  lex_advance(lx);
  if (lx->pos >= lx->len) {
    lex_diag_set(lx, "E0001", sp, "invalid escape sequence in character literal");
    return 0;
  }
  unsigned char e = (unsigned char)lx->src[lx->pos];
  switch (e) {
    case '\\':
      *out = '\\';
      lex_advance(lx);
      return 1;
    case '"':
      *out = '"';
      lex_advance(lx);
      return 1;
    case '\'':
      *out = '\'';
      lex_advance(lx);
      return 1;
    case 'n':
      *out = '\n';
      lex_advance(lx);
      return 1;
    case 'r':
      *out = '\r';
      lex_advance(lx);
      return 1;
    case 't':
      *out = '\t';
      lex_advance(lx);
      return 1;
    case '0':
      *out = 0;
      lex_advance(lx);
      return 1;
    case 'x': {
      lex_advance(lx);
      uint32_t v = 0;
      for (int k = 0; k < 2; k++) {
        if (lx->pos >= lx->len ||
            !is_hex_digit((unsigned char)lx->src[lx->pos])) {
          lex_diag_set(lx, "E0001", sp,
                       "invalid escape sequence in character literal");
          return 0;
        }
        v = v * 16u + (uint32_t)hex_value((unsigned char)lx->src[lx->pos]);
        lex_advance(lx);
      }
      *out = v;
      return 1;
    }
    case 'u': {
      lex_advance(lx);
      if (lx->pos >= lx->len || lx->src[lx->pos] != '{') {
        lex_diag_set(lx, "E0001", sp,
                                    "invalid unicode escape in character literal");
        return 0;
      }
      lex_advance(lx);
      uint32_t cp = 0;
      int ndig = 0;
      while (lx->pos < lx->len && lx->src[lx->pos] != '}') {
        unsigned char d = (unsigned char)lx->src[lx->pos];
        if (!is_hex_digit(d) || ndig >= 6) {
          lex_diag_set(lx, "E0001", sp,
                                    "invalid unicode escape in character literal");
          return 0;
        }
        cp = cp * 16u + (uint32_t)hex_value(d);
        ndig++;
        lex_advance(lx);
      }
      if (ndig == 0 || lx->pos >= lx->len || lx->src[lx->pos] != '}' ||
          cp > 0x10FFFFu || (cp >= 0xD800u && cp <= 0xDFFFu)) {
        lex_diag_set(lx, "E0001", sp,
                                    "invalid unicode escape in character literal");
        return 0;
      }
      lex_advance(lx);
      *out = cp;
      return 1;
    }
    default:
      lex_diag_set(lx, "E0001", sp,
                            "invalid escape sequence in character literal");
      return 0;
  }
}

/* Character literal `'a'`, `'\n'`, `'\u{1F600}'` with an optional integer
 * suffix (`'a'u8`). Produces an INT token whose value is the code point. */
static int scan_char_literal(Lexer *lx) {
  size_t start = lx->pos;
  uint32_t sl = lx->line;
  uint32_t sc = lx->column;
  lex_advance(lx); /* opening quote */
  uint32_t cp = 0;
  if (lx->pos >= lx->len || lx->src[lx->pos] == '\n' ||
      lx->src[lx->pos] == '\r') {
    LangSpan sp = span_from(lx, start, sl, sc);
    return lex_diag_set(lx, "E0001", sp, "unterminated character literal");
  }
  if (lx->src[lx->pos] == '\\') {
    if (!scan_char_escape(lx, &cp)) {
      return 0;
    }
  } else {
    /* Decode one UTF-8 scalar value. */
    const unsigned char *bytes = (const unsigned char *)lx->src + lx->pos;
    size_t avail = lx->len - lx->pos;
    unsigned char b0 = bytes[0];
    size_t need;
    uint32_t v;
    if (b0 < 0x80u) {
      need = 1;
      v = b0;
    } else if ((b0 & 0xE0u) == 0xC0u) {
      need = 2;
      v = (uint32_t)(b0 & 0x1Fu);
    } else if ((b0 & 0xF0u) == 0xE0u) {
      need = 3;
      v = (uint32_t)(b0 & 0x0Fu);
    } else if ((b0 & 0xF8u) == 0xF0u) {
      need = 4;
      v = (uint32_t)(b0 & 0x07u);
    } else {
      need = 0;
      v = 0;
    }
    LangSpan sp = span_from(lx, start, sl, sc);
    if (need == 0 || avail < need) {
      return lex_diag_set(lx, "E0001", sp, "invalid character literal");
    }
    for (size_t i = 1; i < need; i++) {
      if ((bytes[i] & 0xC0u) != 0x80u) {
        return lex_diag_set(lx, "E0001", sp, "invalid character literal");
      }
      v = (v << 6) | (uint32_t)(bytes[i] & 0x3Fu);
    }
    if ((need == 2 && v < 0x80u) || (need == 3 && v < 0x800u) ||
        (need == 4 && v < 0x10000u) || v > 0x10FFFFu ||
        (v >= 0xD800u && v <= 0xDFFFu)) {
      return lex_diag_set(lx, "E0001", sp, "invalid character literal");
    }
    /* lex_advance steps one whole UTF-8 scalar value. */
    lex_advance(lx);
    cp = v;
  }
  if (lx->pos >= lx->len || lx->src[lx->pos] != '\'') {
    LangSpan sp = span_from(lx, start, sl, sc);
    return lex_diag_set(lx, "E0001", sp,
                        "unterminated character literal");
  }
  lex_advance(lx); /* closing quote */
  LangIntSuffix isuf = LANG_INT_SUFFIX_NONE;
  if (lx->pos < lx->len) {
    unsigned char c = (unsigned char)lx->src[lx->pos];
    if (is_ident_start(c)) {
      size_t sstart = lx->pos;
      while (lx->pos < lx->len &&
             is_ident_cont((unsigned char)lx->src[lx->pos])) {
        lex_advance(lx);
      }
      size_t sn = lx->pos - sstart;
      if (!match_int_suffix(lx->src + sstart, sn, &isuf)) {
        LangSpan sp = span_from(lx, start, sl, sc);
        return lex_diag_set(lx, "E0001", sp,
                            "invalid character literal suffix");
      }
    }
  }
  LangSpan sp = span_from(lx, start, sl, sc);
  LangToken tok;
  memset(&tok, 0, sizeof(tok));
  tok.kind = LANG_TOK_INT;
  tok.line = sl;
  tok.column = sc;
  tok.end_line = lx->line;
  tok.end_column = lx->column;
  tok.offset = (uint32_t)start;
  tok.length = sp.length;
  tok.int_value = (uint64_t)cp;
  tok.int_suffix = isuf;
  return push_token(lx, tok);
}

static LangTokenKind two_char_kind(unsigned char a, unsigned char b,
                                   int *matched) {
  *matched = 1;
  if (a == ':' && b == ':') {
    return LANG_TOK_COLONCOLON;
  }
  if (a == '-' && b == '>') {
    return LANG_TOK_ARROW;
  }
  if (a == '=' && b == '>') {
    return LANG_TOK_FATARROW;
  }
  if (a == '=' && b == '=') {
    return LANG_TOK_EQEQ;
  }
  if (a == '!' && b == '=') {
    return LANG_TOK_NE;
  }
  if (a == '<' && b == '<') {
    return LANG_TOK_SHL;
  }
  if (a == '<' && b == '=') {
    return LANG_TOK_LE;
  }
  if (a == '>' && b == '>') {
    return LANG_TOK_SHR;
  }
  if (a == '>' && b == '=') {
    return LANG_TOK_GE;
  }
  if (a == '&' && b == '&') {
    return LANG_TOK_AMPAMP;
  }
  if (a == '|' && b == '|') {
    return LANG_TOK_PIPEPIPE;
  }
  if (a == '+' && b == '=') {
    return LANG_TOK_PLUSEQ;
  }
  if (a == '-' && b == '=') {
    return LANG_TOK_MINUSEQ;
  }
  if (a == '*' && b == '=') {
    return LANG_TOK_STAREQ;
  }
  if (a == '/' && b == '=') {
    return LANG_TOK_SLASHEQ;
  }
  if (a == '%' && b == '=') {
    return LANG_TOK_PERCENTEQ;
  }
  if (a == '?' && b == '?') {
    return LANG_TOK_QUESTIONQUESTION;
  }
  if (a == '.' && b == '.') {
    return LANG_TOK_DOTDOT;
  }
  *matched = 0;
  return LANG_TOK_EOF;
}

static LangTokenKind one_char_kind(unsigned char c, int *matched) {
  *matched = 1;
  switch (c) {
    case '(':
      return LANG_TOK_LPAREN;
    case ')':
      return LANG_TOK_RPAREN;
    case '{':
      return LANG_TOK_LBRACE;
    case '}':
      return LANG_TOK_RBRACE;
    case '[':
      return LANG_TOK_LBRACKET;
    case ']':
      return LANG_TOK_RBRACKET;
    case ',':
      return LANG_TOK_COMMA;
    case ';':
      return LANG_TOK_SEMI;
    case ':':
      return LANG_TOK_COLON;
    case '.':
      return LANG_TOK_DOT;
    case '+':
      return LANG_TOK_PLUS;
    case '-':
      return LANG_TOK_MINUS;
    case '*':
      return LANG_TOK_STAR;
    case '/':
      return LANG_TOK_SLASH;
    case '%':
      return LANG_TOK_PERCENT;
    case '&':
      return LANG_TOK_AMP;
    case '|':
      return LANG_TOK_PIPE;
    case '^':
      return LANG_TOK_CARET;
    case '~':
      return LANG_TOK_TILDE;
    case '!':
      return LANG_TOK_BANG;
    case '<':
      return LANG_TOK_LT;
    case '>':
      return LANG_TOK_GT;
    case '=':
      return LANG_TOK_EQ;
    case '?':
      return LANG_TOK_QUESTION;
    case '@':
      return LANG_TOK_AT;
    case '#':
      return LANG_TOK_HASH;
    default:
      *matched = 0;
      return LANG_TOK_EOF;
  }
}

static int scan_token(Lexer *lx) {
  size_t start = lx->pos;
  uint32_t sl = lx->line;
  uint32_t sc = lx->column;
  unsigned char c = (unsigned char)lx->src[lx->pos];
  /* Loop labels may be written `'label` (spec §05.12) or `label`; the quote
   * is a label sigil and the identifier itself is returned as IDENT. */
  if (c == '\'') {
    /* `'a'` is a character literal; `'label` is a label sigil followed by an
     * identifier (spec §05.12). Disambiguate on the closing quote. */
    if (lx->pos + 1u < lx->len &&
        is_ident_start((unsigned char)lx->src[lx->pos + 1u])) {
      if (!(lx->pos + 2u < lx->len && lx->src[lx->pos + 2u] == '\'')) {
        lex_advance(lx);
        return scan_identifier(lx);
      }
    }
    return scan_char_literal(lx);
  }
  if (is_ident_start(c) && !(c == 'b' && lx->pos + 1 < lx->len &&
                             lx->src[lx->pos + 1] == '"')) {
    return scan_identifier(lx);
  }
  if (is_digit(c)) {
    return scan_number(lx);
  }
  if (c == '"' || ((c == 'b' || c == '$') && lx->pos + 1 < lx->len &&
                   lx->src[lx->pos + 1] == '"')) {
    return scan_string(lx);
  }
  if (lx->pos + 1 < lx->len) {
    int matched = 0;
    unsigned char d = (unsigned char)lx->src[lx->pos + 1];
    LangTokenKind kind = two_char_kind(c, d, &matched);
    if (matched) {
      lex_advance(lx);
      lex_advance(lx);
      LangSpan sp = span_from(lx, start, sl, sc);
      LangToken tok;
      memset(&tok, 0, sizeof(tok));
      tok.kind = kind;
      tok.line = sl;
      tok.column = sc;
      tok.end_line = lx->line;
      tok.end_column = lx->column;
      tok.offset = (uint32_t)start;
      tok.length = sp.length;
      return push_token(lx, tok);
    }
  }
  int matched = 0;
  LangTokenKind kind = one_char_kind(c, &matched);
  if (!matched) {
    lex_advance(lx);
    LangSpan sp = span_from(lx, start, sl, sc);
    return lex_diag_set(lx, "E0001", sp, "invalid character");
  }
  lex_advance(lx);
  LangSpan sp = span_from(lx, start, sl, sc);
  LangToken tok;
  memset(&tok, 0, sizeof(tok));
  tok.kind = kind;
  tok.line = sl;
  tok.column = sc;
  tok.end_line = lx->line;
  tok.end_column = lx->column;
  tok.offset = (uint32_t)start;
  tok.length = sp.length;
  return push_token(lx, tok);
}

/* Scan tokens from the cursor to lx->len and append the EOF token. On failure
 * the token array is released. */
static int scan_all_tokens(Lexer *lx) {
  while (lx->pos < lx->len) {
    if (lex_cancelled_check(lx)) {
      free(lx->tokens);
      lx->tokens = NULL;
      return 0;
    }
    if (!skip_trivia(lx)) {
      free(lx->tokens);
      lx->tokens = NULL;
      return 0;
    }
    if (lx->pos >= lx->len) {
      break;
    }
    if (!scan_token(lx)) {
      free(lx->tokens);
      lx->tokens = NULL;
      return 0;
    }
  }
  LangToken eof;
  memset(&eof, 0, sizeof(eof));
  eof.kind = LANG_TOK_EOF;
  eof.line = lx->line;
  eof.column = lx->column;
  eof.end_line = lx->line;
  eof.end_column = lx->column;
  eof.offset = (uint32_t)lx->pos;
  eof.length = 0;
  if (!push_token(lx, eof)) {
    free(lx->tokens);
    lx->tokens = NULL;
    return 0;
  }
  return 1;
}

/* Find a top-level single ':' in src[from, to), skipping strings, chars and
 * nested delimiters. Returns its index or 0 when absent. */
static size_t find_interp_spec_colon(const char *src, size_t from, size_t to) {
  int parens = 0, brackets = 0, braces = 0;
  size_t i = from;
  while (i < to) {
    char c = src[i];
    if (c == '"' || (c == '$' && i + 1u < to && src[i + 1u] == '"')) {
      if (c == '$') {
        i++;
      }
      i++;
      while (i < to) {
        if (src[i] == '\\' && i + 1u < to) {
          i += 2u;
          continue;
        }
        if (src[i] == '"') {
          i++;
          break;
        }
        i++;
      }
      continue;
    }
    if (c == '\'') {
      i++;
      while (i < to) {
        if (src[i] == '\\' && i + 1u < to) {
          i += 2u;
          continue;
        }
        if (src[i] == '\'') {
          i++;
          break;
        }
        i++;
      }
      continue;
    }
    if (c == '(') {
      parens++;
    } else if (c == ')') {
      parens--;
    } else if (c == '[') {
      brackets++;
    } else if (c == ']') {
      brackets--;
    } else if (c == '{') {
      braces++;
    } else if (c == '}') {
      braces--;
    } else if (c == ':' && parens == 0 && brackets == 0 && braces == 0) {
      int prev_colon = i > from && src[i - 1u] == ':';
      int next_colon = i + 1u < to && src[i + 1u] == ':';
      if (!prev_colon && !next_colon) {
        return i;
      }
    }
    i++;
  }
  return 0;
}

int lang_lex_interp_hole(const char *src, size_t start, size_t limit,
                         uint32_t line, uint32_t column, const char *path,
                         size_t *out_end, LangToken **out_tokens,
                         size_t *out_count, LangDiag *diag) {
  *out_end = start;
  *out_tokens = NULL;
  *out_count = 0;
  if (lex_apply_env_isa() != 0) {
    if (diag != NULL) {
      LangSpan sp;
      memset(&sp, 0, sizeof(sp));
      sp.line = line;
      sp.column = column;
      sp.end_line = line;
      sp.end_column = column + 1u;
      sp.offset = (uint32_t)start;
      sp.length = 0;
      (void)lang_diag_set(diag, "E0000",
                          path != NULL ? path : "<input>", sp,
                          "invalid or unsupported LANG_LEX_ISA");
    }
    return 1;
  }
  Lexer lx;
  memset(&lx, 0, sizeof(lx));
  lx.src = src;
  lx.len = limit;
  lx.pos = start;
  lx.line = line;
  lx.column = column;
  lx.path = path != NULL ? path : "<input>";
  lx.diag = diag;
  lx.isa = lang_lex_active_isa();
  if (!scan_interp_hole(&lx, 1u)) {
    lex_stats_commit(&lx);
    return 1;
  }
  size_t end = lx.pos;
  /* Rewind to just inside the braces and lex the hole's contents. Format
   * specs after a top-level ':' are not normal token syntax (e.g. "3d"), so
   * stop tokenizing at that colon and emit a single COLON token. */
  size_t colon = find_interp_spec_colon(src, start + 1u, end - 1u);
  lx.pos = start + 1u;
  lx.line = line;
  lx.column = column + 1u;
  lx.len = colon != 0 ? colon : end - 1u;
  if (!scan_all_tokens(&lx)) {
    lex_stats_commit(&lx);
    return 1;
  }
  if (colon != 0 && lx.count > 0) {
    LangToken *eof = &lx.tokens[lx.count - 1u];
    uint32_t cl = eof->line;
    uint32_t cc = eof->column;
    memset(eof, 0, sizeof(*eof));
    eof->kind = LANG_TOK_COLON;
    eof->line = cl;
    eof->column = cc;
    eof->end_line = cl;
    eof->end_column = cc + 1u;
    eof->offset = (uint32_t)colon;
    eof->length = 1u;
    LangToken tail_eof;
    memset(&tail_eof, 0, sizeof(tail_eof));
    tail_eof.kind = LANG_TOK_EOF;
    tail_eof.line = cl;
    tail_eof.column = cc + 1u;
    tail_eof.end_line = cl;
    tail_eof.end_column = cc + 1u;
    tail_eof.offset = (uint32_t)(colon + 1u);
    tail_eof.length = 0;
    if (!push_token(&lx, tail_eof)) {
      free(lx.tokens);
      lx.tokens = NULL;
      lex_stats_commit(&lx);
      return 1;
    }
  }
  *out_end = end;
  *out_tokens = lx.tokens;
  *out_count = lx.count;
  lex_stats_commit(&lx);
  return 0;
}

int lang_lex_buffer(const char *src, size_t len, const char *path,
                    LangToken **out_tokens, size_t *out_count,
                    LangDiag *out_diag) {
  return lang_lex_buffer_cancellable(src, len, path, out_tokens, out_count,
                                     out_diag, NULL, NULL, NULL);
}

int lang_lex_buffer_cancellable(const char *src, size_t len, const char *path,
                                LangToken **out_tokens, size_t *out_count,
                                LangDiag *out_diag, LangCancelFn cancel,
                                void *cancel_ud, int *out_cancelled) {
  if (out_cancelled != NULL) {
    *out_cancelled = 0;
  }
  LangDiag local_diag;
  LangDiag *diag = out_diag != NULL ? out_diag : &local_diag;
  lang_diag_init(diag);
  if (out_tokens != NULL) {
    *out_tokens = NULL;
  }
  if (out_count != NULL) {
    *out_count = 0;
  }
  LangSpan start_span;
  memset(&start_span, 0, sizeof(start_span));
  start_span.line = 1;
  start_span.column = 1;
  start_span.end_line = 1;
  start_span.end_column = 2;
  if (src == NULL && len != 0) {
    lang_diag_set(diag, "E0001", path, start_span, "invalid source buffer");
    return 1;
  }
  if (len > LANG_MAX_FILE_SIZE) {
    lang_diag_set(diag, "E0001", path, start_span,
                  "file exceeds maximum size (256 MiB)");
    return 1;
  }
  if (lex_apply_env_isa() != 0) {
    lang_diag_set(diag, "E0000", path, start_span,
                  "invalid or unsupported LANG_LEX_ISA");
    return 1;
  }
  Lexer lx;
  memset(&lx, 0, sizeof(lx));
  lx.src = src != NULL ? src : "";
  lx.len = len;
  lx.pos = 0;
  lx.line = 1;
  lx.column = 1;
  lx.path = path != NULL ? path : "<input>";
  lx.diag = diag;
  lx.isa = lang_lex_active_isa();
  lx.stats.buffers = 1;
  lx.stats.input_bytes = (uint64_t)len;
  lx.cancel = cancel;
  lx.cancel_ud = cancel_ud;
  if (!validate_source(&lx)) {
    lex_stats_commit(&lx);
    if (lx.cancelled) {
      if (out_cancelled != NULL) {
        *out_cancelled = 1;
      }
      return 2;
    }
    return 1;
  }
  if (len >= 3 && (unsigned char)lx.src[0] == 0xEFu &&
      (unsigned char)lx.src[1] == 0xBBu &&
      (unsigned char)lx.src[2] == 0xBFu) {
    lx.pos = 3;
  }
  if (!scan_all_tokens(&lx)) {
    lex_stats_commit(&lx);
    if (lx.cancelled) {
      if (out_cancelled != NULL) {
        *out_cancelled = 1;
      }
      return 2;
    }
    return 1;
  }
  if (out_tokens != NULL) {
    *out_tokens = lx.tokens;
  } else {
    free(lx.tokens);
  }
  if (out_count != NULL) {
    *out_count = lx.count;
  }
  lex_stats_commit(&lx);
  return 0;
}

void lang_tokens_free(LangToken *tokens) { free(tokens); }

const char *lang_token_kind_name(LangTokenKind kind) {
  switch (kind) {
    case LANG_TOK_EOF:
      return "end of file";
    case LANG_TOK_IDENT:
      return "identifier";
    case LANG_TOK_INT:
      return "integer literal";
    case LANG_TOK_FLOAT:
      return "float literal";
    case LANG_TOK_STRING:
      return "string literal";
    case LANG_TOK_KW_FN:
      return "'fn'";
    case LANG_TOK_KW_STRUCT:
      return "'struct'";
    case LANG_TOK_KW_ENUM:
      return "'enum'";
    case LANG_TOK_KW_TRAIT:
      return "'trait'";
    case LANG_TOK_KW_IMPL:
      return "'impl'";
    case LANG_TOK_KW_TYPE:
      return "'type'";
    case LANG_TOK_KW_CONST:
      return "'const'";
    case LANG_TOK_KW_GLOBAL:
      return "'global'";
    case LANG_TOK_KW_IMPORT:
      return "'import'";
    case LANG_TOK_KW_PUB:
      return "'pub'";
    case LANG_TOK_KW_RETURN:
      return "'return'";
    case LANG_TOK_KW_IF:
      return "'if'";
    case LANG_TOK_KW_ELSE:
      return "'else'";
    case LANG_TOK_KW_MATCH:
      return "'match'";
    case LANG_TOK_KW_WHILE:
      return "'while'";
    case LANG_TOK_KW_FOR:
      return "'for'";
    case LANG_TOK_KW_IN:
      return "'in'";
    case LANG_TOK_KW_EXTERN:
      return "'extern'";
    case LANG_TOK_KW_LOOP:
      return "'loop'";
    case LANG_TOK_KW_BREAK:
      return "'break'";
    case LANG_TOK_KW_CONTINUE:
      return "'continue'";
    case LANG_TOK_KW_DEFER:
      return "'defer'";
    case LANG_TOK_KW_ERRDEFER:
      return "'errdefer'";
    case LANG_TOK_KW_DROP:
      return "'drop'";
    case LANG_TOK_KW_UNCHECKED:
      return "'unchecked'";
    case LANG_TOK_KW_TEST:
      return "'test'";
    case LANG_TOK_KW_TRUE:
      return "'true'";
    case LANG_TOK_KW_FALSE:
      return "'false'";
    case LANG_TOK_KW_VIEW:
      return "'view'";
    case LANG_TOK_KW_MUT:
      return "'mut'";
    case LANG_TOK_KW_MOVE:
      return "'move'";
    case LANG_TOK_KW_LINEAR:
      return "'linear'";
    case LANG_TOK_KW_COPY:
      return "'copy'";
    case LANG_TOK_KW_AS:
      return "'as'";
    case LANG_TOK_KW_WHERE:
      return "'where'";
    case LANG_TOK_LPAREN:
      return "'('";
    case LANG_TOK_RPAREN:
      return "')'";
    case LANG_TOK_LBRACE:
      return "'{'";
    case LANG_TOK_RBRACE:
      return "'}'";
    case LANG_TOK_LBRACKET:
      return "'['";
    case LANG_TOK_RBRACKET:
      return "']'";
    case LANG_TOK_COMMA:
      return "','";
    case LANG_TOK_SEMI:
      return "';'";
    case LANG_TOK_COLON:
      return "':'";
    case LANG_TOK_COLONCOLON:
      return "'::'";
    case LANG_TOK_DOT:
      return "'.'";
    case LANG_TOK_DOTDOT:
      return "'..'";
    case LANG_TOK_ARROW:
      return "'->'";
    case LANG_TOK_FATARROW:
      return "'=>'";
    case LANG_TOK_PLUS:
      return "'+'";
    case LANG_TOK_MINUS:
      return "'-'";
    case LANG_TOK_STAR:
      return "'*'";
    case LANG_TOK_SLASH:
      return "'/'";
    case LANG_TOK_PERCENT:
      return "'%'";
    case LANG_TOK_AMP:
      return "'&'";
    case LANG_TOK_AMPAMP:
      return "'&&'";
    case LANG_TOK_PIPE:
      return "'|'";
    case LANG_TOK_PIPEPIPE:
      return "'||'";
    case LANG_TOK_CARET:
      return "'^'";
    case LANG_TOK_TILDE:
      return "'~'";
    case LANG_TOK_BANG:
      return "'!'";
    case LANG_TOK_LT:
      return "'<'";
    case LANG_TOK_GT:
      return "'>'";
    case LANG_TOK_LE:
      return "'<='";
    case LANG_TOK_GE:
      return "'>='";
    case LANG_TOK_EQEQ:
      return "'=='";
    case LANG_TOK_NE:
      return "'!='";
    case LANG_TOK_SHL:
      return "'<<'";
    case LANG_TOK_SHR:
      return "'>>'";
    case LANG_TOK_EQ:
      return "'='";
    case LANG_TOK_PLUSEQ:
      return "'+='";
    case LANG_TOK_MINUSEQ:
      return "'-='";
    case LANG_TOK_STAREQ:
      return "'*='";
    case LANG_TOK_SLASHEQ:
      return "'/='";
    case LANG_TOK_PERCENTEQ:
      return "'%='";
    case LANG_TOK_QUESTION:
      return "'?'";
    case LANG_TOK_QUESTIONQUESTION:
      return "'?" "?'";
    case LANG_TOK_AT:
      return "'@'";
    case LANG_TOK_HASH:
      return "'#'";
  }
  return "token";
}

const char *lang_int_suffix_name(LangIntSuffix suffix) {
  switch (suffix) {
    case LANG_INT_SUFFIX_NONE:
      return "";
    case LANG_INT_SUFFIX_I8:
      return "i8";
    case LANG_INT_SUFFIX_I16:
      return "i16";
    case LANG_INT_SUFFIX_I32:
      return "i32";
    case LANG_INT_SUFFIX_I64:
      return "i64";
    case LANG_INT_SUFFIX_U8:
      return "u8";
    case LANG_INT_SUFFIX_U16:
      return "u16";
    case LANG_INT_SUFFIX_U32:
      return "u32";
    case LANG_INT_SUFFIX_U64:
      return "u64";
    case LANG_INT_SUFFIX_ISIZE:
      return "isize";
    case LANG_INT_SUFFIX_USIZE:
      return "usize";
  }
  return "";
}

const char *lang_float_suffix_name(LangFloatSuffix suffix) {
  switch (suffix) {
    case LANG_FLOAT_SUFFIX_NONE:
      return "";
    case LANG_FLOAT_SUFFIX_F32:
      return "f32";
    case LANG_FLOAT_SUFFIX_F64:
      return "f64";
  }
  return "";
}
