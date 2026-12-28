#include "json.h"

#include <errno.h>
#include <limits.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- growable buffer -------------------------------------------------- */

void sb_init(StrBuf *sb) {
  sb->data = NULL;
  sb->len = 0;
  sb->cap = 0;
}

void sb_free(StrBuf *sb) {
  free(sb->data);
  sb->data = NULL;
  sb->len = 0;
  sb->cap = 0;
}

int sb_reserve(StrBuf *sb, size_t extra) {
  if (extra > SIZE_MAX - sb->len - 1u) {
    return -1;
  }
  size_t need = sb->len + extra + 1u;
  if (need <= sb->cap) {
    return 0;
  }
  size_t cap = sb->cap == 0 ? 64u : sb->cap;
  while (cap < need) {
    if (cap > SIZE_MAX / 2u) {
      cap = need;
      break;
    }
    cap *= 2u;
  }
  char *p = (char *)realloc(sb->data, cap);
  if (p == NULL) {
    return -1;
  }
  sb->data = p;
  sb->cap = cap;
  if (sb->len == 0) {
    sb->data[0] = '\0';
  }
  return 0;
}

int sb_append(StrBuf *sb, const char *data, size_t len) {
  if (sb_reserve(sb, len) != 0) {
    return -1;
  }
  if (len > 0) {
    memcpy(sb->data + sb->len, data, len);
    sb->len += len;
  }
  sb->data[sb->len] = '\0';
  return 0;
}

int sb_puts(StrBuf *sb, const char *s) {
  return sb_append(sb, s, strlen(s));
}

int sb_putc(StrBuf *sb, char c) {
  return sb_append(sb, &c, 1);
}

int sb_printf(StrBuf *sb, const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  va_list ap2;
  va_copy(ap2, ap);
  int n = vsnprintf(NULL, 0, fmt, ap);
  va_end(ap);
  if (n < 0) {
    va_end(ap2);
    return -1;
  }
  size_t need = (size_t)n;
  if (sb_reserve(sb, need) != 0) {
    va_end(ap2);
    return -1;
  }
  int w = vsnprintf(sb->data + sb->len, sb->cap - sb->len, fmt, ap2);
  va_end(ap2);
  if (w < 0 || (size_t)w != need) {
    return -1;
  }
  sb->len += need;
  return 0;
}

char *sb_take(StrBuf *sb) {
  char *p = sb->data;
  sb->data = NULL;
  sb->len = 0;
  sb->cap = 0;
  return p;
}

/* ---- JSON string output ---------------------------------------------- */

int json_append_string(StrBuf *sb, const char *s, size_t len) {
  if (sb_putc(sb, '"') != 0) {
    return -1;
  }
  for (size_t i = 0; i < len; i++) {
    unsigned char c = (unsigned char)s[i];
    const char *esc = NULL;
    switch (c) {
      case '"':
        esc = "\\\"";
        break;
      case '\\':
        esc = "\\\\";
        break;
      case '\b':
        esc = "\\b";
        break;
      case '\f':
        esc = "\\f";
        break;
      case '\n':
        esc = "\\n";
        break;
      case '\r':
        esc = "\\r";
        break;
      case '\t':
        esc = "\\t";
        break;
      default:
        break;
    }
    if (esc != NULL) {
      if (sb_puts(sb, esc) != 0) {
        return -1;
      }
    } else if (c < 0x20u) {
      if (sb_printf(sb, "\\u%04x", (unsigned)c) != 0) {
        return -1;
      }
    } else {
      if (sb_putc(sb, (char)c) != 0) {
        return -1;
      }
    }
  }
  return sb_putc(sb, '"');
}

int json_append_cstr(StrBuf *sb, const char *s) {
  return json_append_string(sb, s, strlen(s));
}

int json_write_value(StrBuf *sb, const JsonValue *v) {
  if (v == NULL) {
    return sb_puts(sb, "null");
  }
  switch (v->type) {
    case JSON_NULL:
      return sb_puts(sb, "null");
    case JSON_BOOL:
      return sb_puts(sb, v->as.boolean ? "true" : "false");
    case JSON_NUMBER:
      return sb_puts(sb, v->as.number.raw != NULL ? v->as.number.raw : "0");
    case JSON_STRING:
      return json_append_string(sb, v->as.string.ptr, v->as.string.len);
    case JSON_ARRAY:
      if (sb_putc(sb, '[') != 0) {
        return -1;
      }
      for (size_t i = 0; i < v->as.array.count; i++) {
        if (i > 0 && sb_putc(sb, ',') != 0) {
          return -1;
        }
        if (json_write_value(sb, v->as.array.items[i]) != 0) {
          return -1;
        }
      }
      return sb_putc(sb, ']');
    case JSON_OBJECT:
      if (sb_putc(sb, '{') != 0) {
        return -1;
      }
      for (size_t i = 0; i < v->as.object.count; i++) {
        if (i > 0 && sb_putc(sb, ',') != 0) {
          return -1;
        }
        if (json_append_cstr(sb, v->as.object.keys[i]) != 0 ||
            sb_putc(sb, ':') != 0 ||
            json_write_value(sb, v->as.object.vals[i]) != 0) {
          return -1;
        }
      }
      return sb_putc(sb, '}');
    default:
      return sb_puts(sb, "null");
  }
}

/* ---- JSON parser ------------------------------------------------------ */

typedef struct JsonParser {
  const char *s;
  size_t len;
  size_t pos;
  int depth;
} JsonParser;

#define JSON_MAX_DEPTH 128

static void skip_ws(JsonParser *p) {
  while (p->pos < p->len) {
    char c = p->s[p->pos];
    if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
      p->pos++;
    } else {
      break;
    }
  }
}

static int parse_value(JsonParser *p, JsonValue **out);

static int hex4(JsonParser *p, uint32_t *out) {
  if (p->pos + 4u > p->len) {
    return -1;
  }
  uint32_t v = 0;
  for (size_t i = 0; i < 4u; i++) {
    unsigned char c = (unsigned char)p->s[p->pos + i];
    uint32_t d;
    if (c >= '0' && c <= '9') {
      d = (uint32_t)(c - '0');
    } else if (c >= 'a' && c <= 'f') {
      d = (uint32_t)(c - 'a') + 10u;
    } else if (c >= 'A' && c <= 'F') {
      d = (uint32_t)(c - 'A') + 10u;
    } else {
      return -1;
    }
    v = (v << 4) | d;
  }
  p->pos += 4u;
  *out = v;
  return 0;
}

static int append_utf8_cp(StrBuf *sb, uint32_t cp) {
  char tmp[4];
  size_t n;
  if (cp <= 0x7Fu) {
    tmp[0] = (char)cp;
    n = 1;
  } else if (cp <= 0x7FFu) {
    tmp[0] = (char)(0xC0u | (cp >> 6));
    tmp[1] = (char)(0x80u | (cp & 0x3Fu));
    n = 2;
  } else if (cp <= 0xFFFFu) {
    tmp[0] = (char)(0xE0u | (cp >> 12));
    tmp[1] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
    tmp[2] = (char)(0x80u | (cp & 0x3Fu));
    n = 3;
  } else {
    tmp[0] = (char)(0xF0u | (cp >> 18));
    tmp[1] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
    tmp[2] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
    tmp[3] = (char)(0x80u | (cp & 0x3Fu));
    n = 4;
  }
  return sb_append(sb, tmp, n);
}

static int parse_string(JsonParser *p, char **out, size_t *out_len) {
  if (p->pos >= p->len || p->s[p->pos] != '"') {
    return -1;
  }
  p->pos++;
  StrBuf sb;
  sb_init(&sb);
  while (p->pos < p->len) {
    unsigned char c = (unsigned char)p->s[p->pos++];
    if (c == '"') {
      if (sb.data == NULL) {
        if (sb_puts(&sb, "") != 0) {
          return -1;
        }
      }
      size_t n = sb.len;
      *out = sb_take(&sb);
      *out_len = n;
      return 0;
    }
    if (c == '\\') {
      if (p->pos >= p->len) {
        break;
      }
      char e = p->s[p->pos++];
      switch (e) {
        case '"':
          if (sb_putc(&sb, '"') != 0) {
            goto fail;
          }
          break;
        case '\\':
          if (sb_putc(&sb, '\\') != 0) {
            goto fail;
          }
          break;
        case '/':
          if (sb_putc(&sb, '/') != 0) {
            goto fail;
          }
          break;
        case 'b':
          if (sb_putc(&sb, '\b') != 0) {
            goto fail;
          }
          break;
        case 'f':
          if (sb_putc(&sb, '\f') != 0) {
            goto fail;
          }
          break;
        case 'n':
          if (sb_putc(&sb, '\n') != 0) {
            goto fail;
          }
          break;
        case 'r':
          if (sb_putc(&sb, '\r') != 0) {
            goto fail;
          }
          break;
        case 't':
          if (sb_putc(&sb, '\t') != 0) {
            goto fail;
          }
          break;
        case 'u': {
          uint32_t cp = 0;
          if (hex4(p, &cp) != 0) {
            goto fail;
          }
          if (cp >= 0xD800u && cp <= 0xDBFFu) {
            /* Try to combine a trailing surrogate pair. */
            if (p->pos + 6u <= p->len && p->s[p->pos] == '\\' &&
                p->s[p->pos + 1u] == 'u') {
              size_t save = p->pos;
              p->pos += 2u;
              uint32_t lo = 0;
              if (hex4(p, &lo) == 0 && lo >= 0xDC00u && lo <= 0xDFFFu) {
                cp = 0x10000u + ((cp - 0xD800u) << 10) +
                     (lo - 0xDC00u);
              } else {
                p->pos = save;
                cp = 0xFFFDu;
              }
            } else {
              cp = 0xFFFDu;
            }
          } else if (cp >= 0xDC00u && cp <= 0xDFFFu) {
            cp = 0xFFFDu;
          }
          if (append_utf8_cp(&sb, cp) != 0) {
            goto fail;
          }
          break;
        }
        default:
          goto fail;
      }
      continue;
    }
    if (c < 0x20u) {
      goto fail;
    }
    if (sb_putc(&sb, (char)c) != 0) {
      goto fail;
    }
  }
fail:
  sb_free(&sb);
  return -1;
}

static int parse_number(JsonParser *p, char **out) {
  size_t start = p->pos;
  if (p->pos < p->len && p->s[p->pos] == '-') {
    p->pos++;
  }
  if (p->pos >= p->len) {
    return -1;
  }
  if (p->s[p->pos] == '0') {
    p->pos++;
  } else if (p->s[p->pos] >= '1' && p->s[p->pos] <= '9') {
    while (p->pos < p->len && p->s[p->pos] >= '0' &&
           p->s[p->pos] <= '9') {
      p->pos++;
    }
  } else {
    return -1;
  }
  if (p->pos < p->len && p->s[p->pos] == '.') {
    p->pos++;
    size_t digits = p->pos;
    while (p->pos < p->len && p->s[p->pos] >= '0' &&
           p->s[p->pos] <= '9') {
      p->pos++;
    }
    if (p->pos == digits) {
      return -1;
    }
  }
  if (p->pos < p->len && (p->s[p->pos] == 'e' || p->s[p->pos] == 'E')) {
    p->pos++;
    if (p->pos < p->len &&
        (p->s[p->pos] == '+' || p->s[p->pos] == '-')) {
      p->pos++;
    }
    size_t digits = p->pos;
    while (p->pos < p->len && p->s[p->pos] >= '0' &&
           p->s[p->pos] <= '9') {
      p->pos++;
    }
    if (p->pos == digits) {
      return -1;
    }
  }
  size_t n = p->pos - start;
  char *raw = (char *)malloc(n + 1u);
  if (raw == NULL) {
    return -1;
  }
  memcpy(raw, p->s + start, n);
  raw[n] = '\0';
  *out = raw;
  return 0;
}

static int parse_array(JsonParser *p, JsonValue **out) {
  p->pos++; /* '[' */
  JsonValue *v = (JsonValue *)calloc(1, sizeof(*v));
  if (v == NULL) {
    return -1;
  }
  v->type = JSON_ARRAY;
  skip_ws(p);
  if (p->pos < p->len && p->s[p->pos] == ']') {
    p->pos++;
    *out = v;
    return 0;
  }
  size_t cap = 0;
  for (;;) {
    JsonValue *item = NULL;
    if (parse_value(p, &item) != 0) {
      json_free(v);
      return -1;
    }
    if (v->as.array.count == cap) {
      size_t ncap = cap == 0 ? 8u : cap * 2u;
      if (ncap > SIZE_MAX / sizeof(JsonValue *)) {
        json_free(item);
        json_free(v);
        return -1;
      }
      JsonValue **items = (JsonValue **)realloc(
          v->as.array.items, ncap * sizeof(JsonValue *));
      if (items == NULL) {
        json_free(item);
        json_free(v);
        return -1;
      }
      v->as.array.items = items;
      cap = ncap;
    }
    v->as.array.items[v->as.array.count++] = item;
    skip_ws(p);
    if (p->pos >= p->len) {
      json_free(v);
      return -1;
    }
    char c = p->s[p->pos];
    if (c == ',') {
      p->pos++;
      skip_ws(p);
      continue;
    }
    if (c == ']') {
      p->pos++;
      *out = v;
      return 0;
    }
    json_free(v);
    return -1;
  }
}

static int parse_object(JsonParser *p, JsonValue **out) {
  p->pos++; /* '{' */
  JsonValue *v = (JsonValue *)calloc(1, sizeof(*v));
  if (v == NULL) {
    return -1;
  }
  v->type = JSON_OBJECT;
  skip_ws(p);
  if (p->pos < p->len && p->s[p->pos] == '}') {
    p->pos++;
    *out = v;
    return 0;
  }
  size_t cap = 0;
  for (;;) {
    skip_ws(p);
    if (p->pos >= p->len || p->s[p->pos] != '"') {
      json_free(v);
      return -1;
    }
    char *key = NULL;
    size_t key_len = 0;
    if (parse_string(p, &key, &key_len) != 0) {
      json_free(v);
      return -1;
    }
    if (memchr(key, '\0', key_len) != NULL) {
      free(key);
      json_free(v);
      return -1;
    }
    skip_ws(p);
    if (p->pos >= p->len || p->s[p->pos] != ':') {
      free(key);
      json_free(v);
      return -1;
    }
    p->pos++;
    JsonValue *val = NULL;
    if (parse_value(p, &val) != 0) {
      free(key);
      json_free(v);
      return -1;
    }
    if (v->as.object.count == cap) {
      size_t ncap = cap == 0 ? 8u : cap * 2u;
      if (ncap > SIZE_MAX / sizeof(char *) ||
          ncap > SIZE_MAX / sizeof(JsonValue *)) {
        free(key);
        json_free(val);
        json_free(v);
        return -1;
      }
      char **keys =
          (char **)realloc(v->as.object.keys, ncap * sizeof(char *));
      if (keys == NULL) {
        free(key);
        json_free(val);
        json_free(v);
        return -1;
      }
      v->as.object.keys = keys;
      JsonValue **vals = (JsonValue **)realloc(
          v->as.object.vals, ncap * sizeof(JsonValue *));
      if (vals == NULL) {
        free(key);
        json_free(val);
        json_free(v);
        return -1;
      }
      v->as.object.vals = vals;
      cap = ncap;
    }
    v->as.object.keys[v->as.object.count] = key;
    v->as.object.vals[v->as.object.count] = val;
    v->as.object.count++;
    skip_ws(p);
    if (p->pos >= p->len) {
      json_free(v);
      return -1;
    }
    char c = p->s[p->pos];
    if (c == ',') {
      p->pos++;
      continue;
    }
    if (c == '}') {
      p->pos++;
      *out = v;
      return 0;
    }
    json_free(v);
    return -1;
  }
}

static int parse_value(JsonParser *p, JsonValue **out) {
  if (p->depth >= JSON_MAX_DEPTH) {
    return -1;
  }
  skip_ws(p);
  if (p->pos >= p->len) {
    return -1;
  }
  char c = p->s[p->pos];
  p->depth++;
  int rc = -1;
  JsonValue *v = NULL;
  if (c == '"') {
    char *s = NULL;
    size_t n = 0;
    if (parse_string(p, &s, &n) == 0) {
      v = (JsonValue *)calloc(1, sizeof(*v));
      if (v != NULL) {
        v->type = JSON_STRING;
        v->as.string.ptr = s;
        v->as.string.len = n;
        *out = v;
        rc = 0;
      } else {
        free(s);
      }
    }
  } else if (c == '{') {
    rc = parse_object(p, out);
  } else if (c == '[') {
    rc = parse_array(p, out);
  } else if (c == 't') {
    if (p->pos + 4u <= p->len &&
        memcmp(p->s + p->pos, "true", 4u) == 0) {
      p->pos += 4u;
      v = (JsonValue *)calloc(1, sizeof(*v));
      if (v != NULL) {
        v->type = JSON_BOOL;
        v->as.boolean = 1;
        *out = v;
        rc = 0;
      }
    }
  } else if (c == 'f') {
    if (p->pos + 5u <= p->len &&
        memcmp(p->s + p->pos, "false", 5u) == 0) {
      p->pos += 5u;
      v = (JsonValue *)calloc(1, sizeof(*v));
      if (v != NULL) {
        v->type = JSON_BOOL;
        v->as.boolean = 0;
        *out = v;
        rc = 0;
      }
    }
  } else if (c == 'n') {
    if (p->pos + 4u <= p->len &&
        memcmp(p->s + p->pos, "null", 4u) == 0) {
      p->pos += 4u;
      v = (JsonValue *)calloc(1, sizeof(*v));
      if (v != NULL) {
        v->type = JSON_NULL;
        *out = v;
        rc = 0;
      }
    }
  } else if (c == '-' || (c >= '0' && c <= '9')) {
    char *raw = NULL;
    if (parse_number(p, &raw) == 0) {
      v = (JsonValue *)calloc(1, sizeof(*v));
      if (v != NULL) {
        v->type = JSON_NUMBER;
        v->as.number.raw = raw;
        *out = v;
        rc = 0;
      } else {
        free(raw);
      }
    }
  }
  p->depth--;
  return rc;
}

int json_parse(const char *text, size_t len, JsonValue **out) {
  if (out != NULL) {
    *out = NULL;
  }
  if (text == NULL || out == NULL) {
    return -1;
  }
  JsonParser p;
  p.s = text;
  p.len = len;
  p.pos = 0;
  p.depth = 0;
  JsonValue *v = NULL;
  if (parse_value(&p, &v) != 0) {
    return -1;
  }
  skip_ws(&p);
  if (p.pos != p.len) {
    json_free(v);
    return -1;
  }
  *out = v;
  return 0;
}

void json_free(JsonValue *v) {
  if (v == NULL) {
    return;
  }
  switch (v->type) {
    case JSON_STRING:
      free(v->as.string.ptr);
      break;
    case JSON_NUMBER:
      free(v->as.number.raw);
      break;
    case JSON_ARRAY:
      for (size_t i = 0; i < v->as.array.count; i++) {
        json_free(v->as.array.items[i]);
      }
      free(v->as.array.items);
      break;
    case JSON_OBJECT:
      for (size_t i = 0; i < v->as.object.count; i++) {
        free(v->as.object.keys[i]);
        json_free(v->as.object.vals[i]);
      }
      free(v->as.object.keys);
      free(v->as.object.vals);
      break;
    default:
      break;
  }
  free(v);
}

JsonValue *json_get(const JsonValue *obj, const char *key) {
  if (obj == NULL || obj->type != JSON_OBJECT) {
    return NULL;
  }
  /* Last duplicate key wins, matching common JSON parsers. */
  for (size_t i = obj->as.object.count; i > 0; i--) {
    if (strcmp(obj->as.object.keys[i - 1u], key) == 0) {
      return obj->as.object.vals[i - 1u];
    }
  }
  return NULL;
}

const char *json_as_cstr(const JsonValue *v, size_t *out_len) {
  if (out_len != NULL) {
    *out_len = 0;
  }
  if (v == NULL || v->type != JSON_STRING) {
    return NULL;
  }
  if (memchr(v->as.string.ptr, '\0', v->as.string.len) != NULL) {
    return NULL;
  }
  if (out_len != NULL) {
    *out_len = v->as.string.len;
  }
  return v->as.string.ptr;
}

const char *json_as_string(const JsonValue *v, size_t *out_len) {
  if (out_len != NULL) {
    *out_len = 0;
  }
  if (v == NULL || v->type != JSON_STRING) {
    return NULL;
  }
  if (out_len != NULL) {
    *out_len = v->as.string.len;
  }
  return v->as.string.ptr;
}

int json_as_int(const JsonValue *v, long long *out) {
  if (out != NULL) {
    *out = 0;
  }
  if (v == NULL || v->type != JSON_NUMBER || v->as.number.raw == NULL ||
      out == NULL) {
    return 0;
  }
  const char *s = v->as.number.raw;
  for (const char *p = s; *p != '\0'; p++) {
    if (*p == '.' || *p == 'e' || *p == 'E') {
      return 0;
    }
  }
  errno = 0;
  char *end = NULL;
  long long val = strtoll(s, &end, 10);
  if (errno == ERANGE || end == s || *end != '\0') {
    return 0;
  }
  *out = val;
  return 1;
}

int json_is_str(const JsonValue *v, const char *s) {
  if (v == NULL || v->type != JSON_STRING || s == NULL) {
    return 0;
  }
  size_t n = strlen(s);
  return v->as.string.len == n &&
         memcmp(v->as.string.ptr, s, n) == 0;
}
