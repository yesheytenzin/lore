#ifndef LANG_FRONTEND_PAR_H
#define LANG_FRONTEND_PAR_H

#include <stddef.h>
#include <stdint.h>

/* Reusable deterministic parallel map for independent frontend work items
 * (per-module read/lex/parse, per-file analysis). Workers claim indices from
 * one atomic-under-mutex counter; caller callbacks receive disjoint indices
 * and write disjoint state. Results must not depend on execution order.
 * Map calls are serialized on a pool. */
typedef struct LangParPool LangParPool;
typedef void (*LangParFn)(void *ctx, size_t index);

/* Create a pool with `jobs` total workers (0 and 1 mean caller-only work).
 * Returns NULL on allocation/thread-creation failure. */
LangParPool *lang_par_pool_new(unsigned jobs);
void lang_par_pool_free(LangParPool *pool);
unsigned lang_par_pool_jobs(const LangParPool *pool);
/* Receipt: number of tasks stolen from another worker's deque so far. */
uint64_t lang_par_pool_steals(const LangParPool *pool);
/* Run fn(ctx, i) for every i in [0, count). Blocks until all indices finish.
 * count == 0 is a no-op. The calling thread participates in claiming work. */
void lang_par_pool_map(LangParPool *pool, size_t count, LangParFn fn,
                       void *ctx);

#endif /* LANG_FRONTEND_PAR_H */
