#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
  const char *s;
  size_t n;
  size_t i;
  char *out;
  size_t on;
} Parser;

static void skip_ws(Parser *p) {
  while (p->i < p->n) {
    char c = p->s[p->i];
    if (c == ' ' || c == '\n' || c == '\r' || c == '\t') {
      p->i++;
    } else {
      break;
    }
  }
}

static void put(Parser *p, char c) { p->out[p->on++] = c; }

static int match_lit(Parser *p, const char *lit) {
  size_t len = strlen(lit);
  if (p->i + len > p->n) return 0;
  if (memcmp(p->s + p->i, lit, len) != 0) return 0;
  for (size_t k = 0; k < len; k++) put(p, lit[k]);
  p->i += len;
  return 1;
}

static int parse_string(Parser *p) {
  if (p->i >= p->n || p->s[p->i] != '"') return 0;
  put(p, p->s[p->i++]);
  while (p->i < p->n) {
    char c = p->s[p->i++];
    put(p, c);
    if (c == '\\') {
      if (p->i >= p->n) return 0;
      put(p, p->s[p->i++]);
    } else if (c == '"') {
      return 1;
    }
  }
  return 0;
}

static int parse_number(Parser *p) {
  if (p->i < p->n && p->s[p->i] == '-') put(p, p->s[p->i++]);
  if (p->i >= p->n || p->s[p->i] < '0' || p->s[p->i] > '9') return 0;
  put(p, p->s[p->i++]);
  while (p->i < p->n && p->s[p->i] >= '0' && p->s[p->i] <= '9') {
    put(p, p->s[p->i++]);
  }
  if (p->i < p->n && p->s[p->i] == '.') {
    put(p, p->s[p->i++]);
    if (p->i >= p->n || p->s[p->i] < '0' || p->s[p->i] > '9') return 0;
    while (p->i < p->n && p->s[p->i] >= '0' && p->s[p->i] <= '9') {
      put(p, p->s[p->i++]);
    }
  }
  if (p->i < p->n && (p->s[p->i] == 'e' || p->s[p->i] == 'E')) {
    put(p, p->s[p->i++]);
    if (p->i < p->n && (p->s[p->i] == '+' || p->s[p->i] == '-')) {
      put(p, p->s[p->i++]);
    }
    if (p->i >= p->n || p->s[p->i] < '0' || p->s[p->i] > '9') return 0;
    while (p->i < p->n && p->s[p->i] >= '0' && p->s[p->i] <= '9') {
      put(p, p->s[p->i++]);
    }
  }
  return 1;
}

static int parse_value(Parser *p);

static int parse_array(Parser *p) {
  put(p, '[');
  p->i++;
  skip_ws(p);
  if (p->i < p->n && p->s[p->i] == ']') {
    put(p, ']');
    p->i++;
    return 1;
  }
  for (;;) {
    if (!parse_value(p)) return 0;
    skip_ws(p);
    if (p->i >= p->n) return 0;
    if (p->s[p->i] == ',') {
      put(p, ',');
      p->i++;
      continue;
    }
    if (p->s[p->i] == ']') {
      put(p, ']');
      p->i++;
      return 1;
    }
    return 0;
  }
}

static int parse_object(Parser *p) {
  put(p, '{');
  p->i++;
  skip_ws(p);
  if (p->i < p->n && p->s[p->i] == '}') {
    put(p, '}');
    p->i++;
    return 1;
  }
  for (;;) {
    skip_ws(p);
    if (!parse_string(p)) return 0;
    skip_ws(p);
    if (p->i >= p->n || p->s[p->i] != ':') return 0;
    put(p, ':');
    p->i++;
    if (!parse_value(p)) return 0;
    skip_ws(p);
    if (p->i >= p->n) return 0;
    if (p->s[p->i] == ',') {
      put(p, ',');
      p->i++;
      continue;
    }
    if (p->s[p->i] == '}') {
      put(p, '}');
      p->i++;
      return 1;
    }
    return 0;
  }
}

static int parse_value(Parser *p) {
  skip_ws(p);
  if (p->i >= p->n) return 0;
  char c = p->s[p->i];
  if (c == '"') return parse_string(p);
  if (c == '{') return parse_object(p);
  if (c == '[') return parse_array(p);
  if (c == 't') return match_lit(p, "true");
  if (c == 'f') return match_lit(p, "false");
  if (c == 'n') return match_lit(p, "null");
  if (c == '-' || (c >= '0' && c <= '9')) return parse_number(p);
  return 0;
}

static int parse_doc(Parser *p) {
  if (!parse_value(p)) return 0;
  skip_ws(p);
  return p->i == p->n;
}

static uint64_t fnv1a32(const char *data, size_t len) {
  uint64_t h = UINT64_C(2166136261);
  for (size_t i = 0; i < len; i++) {
    h = ((h ^ (uint64_t)(unsigned char)data[i]) * UINT64_C(16777619)) & UINT64_C(4294967295);
  }
  return h;
}

int main(int argc, char **argv) {
  if (argc < 3) return 2;
  const char *doc = argv[1];
  size_t inlen = strlen(doc);
  uint64_t rounds = strtoull(argv[2], NULL, 10);
  uint64_t total_len = 0;
  uint64_t total_hash = 0;
  for (uint64_t r = 0; r < rounds; r++) {
    char *out = malloc(inlen + 1);
    if (out == NULL) return 1;
    Parser p = {doc, inlen, 0, out, 0};
    if (!parse_doc(&p)) {
      free(out);
      return 1;
    }
    total_len += (uint64_t)p.on;
    total_hash += fnv1a32(out, p.on);
    free(out);
  }
  printf("%" PRIu64 " %" PRIu64 "\n", total_len, total_hash);
  return 0;
}
