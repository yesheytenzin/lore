/* Deterministic lexer microbenchmark and parity probe.
 *
 * Builds with src/frontend/lexer.c and src/frontend/diag.c. Lexes each input
 * file once for a token/diagnostic hash, then times --repeat complete passes
 * after --warmup untimed passes. Output is one JSON object on stdout so the
 * Python runner can compare scalar/SSE2/AVX2 results byte-for-byte. */
#define _POSIX_C_SOURCE 200809L

#include "frontend/lexer.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef struct BenchFile {
  char *data;
  size_t len;
  const char *name;
} BenchFile;

static uint64_t fnv_bytes(uint64_t h, const void *data, size_t n) {
  const unsigned char *p = (const unsigned char *)data;
  for (size_t i = 0; i < n; i++) {
    h ^= (uint64_t)p[i];
    h *= 1099511628211ULL;
  }
  return h;
}

static uint64_t fnv_u64(uint64_t h, uint64_t value) {
  unsigned char b[8];
  for (int i = 0; i < 8; i++) {
    b[i] = (unsigned char)((value >> (8 * i)) & 0xFFu);
  }
  return fnv_bytes(h, b, sizeof(b));
}

static uint64_t fnv_token(uint64_t h, const LangToken *t) {
  h = fnv_u64(h, (uint64_t)t->kind);
  h = fnv_u64(h, (uint64_t)t->line);
  h = fnv_u64(h, (uint64_t)t->column);
  h = fnv_u64(h, (uint64_t)t->end_line);
  h = fnv_u64(h, (uint64_t)t->end_column);
  h = fnv_u64(h, (uint64_t)t->offset);
  h = fnv_u64(h, (uint64_t)t->length);
  h = fnv_u64(h, t->int_value);
  h = fnv_u64(h, (uint64_t)t->int_suffix);
  h = fnv_u64(h, (uint64_t)t->float_suffix);
  h = fnv_u64(h, (uint64_t)t->is_byte_string);
  h = fnv_u64(h, (uint64_t)t->is_interpolated);
  return h;
}

static uint64_t fnv_diag(uint64_t h, const LangDiag *d) {
  h = fnv_u64(h, (uint64_t)d->has_error);
  h = fnv_bytes(h, d->code, sizeof(d->code));
  h = fnv_bytes(h, d->message, sizeof(d->message));
  h = fnv_bytes(h, d->file, sizeof(d->file));
  h = fnv_u64(h, (uint64_t)d->span.line);
  h = fnv_u64(h, (uint64_t)d->span.column);
  h = fnv_u64(h, (uint64_t)d->span.end_line);
  h = fnv_u64(h, (uint64_t)d->span.end_column);
  h = fnv_u64(h, (uint64_t)d->span.offset);
  h = fnv_u64(h, (uint64_t)d->span.length);
  return h;
}

static int read_file(const char *path, BenchFile *out) {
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
  if (fseek(f, 0, SEEK_SET) != 0) {
    fclose(f);
    return -1;
  }
  size_t len = (size_t)sz;
  char *buf = (char *)malloc(len + 1u);
  if (buf == NULL) {
    fclose(f);
    return -1;
  }
  size_t got = len > 0 ? fread(buf, 1, len, f) : 0u;
  fclose(f);
  if (got != len) {
    free(buf);
    return -1;
  }
  buf[len] = '\0';
  out->data = buf;
  out->len = len;
  out->name = path;
  return 0;
}

static uint64_t now_ns(void) {
  struct timespec ts;
  if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
    return 0;
  }
  return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

static int parse_isa(const char *name, LangLexIsa *out) {
  if (strcmp(name, "auto") == 0) {
    *out = LANG_LEX_ISA_AUTO;
  } else if (strcmp(name, "scalar") == 0) {
    *out = LANG_LEX_ISA_SCALAR;
  } else if (strcmp(name, "sse2") == 0) {
    *out = LANG_LEX_ISA_SSE2;
  } else if (strcmp(name, "avx2") == 0) {
    *out = LANG_LEX_ISA_AVX2;
  } else {
    return -1;
  }
  return 0;
}

int main(int argc, char **argv) {
  const char *isa_name = "auto";
  unsigned repeat = 1;
  unsigned warmup = 0;
  int probe = 0;
  char **paths = (char **)calloc((size_t)argc, sizeof(char *));
  if (paths == NULL) {
    fprintf(stderr, "lexer_bench: out of memory\n");
    return 2;
  }
  size_t npaths = 0;
  for (int i = 1; i < argc; i++) {
    if (strcmp(argv[i], "--isa") == 0 && i + 1 < argc) {
      isa_name = argv[++i];
    } else if (strcmp(argv[i], "--repeat") == 0 && i + 1 < argc) {
      repeat = (unsigned)strtoul(argv[++i], NULL, 10);
    } else if (strcmp(argv[i], "--warmup") == 0 && i + 1 < argc) {
      warmup = (unsigned)strtoul(argv[++i], NULL, 10);
    } else if (strcmp(argv[i], "--probe") == 0) {
      probe = 1;
    } else if (argv[i][0] == '-') {
      fprintf(stderr, "lexer_bench: unknown argument %s\n", argv[i]);
      free(paths);
      return 2;
    } else {
      paths[npaths++] = argv[i];
    }
  }
  LangLexIsa requested = LANG_LEX_ISA_AUTO;
  if (parse_isa(isa_name, &requested) != 0) {
    fprintf(stderr, "lexer_bench: invalid ISA name %s\n", isa_name);
    free(paths);
    return 2;
  }
  int set_rc = lang_lex_set_isa(requested);
  if (probe) {
    int supported = set_rc == 0;
    LangLexIsa active = supported ? lang_lex_active_isa()
                                  : LANG_LEX_ISA_SCALAR;
    printf("{\"requested\":\"%s\",\"supported\":%s,\"active\":\"%s\"}\n",
           isa_name, supported ? "true" : "false",
           lang_lex_isa_name(active));
    free(paths);
    return 0;
  }
  if (set_rc != 0) {
    fprintf(stderr, "lexer_bench: ISA %s is unsupported on this build/host\n",
            isa_name);
    free(paths);
    return 3;
  }
  if (npaths == 0 || repeat == 0) {
    fprintf(stderr, "lexer_bench: need at least one file and --repeat > 0\n");
    free(paths);
    return 2;
  }
  BenchFile *files = (BenchFile *)calloc(npaths, sizeof(BenchFile));
  if (files == NULL) {
    fprintf(stderr, "lexer_bench: out of memory\n");
    free(paths);
    return 2;
  }
  uint64_t total_bytes = 0;
  for (size_t i = 0; i < npaths; i++) {
    if (read_file(paths[i], &files[i]) != 0) {
      fprintf(stderr, "lexer_bench: cannot read %s\n", paths[i]);
      for (size_t k = 0; k < i; k++) {
        free(files[k].data);
      }
      free(files);
      free(paths);
      return 2;
    }
    total_bytes += (uint64_t)files[i].len;
  }

  uint64_t hash = 1469598103934665603ULL;
  uint64_t tokens_per_pass = 0;
  uint64_t diag_errors = 0;
  for (size_t pass = 0; pass < warmup; pass++) {
    for (size_t i = 0; i < npaths; i++) {
      LangDiag diag;
      lang_diag_init(&diag);
      LangToken *tokens = NULL;
      size_t n = 0;
      (void)lang_lex_buffer(files[i].data, files[i].len, files[i].name,
                            &tokens, &n, &diag);
      lang_tokens_free(tokens);
    }
  }
  for (size_t i = 0; i < npaths; i++) {
    LangDiag diag;
    lang_diag_init(&diag);
    LangToken *tokens = NULL;
    size_t n = 0;
    int rc = lang_lex_buffer(files[i].data, files[i].len, files[i].name,
                             &tokens, &n, &diag);
    hash = fnv_u64(hash, (uint64_t)(uint32_t)rc);
    hash = fnv_u64(hash, (uint64_t)n);
    for (size_t k = 0; k < n; k++) {
      hash = fnv_token(hash, &tokens[k]);
    }
    hash = fnv_diag(hash, &diag);
    tokens_per_pass += (uint64_t)n;
    if (rc != 0) {
      diag_errors++;
    }
    lang_tokens_free(tokens);
  }

  lang_lex_stats_reset();
  uint64_t t0 = now_ns();
  for (unsigned pass = 0; pass < repeat; pass++) {
    for (size_t i = 0; i < npaths; i++) {
      LangDiag diag;
      lang_diag_init(&diag);
      LangToken *tokens = NULL;
      size_t n = 0;
      (void)lang_lex_buffer(files[i].data, files[i].len, files[i].name,
                            &tokens, &n, &diag);
      lang_tokens_free(tokens);
    }
  }
  uint64_t t1 = now_ns();
  LangLexStats st;
  lang_lex_stats(&st);
  uint64_t elapsed = t1 >= t0 ? t1 - t0 : 1u;
  double tokens_per_sec =
      (double)(tokens_per_pass * (uint64_t)repeat) * 1e9 / (double)elapsed;
  double bytes_per_sec =
      (double)(total_bytes * (uint64_t)repeat) * 1e9 / (double)elapsed;
  printf("{\"schema_version\":1,\"isa\":\"%s\",\"active_isa\":\"%s\","
         "\"files\":%zu,\"bytes_per_pass\":%llu,"
         "\"tokens_per_pass\":%llu,\"diag_errors\":%llu,"
         "\"token_hash\":\"0x%016llx\",\"warmup\":%u,\"repeat\":%u,"
         "\"elapsed_ns\":%llu,\"tokens_per_sec\":%.3f,"
         "\"bytes_per_sec\":%.3f,",
         isa_name, lang_lex_isa_name(lang_lex_active_isa()), npaths,
         (unsigned long long)total_bytes,
         (unsigned long long)tokens_per_pass,
         (unsigned long long)diag_errors, (unsigned long long)hash, warmup,
         repeat, (unsigned long long)elapsed, tokens_per_sec, bytes_per_sec);
  printf("\"stats\":{\"buffers\":%llu,\"input_bytes\":%llu,"
         "\"tokens\":%llu,\"scan_bytes\":%llu,\"simd_bytes\":%llu,"
         "\"scalar_bytes\":%llu,\"ident_scan_bytes\":%llu,"
         "\"number_scan_bytes\":%llu,\"whitespace_scan_bytes\":%llu,"
         "\"comment_scan_bytes\":%llu,\"simd_blocks_sse2\":%llu,"
         "\"simd_blocks_avx2\":%llu}}\n",
         (unsigned long long)st.buffers,
         (unsigned long long)st.input_bytes,
         (unsigned long long)st.tokens,
         (unsigned long long)st.scan_bytes,
         (unsigned long long)st.simd_bytes,
         (unsigned long long)st.scalar_bytes,
         (unsigned long long)st.ident_scan_bytes,
         (unsigned long long)st.number_scan_bytes,
         (unsigned long long)st.whitespace_scan_bytes,
         (unsigned long long)st.comment_scan_bytes,
         (unsigned long long)st.simd_blocks_sse2,
         (unsigned long long)st.simd_blocks_avx2);
  for (size_t i = 0; i < npaths; i++) {
    free(files[i].data);
  }
  free(files);
  free(paths);
  return diag_errors == 0 ? 0 : 1;
}
