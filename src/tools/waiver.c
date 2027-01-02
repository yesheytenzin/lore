#include "waiver.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LANG_WAIVER_MAX_FILE (16u * 1024u * 1024u)

void lang_waiver_registry_init(LangWaiverRegistry *reg) {
  if (reg != NULL) {
    memset(reg, 0, sizeof(*reg));
  }
}

void lang_waiver_registry_free(LangWaiverRegistry *reg) {
  if (reg == NULL) {
    return;
  }
  for (size_t i = 0; i < reg->count; i++) {
    free(reg->items[i].id);
    free(reg->items[i].reason);
  }
  free(reg->items);
  memset(reg, 0, sizeof(*reg));
}

int lang_waiver_id_is_blanket(const char *id) {
  if (id == NULL || id[0] == '\0') {
    return 1;
  }
  if (strcmp(id, "all") == 0 || strcmp(id, "any") == 0 ||
      strcmp(id, "unchecked") == 0 || strcmp(id, "extern") == 0 ||
      strcmp(id, "raw_ptr") == 0 || strcmp(id, "waiver") == 0) {
    return 1;
  }
  for (const char *p = id; *p != '\0'; p++) {
    if (*p == '*' || *p == '?' || *p == '[' || *p == ']') {
      return 1;
    }
  }
  return 0;
}

static char *waiver_strdup(const char *s) {
  size_t n = strlen(s);
  char *out = (char *)malloc(n + 1u);
  if (out != NULL) {
    memcpy(out, s, n + 1u);
  }
  return out;
}

int lang_waiver_registry_add(LangWaiverRegistry *reg, const char *id,
                             const char *reason) {
  if (reg == NULL || reg->oom) {
    return -1;
  }
  if (id == NULL || id[0] == '\0' || lang_waiver_id_is_blanket(id)) {
    return -3;
  }
  if (reason == NULL || reason[0] == '\0') {
    return -3;
  }
  for (size_t i = 0; i < reg->count; i++) {
    if (strcmp(reg->items[i].id, id) == 0) {
      return -2;
    }
  }
  if (reg->count == reg->cap) {
    size_t cap = reg->cap == 0 ? 8u : reg->cap * 2u;
    if (cap < reg->cap) {
      reg->oom = 1;
      return -1;
    }
    LangWaiverEntry *grown =
        (LangWaiverEntry *)realloc(reg->items, cap * sizeof(*grown));
    if (grown == NULL) {
      reg->oom = 1;
      return -1;
    }
    reg->items = grown;
    reg->cap = cap;
  }
  char *id_copy = waiver_strdup(id);
  char *reason_copy = waiver_strdup(reason);
  if (id_copy == NULL || reason_copy == NULL) {
    free(id_copy);
    free(reason_copy);
    reg->oom = 1;
    return -1;
  }
  reg->items[reg->count].id = id_copy;
  reg->items[reg->count].reason = reason_copy;
  reg->count++;
  return 0;
}

const LangWaiverEntry *lang_waiver_registry_find(const LangWaiverRegistry *reg,
                                                 const char *id) {
  if (reg == NULL || id == NULL) {
    return NULL;
  }
  for (size_t i = 0; i < reg->count; i++) {
    if (strcmp(reg->items[i].id, id) == 0) {
      return &reg->items[i];
    }
  }
  return NULL;
}

/* ---- minimal JSON object-of-strings parser ---------------------------- */

typedef struct WaiverJson {
  const char *p;
  char *err;
  size_t errcap;
} WaiverJson;

static void wj_error(WaiverJson *j, const char *msg) {
  if (j->err != NULL && j->errcap > 0 && j->err[0] == '\0') {
    (void)snprintf(j->err, j->errcap, "%s", msg);
  }
}

static void wj_skip(WaiverJson *j) {
  while (*j->p == ' ' || *j->p == '\t' || *j->p == '\n' ||
         *j->p == '\r') {
    j->p++;
  }
}

/* Parse a JSON string into caller buffer. Returns 1 on success, 0 on error. */
static int wj_string(WaiverJson *j, char *out, size_t cap) {
  wj_skip(j);
  if (*j->p != '"') {
    wj_error(j, "expected JSON string");
    return 0;
  }
  j->p++;
  size_t n = 0;
  while (*j->p != '\0' && *j->p != '"') {
    unsigned char c = (unsigned char)*j->p;
    if (c < 0x20u) {
      wj_error(j, "control character in JSON string");
      return 0;
    }
    if (c == '\\') {
      j->p++;
      char e = *j->p;
      if (e == '\0') {
        wj_error(j, "unterminated JSON escape");
        return 0;
      }
      switch (e) {
        case '"':
        case '\\':
        case '/':
          c = (unsigned char)e;
          break;
        case 'b':
          c = '\b';
          break;
        case 'f':
          c = '\f';
          break;
        case 'n':
          c = '\n';
          break;
        case 'r':
          c = '\r';
          break;
        case 't':
          c = '\t';
          break;
        default:
          wj_error(j, "unsupported JSON escape in waiver registry");
          return 0;
      }
      j->p++;
    } else {
      j->p++;
    }
    if (out != NULL) {
      if (n + 1u >= cap) {
        wj_error(j, "waiver string too long");
        return 0;
      }
      out[n++] = (char)c;
    } else {
      n++;
    }
  }
  if (*j->p != '"') {
    wj_error(j, "unterminated JSON string");
    return 0;
  }
  j->p++;
  if (out != NULL) {
    out[n] = '\0';
  }
  return 1;
}

static int wj_parse_object(WaiverJson *j, LangWaiverRegistry *reg) {
  wj_skip(j);
  if (*j->p != '{') {
    wj_error(j, "waiver registry must be a JSON object");
    return 0;
  }
  j->p++;
  wj_skip(j);
  if (*j->p == '}') {
    j->p++;
    wj_skip(j);
    if (*j->p != '\0') {
      wj_error(j, "trailing data after waiver registry");
      return 0;
    }
    return 1;
  }
  for (;;) {
    char id[512];
    if (!wj_string(j, id, sizeof(id))) {
      return 0;
    }
    if (id[0] == '\0') {
      wj_error(j, "empty waiver ID");
      return 0;
    }
    if (lang_waiver_id_is_blanket(id)) {
      wj_error(j, "blanket/wildcard waiver IDs are forbidden");
      return 0;
    }
    wj_skip(j);
    if (*j->p != ':') {
      wj_error(j, "expected ':' after waiver ID");
      return 0;
    }
    j->p++;
    char reason[1024];
    if (!wj_string(j, reason, sizeof(reason))) {
      return 0;
    }
    if (reason[0] == '\0') {
      wj_error(j, "waiver reason must be non-empty");
      return 0;
    }
    int rc = lang_waiver_registry_add(reg, id, reason);
    if (rc == -2) {
      char msg[640];
      (void)snprintf(msg, sizeof(msg), "duplicate waiver ID '%s'", id);
      wj_error(j, msg);
      return 0;
    }
    if (rc != 0) {
      wj_error(j, "out of memory or invalid waiver entry");
      return 0;
    }
    wj_skip(j);
    if (*j->p == ',') {
      j->p++;
      wj_skip(j);
      continue;
    }
    if (*j->p == '}') {
      j->p++;
      wj_skip(j);
      if (*j->p != '\0') {
        wj_error(j, "trailing data after waiver registry");
        return 0;
      }
      return 1;
    }
    wj_error(j, "expected ',' or '}' in waiver registry");
    return 0;
  }
}

int lang_waiver_registry_load(const char *path, LangWaiverRegistry *reg,
                              char *errbuf, size_t errcap) {
  if (errbuf != NULL && errcap > 0) {
    errbuf[0] = '\0';
  }
  if (path == NULL || reg == NULL) {
    if (errbuf != NULL && errcap > 0) {
      (void)snprintf(errbuf, errcap, "invalid waiver registry path");
    }
    return -1;
  }
  lang_waiver_registry_init(reg);
  FILE *f = fopen(path, "rb");
  if (f == NULL) {
    if (errbuf != NULL && errcap > 0) {
      (void)snprintf(errbuf, errcap, "cannot read waiver registry '%s': %s",
                     path, strerror(errno));
    }
    return -1;
  }
  if (fseek(f, 0, SEEK_END) != 0) {
    fclose(f);
    if (errbuf != NULL && errcap > 0) {
      (void)snprintf(errbuf, errcap, "cannot seek waiver registry '%s'", path);
    }
    return -1;
  }
  long sz = ftell(f);
  if (sz < 0 || (unsigned long long)sz > (unsigned long long)LANG_WAIVER_MAX_FILE) {
    fclose(f);
    if (errbuf != NULL && errcap > 0) {
      (void)snprintf(errbuf, errcap, "waiver registry '%s' is too large", path);
    }
    return -1;
  }
  if (fseek(f, 0, SEEK_SET) != 0) {
    fclose(f);
    if (errbuf != NULL && errcap > 0) {
      (void)snprintf(errbuf, errcap, "cannot seek waiver registry '%s'", path);
    }
    return -1;
  }
  size_t len = (size_t)sz;
  char *buf = (char *)malloc(len + 1u);
  if (buf == NULL) {
    fclose(f);
    if (errbuf != NULL && errcap > 0) {
      (void)snprintf(errbuf, errcap, "out of memory reading waiver registry");
    }
    return -1;
  }
  size_t got = len > 0 ? fread(buf, 1, len, f) : 0;
  fclose(f);
  if (got != len) {
    free(buf);
    if (errbuf != NULL && errcap > 0) {
      (void)snprintf(errbuf, errcap, "cannot read waiver registry '%s'", path);
    }
    return -1;
  }
  buf[len] = '\0';
  WaiverJson j;
  j.p = buf;
  j.err = errbuf;
  j.errcap = errcap;
  if (errbuf != NULL && errcap > 0) {
    errbuf[0] = '\0';
  }
  if (!wj_parse_object(&j, reg)) {
    free(buf);
    lang_waiver_registry_free(reg);
    if (errbuf != NULL && errcap > 0 && errbuf[0] == '\0') {
      (void)snprintf(errbuf, errcap, "malformed waiver registry '%s'", path);
    }
    return -2;
  }
  free(buf);
  if (reg->oom) {
    lang_waiver_registry_free(reg);
    if (errbuf != NULL && errcap > 0) {
      (void)snprintf(errbuf, errcap, "out of memory reading waiver registry");
    }
    return -1;
  }
  return 0;
}
