#ifndef LANG_FRONTEND_PRECOMPILED_H
#define LANG_FRONTEND_PRECOMPILED_H

#include "ast.h"

#include <stddef.h>
#include <stdint.h>

/* Deterministic precompiled stdlib interface/header cache.
 *
 * Artifact format (little-endian, offline, path-independent):
 *   128-byte header: magic "LOREPHC1", format version 1, header size,
 *   payload length, reserved zero, compiler SHA-256 (64 lowercase hex),
 *   entry count, payload SHA-256.
 *   payload: entries sorted by relative stdlib module path; each entry has
 *   content SHA-256, public interface SHA-256, canonical interface text
 *   (exports/types/effects/derive markers), import edges, export name/kind
 *   lists, effect names, derive markers, AST payload digest, and the encoded
 *   parser AST.
 *
 * Cache lookup is allowed only for modules resolved from the stdlib tree.
 * A hit requires exact format/compiler match, payload digest match, module
 * path match, source content SHA-256 match, metadata/interface digest match,
 * and strict AST decode plus recomputed interface hash match. Any mismatch
 * or corruption is a silent fallback to parsing source and never changes
 * diagnostics or outputs.
 */

typedef struct LangPrecompiledStats {
  uint64_t lookups;
  uint64_t hits;
  uint64_t misses;
  uint64_t stale;
  uint64_t corrupt;
  uint64_t disabled;
  uint64_t rebuilt;
  size_t artifact_entries;
} LangPrecompiledStats;

/* Configuration. `path == NULL` resets to LANG_STDLIB_CACHE or the default
 * `<exe-dir>/cache/stdlib-headers.lph`. `LANG_STDLIB_CACHE=0|false|off|no|
 * disabled|none` disables the cache. */
void lang_precompiled_set_cache_path(const char *path);
void lang_precompiled_set_enabled(int enabled);
int lang_precompiled_is_enabled(void);
void lang_precompiled_default_path(char *buf, size_t cap);

void lang_precompiled_reset_stats(void);
void lang_precompiled_get_stats(LangPrecompiledStats *out);

/* Try to load `path`'s stdlib module AST from the precompiled artifact.
 * `content_sha` may be NULL (computed from src when needed). Returns 1 and
 * sets *out_mod on a verified hit, otherwise returns 0 without modifying
 * *out_mod. Never emits diagnostics or prints. Records a receipt entry for
 * stdlib module paths. */
int lang_precompiled_parse_source(const char *path, const char *src,
                                  size_t len,
                                  const unsigned char content_sha[32],
                                  LangModule **out_mod);

/* Write the deterministic JSON receipt for all recorded lookups to `path`
 * atomically. Returns 0 on success, 2 on I/O failure. Also installed via
 * atexit when LANG_STDLIB_CACHE_REPORT is set. */
int lang_precompiled_write_report(const char *path);

/* CLI implementation for `lang stdlib-cache <build|verify|list> ...`. Returns
 * process exit code (0 success, 1 validation failure, 2 usage/IO error). */
int lang_precompiled_cli(int argc, char **argv);

#endif /* LANG_FRONTEND_PRECOMPILED_H */
