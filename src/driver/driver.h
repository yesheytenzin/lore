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
  /* Per-call query-engine statistics (see docs/query-engine.md). */
  uint64_t query_hits;
  uint64_t query_recomputed;
  uint64_t query_early_cutoffs;
  uint64_t query_threads;
  /* Work-stealing/cancellation query-engine receipts (timing-dependent
   * counters; core hit/recompute/early-cutoff counts stay deterministic). */
  uint64_t query_cancelled;
  uint64_t query_steals;
  uint64_t query_help_waits;
  uint64_t query_help_tasks;
  /* Parallel frontend discovery parse receipts. parse_threads is the
   * requested worker count, parse_waves the number of discovery parse waves,
   * parse_parallel_modules the modules parsed on a parallel wave (0 when
   * --jobs 1 or cached), and parse_modules the total modules parsed during
   * discovery (cache hits deferred to check bodies are not counted). */
  uint64_t parse_threads;
  uint64_t parse_waves;
  uint64_t parse_parallel_modules;
  uint64_t parse_modules;
} LangDriverStats;

int lang_check_path(const char *path, int json);
/* Same as lang_check_path with a query-engine worker count; jobs < 1 is 1.
 * Module checks are scheduled as independent query roots on a persistent
 * worker pool while diagnostics/order stay deterministic. */
int lang_check_path_jobs(const char *path, int json, unsigned jobs);
/* Same as lang_check_path_jobs, with no_cache != 0 disabling persistent
 * store reads/writes for this check (semantics and diagnostics are
 * identical; files_cached stays 0 and no store directory is created). */
int lang_check_path_jobs_opts(const char *path, int json, unsigned jobs,
                              int no_cache);
/* Disable persistent driver caching until this is called again with 0. */
void lang_driver_set_no_cache(int no_cache);

/* Statistics from the most recent lang_check_path call. */
LangDriverStats lang_driver_stats(void);

/* Clear in-memory cache and statistics (and close any open store handle). */
void lang_driver_reset(void);

#ifdef __cplusplus
}
#endif

#endif /* LANG_DRIVER_DRIVER_H */
