/* Persistent source-file query graph shared by compiler tools.
 *
 * Each canonical path is a Qe node whose input version is a deterministic
 * stat fingerprint (dev/ino/size/mtime/ctime nanoseconds + path). The query
 * body reads the file once and stores its bytes in the content-addressed
 * Store under namespace `source-v1`; the node's output hash is the first
 * 8 bytes of the file SHA-256, which is also the Store content key, so a
 * later process can serve an unchanged file without touching the disk again.
 *
 * The graph is an optimization only: missing/evicted/corrupt payloads are
 * detected, the node is invalidated, and the body re-reads the file. Any
 * store failure degrades to a live read with identical bytes. */
#ifndef LANG_QUERY_SOURCE_GRAPH_H
#define LANG_QUERY_SOURCE_GRAPH_H

#include "../store/store.h"

#include <stddef.h>
#include <stdint.h>

typedef struct LangSourceGraph LangSourceGraph;

typedef struct LangSourceGraphStats {
  uint64_t query_hits;
  uint64_t query_recomputed;
  uint64_t store_hits;
  uint64_t store_misses;
  uint64_t disk_reads;
  uint64_t bytes_served;
  uint64_t corrupt_recovered;
  uint64_t persist_nodes_loaded;
  uint64_t persist_records_stale;
  uint64_t persist_corrupt_records;
  uint64_t persist_corrupt_index;
  uint64_t persist_write_errors;
} LangSourceGraphStats;

/* Create a graph. If `store_dir` is non-NULL and non-empty, a Store is
 * opened/created there and the persisted query graph is loaded (corrupt
 * graph/record state is dropped and counted, never trusted). `namespace_id`
 * defaults to "source-v1" when NULL. Returns NULL on allocation failure. */
LangSourceGraph *lang_sgraph_new(const char *store_dir,
                                 const char *namespace_id);

/* Create a graph borrowing an already-open Store (not closed by free). */
LangSourceGraph *lang_sgraph_new_borrowed(Store *store,
                                          const char *namespace_id);

/* Persist the graph, detach Qe from the store, and free. */
void lang_sgraph_free(LangSourceGraph *g);

/* Apply a live-payload byte budget to the attached store. Returns 0 on
 * success, negative on store error. */
int lang_sgraph_set_budget(LangSourceGraph *g, uint64_t max_bytes);

/* Read a file through the query graph. Returns 0 on success with *out
 * malloc'd (NUL-terminated, caller frees) and *out_len set; -1 on I/O error
 * (errno preserved when possible); -2 when the file exceeds
 * LANG_MAX_FILE_SIZE. */
int lang_sgraph_read(LangSourceGraph *g, const char *path, char **out,
                     size_t *out_len);

/* Direct read bypassing the graph (used when no graph is active). */
int lang_sgraph_read_direct(const char *path, char **out, size_t *out_len);

void lang_sgraph_stats(const LangSourceGraph *g, LangSourceGraphStats *out);

/* Process-global active graph used by the loader read hook and CLI tools.
 * Activating installs the loader hook; deactivating restores direct reads.
 * The active graph is flushed/freed at process exit if still installed. */
void lang_sgraph_activate(LangSourceGraph *g);
void lang_sgraph_deactivate(void);
LangSourceGraph *lang_sgraph_active(void);
int lang_sgraph_read_active(const char *path, char **out, size_t *out_len);

/* Bind/unbind the loader read hook on the current thread to `g` without
 * taking ownership (used by LSP sessions that share a graph across threads).
 * Binding NULL restores direct reads on that thread. */
void lang_sgraph_thread_bind(LangSourceGraph *g);
void lang_sgraph_thread_unbind(void);

#endif /* LANG_QUERY_SOURCE_GRAPH_H */
