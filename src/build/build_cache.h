#ifndef LANG_BUILD_BUILD_CACHE_H
#define LANG_BUILD_BUILD_CACHE_H

#include "../frontend/loader.h"
#include "../frontend/hash.h"

#include <stddef.h>
#include <stdint.h>

/* Deterministic per-module/object build cache.
 *
 * Cache entries are content-addressed by a SHA-256 key covering:
 *   - cache format + compiler version + compiler executable SHA-256,
 *   - artifact kind/options (backend, opt, target, layout, debug, min-size,
 *     runtime mode, IR profile content),
 *   - the complete ordered module graph: canonical module path, SHA-256 of
 *     each module's source bytes, SHA-256 of each module's public interface,
 *     and the import edges.
 *
 * Entry data is stored with a metadata digest and verified on every hit;
 * malformed/truncated/mismatched entries are reported as corrupt, removed,
 * and rebuilt. Per-unit reference files record the last key used for a unit
 * so dependency/interface/option changes are reported as stale. Concurrent
 * writers install files atomically (mkstemp + fsync + rename).
 */

typedef enum LangBuildCacheStatus {
  LANG_BUILD_CACHE_DISABLED = 0,
  LANG_BUILD_CACHE_HIT = 1,
  LANG_BUILD_CACHE_MISS = 2,
  LANG_BUILD_CACHE_STALE = 3,
  LANG_BUILD_CACHE_CORRUPT = 4
} LangBuildCacheStatus;

typedef struct LangBuildCacheOptions {
  /* Stable backend identifier (0 direct x86-64, 1 fast x86-64,
   * 2 direct arm64, 3 fast arm64, 4 riscv64, 5 llvm). */
  int backend;
  int opt_level;
  int min_size;
  int layout_mode;
  int target;       /* 0 x86_64, 1 aarch64, 2 riscv64 */
  int runtime_mode; /* 0 inline, 1 shared */
  int debug_mode;   /* 0 line/debug default */
  const char *ir_profile_path;
  const char *profile_out_path;
  const char *sysroot;
  /* Optional deterministic toolchain/profile inputs whose path + content
   * hash are part of the key (shared runtime source, selected assembler,
   * PGO/AutoFDO/BOLT profile, ...). */
  const char *toolchain_tag;
  const char *toolchain_path;
  const char *runtime_path;
  const char *pgo_profile_path;
  unsigned extra_flags;
  const char *extra_tag;
} LangBuildCacheOptions;

/* Incremental deterministic cache-key builder. lang_build_cache_key_init
 * hashes the cache format tag and compiler version; callers append domain
 * tags, option values, ordered module/input hashes and toolchain/profile
 * file digests (path + SHA-256, or a missing/unreadable marker). */
typedef struct LangBuildCacheKey {
  LangHash h;
} LangBuildCacheKey;

void lang_build_cache_key_init(LangBuildCacheKey *key);
void lang_build_cache_key_str(LangBuildCacheKey *key, const char *text);
void lang_build_cache_key_bytes(LangBuildCacheKey *key, const void *data,
                                size_t len);
void lang_build_cache_key_u32(LangBuildCacheKey *key, uint32_t value);
void lang_build_cache_key_file(LangBuildCacheKey *key, const char *path);
void lang_build_cache_key_path_state(LangBuildCacheKey *key,
                                     const char *path);
void lang_build_cache_key_final(LangBuildCacheKey *key,
                                unsigned char out_key[32]);

const char *lang_build_cache_status_name(LangBuildCacheStatus status);
const char *lang_build_cache_backend_name(int backend);
const char *lang_build_cache_target_name(int target);
const char *lang_build_cache_runtime_name(int runtime_mode);
const char *lang_build_cache_layout_name(int layout_mode);

/* Global cache configuration (set once by the CLI before a build). */
void lang_build_set_cache_dir(const char *dir);
void lang_build_set_cache_enabled(int enabled);
int lang_build_cache_is_enabled(void);
const char *lang_build_cache_dir(void);

/* Compute the deterministic key for `prog` + options. Returns 0 on success,
 * -1 on allocation/profile-read failure. */
int lang_build_cache_compute_key(const LangProgram *prog,
                                 const LangBuildCacheOptions *opts,
                                 unsigned char out_key[32]);

/* Fetch an artifact. On HIT writes a malloc'd buffer to *out_data / *out_len
 * (caller frees) and returns 0. On MISS/STALE/CORRUPT/DISABLED returns 0
 * with *out_data = NULL and *out_len = 0. Returns -1 only on internal
 * allocation failure (callers then rebuild normally). */
int lang_build_cache_fetch(const unsigned char key[32], const char *artifact,
                           const char *unit_path, uint8_t **out_data,
                           size_t *out_len, LangBuildCacheStatus *out_status);

/* Store an artifact atomically under its key and update the unit reference.
 * Returns 0 on success, -1 on an I/O error after printing a warning. */
int lang_build_cache_store(const unsigned char key[32], const char *artifact,
                           const char *unit_path, const uint8_t *data,
                           size_t len);

/* Record a receipt entry for one compile/link unit. Entries are emitted in
 * the order recorded (callers record in deterministic input order after
 * parallel workers join). A recorded entry also counts toward summary stats. */
void lang_build_cache_reset_receipts(void);
void lang_build_cache_record(const char *artifact, const char *unit_path,
                             const LangProgram *prog,
                             const LangBuildCacheOptions *opts,
                             const unsigned char key[32],
                             LangBuildCacheStatus status, size_t artifact_bytes,
                             int relinked);
int lang_build_cache_receipt_count(void);
/* Write the deterministic schema_version 1 JSON receipt to `path`
 * atomically. Returns 0 on success, 2 on I/O failure (after diagnostic). */
int lang_build_cache_write_report(const char *path, int ok, unsigned jobs);
void lang_build_cache_global_stats(uint64_t *lookups, uint64_t *hits,
                                   uint64_t *misses, uint64_t *stale,
                                   uint64_t *corrupt, uint64_t *writes);

#endif /* LANG_BUILD_BUILD_CACHE_H */
