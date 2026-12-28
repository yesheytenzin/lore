#ifndef LANG_LSP_JSON_H
#define LANG_LSP_JSON_H

#include <stddef.h>

/* Minimal JSON value model used by the LSP server. Strings are byte slices
 * (they may contain embedded NULs from \u0000); object keys are NUL-free
 * C strings. */

typedef enum JsonType {
  JSON_NULL = 0,
  JSON_BOOL,
  JSON_NUMBER,
  JSON_STRING,
  JSON_ARRAY,
  JSON_OBJECT
} JsonType;

typedef struct JsonValue JsonValue;

struct JsonValue {
  JsonType type;
  union {
    int boolean;
    struct {
      char *raw; /* original lexeme, NUL-terminated */
    } number;
    struct {
      char *ptr;
      size_t len;
    } string;
    struct {
      JsonValue **items;
      size_t count;
    } array;
    struct {
      char **keys;
      JsonValue **vals;
      size_t count;
    } object;
  } as;
};

/* Parse one complete JSON document. Returns 0 on success (out receives a
 * heap value freed with json_free), -1 on malformed input or OOM. */
int json_parse(const char *text, size_t len, JsonValue **out);
void json_free(JsonValue *v);

JsonValue *json_get(const JsonValue *obj, const char *key);

/* Return the string pointer when v is a JSON string with no embedded NUL.
 * *out_len is optional. */
const char *json_as_cstr(const JsonValue *v, size_t *out_len);
/* Return string bytes + length when v is a JSON string. */
const char *json_as_string(const JsonValue *v, size_t *out_len);
/* Parse an integer JSON number into out. Returns 1 on success. */
int json_as_int(const JsonValue *v, long long *out);
/* Return 1 when v is a JSON string equal to s. */
int json_is_str(const JsonValue *v, const char *s);

/* Growable byte buffer with a trailing NUL. */
typedef struct StrBuf {
  char *data;
  size_t len;
  size_t cap;
} StrBuf;

void sb_init(StrBuf *sb);
void sb_free(StrBuf *sb);
int sb_reserve(StrBuf *sb, size_t extra);
int sb_append(StrBuf *sb, const char *data, size_t len);
int sb_puts(StrBuf *sb, const char *s);
int sb_putc(StrBuf *sb, char c);
int sb_printf(StrBuf *sb, const char *fmt, ...);
/* Detach the NUL-terminated buffer (caller frees with free). */
char *sb_take(StrBuf *sb);

/* Append a JSON string literal (with quotes) encoding bytes [s, s+len). */
int json_append_string(StrBuf *sb, const char *s, size_t len);
/* Append a JSON string literal for a NUL-terminated string. */
int json_append_cstr(StrBuf *sb, const char *s);
/* Serialize an arbitrary parsed JSON value (for echoing request ids). */
int json_write_value(StrBuf *sb, const JsonValue *v);

#endif /* LANG_LSP_JSON_H */
