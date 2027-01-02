/* Persistent content-addressed store for the Lang compiler scaffold.
 *
 * Layout under `dir`:
 *   store.log   append-only record log (magic + version header records)
 *   store.idx   atomically replaced sorted index (cache of the log)
 *   lock        flock(2) inter-process lock (shared readers, exclusive writers)
 *
 * Keys are deterministic 64-bit truncated SHA-256 hashes of the payload;
 * every record carries the full 32-byte SHA-256 digest, which is verified on
 * read and before an index entry is trusted. Content is immutable and
 * deduplicated by key. The store is a cache: a torn/corrupt trailing record
 * is detected, recorded in StoreStats, and truncated back to the last valid
 * record boundary; corrupt interior records are skipped on scan and dropped
 * by compaction; unknown log format versions are rejected with
 * STORE_ERR_VERSION and never modified.
 *
 * All APIs are thread-safe for a single Store instance (internal mutex) and
 * safe across multiple Store instances/processes sharing a directory
 * (shared flock for read-only paths, exclusive flock for mutations/repairs,
 * refresh-on-change, and atomic temp+fsync+rename replacement of log/index).
 */
#ifndef LANG_STORE_H
#define LANG_STORE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct Store Store;

/* Return codes. Positive 0/1 results are noted per function. */
#define STORE_OK 0
#define STORE_ERR_IO (-1)
#define STORE_ERR_NOENT (-2)
#define STORE_ERR_FORMAT (-3)
#define STORE_ERR_VERSION (-4)
#define STORE_ERR_CORRUPT (-5)
#define STORE_ERR_BUDGET (-6)
#define STORE_ERR_COLLISION (-7)
#define STORE_ERR_RANGE (-8)
#define STORE_ERR_NOMEM (-9)

/* Maximum payload accepted by put/get (bounds untrusted lengths). */
#define STORE_MAX_PAYLOAD ((uint64_t)256u * 1024u * 1024u)

/* Open (or create) the store rooted at `dir`. `create` must be non-zero to
 * create a missing directory/log; existing stores open with create == 0.
 * On failure *out is unchanged/NULL and a negative STORE_ERR_* is returned
 * (STORE_ERR_VERSION for an unknown log format version,
 * STORE_ERR_FORMAT for a bad magic/header). */
int store_open(Store **out, const char *dir, int create);

/* Close and free. Persists the index best-effort; safe with NULL. */
void store_close(Store *s);

/* Insert `payload` (len may be 0; payload NULL allowed iff len == 0).
 * The key depends only on the payload bytes (SHA-256 truncated to 64 bits,
 * little-endian first 8 bytes). Putting identical payload/kind again returns
 * the same key without appending another record. If a 64-bit key collision
 * with a different full digest is detected, returns STORE_ERR_COLLISION.
 * Returns STORE_OK on success and stores the key in *key_out if non-NULL. */
int store_put(Store *s, uint32_t kind, const void *payload, size_t len,
              uint64_t *key_out);

/* Fetch an entry. Returns 1 on success (with *payload_out malloc'd, caller
 * frees; zero-length payload returns a non-NULL pointer and *len_out == 0),
 * 0 if the key is absent, negative STORE_ERR_* on corruption/IO error.
 * Full SHA-256 content verification is performed before returning. */
int store_get(Store *s, uint64_t key, uint32_t *kind_out, void **payload_out,
              size_t *len_out);

/* Return 1 if present, 0 if absent, negative on refresh/IO error. */
int store_has(Store *s, uint64_t key);

/* Borrowed directory path passed to store_open (NULL if s == NULL). */
const char *store_root(const Store *s);

/* Remove an entry (appends a durable tombstone). Returns 1 if removed,
 * 0 if absent, negative on error. */
int store_remove(Store *s, uint64_t key);

/* Rewrite the log with only live, verified entries (sorted by key) via a
 * unique temp file + fsync + atomic rename, then replace the index. Returns
 * STORE_OK or negative STORE_ERR_*. */
int store_compact(Store *s);

/* Logical payload bytes currently live in the store (sum of entry lengths). */
uint64_t store_bytes(Store *s);

/* Set a byte budget (0 means unlimited, the default). If live bytes exceed
 * max_bytes, least-recently-used entries are evicted via durable tombstones
 * until within budget. Returns STORE_OK or negative on eviction error. */
int store_set_budget(Store *s, uint64_t max_bytes);

/* Recovery/operation counters and on-disk sizes since this Store was opened.
 * Counters are deterministic for a given operation sequence (no wall clock);
 * log_bytes/index_bytes are current file sizes (0 when absent). Returns
 * STORE_OK or negative on lock/IO error. */
typedef struct StoreStats {
  uint64_t live_entries;
  uint64_t live_bytes;
  uint64_t log_bytes;
  uint64_t index_bytes;
  uint64_t evictions;
  uint64_t compactions;
  uint64_t truncated_bytes;
  uint64_t corrupt_records;
  uint64_t index_loads;
  uint64_t index_rebuilds;
} StoreStats;

int store_get_stats(Store *s, StoreStats *out);

/* Parse LANG_CACHE_MAX_BYTES / LANG_CACHE_MAX_GB into a byte budget.
 * Returns 0 with *specified = 0 when neither variable is set, 0 with
 * *specified = 1 and *out set on success, or -1 with a deterministic
 * human-readable error in err (never silently falls back) on malformed or
 * overflowing input. `LANG_CACHE_MAX_BYTES` takes precedence over GB when
 * both are present. The parser is locale-independent and uses integer math
 * only (GB accepts up to 9 fractional digits, truncated to whole bytes). */
int store_env_budget(uint64_t *out, int *specified, char *err, size_t errsz);

#ifdef __cplusplus
}
#endif

#endif /* LANG_STORE_H */
