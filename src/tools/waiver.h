#ifndef LANG_TOOLS_WAIVER_H
#define LANG_TOOLS_WAIVER_H

#include <stddef.h>

/* Shared waiver-registry loader/validator for `lang audit` and
 * `lang verify`.
 *
 * Registry format (schema_version 1, reused by both commands):
 *   { "obligation-or-site-id": "non-empty documented reason", ... }
 *
 * Loading fails loudly on malformed JSON, duplicate IDs, empty IDs/reasons,
 * non-string values, trailing data, and blanket/wildcard IDs (`*`, `all`,
 * `unchecked.*`, etc.).  Callers must additionally bind every waiver ID to a
 * real site/obligation and fail on unknown or stale IDs.
 */

typedef struct LangWaiverEntry {
  char *id;
  char *reason;
} LangWaiverEntry;

typedef struct LangWaiverRegistry {
  LangWaiverEntry *items;
  size_t count;
  size_t cap;
  int oom;
} LangWaiverRegistry;

void lang_waiver_registry_init(LangWaiverRegistry *reg);
void lang_waiver_registry_free(LangWaiverRegistry *reg);

/* True when id is not a single concrete site/obligation ID (empty, contains
 * wildcard characters, or is a broad alias such as `all`). */
int lang_waiver_id_is_blanket(const char *id);

/* Add one entry. Returns 0 on success, -1 on OOM, -2 on duplicate ID, -3 on
 * invalid/blanket ID or empty reason. */
int lang_waiver_registry_add(LangWaiverRegistry *reg, const char *id,
                             const char *reason);

/* Load a JSON object mapping ID -> reason string. Returns 0 on success, -1
 * on I/O/allocation error, -2 on malformed JSON or invalid/duplicate/blanket
 * entries. Error text is written to errbuf without a diagnostic prefix. */
int lang_waiver_registry_load(const char *path, LangWaiverRegistry *reg,
                              char *errbuf, size_t errcap);

const LangWaiverEntry *lang_waiver_registry_find(const LangWaiverRegistry *reg,
                                                 const char *id);

#endif /* LANG_TOOLS_WAIVER_H */
