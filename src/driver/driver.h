#ifndef LANG_DRIVER_DRIVER_H
#define LANG_DRIVER_DRIVER_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Incremental multi-file driver for the Lang compiler scaffold.
 *
 * lang_check_path handles:
 *   - a single .lore file (frontend check through the cached driver shape),
 *   - a package directory containing lang.toml,
 *   - a directory of .lore files (no manifest).
 *
 * Returns 0 when clean, 1 when diagnostics were produced, and 2 on a usage
 * or I/O error. Human diagnostics go to stderr; with json != 0 a
 * schema_version 1 JSON document is written to stdout:
 *
 *   {"schema_version":1,"ok":bool,"files_total":N,"files_checked":N,
 *    "files_cached":N,"diagnostics":[...]}
 */

typedef struct LangDriverStats {
  uint64_t files_checked;
  uint64_t files_cached;
  uint64_t files_total;
  uint64_t modules;
  uint64_t imports_resolved;
} LangDriverStats;

int lang_check_path(const char *path, int json);

/* Statistics from the most recent lang_check_path call. */
LangDriverStats lang_driver_stats(void);

/* Clear in-memory cache and statistics (and close any open store handle). */
void lang_driver_reset(void);

#ifdef __cplusplus
}
#endif

#endif /* LANG_DRIVER_DRIVER_H */
