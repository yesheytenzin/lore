#include "lint.h"

#include "../frontend/ast.h"
#include "../frontend/lexer.h"
#include "../frontend/parser.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LINT_MAX_FINDINGS 100000u

typedef struct LintCtx {
  unsigned char *suppressed;
  size_t suppressed_cap;
  LangLintFinding *list;
  size_t count;
  size_t cap;
  int oom;
} LintCtx;

/* ---- comment suppression directives ---------------------------------- */

static int ident_char(unsigned char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
         (c >= '0' && c <= '9') || c == '_';
}

static int contains_code_token(const char *s, size_t len) {
  /* Look for W0101 (or '*' / "all") as a delimited token. */
  for (size_t i = 0; i < len; i++) {
    if (s[i] == '*') {
      return 1;
    }
    while (i < len && (s[i] == ',' || s[i] == ' ' || s[i] == '\t' ||
                       s[i] == '\n' || s[i] == '\r')) {
      i++;
    }
    size_t start = i;
    while (i < len && ident_char((unsigned char)s[i])) {
      i++;
    }
    size_t n = i - start;
    if (n == 5u && memcmp(s + start, "W0101", 5u) == 0) {
      return 1;
    }
    if (n == 3u && memcmp(s + start, "all", 3u) == 0) {
      return 1;
    }
  }
  return 0;
}

/* Returns 1 when the comment text contains an @allow/@suppress directive that
 * applies to W0101. */
static int comment_allows(const char *text, size_t len) {
  /* Alternate form: a suppression comment that mentions W0199 together with
   * the suppressed code, e.g. `// W0199 allow W0101`. */
  int has_w0199 = 0;
  int has_w0101 = 0;
  for (size_t i = 0; i + 5u <= len; i++) {
    if (memcmp(text + i, "W0199", 5u) == 0) {
      has_w0199 = 1;
    }
    if (memcmp(text + i, "W0101", 5u) == 0) {
      has_w0101 = 1;
    }
  }
  if (has_w0199 && has_w0101) {
    return 1;
  }
  for (size_t i = 0; i < len; i++) {
    if (text[i] != '@') {
      continue;
    }
    size_t j = i + 1u;
    size_t kw_len = 0;
    if (j + 5u <= len && memcmp(text + j, "allow", 5u) == 0) {
      kw_len = 5u;
    } else if (j + 8u <= len && memcmp(text + j, "suppress", 8u) == 0) {
      kw_len = 8u;
    } else {
      continue;
    }
    j += kw_len;
    while (j < len && (text[j] == ' ' || text[j] == '\t')) {
      j++;
    }
    if (j < len && (text[j] == ':' || text[j] == '=')) {
      j++;
      while (j < len && (text[j] == ' ' || text[j] == '\t')) {
        j++;
      }
    }
    size_t spec_start = j;
    size_t spec_end = len;
    if (j < len && text[j] == '(') {
      spec_start = j + 1u;
      spec_end = spec_start;
      while (spec_end < len && text[spec_end] != ')' &&
             text[spec_end] != '\n' && text[spec_end] != '\r') {
        spec_end++;
      }
    } else {
      while (spec_end > spec_start &&
             (text[spec_end - 1u] == '\n' || text[spec_end - 1u] == '\r')) {
        spec_end--;
      }
    }
    if (contains_code_token(text + spec_start, spec_end - spec_start)) {
      return 1;
    }
    i = spec_end;
  }
  return 0;
}

static void mark_suppression(LintCtx *ctx, uint32_t line) {
  if (ctx->suppressed == NULL) {
    return;
  }
  if ((size_t)line < ctx->suppressed_cap) {
    ctx->suppressed[line] = 1;
  }
  if ((size_t)line + 1u < ctx->suppressed_cap) {
    ctx->suppressed[line + 1u] = 1;
  }
}

/* Scan a gap between tokens for comments carrying suppression directives. */
static void scan_directive_gap(const char *src, size_t end, size_t *pos_io,
                               uint32_t *line_io, LintCtx *ctx) {
  size_t i = *pos_io;
  uint32_t line = *line_io;
  while (i < end) {
    unsigned char c = (unsigned char)src[i];
    if (i == 0 && end >= 3u && (unsigned char)src[0] == 0xEFu &&
        (unsigned char)src[1] == 0xBBu && (unsigned char)src[2] == 0xBFu) {
      i += 3u;
      continue;
    }
    if (c == '\r') {
      i++;
      if (i < end && src[i] == '\n') {
        i++;
      }
      line++;
      continue;
    }
    if (c == '\n') {
      i++;
      line++;
      continue;
    }
    if (c == ' ' || c == '\t') {
      i++;
      continue;
    }
    if (c == '/' && i + 1u < end && src[i + 1u] == '/') {
      size_t start = i;
      uint32_t sl = line;
      i += 2u;
      while (i < end && src[i] != '\n' && src[i] != '\r') {
        i++;
      }
      if (comment_allows(src + start, i - start)) {
        mark_suppression(ctx, sl);
      }
      continue;
    }
    if (c == '/' && i + 1u < end && src[i + 1u] == '*') {
      size_t start = i;
      uint32_t sl = line;
      unsigned depth = 1u;
      i += 2u;
      while (i < end && depth > 0) {
        if (src[i] == '/' && i + 1u < end && src[i + 1u] == '*') {
          depth++;
          i += 2u;
        } else if (src[i] == '*' && i + 1u < end && src[i + 1u] == '/') {
          depth--;
          i += 2u;
        } else if (src[i] == '\r') {
          i++;
          if (i < end && src[i] == '\n') {
            i++;
          }
          line++;
        } else if (src[i] == '\n') {
          i++;
          line++;
        } else {
          i++;
        }
      }
      if (comment_allows(src + start, i - start)) {
        mark_suppression(ctx, sl);
      }
      continue;
    }
    i++;
  }
  *pos_io = i;
  *line_io = line;
}

/* ---- AST traversal ---------------------------------------------------- */

static int is_pure_expr(const LangExpr *e) {
  if (e == NULL) {
    return 0;
  }
  switch (e->kind) {
    case LANG_EXPR_INT:
    case LANG_EXPR_FLOAT:
    case LANG_EXPR_BOOL:
    case LANG_EXPR_STRING:
    case LANG_EXPR_IDENT:
    case LANG_EXPR_PATH:
      return 1;
    case LANG_EXPR_UNARY:
      return is_pure_expr(e->as.unary.operand);
    case LANG_EXPR_BINARY:
      return is_pure_expr(e->as.binary.lhs) &&
             is_pure_expr(e->as.binary.rhs);
    case LANG_EXPR_FIELD:
      return is_pure_expr(e->as.field.base);
    case LANG_EXPR_CAST:
      return is_pure_expr(e->as.cast.operand);
    case LANG_EXPR_ARRAY: {
      for (size_t i = 0; i < e->as.array.count; i++) {
        if (!is_pure_expr(e->as.array.elems[i])) {
          return 0;
        }
      }
      return 1;
    }
    case LANG_EXPR_COALESCE:
      return is_pure_expr(e->as.coalesce.lhs) &&
             is_pure_expr(e->as.coalesce.rhs);
    case LANG_EXPR_TRY:
    case LANG_EXPR_ASSIGN:
    case LANG_EXPR_CALL:
    case LANG_EXPR_INDEX:
    case LANG_EXPR_BLOCK:
    case LANG_EXPR_SPAWN:
      return 0;
  }
  return 0;
}

static void walk_block(LintCtx *ctx, const LangBlock *blk);
static void walk_stmt(LintCtx *ctx, const LangStmt *st);
static void walk_expr(LintCtx *ctx, const LangExpr *e);
static void walk_item(LintCtx *ctx, const LangItem *item);

static void add_finding(LintCtx *ctx, const LangStmt *st,
                        const LangExpr *e) {
  if (ctx->suppressed != NULL) {
    if ((size_t)e->span.line < ctx->suppressed_cap &&
        ctx->suppressed[e->span.line]) {
      return;
    }
    if ((size_t)st->span.line < ctx->suppressed_cap &&
        ctx->suppressed[st->span.line]) {
      return;
    }
  }
  if (ctx->count >= LINT_MAX_FINDINGS) {
    return;
  }
  if (ctx->count == ctx->cap) {
    size_t cap = ctx->cap == 0 ? 16u : ctx->cap * 2u;
    if (cap > LINT_MAX_FINDINGS) {
      cap = LINT_MAX_FINDINGS;
    }
    LangLintFinding *grown =
        (LangLintFinding *)realloc(ctx->list, cap * sizeof(*grown));
    if (grown == NULL) {
      ctx->oom = 1;
      return;
    }
    ctx->list = grown;
    ctx->cap = cap;
  }
  LangLintFinding *f = &ctx->list[ctx->count++];
  memset(f, 0, sizeof(*f));
  f->offset = (size_t)st->span.offset;
  f->length = (size_t)st->span.length;
  f->span = e->span;
  f->code = "W0101";
  f->message = "unused value: expression result is ignored";
}

static void walk_block(LintCtx *ctx, const LangBlock *blk) {
  if (blk == NULL) {
    return;
  }
  for (size_t i = 0; i < blk->count; i++) {
    walk_stmt(ctx, blk->stmts[i]);
  }
}

static void walk_match_arm(LintCtx *ctx, const LangMatchArm *arm) {
  if (arm->guard != NULL) {
    walk_expr(ctx, arm->guard);
  }
  if (arm->block != NULL) {
    walk_block(ctx, arm->block);
  }
  if (arm->expr != NULL) {
    walk_expr(ctx, arm->expr);
  }
}

static void walk_stmt(LintCtx *ctx, const LangStmt *st) {
  if (st == NULL) {
    return;
  }
  switch (st->kind) {
    case LANG_STMT_LOCAL:
      if (st->as.local.init != NULL) {
        walk_expr(ctx, st->as.local.init);
      }
      break;
    case LANG_STMT_EXPR:
      if (is_pure_expr(st->as.expr_stmt.expr)) {
        add_finding(ctx, st, st->as.expr_stmt.expr);
      }
      walk_expr(ctx, st->as.expr_stmt.expr);
      break;
    case LANG_STMT_IF:
      walk_expr(ctx, st->as.if_stmt.cond);
      walk_block(ctx, st->as.if_stmt.then_block);
      if (st->as.if_stmt.else_if != NULL) {
        walk_stmt(ctx, st->as.if_stmt.else_if);
      }
      walk_block(ctx, st->as.if_stmt.else_block);
      break;
    case LANG_STMT_WHILE:
      walk_expr(ctx, st->as.while_stmt.cond);
      walk_block(ctx, st->as.while_stmt.body);
      break;
    case LANG_STMT_FOR:
      walk_expr(ctx, st->as.for_stmt.iter);
      walk_block(ctx, st->as.for_stmt.body);
      break;
    case LANG_STMT_LOOP:
      walk_block(ctx, st->as.loop_stmt.body);
      break;
    case LANG_STMT_RETURN:
      if (st->as.return_stmt.value != NULL) {
        walk_expr(ctx, st->as.return_stmt.value);
      }
      break;
    case LANG_STMT_BREAK:
    case LANG_STMT_CONTINUE:
      break;
    case LANG_STMT_DEFER:
      walk_block(ctx, st->as.defer_stmt.body);
      break;
    case LANG_STMT_UNCHECKED:
      walk_expr(ctx, st->as.unchecked_stmt.requires);
      walk_block(ctx, st->as.unchecked_stmt.body);
      break;
    case LANG_STMT_SCOPE:
      walk_block(ctx, st->as.scope_stmt.body);
      break;
    case LANG_STMT_MATCH:
      walk_expr(ctx, st->as.match_stmt.scrutinee);
      for (size_t i = 0; i < st->as.match_stmt.n_arms; i++) {
        walk_match_arm(ctx, &st->as.match_stmt.arms[i]);
      }
      break;
  }
}

static void walk_expr(LintCtx *ctx, const LangExpr *e) {
  if (e == NULL) {
    return;
  }
  switch (e->kind) {
    case LANG_EXPR_INT:
    case LANG_EXPR_FLOAT:
    case LANG_EXPR_BOOL:
    case LANG_EXPR_STRING:
    case LANG_EXPR_IDENT:
    case LANG_EXPR_PATH:
      break;
    case LANG_EXPR_UNARY:
      walk_expr(ctx, e->as.unary.operand);
      break;
    case LANG_EXPR_BINARY:
      walk_expr(ctx, e->as.binary.lhs);
      walk_expr(ctx, e->as.binary.rhs);
      break;
    case LANG_EXPR_ASSIGN:
      walk_expr(ctx, e->as.assign.target);
      walk_expr(ctx, e->as.assign.value);
      break;
    case LANG_EXPR_CALL:
      walk_expr(ctx, e->as.call.callee);
      for (size_t i = 0; i < e->as.call.n_args; i++) {
        walk_expr(ctx, e->as.call.args[i]);
      }
      break;
    case LANG_EXPR_INDEX:
      walk_expr(ctx, e->as.index.base);
      walk_expr(ctx, e->as.index.index);
      break;
    case LANG_EXPR_FIELD:
      walk_expr(ctx, e->as.field.base);
      break;
    case LANG_EXPR_ARRAY:
      for (size_t i = 0; i < e->as.array.count; i++) {
        walk_expr(ctx, e->as.array.elems[i]);
      }
      break;
    case LANG_EXPR_BLOCK:
      walk_block(ctx, e->as.block.block);
      break;
    case LANG_EXPR_CAST:
      walk_expr(ctx, e->as.cast.operand);
      break;
    case LANG_EXPR_TRY:
      walk_expr(ctx, e->as.try_expr.operand);
      break;
    case LANG_EXPR_COALESCE:
      walk_expr(ctx, e->as.coalesce.lhs);
      walk_expr(ctx, e->as.coalesce.rhs);
      break;
    case LANG_EXPR_SPAWN:
      walk_expr(ctx, e->as.spawn.call);
      break;
  }
}

static void walk_item(LintCtx *ctx, const LangItem *item) {
  if (item == NULL) {
    return;
  }
  switch (item->kind) {
    case LANG_ITEM_FN:
      for (size_t i = 0; i < item->as.fn.n_contracts; i++) {
        if (item->as.fn.contracts[i].expr != NULL) {
          walk_expr(ctx, item->as.fn.contracts[i].expr);
        }
      }
      walk_block(ctx, item->as.fn.body);
      break;
    case LANG_ITEM_CONST:
    case LANG_ITEM_GLOBAL:
      if (item->as.const_decl.init != NULL) {
        walk_expr(ctx, item->as.const_decl.init);
      }
      break;
    case LANG_ITEM_DROP:
      walk_block(ctx, item->as.drop_decl.body);
      break;
    case LANG_ITEM_TEST:
      walk_block(ctx, item->as.test_decl.body);
      break;
    case LANG_ITEM_IMPL:
      for (size_t i = 0; i < item->as.methods.n_methods; i++) {
        walk_item(ctx, item->as.methods.methods[i]);
      }
      break;
    case LANG_ITEM_STRUCT:
    case LANG_ITEM_ENUM:
    case LANG_ITEM_TRAIT:
    case LANG_ITEM_TYPE:
    case LANG_ITEM_EXTERN:
      break;
  }
}

static int cmp_findings(const void *a, const void *b) {
  const LangLintFinding *fa = (const LangLintFinding *)a;
  const LangLintFinding *fb = (const LangLintFinding *)b;
  if (fa->span.line != fb->span.line) {
    return fa->span.line < fb->span.line ? -1 : 1;
  }
  if (fa->span.column != fb->span.column) {
    return fa->span.column < fb->span.column ? -1 : 1;
  }
  if (fa->offset != fb->offset) {
    return fa->offset < fb->offset ? -1 : 1;
  }
  return 0;
}

static size_t count_lines(const char *src, size_t len) {
  size_t lines = 1;
  size_t i = 0;
  while (i < len) {
    if (src[i] == '\r') {
      i++;
      if (i < len && src[i] == '\n') {
        i++;
      }
      lines++;
    } else if (src[i] == '\n') {
      i++;
      lines++;
    } else {
      i++;
    }
  }
  return lines;
}

int lang_lint_findings(const char *src, size_t len, const char *path,
                       LangLintFinding **out, size_t *out_count,
                       LangDiag *out_diag) {
  LangDiag local_diag;
  LangDiag *diag = out_diag != NULL ? out_diag : &local_diag;
  lang_diag_init(diag);
  if (out != NULL) {
    *out = NULL;
  }
  if (out_count != NULL) {
    *out_count = 0;
  }
  if (src == NULL && len != 0) {
    return 1;
  }
  if (src == NULL) {
    src = "";
  }
  const char *p = path != NULL ? path : "<input>";

  LangToken *tokens = NULL;
  size_t n_tokens = 0;
  if (lang_lex_buffer(src, len, p, &tokens, &n_tokens, diag) != 0) {
    lang_tokens_free(tokens);
    return 1;
  }
  LangModule *mod = NULL;
  if (lang_parse_tokens(p, src, tokens, n_tokens, &mod, diag) != 0) {
    lang_tokens_free(tokens);
    return 1;
  }

  size_t total_lines = count_lines(src, len);
  LintCtx ctx;
  memset(&ctx, 0, sizeof(ctx));
  ctx.suppressed_cap = total_lines + 4u;
  ctx.suppressed = (unsigned char *)calloc(ctx.suppressed_cap, 1u);
  if (ctx.suppressed == NULL) {
    lang_module_free(mod);
    lang_tokens_free(tokens);
    return 1;
  }

  /* Scan comments between tokens for suppression directives. */
  size_t pos = 0;
  uint32_t line = 1;
  for (size_t i = 0; i < n_tokens; i++) {
    if (tokens[i].kind == LANG_TOK_EOF) {
      break;
    }
    size_t off = (size_t)tokens[i].offset;
    if (off < pos || off > len) {
      break;
    }
    scan_directive_gap(src, off, &pos, &line, &ctx);
    pos = off + (size_t)tokens[i].length;
    line = tokens[i].end_line;
  }
  scan_directive_gap(src, len, &pos, &line, &ctx);

  for (size_t i = 0; i < mod->n_items; i++) {
    walk_item(&ctx, mod->items[i]);
  }

  lang_module_free(mod);
  lang_tokens_free(tokens);

  if (ctx.oom) {
    free(ctx.list);
    free(ctx.suppressed);
    return 1;
  }
  if (ctx.count > 1) {
    qsort(ctx.list, ctx.count, sizeof(*ctx.list), cmp_findings);
  }
  free(ctx.suppressed);
  if (out != NULL) {
    *out = ctx.list;
  } else {
    free(ctx.list);
  }
  if (out_count != NULL) {
    *out_count = ctx.count;
  }
  return 0;
}

void lang_lint_findings_free(LangLintFinding *findings) { free(findings); }

/* ---- file / JSON output ----------------------------------------------- */

static void print_json_string(FILE *out, const char *s) {
  fputc('"', out);
  for (const unsigned char *p = (const unsigned char *)s; p != NULL && *p != '\0';
       p++) {
    unsigned char c = *p;
    switch (c) {
      case '"':
        fputs("\\\"", out);
        break;
      case '\\':
        fputs("\\\\", out);
        break;
      case '\n':
        fputs("\\n", out);
        break;
      case '\r':
        fputs("\\r", out);
        break;
      case '\t':
        fputs("\\t", out);
        break;
      case '\b':
        fputs("\\b", out);
        break;
      case '\f':
        fputs("\\f", out);
        break;
      default:
        if (c < 0x20u) {
          fprintf(out, "\\u%04x", (unsigned)c);
        } else {
          fputc((int)c, out);
        }
        break;
    }
  }
  fputc('"', out);
}

static void emit_diag_json_item(FILE *out, const char *code,
                                const char *message, const char *file,
                                const LangSpan *span, const char *severity) {
  fputs("{\"code\":", out);
  print_json_string(out, code);
  fputs(",\"message\":", out);
  print_json_string(out, message);
  fputs(",\"file\":", out);
  print_json_string(out, file);
  fprintf(out, ",\"line\":%lu,\"column\":%lu,\"end_line\":%lu,"
               "\"end_column\":%lu,\"severity\":",
          (unsigned long)span->line, (unsigned long)span->column,
          (unsigned long)span->end_line, (unsigned long)span->end_column);
  print_json_string(out, severity);
  fputc('}', out);
}

static void find_line_bounds(const char *src, size_t len, uint32_t line,
                             size_t *out_start, size_t *out_end) {
  size_t start = 0;
  size_t pos = 0;
  uint32_t cur = 1;
  while (cur < line && pos < len) {
    unsigned char c = (unsigned char)src[pos];
    pos++;
    if (c == '\r') {
      if (pos < len && src[pos] == '\n') {
        pos++;
      }
      cur++;
      start = pos;
    } else if (c == '\n') {
      cur++;
      start = pos;
    }
  }
  size_t end = start;
  while (end < len && src[end] != '\n' && src[end] != '\r') {
    end++;
  }
  *out_start = start;
  *out_end = end;
}

static void render_warning_human(FILE *out, const char *src, size_t len,
                                 const char *file, const char *code,
                                 const char *message, const LangSpan *span) {
  fprintf(out, "%s:%lu:%lu: warning: %s [%s]\n", file,
          (unsigned long)span->line, (unsigned long)span->column, message, code);
  size_t start = 0;
  size_t end = 0;
  find_line_bounds(src, len, span->line, &start, &end);
  if (start >= end || start >= len) {
    return;
  }
  size_t line_len = end - start;
  if (line_len > 1000u) {
    line_len = 1000u;
  }
  fputs("  ", out);
  fwrite(src + start, 1, line_len, out);
  fputc('\n', out);
  uint32_t col = span->column > 0 ? span->column - 1u : 0u;
  if (col > 500u) {
    col = 500u;
  }
  fputs("  ", out);
  for (uint32_t i = 0; i < col; i++) {
    fputc(' ', out);
  }
  fputs("^\n", out);
}

/* Returns 0 ok, -1 I/O error, -2 too large. */
static int read_whole_file(const char *path, char **out_buf, size_t *out_len) {
  *out_buf = NULL;
  *out_len = 0;
  FILE *f = fopen(path, "rb");
  if (f == NULL) {
    return -1;
  }
  if (fseek(f, 0, SEEK_END) != 0) {
    fclose(f);
    return -1;
  }
  long sz = ftell(f);
  if (sz < 0) {
    fclose(f);
    return -1;
  }
  if ((unsigned long long)sz > (unsigned long long)LANG_MAX_FILE_SIZE) {
    fclose(f);
    return -2;
  }
  if (fseek(f, 0, SEEK_SET) != 0) {
    fclose(f);
    return -1;
  }
  size_t n = (size_t)sz;
  char *buf = (char *)malloc(n + 1u);
  if (buf == NULL) {
    fclose(f);
    return -1;
  }
  size_t got = 0;
  if (n > 0) {
    got = fread(buf, 1, n, f);
  }
  if (got != n || ferror(f)) {
    free(buf);
    fclose(f);
    return -1;
  }
  fclose(f);
  buf[n] = '\0';
  *out_buf = buf;
  *out_len = n;
  return 0;
}

int lang_lint_file(const char *path, int json) {
  if (path == NULL) {
    fprintf(stderr, "lang: error: missing input file for 'lint'\n");
    return 2;
  }
  char *src = NULL;
  size_t len = 0;
  int rr = read_whole_file(path, &src, &len);
  if (rr == -2) {
    LangDiag d;
    lang_diag_init(&d);
    LangSpan sp;
    memset(&sp, 0, sizeof(sp));
    sp.line = 1;
    sp.column = 1;
    sp.end_line = 1;
    sp.end_column = 2;
    (void)lang_diag_set(&d, "E0001", path, sp,
                        "file exceeds maximum size (256 MiB)");
    if (json) {
      fputs("{\"schema_version\":1,\"diagnostics\":[", stdout);
      emit_diag_json_item(stdout, d.code, d.message, d.file, &d.span, "error");
      fputs("]}\n", stdout);
    } else {
      lang_diag_render_human(stderr, &d, NULL, 0);
    }
    return 1;
  }
  if (rr != 0) {
    fprintf(stderr, "lang: error: cannot read '%s': %s\n", path,
            strerror(errno));
    return 2;
  }

  LangLintFinding *findings = NULL;
  size_t count = 0;
  LangDiag diag;
  lang_diag_init(&diag);
  if (lang_lint_findings(src, len, path, &findings, &count, &diag) != 0) {
    if (diag.has_error) {
      if (json) {
        fputs("{\"schema_version\":1,\"diagnostics\":[", stdout);
        emit_diag_json_item(stdout, diag.code, diag.message, diag.file,
                            &diag.span, "error");
        fputs("]}\n", stdout);
      } else {
        lang_diag_render_human(stderr, &diag, src, len);
      }
    } else {
      fprintf(stderr, "lang: error: failed to lint '%s'\n", path);
    }
    free(src);
    return 1;
  }

  if (json) {
    fputs("{\"schema_version\":1,\"diagnostics\":[", stdout);
    for (size_t i = 0; i < count; i++) {
      if (i > 0) {
        fputc(',', stdout);
      }
      emit_diag_json_item(stdout, findings[i].code, findings[i].message, path,
                          &findings[i].span, "warning");
    }
    fputs("]}\n", stdout);
  } else {
    for (size_t i = 0; i < count; i++) {
      render_warning_human(stderr, src, len, path, findings[i].code,
                           findings[i].message, &findings[i].span);
    }
  }

  lang_lint_findings_free(findings);
  free(src);
  return count > 0 ? 1 : 0;
}
