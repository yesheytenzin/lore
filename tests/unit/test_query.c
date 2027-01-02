#include "query/qe.h"
#include "query/source_graph.h"
#include "store/store.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

static int g_checks;
static int g_failures;
static pthread_t g_main_thread;

#define CHECK(cond)                                                           \
  do {                                                                        \
    g_checks++;                                                               \
    if (!(cond)) {                                                            \
      g_failures++;                                                           \
      fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);         \
    }                                                                         \
  } while (0)

#define CHECK_EQ_U64(got, want)                                               \
  do {                                                                        \
    uint64_t g_ = (uint64_t)(got);                                            \
    uint64_t w_ = (uint64_t)(want);                                           \
    g_checks++;                                                               \
    if (g_ != w_) {                                                           \
      g_failures++;                                                           \
      fprintf(stderr, "FAIL %s:%d: got %llu, want %llu\n", __FILE__,          \
              __LINE__, (unsigned long long)g_, (unsigned long long)w_);      \
    }                                                                         \
  } while (0)

/* ---- query bodies ---------------------------------------------------- */

typedef struct {
  uint32_t tag;
  uint64_t add;
  uint64_t mod; /* 0 = no mod (identity), else hash input % mod */
} LeafArgs;

static uint64_t leaf_fn(Qe *q, void *ud) {
  LeafArgs *a = (LeafArgs *)ud;
  uint64_t x = qe_input(q, a->tag) + a->add;
  if (a->mod != 0) {
    x %= a->mod;
  }
  return qe_mix(x);
}

typedef struct {
  uint32_t tag;
  uint64_t add;
  _Atomic uint64_t *runs;
} CountLeafArgs;

static uint64_t count_leaf_fn(Qe *q, void *ud) {
  CountLeafArgs *a = (CountLeafArgs *)ud;
  if (a->runs != NULL) {
    atomic_fetch_add_explicit(a->runs, 1, memory_order_relaxed);
  }
  uint64_t x = qe_input(q, a->tag) + a->add;
  return qe_mix(x);
}

typedef struct {
  QeKey dep_key;
  QeQueryFn dep_fn;
  void *dep_ud;
  uint64_t salt;
} ChainArgs;

static uint64_t chain_fn(Qe *q, void *ud) {
  ChainArgs *a = (ChainArgs *)ud;
  uint64_t h = qe_dep(q, a->dep_key, a->dep_fn, a->dep_ud);
  return qe_mix(h ^ a->salt);
}

/* Fork-join: depends on two children. */
typedef struct {
  QeKey left_key;
  QeKey right_key;
  ChainArgs left;  /* body args for the node at left_key */
  ChainArgs right; /* body args for the node at right_key */
} ForkArgs;

static uint64_t fork_fn(Qe *q, void *ud) {
  ForkArgs *a = (ForkArgs *)ud;
  uint64_t hl = qe_dep(q, a->left_key, chain_fn, &a->left);
  uint64_t hr = qe_dep(q, a->right_key, chain_fn, &a->right);
  return qe_combine(hl, hr);
}

/* Cycle pair. */
typedef struct {
  QeKey other_key;
  QeQueryFn other_fn;
  void *other_ud;
} CycleArgs;

static uint64_t cyc_a(Qe *q, void *ud);
static uint64_t cyc_b(Qe *q, void *ud);

static uint64_t cyc_a(Qe *q, void *ud) {
  CycleArgs *a = (CycleArgs *)ud;
  (void)qe_dep(q, a->other_key, a->other_fn, a->other_ud);
  return 1;
}

static uint64_t cyc_b(Qe *q, void *ud) {
  CycleArgs *a = (CycleArgs *)ud;
  (void)qe_dep(q, a->other_key, a->other_fn, a->other_ud);
  return 2;
}

typedef struct {
  QeKey leaf_key;
  QeQueryFn leaf_fn;
  void *leaf_ud;
  uint64_t salt;
} SharedRootArgs;

static uint64_t shared_root_fn(Qe *q, void *ud) {
  SharedRootArgs *a = (SharedRootArgs *)ud;
  uint64_t h = qe_dep(q, a->leaf_key, a->leaf_fn, a->leaf_ud);
  return qe_mix(h ^ a->salt);
}

static void check_stats_equal(QeStats a, QeStats b) {
  CHECK_EQ_U64(a.hits, b.hits);
  CHECK_EQ_U64(a.recomputed, b.recomputed);
  CHECK_EQ_U64(a.early_cutoffs, b.early_cutoffs);
  CHECK_EQ_U64(a.cycle_errors, b.cycle_errors);
  CHECK_EQ_U64(a.max_depth, b.max_depth);
}

/* ---- original single-threaded coverage ------------------------------- */

static void test_linear_chain_and_invalidation(void) {
  Qe *q = qe_new();
  LeafArgs leaf = {.tag = 1, .add = 0, .mod = 0};
  ChainArgs b = {.dep_key = 10, .dep_fn = leaf_fn, .dep_ud = &leaf, .salt = 7};
  ChainArgs c = {.dep_key = 11, .dep_fn = chain_fn, .dep_ud = &b, .salt = 9};

  qe_set_input(q, 1, 100);

  uint64_t h1 = qe_get(q, 12, chain_fn, &c);
  QeStats s = qe_stats(q);
  CHECK_EQ_U64(s.recomputed, 3); /* leaf, b, c */
  CHECK_EQ_U64(s.hits, 0);
  CHECK_EQ_U64(s.cycle_errors, 0);
  CHECK(h1 != 0);

  /* No changes: every node reused. */
  qe_stats_reset(q);
  uint64_t h2 = qe_get(q, 12, chain_fn, &c);
  s = qe_stats(q);
  CHECK_EQ_U64(h2, h1);
  CHECK_EQ_U64(s.recomputed, 0);
  CHECK(s.hits >= 1);

  /* Change the input: everything recomputes and output changes. */
  qe_set_input(q, 1, 101);
  qe_stats_reset(q);
  uint64_t h3 = qe_get(q, 12, chain_fn, &c);
  s = qe_stats(q);
  CHECK(h3 != h1);
  CHECK_EQ_U64(s.recomputed, 3);
  CHECK_EQ_U64(s.early_cutoffs, 0);

  /* Unrelated input tag does not invalidate anything. */
  qe_set_input(q, 99, 5);
  qe_stats_reset(q);
  uint64_t h4 = qe_get(q, 12, chain_fn, &c);
  s = qe_stats(q);
  CHECK_EQ_U64(h4, h3);
  CHECK_EQ_U64(s.recomputed, 0);

  qe_free(q);
}

static void test_early_cutoff(void) {
  Qe *q = qe_new();
  /* leaf returns hash(input % 2): changing 1 -> 3 produces the same hash. */
  LeafArgs leaf = {.tag = 1, .add = 0, .mod = 2};
  ChainArgs b = {.dep_key = 10, .dep_fn = leaf_fn, .dep_ud = &leaf, .salt = 7};
  ChainArgs c = {.dep_key = 11, .dep_fn = chain_fn, .dep_ud = &b, .salt = 9};

  qe_set_input(q, 1, 1);
  uint64_t h1 = qe_get(q, 12, chain_fn, &c);

  qe_set_input(q, 1, 3);
  qe_stats_reset(q);
  uint64_t h2 = qe_get(q, 12, chain_fn, &c);
  QeStats s = qe_stats(q);
  CHECK_EQ_U64(h2, h1);
  CHECK_EQ_U64(s.recomputed, 1); /* only the leaf */
  CHECK_EQ_U64(s.early_cutoffs, 1);
  CHECK(s.hits >= 2); /* b and c reused (never recomputed) */

  /* Changing parity changes everything. */
  qe_set_input(q, 1, 2);
  qe_stats_reset(q);
  uint64_t h3 = qe_get(q, 12, chain_fn, &c);
  s = qe_stats(q);
  CHECK(h3 != h1);
  CHECK_EQ_U64(s.recomputed, 3);
  CHECK_EQ_U64(s.early_cutoffs, 0);

  qe_free(q);
}

static void test_diamond(void) {
  Qe *q = qe_new();
  /* leaf(key 9) <- left(key 10), right(key 11) <- fork(key 20) */
  LeafArgs leaf = {.tag = 1, .add = 0, .mod = 2};
  ChainArgs left = {.dep_key = 9, .dep_fn = leaf_fn, .dep_ud = &leaf, .salt = 1};
  ChainArgs right = {.dep_key = 9, .dep_fn = leaf_fn, .dep_ud = &leaf, .salt = 2};
  ForkArgs fork;
  fork.left_key = 10;
  fork.right_key = 11;
  fork.left = left;
  fork.right = right;

  qe_set_input(q, 1, 5);
  uint64_t h1 = qe_get(q, 20, fork_fn, &fork);
  QeStats s = qe_stats(q);
  CHECK_EQ_U64(s.recomputed, 4); /* leaf, two children (distinct keys), fork */

  /* Same parity: leaf recomputes with same hash, children+fork reused. */
  qe_set_input(q, 1, 7);
  qe_stats_reset(q);
  uint64_t h2 = qe_get(q, 20, fork_fn, &fork);
  s = qe_stats(q);
  CHECK_EQ_U64(h2, h1);
  CHECK_EQ_U64(s.recomputed, 1);
  CHECK_EQ_U64(s.early_cutoffs, 1);

  /* Parity flip: all recompute. */
  qe_set_input(q, 1, 6);
  qe_stats_reset(q);
  (void)qe_get(q, 20, fork_fn, &fork);
  s = qe_stats(q);
  CHECK_EQ_U64(s.recomputed, 4);

  qe_free(q);
}

static void test_cycle_detection(void) {
  Qe *q = qe_new();
  CycleArgs ab = {.other_key = 101, .other_fn = cyc_b, .other_ud = NULL};
  CycleArgs ba = {.other_key = 100, .other_fn = cyc_a, .other_ud = NULL};
  ab.other_ud = &ba;
  ba.other_ud = &ab;

  uint64_t h = qe_get(q, 100, cyc_a, &ab);
  QeStats s = qe_stats(q);
  CHECK_EQ_U64(h, 0);
  CHECK(s.cycle_errors >= 1);
  CHECK(qe_cycle_hit(q));

  /* A self-cycle also terminates. */
  QeKey self_key = 200;
  CycleArgs self = {.other_key = self_key, .other_fn = cyc_a, .other_ud = NULL};
  self.other_ud = &self;
  qe_stats_reset(q);
  uint64_t hs = qe_get(q, self_key, cyc_a, &self);
  CHECK_EQ_U64(hs, 0);
  CHECK(qe_stats(q).cycle_errors >= 1);

  /* After a cycle, normal queries still work. */
  LeafArgs leaf = {.tag = 7, .add = 0, .mod = 0};
  qe_set_input(q, 7, 42);
  qe_stats_reset(q);
  uint64_t ok = qe_get(q, 300, leaf_fn, &leaf);
  CHECK(ok != 0);
  CHECK_EQ_U64(qe_stats(q).recomputed, 1);
  CHECK(!qe_cycle_hit(q));

  qe_free(q);
}

static void test_deep_chain(void) {
  enum { N = 2000 };
  Qe *q = qe_new();
  LeafArgs leaf = {.tag = 1, .add = 0, .mod = 0};
  ChainArgs *args = calloc(N, sizeof(ChainArgs));
  if (!args) {
    abort();
  }
  qe_set_input(q, 1, 1);
  args[0].dep_key = 900000;
  args[0].dep_fn = leaf_fn;
  args[0].dep_ud = &leaf;
  args[0].salt = 1;
  for (int i = 1; i < N; i++) {
    args[i].dep_key = (QeKey)(1000 + i - 1);
    args[i].dep_fn = chain_fn;
    args[i].dep_ud = &args[i - 1];
    args[i].salt = (uint64_t)i;
  }
  uint64_t h = qe_get(q, 1000 + N - 1, chain_fn, &args[N - 1]);
  QeStats s = qe_stats(q);
  CHECK(h != 0);
  CHECK_EQ_U64(s.recomputed, (uint64_t)N + 1);
  CHECK(s.max_depth >= (uint64_t)N + 1);

  /* Second evaluation reuses everything. */
  qe_stats_reset(q);
  uint64_t h2 = qe_get(q, 1000 + N - 1, chain_fn, &args[N - 1]);
  CHECK_EQ_U64(h2, h);
  CHECK_EQ_U64(qe_stats(q).recomputed, 0);
  free(args);
  qe_free(q);
}

static void test_hash_helpers(void) {
  CHECK(qe_mix(0) != qe_mix(1));
  CHECK(qe_mix(42) == qe_mix(42));
  CHECK(qe_combine(1, 2) != qe_combine(2, 1));
  CHECK(qe_combine(3, 4) == qe_combine(3, 4));
}

/* ---- parallel scheduler tests ---------------------------------------- */

static void test_threads_config(void) {
  Qe *q0 = qe_new();
  CHECK_EQ_U64(qe_threads(q0), 1);
  qe_free(q0);
  Qe *q8 = qe_new_threads(8);
  CHECK_EQ_U64(qe_threads(q8), 8);
  qe_free(q8);
  Qe *qz = qe_new_threads(0);
  CHECK_EQ_U64(qe_threads(qz), 1);
  qe_free(qz);
}

static void test_parallel_chains_equal_sequential(void) {
  enum { N = 2000 };
  LeafArgs *leaves = calloc(N, sizeof(LeafArgs));
  ChainArgs *mids = calloc(N, sizeof(ChainArgs));
  ChainArgs *tops = calloc(N, sizeof(ChainArgs));
  QeRequest *roots = calloc(N, sizeof(QeRequest));
  uint64_t *out_seq = calloc(N, sizeof(uint64_t));
  uint64_t *out_par = calloc(N, sizeof(uint64_t));
  if (!leaves || !mids || !tops || !roots || !out_seq || !out_par) {
    abort();
  }
  for (int i = 0; i < N; i++) {
    QeKey base = (QeKey)(100000 + (uint64_t)i * 3);
    leaves[i].tag = 1;
    leaves[i].add = (uint64_t)i;
    leaves[i].mod = 0;
    mids[i].dep_key = base;
    mids[i].dep_fn = leaf_fn;
    mids[i].dep_ud = &leaves[i];
    mids[i].salt = (uint64_t)i * 7 + 1;
    tops[i].dep_key = base + 1;
    tops[i].dep_fn = chain_fn;
    tops[i].dep_ud = &mids[i];
    tops[i].salt = (uint64_t)i * 11 + 3;
    roots[i].key = base + 2;
    roots[i].fn = chain_fn;
    roots[i].ud = &tops[i];
  }

  Qe *qs = qe_new();
  Qe *qp = qe_new_threads(8);
  qe_set_input(qs, 1, 12345);
  qe_set_input(qp, 1, 12345);

  uint64_t fs = qe_eval_roots(qs, roots, N, out_seq);
  uint64_t fp = qe_eval_roots(qp, roots, N, out_par);
  CHECK_EQ_U64(fs, 0);
  CHECK_EQ_U64(fp, 0);
  for (int i = 0; i < N; i++) {
    CHECK_EQ_U64(out_par[i], out_seq[i]);
    CHECK(out_par[i] != 0);
  }
  QeStats ss = qe_stats(qs);
  QeStats sp = qe_stats(qp);
  CHECK_EQ_U64(sp.recomputed, 3 * N);
  CHECK_EQ_U64(sp.hits, 0);
  CHECK_EQ_U64(sp.max_depth, 3);
  check_stats_equal(ss, sp);

  /* Warm parallel evaluation: all roots validate as hits, deterministically. */
  qe_stats_reset(qs);
  qe_stats_reset(qp);
  fs = qe_eval_roots(qs, roots, N, out_seq);
  fp = qe_eval_roots(qp, roots, N, out_par);
  CHECK_EQ_U64(fs, 0);
  CHECK_EQ_U64(fp, 0);
  for (int i = 0; i < N; i++) {
    CHECK_EQ_U64(out_par[i], out_seq[i]);
  }
  check_stats_equal(qe_stats(qs), qe_stats(qp));
  CHECK_EQ_U64(qe_stats(qp).recomputed, 0);

  free(leaves);
  free(mids);
  free(tops);
  free(roots);
  free(out_seq);
  free(out_par);
  qe_free(qs);
  qe_free(qp);
}

static void test_parallel_diamonds_equal_sequential(void) {
  enum { N = 500 };
  LeafArgs *leaves = calloc(N, sizeof(LeafArgs));
  ForkArgs *forks = calloc(N, sizeof(ForkArgs));
  QeRequest *roots = calloc(N, sizeof(QeRequest));
  uint64_t *out_seq = calloc(N, sizeof(uint64_t));
  uint64_t *out_par = calloc(N, sizeof(uint64_t));
  if (!leaves || !forks || !roots || !out_seq || !out_par) {
    abort();
  }
  for (int i = 0; i < N; i++) {
    QeKey base = (QeKey)(500000 + (uint64_t)i * 4);
    leaves[i].tag = 1;
    leaves[i].add = (uint64_t)i;
    leaves[i].mod = 2;
    forks[i].left_key = base + 1;
    forks[i].right_key = base + 2;
    forks[i].left.dep_key = base;
    forks[i].left.dep_fn = leaf_fn;
    forks[i].left.dep_ud = &leaves[i];
    forks[i].left.salt = (uint64_t)i * 3 + 1;
    forks[i].right.dep_key = base;
    forks[i].right.dep_fn = leaf_fn;
    forks[i].right.dep_ud = &leaves[i];
    forks[i].right.salt = (uint64_t)i * 5 + 2;
    roots[i].key = base + 3;
    roots[i].fn = fork_fn;
    roots[i].ud = &forks[i];
  }

  Qe *qs = qe_new();
  Qe *qp = qe_new_threads(8);
  qe_set_input(qs, 1, 10);
  qe_set_input(qp, 1, 10);
  CHECK_EQ_U64(qe_eval_roots(qs, roots, N, out_seq), 0);
  CHECK_EQ_U64(qe_eval_roots(qp, roots, N, out_par), 0);
  for (int i = 0; i < N; i++) {
    CHECK_EQ_U64(out_par[i], out_seq[i]);
  }
  check_stats_equal(qe_stats(qs), qe_stats(qp));
  CHECK_EQ_U64(qe_stats(qp).recomputed, 4 * N);
  /* The second arm validates the shared leaf as a hit in every diamond. */
  CHECK_EQ_U64(qe_stats(qp).hits, N);

  /* Parity-preserving input update: only leaves recompute, early cutoff
   * stops both arms and the fork. */
  qe_set_input(qs, 1, 12);
  qe_set_input(qp, 1, 12);
  qe_stats_reset(qs);
  qe_stats_reset(qp);
  CHECK_EQ_U64(qe_eval_roots(qs, roots, N, out_seq), 0);
  CHECK_EQ_U64(qe_eval_roots(qp, roots, N, out_par), 0);
  for (int i = 0; i < N; i++) {
    CHECK_EQ_U64(out_par[i], out_seq[i]);
  }
  check_stats_equal(qe_stats(qs), qe_stats(qp));
  CHECK_EQ_U64(qe_stats(qp).recomputed, N);
  CHECK_EQ_U64(qe_stats(qp).early_cutoffs, N);

  free(leaves);
  free(forks);
  free(roots);
  free(out_seq);
  free(out_par);
  qe_free(qs);
  qe_free(qp);
}

static void test_shared_dependency_computed_once(void) {
  enum { N = 200 };
  _Atomic uint64_t runs = 0;
  CountLeafArgs leaf = {.tag = 1, .add = 9, .runs = &runs};
  SharedRootArgs *args = calloc(N, sizeof(SharedRootArgs));
  QeRequest *roots = calloc(N, sizeof(QeRequest));
  uint64_t *out = calloc(N, sizeof(uint64_t));
  if (!args || !roots || !out) {
    abort();
  }
  for (int i = 0; i < N; i++) {
    args[i].leaf_key = 77;
    args[i].leaf_fn = count_leaf_fn;
    args[i].leaf_ud = &leaf;
    args[i].salt = (uint64_t)i + 1;
    roots[i].key = (QeKey)(10000 + i);
    roots[i].fn = shared_root_fn;
    roots[i].ud = &args[i];
  }

  Qe *qp = qe_new_threads(8);
  qe_set_input(qp, 1, 42);
  uint64_t f = qe_eval_roots(qp, roots, N, out);
  CHECK_EQ_U64(f, 0);
  CHECK_EQ_U64(atomic_load_explicit(&runs, memory_order_relaxed), 1);
  QeStats sp = qe_stats(qp);
  CHECK_EQ_U64(sp.recomputed, (uint64_t)N + 1);
  CHECK_EQ_U64(sp.hits, (uint64_t)N - 1);
  CHECK_EQ_U64(sp.max_depth, 2);
  for (int i = 0; i < N; i++) {
    CHECK(out[i] != 0);
  }

  /* Compare with sequential engine (same shared-dependency stats). */
  atomic_store_explicit(&runs, 0, memory_order_relaxed);
  Qe *qs = qe_new();
  qe_set_input(qs, 1, 42);
  CHECK_EQ_U64(qe_eval_roots(qs, roots, N, NULL), 0);
  CHECK_EQ_U64(atomic_load_explicit(&runs, memory_order_relaxed), 1);
  check_stats_equal(qe_stats(qs), sp);

  free(args);
  free(roots);
  free(out);
  qe_free(qs);
  qe_free(qp);
}

static void test_parallel_cycle_detection(void) {
  enum { N = 100 };
  CycleArgs *a_args = calloc(N, sizeof(CycleArgs));
  CycleArgs *b_args = calloc(N, sizeof(CycleArgs));
  QeRequest *roots = calloc(2 * N, sizeof(QeRequest));
  uint64_t *out = calloc(2 * N, sizeof(uint64_t));
  if (!a_args || !b_args || !roots || !out) {
    abort();
  }
  for (int i = 0; i < N; i++) {
    QeKey ka = (QeKey)(700000 + (uint64_t)i * 2);
    QeKey kb = ka + 1;
    a_args[i].other_key = kb;
    a_args[i].other_fn = cyc_b;
    a_args[i].other_ud = &b_args[i];
    b_args[i].other_key = ka;
    b_args[i].other_fn = cyc_a;
    b_args[i].other_ud = &a_args[i];
    roots[2 * i].key = ka;
    roots[2 * i].fn = cyc_a;
    roots[2 * i].ud = &a_args[i];
    roots[2 * i + 1].key = kb;
    roots[2 * i + 1].fn = cyc_b;
    roots[2 * i + 1].ud = &b_args[i];
  }

  Qe *qp = qe_new_threads(8);
  uint64_t failures = qe_eval_roots(qp, roots, 2 * N, out);
  CHECK_EQ_U64(failures, 2 * N);
  for (int i = 0; i < 2 * N; i++) {
    CHECK_EQ_U64(out[i], 0);
  }
  QeStats sp = qe_stats(qp);
  CHECK(sp.cycle_errors >= (uint64_t)N);
  CHECK(qe_cycle_hit(qp));

  /* Engine remains usable after parallel cycle failures. */
  LeafArgs leaf = {.tag = 7, .add = 0, .mod = 0};
  qe_set_input(qp, 7, 42);
  qe_stats_reset(qp);
  uint64_t ok = qe_get(qp, 999999, leaf_fn, &leaf);
  CHECK(ok != 0);
  CHECK_EQ_U64(qe_stats(qp).recomputed, 1);
  CHECK(!qe_cycle_hit(qp));

  free(a_args);
  free(b_args);
  free(roots);
  free(out);
  qe_free(qp);
}

static void test_parallel_invalidation_consistency(void) {
  enum { N = 100 };
  LeafArgs *leaves = calloc(N, sizeof(LeafArgs));
  ChainArgs *mids = calloc(N, sizeof(ChainArgs));
  ChainArgs *tops = calloc(N, sizeof(ChainArgs));
  QeRequest *roots = calloc(N, sizeof(QeRequest));
  uint64_t *out_seq = calloc(N, sizeof(uint64_t));
  uint64_t *out_par = calloc(N, sizeof(uint64_t));
  if (!leaves || !mids || !tops || !roots || !out_seq || !out_par) {
    abort();
  }
  for (int i = 0; i < N; i++) {
    QeKey base = (QeKey)(800000 + (uint64_t)i * 3);
    leaves[i].tag = 1;
    leaves[i].add = (uint64_t)i;
    leaves[i].mod = 2;
    mids[i].dep_key = base;
    mids[i].dep_fn = leaf_fn;
    mids[i].dep_ud = &leaves[i];
    mids[i].salt = (uint64_t)i + 5;
    tops[i].dep_key = base + 1;
    tops[i].dep_fn = chain_fn;
    tops[i].dep_ud = &mids[i];
    tops[i].salt = (uint64_t)i + 9;
    roots[i].key = base + 2;
    roots[i].fn = chain_fn;
    roots[i].ud = &tops[i];
  }

  Qe *qs = qe_new();
  Qe *qp = qe_new_threads(8);
  uint64_t versions[] = {1, 1, 3, 3, 2, 4, 5, 7, 6, 6};
  for (size_t step = 0; step < sizeof(versions) / sizeof(versions[0]);
       step++) {
    qe_stats_reset(qs);
    qe_stats_reset(qp);
    qe_set_input(qs, 1, versions[step]);
    qe_set_input(qp, 1, versions[step]);
    uint64_t fs = qe_eval_roots(qs, roots, N, out_seq);
    uint64_t fp = qe_eval_roots(qp, roots, N, out_par);
    CHECK_EQ_U64(fs, 0);
    CHECK_EQ_U64(fp, 0);
    for (int i = 0; i < N; i++) {
      CHECK_EQ_U64(out_par[i], out_seq[i]);
    }
    check_stats_equal(qe_stats(qs), qe_stats(qp));
    CHECK_EQ_U64(qe_cycle_hit(qs), qe_cycle_hit(qp));
  }
  CHECK_EQ_U64(qe_stats(qp).recomputed, 0); /* last step repeated version */

  free(leaves);
  free(mids);
  free(tops);
  free(roots);
  free(out_seq);
  free(out_par);
  qe_free(qs);
  qe_free(qp);
}

static void test_stress_many_threads(void) {
  enum { N = 400 };
  LeafArgs *leaves = calloc(N, sizeof(LeafArgs));
  ForkArgs *forks = calloc(N, sizeof(ForkArgs));
  QeRequest *roots = calloc(N, sizeof(QeRequest));
  uint64_t *out = calloc(N, sizeof(uint64_t));
  uint64_t *ref = calloc(N, sizeof(uint64_t));
  if (!leaves || !forks || !roots || !out || !ref) {
    abort();
  }
  for (int i = 0; i < N; i++) {
    QeKey base = (QeKey)(1200000 + (uint64_t)i * 4);
    leaves[i].tag = (uint32_t)(1 + (i % 4));
    leaves[i].add = (uint64_t)i;
    leaves[i].mod = 0;
    forks[i].left_key = base + 1;
    forks[i].right_key = base + 2;
    forks[i].left.dep_key = base;
    forks[i].left.dep_fn = leaf_fn;
    forks[i].left.dep_ud = &leaves[i];
    forks[i].left.salt = (uint64_t)i * 13 + 1;
    forks[i].right.dep_key = base;
    forks[i].right.dep_fn = leaf_fn;
    forks[i].right.dep_ud = &leaves[i];
    forks[i].right.salt = (uint64_t)i * 17 + 2;
    roots[i].key = base + 3;
    roots[i].fn = fork_fn;
    roots[i].ud = &forks[i];
  }

  Qe *qs = qe_new();
  Qe *qp = qe_new_threads(16);
  for (uint32_t tag = 1; tag <= 4; tag++) {
    qe_set_input(qs, tag, (uint64_t)tag * 11);
    qe_set_input(qp, tag, (uint64_t)tag * 11);
  }
  CHECK_EQ_U64(qe_eval_roots(qs, roots, N, ref), 0);
  for (int round = 0; round < 3; round++) {
    qe_stats_reset(qp);
    CHECK_EQ_U64(qe_eval_roots(qp, roots, N, out), 0);
    for (int i = 0; i < N; i++) {
      CHECK_EQ_U64(out[i], ref[i]);
    }
    if (round == 0) {
      CHECK_EQ_U64(qe_stats(qp).recomputed, 4 * N);
      CHECK_EQ_U64(qe_stats(qp).hits, N);
    } else {
      CHECK_EQ_U64(qe_stats(qp).recomputed, 0);
      CHECK_EQ_U64(qe_stats(qp).hits, 5 * N);
    }
  }

  free(leaves);
  free(forks);
  free(roots);
  free(out);
  free(ref);
  qe_free(qs);
  qe_free(qp);
}

/* Concurrent input updates while evaluations are in flight: results are
 * unspecified, but must be memory-safe and race-free. */
typedef struct {
  Qe *q;
  int iterations;
} MutatorArgs;

static void *mutator_main(void *arg) {
  MutatorArgs *m = (MutatorArgs *)arg;
  for (int i = 0; i < m->iterations; i++) {
    qe_set_input(m->q, (uint32_t)(i % 64), (uint64_t)i + 1);
  }
  return NULL;
}

static void test_concurrent_input_updates_safe(void) {
  enum { N = 80 };
  LeafArgs *leaves = calloc(N, sizeof(LeafArgs));
  ChainArgs *mids = calloc(N, sizeof(ChainArgs));
  QeRequest *roots = calloc(N, sizeof(QeRequest));
  uint64_t *out = calloc(N, sizeof(uint64_t));
  if (!leaves || !mids || !roots || !out) {
    abort();
  }
  for (int i = 0; i < N; i++) {
    QeKey base = (QeKey)(1500000 + (uint64_t)i * 2);
    leaves[i].tag = (uint32_t)(i % 64);
    leaves[i].add = (uint64_t)i;
    leaves[i].mod = 0;
    mids[i].dep_key = base;
    mids[i].dep_fn = leaf_fn;
    mids[i].dep_ud = &leaves[i];
    mids[i].salt = (uint64_t)i;
    roots[i].key = base + 1;
    roots[i].fn = chain_fn;
    roots[i].ud = &mids[i];
  }

  Qe *qp = qe_new_threads(8);
  for (uint32_t tag = 0; tag < 64; tag++) {
    qe_set_input(qp, tag, tag);
  }
  MutatorArgs ma = {.q = qp, .iterations = 2000};
  pthread_t mut;
  if (pthread_create(&mut, NULL, mutator_main, &ma) != 0) {
    abort();
  }
  for (int round = 0; round < 10; round++) {
    (void)qe_eval_roots(qp, roots, N, out);
  }
  pthread_join(mut, NULL);

  free(leaves);
  free(mids);
  free(roots);
  free(out);
  qe_free(qp);
}


/* ---- work stealing / help-on-wait / cancellation / preview / priority */

static int wait_flag_until(_Atomic int *flag, int want, int timeout_ms) {
  struct timespec now;
  if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) {
    return 0;
  }
  long long deadline = (long long)now.tv_sec * 1000LL +
                       (long long)now.tv_nsec / 1000000LL + timeout_ms;
  for (;;) {
    if (atomic_load_explicit(flag, memory_order_acquire) == want) {
      return 1;
    }
    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) {
      return 0;
    }
    long long cur = (long long)now.tv_sec * 1000LL +
                    (long long)now.tv_nsec / 1000000LL;
    if (cur >= deadline) {
      return 0;
    }
    struct timespec nap = {0, 100000L};
    (void)nanosleep(&nap, NULL);
  }
}

typedef struct {
  _Atomic int *done;
  _Atomic int *worker_runs;
  int wait_all;
  int target;
  uint64_t add;
} StealArgs;

static uint64_t steal_fn(Qe *q, void *ud) {
  (void)q;
  StealArgs *a = (StealArgs *)ud;
  if (a->wait_all) {
    (void)wait_flag_until(a->done, a->target, 5000);
  } else {
    if (!pthread_equal(pthread_self(), g_main_thread) &&
        a->worker_runs != NULL) {
      atomic_fetch_add_explicit(a->worker_runs, 1, memory_order_relaxed);
    }
    atomic_fetch_add_explicit(a->done, 1, memory_order_release);
  }
  return qe_mix(a->add);
}

static void test_work_stealing(void) {
  enum { N = 20 };
  _Atomic int done = 0;
  _Atomic int worker_runs = 0;
  StealArgs *args = calloc(N, sizeof(StealArgs));
  QeRequest *roots = calloc(N, sizeof(QeRequest));
  uint64_t *out = calloc(N, sizeof(uint64_t));
  if (!args || !roots || !out) {
    abort();
  }
  for (int i = 0; i < N; i++) {
    args[i].done = &done;
    args[i].worker_runs = &worker_runs;
    args[i].wait_all = (i == 0);
    args[i].target = N - 1;
    args[i].add = (uint64_t)i + 10;
    roots[i].key = (QeKey)(2000000 + i);
    roots[i].fn = steal_fn;
    roots[i].ud = &args[i];
  }
  Qe *q = qe_new_threads(2);
  qe_stats_reset(q);
  uint64_t failures = qe_eval_roots(q, roots, N, out);
  CHECK_EQ_U64(failures, 0);
  CHECK_EQ_U64(atomic_load_explicit(&done, memory_order_acquire), N - 1);
  CHECK_EQ_U64(atomic_load_explicit(&worker_runs, memory_order_relaxed),
               N - 1);
  for (int i = 0; i < N; i++) {
    CHECK_EQ_U64(out[i], qe_mix((uint64_t)i + 10));
  }
  QeStats s = qe_stats(q);
  CHECK_EQ_U64(s.recomputed, N);
  CHECK(s.steals > 0);
  CHECK(s.hits == 0);
  free(args);
  free(roots);
  free(out);
  qe_free(q);
}

typedef struct {
  _Atomic int *b_started;
  _Atomic int *a_started;
  _Atomic int *c_started;
} HelpArgs;

static uint64_t help_b_fn(Qe *q, void *ud) {
  (void)q;
  HelpArgs *a = (HelpArgs *)ud;
  atomic_store_explicit(a->b_started, 1, memory_order_release);
  CHECK(wait_flag_until(a->a_started, 1, 5000));
  CHECK(wait_flag_until(a->c_started, 1, 5000));
  return 111u;
}

static uint64_t help_a_fn(Qe *q, void *ud) {
  HelpArgs *a = (HelpArgs *)ud;
  atomic_store_explicit(a->a_started, 1, memory_order_release);
  uint64_t h = qe_dep(q, 9101, help_b_fn, ud);
  return qe_mix(h ^ 5u);
}

static uint64_t help_c_fn(Qe *q, void *ud) {
  (void)q;
  HelpArgs *a = (HelpArgs *)ud;
  atomic_store_explicit(a->c_started, 1, memory_order_release);
  return 222u;
}

static void test_help_on_wait(void) {
  _Atomic int b_started = 0;
  _Atomic int a_started = 0;
  _Atomic int c_started = 0;
  HelpArgs args = {&b_started, &a_started, &c_started};
  QeRequest roots[3];
  memset(roots, 0, sizeof(roots));
  roots[0].key = 9101;
  roots[0].fn = help_b_fn;
  roots[0].ud = &args;
  roots[1].key = 9102;
  roots[1].fn = help_a_fn;
  roots[1].ud = &args;
  roots[2].key = 9103;
  roots[2].fn = help_c_fn;
  roots[2].ud = &args;
  uint32_t priorities[3] = {0u, 0u, 1u};
  uint64_t out[3] = {0, 0, 0};

  Qe *q = qe_new_threads(2);
  qe_stats_reset(q);
  uint64_t failures = qe_eval_roots_prio(q, roots, priorities, 3, out);
  CHECK_EQ_U64(failures, 0);
  CHECK_EQ_U64(out[0], 111u);
  CHECK_EQ_U64(out[1], qe_mix(111u ^ 5u));
  CHECK_EQ_U64(out[2], 222u);
  QeStats s = qe_stats(q);
  CHECK_EQ_U64(s.recomputed, 3);
  CHECK_EQ_U64(s.hits, 1);
  CHECK(s.help_waits > 0);
  CHECK(s.help_tasks > 0);
  qe_free(q);
}

typedef struct {
  _Atomic int *phase;
  _Atomic int *entered;
} CancelArgs;

static uint64_t cancel_body_fn(Qe *q, void *ud) {
  CancelArgs *a = (CancelArgs *)ud;
  atomic_store_explicit(a->entered, 1, memory_order_release);
  int phase = atomic_load_explicit(a->phase, memory_order_acquire);
  if (phase == 1) {
    int guard = 0;
    while (!qe_cancel_requested(q) && guard++ < 50000) {
      struct timespec nap = {0, 100000L};
      (void)nanosleep(&nap, NULL);
    }
    return 0xbadu;
  }
  if (phase == 2) {
    qe_cancel(q);
    return 0xbadu;
  }
  return qe_mix(77u);
}

typedef struct {
  Qe *q;
  _Atomic int *entered;
} CancellerArgs;

static void *canceller_main(void *arg) {
  CancellerArgs *c = (CancellerArgs *)arg;
  if (wait_flag_until(c->entered, 1, 5000)) {
    qe_cancel(c->q);
  }
  return NULL;
}

static void test_cancellation(void) {
  /* Sequential self-cancellation: body observes cancellation and result is
   * never published; the next evaluation recomputes cleanly. */
  _Atomic int phase = 2;
  _Atomic int entered = 0;
  CancelArgs args = {&phase, &entered};
  Qe *q = qe_new();
  uint64_t h = qe_get(q, 500, cancel_body_fn, &args);
  CHECK_EQ_U64(h, 0);
  QeStats s = qe_stats(q);
  CHECK_EQ_U64(s.recomputed, 1);
  CHECK_EQ_U64(s.cancelled, 1);
  CHECK_EQ_U64(s.cycle_errors, 0);
  CHECK(qe_cancel_hit(q));
  atomic_store_explicit(&phase, 0, memory_order_release);
  qe_stats_reset(q);
  uint64_t h2 = qe_get(q, 500, cancel_body_fn, &args);
  CHECK_EQ_U64(h2, qe_mix(77u));
  s = qe_stats(q);
  CHECK_EQ_U64(s.recomputed, 1);
  CHECK_EQ_U64(s.cancelled, 0);
  CHECK(!qe_cancel_hit(q));
  qe_free(q);

  /* External cancellation while a body is in flight in a pool. */
  phase = 1;
  entered = 0;
  Qe *qp = qe_new_threads(2);
  QeRequest req;
  memset(&req, 0, sizeof(req));
  req.key = 501;
  req.fn = cancel_body_fn;
  req.ud = &args;
  uint64_t out = 0;
  pthread_t th;
  CancellerArgs ca = {qp, &entered};
  if (pthread_create(&th, NULL, canceller_main, &ca) != 0) {
    abort();
  }
  uint64_t failures = qe_eval_roots(qp, &req, 1, &out);
  pthread_join(th, NULL);
  CHECK_EQ_U64(failures, 1);
  CHECK_EQ_U64(out, 0);
  s = qe_stats(qp);
  CHECK_EQ_U64(s.cancelled, 1);
  CHECK(qe_cancel_hit(qp));
  atomic_store_explicit(&phase, 0, memory_order_release);
  qe_stats_reset(qp);
  failures = qe_eval_roots(qp, &req, 1, &out);
  CHECK_EQ_U64(failures, 0);
  CHECK_EQ_U64(out, qe_mix(77u));
  CHECK_EQ_U64(qe_stats(qp).cancelled, 0);
  qe_free(qp);
}

typedef struct {
  QeKey other;
  int do_cancel;
} CancelKeyArgs;

static uint64_t cancel_key_a_fn(Qe *q, void *ud) {
  CancelKeyArgs *a = (CancelKeyArgs *)ud;
  if (a->do_cancel) {
    qe_cancel_key(q, a->other);
  }
  return qe_mix(42u);
}

static uint64_t cancel_key_b_fn(Qe *q, void *ud) {
  (void)q;
  (void)ud;
  return qe_mix(99u);
}

typedef struct {
  int cancel_dep;
  _Atomic int *dep_runs;
} CancelDepArgs;

static uint64_t cancel_dep_leaf_fn(Qe *q, void *ud) {
  (void)q;
  CancelDepArgs *a = (CancelDepArgs *)ud;
  atomic_fetch_add_explicit(a->dep_runs, 1, memory_order_relaxed);
  return qe_mix(123u);
}

static uint64_t cancel_dep_root_fn(Qe *q, void *ud) {
  CancelDepArgs *a = (CancelDepArgs *)ud;
  if (a->cancel_dep) {
    qe_cancel_key(q, 8888);
  }
  uint64_t d = qe_dep(q, 8888, cancel_dep_leaf_fn, ud);
  return qe_mix(d ^ 1u);
}

static void test_cancel_key(void) {
  CancelKeyArgs a_args = {701, 1};
  QeRequest roots[2];
  memset(roots, 0, sizeof(roots));
  roots[0].key = 700;
  roots[0].fn = cancel_key_a_fn;
  roots[0].ud = &a_args;
  roots[1].key = 701;
  roots[1].fn = cancel_key_b_fn;
  roots[1].ud = NULL;
  uint64_t out[2] = {0, 0};
  Qe *q = qe_new();
  qe_stats_reset(q);
  uint64_t failures = qe_eval_roots(q, roots, 2, out);
  CHECK_EQ_U64(failures, 1);
  CHECK_EQ_U64(out[0], qe_mix(42u));
  CHECK_EQ_U64(out[1], 0);
  QeStats s = qe_stats(q);
  CHECK_EQ_U64(s.recomputed, 1);
  CHECK_EQ_U64(s.cancelled, 1);
  CHECK(qe_cancel_hit(q));
  a_args.do_cancel = 0;
  qe_stats_reset(q);
  failures = qe_eval_roots(q, roots, 2, out);
  CHECK_EQ_U64(failures, 0);
  CHECK_EQ_U64(out[0], qe_mix(42u));
  CHECK_EQ_U64(out[1], qe_mix(99u));
  s = qe_stats(q);
  CHECK_EQ_U64(s.hits, 1);
  CHECK_EQ_U64(s.recomputed, 1);
  CHECK_EQ_U64(s.cancelled, 0);
  qe_free(q);

  /* Cancelling a key before its first intern cancels the pending dep. */
  _Atomic int runs = 0;
  CancelDepArgs dep = {1, &runs};
  QeRequest dep_root;
  memset(&dep_root, 0, sizeof(dep_root));
  dep_root.key = 8890;
  dep_root.fn = cancel_dep_root_fn;
  dep_root.ud = &dep;
  uint64_t dout = 0;
  Qe *qd = qe_new();
  qe_stats_reset(qd);
  failures = qe_eval_roots(qd, &dep_root, 1, &dout);
  CHECK_EQ_U64(failures, 1);
  CHECK_EQ_U64(dout, 0);
  CHECK_EQ_U64(atomic_load_explicit(&runs, memory_order_relaxed), 0);
  s = qe_stats(qd);
  CHECK_EQ_U64(s.recomputed, 1);
  CHECK_EQ_U64(s.cancelled, 1);
  dep.cancel_dep = 0;
  qe_stats_reset(qd);
  failures = qe_eval_roots(qd, &dep_root, 1, &dout);
  CHECK_EQ_U64(failures, 0);
  CHECK(dout != 0);
  CHECK_EQ_U64(atomic_load_explicit(&runs, memory_order_relaxed), 1);
  s = qe_stats(qd);
  CHECK_EQ_U64(s.recomputed, 2);
  CHECK_EQ_U64(s.cancelled, 0);
  qe_free(qd);
}

static void test_preview(void) {
  LeafArgs leaf = {.tag = 1, .add = 0, .mod = 0};
  ChainArgs mid = {.dep_key = 11, .dep_fn = leaf_fn, .dep_ud = &leaf, .salt = 3};
  ChainArgs top = {.dep_key = 12, .dep_fn = chain_fn, .dep_ud = &mid, .salt = 5};
  QeRequest roots[3];
  memset(roots, 0, sizeof(roots));
  roots[0].key = 11;
  roots[0].fn = leaf_fn;
  roots[0].ud = &leaf;
  roots[1].key = 12;
  roots[1].fn = chain_fn;
  roots[1].ud = &mid;
  roots[2].key = 13;
  roots[2].fn = chain_fn;
  roots[2].ud = &top;
  uint64_t out[3] = {0, 0, 0};

  Qe *q = qe_new_threads(4);
  qe_set_input(q, 1, 10);
  uint64_t failures = qe_eval_roots(q, roots, 3, out);
  CHECK_EQ_U64(failures, 0);
  uint64_t h0 = out[0];
  uint64_t h1 = out[1];
  uint64_t h2 = out[2];
  qe_stats_reset(q);

  /* Preview of the warm graph matches the cache and touches no stats. */
  uint64_t pout[3] = {0, 0, 0};
  failures = qe_preview_roots(q, roots, 3, pout);
  CHECK_EQ_U64(failures, 0);
  CHECK_EQ_U64(pout[0], h0);
  CHECK_EQ_U64(pout[1], h1);
  CHECK_EQ_U64(pout[2], h2);
  QeStats s = qe_stats(q);
  CHECK_EQ_U64(s.hits, 0);
  CHECK_EQ_U64(s.recomputed, 0);
  CHECK_EQ_U64(s.early_cutoffs, 0);
  CHECK_EQ_U64(s.cancelled, 0);
  CHECK_EQ_U64(qe_stats(q).cycle_errors, 0);

  /* Preview after an input edit computes the new hashes without mutating the
   * engine cache; the subsequent real evaluation matches the preview. */
  qe_set_input(q, 1, 20);
  failures = qe_preview_roots(q, roots, 3, pout);
  CHECK_EQ_U64(failures, 0);
  CHECK(pout[0] != h0);
  CHECK(pout[1] != h1);
  s = qe_stats(q);
  CHECK_EQ_U64(s.recomputed, 0);
  CHECK_EQ_U64(s.hits, 0);
  uint64_t real[3] = {0, 0, 0};
  failures = qe_eval_roots(q, roots, 3, real);
  CHECK_EQ_U64(failures, 0);
  CHECK_EQ_U64(real[0], pout[0]);
  CHECK_EQ_U64(real[1], pout[1]);
  CHECK_EQ_U64(real[2], pout[2]);
  s = qe_stats(q);
  CHECK_EQ_U64(s.recomputed, 3);
  qe_free(q);
}

typedef struct {
  int index;
  _Atomic int *order;
  _Atomic int *pos;
} PrioArgs;

static uint64_t prio_fn(Qe *q, void *ud) {
  (void)q;
  PrioArgs *a = (PrioArgs *)ud;
  if (a->pos != NULL && a->order != NULL) {
    int pos = atomic_fetch_add_explicit(a->pos, 1, memory_order_relaxed);
    atomic_store_explicit(&a->order[pos], a->index, memory_order_relaxed);
  }
  return qe_mix((uint64_t)a->index + 123u);
}

static void test_priority_order(void) {
  enum { N = 5 };
  _Atomic int order[N];
  _Atomic int pos = 0;
  PrioArgs args[N];
  QeRequest roots[N];
  uint32_t prios[N] = {3u, 0u, 2u, 0u, 1u};
  uint64_t out[N];
  memset(roots, 0, sizeof(roots));
  for (int i = 0; i < N; i++) {
    atomic_init(&order[i], -1);
    args[i].index = i;
    args[i].order = order;
    args[i].pos = &pos;
    roots[i].key = (QeKey)(3000000 + i);
    roots[i].fn = prio_fn;
    roots[i].ud = &args[i];
  }
  Qe *q = qe_new();
  uint64_t failures = qe_eval_roots_prio(q, roots, prios, N, out);
  CHECK_EQ_U64(failures, 0);
  const int want[N] = {1, 3, 4, 2, 0};
  for (int i = 0; i < N; i++) {
    CHECK_EQ_U64(atomic_load_explicit(&order[i], memory_order_relaxed),
                 (uint64_t)want[i]);
    CHECK_EQ_U64(out[want[i]], qe_mix((uint64_t)want[i] + 123u));
  }
  qe_free(q);
}

static void test_priority_parallel_determinism(void) {
  enum { N = 200 };
  PrioArgs *args = calloc(N, sizeof(PrioArgs));
  QeRequest *roots = calloc(N, sizeof(QeRequest));
  uint32_t *prios = calloc(N, sizeof(uint32_t));
  uint64_t *out1 = calloc(N, sizeof(uint64_t));
  uint64_t *out4 = calloc(N, sizeof(uint64_t));
  if (!args || !roots || !prios || !out1 || !out4) {
    abort();
  }
  for (int i = 0; i < N; i++) {
    args[i].index = i;
    args[i].order = NULL;
    args[i].pos = NULL;
    roots[i].key = (QeKey)(3100000 + i);
    roots[i].fn = prio_fn;
    roots[i].ud = &args[i];
    prios[i] = (uint32_t)((i * 7) % 5);
  }
  Qe *qs = qe_new();
  Qe *qp = qe_new_threads(4);
  qe_set_input(qs, 1, 5);
  qe_set_input(qp, 1, 5);
  for (int round = 0; round < 5; round++) {
    qe_stats_reset(qs);
    qe_stats_reset(qp);
    uint64_t fs = qe_eval_roots_prio(qs, roots, prios, N, out1);
    uint64_t fp = qe_eval_roots_prio(qp, roots, prios, N, out4);
    CHECK_EQ_U64(fs, 0);
    CHECK_EQ_U64(fp, 0);
    for (int i = 0; i < N; i++) {
      CHECK_EQ_U64(out4[i], out1[i]);
    }
    check_stats_equal(qe_stats(qs), qe_stats(qp));
  }
  free(args);
  free(roots);
  free(prios);
  free(out1);
  free(out4);
  qe_free(qs);
  qe_free(qp);
}


/* ---- persistent query node metadata graph ---------------------------- */

typedef struct {
  uint32_t tag;
  uint64_t salt;
  _Atomic uint64_t *runs;
} MetaLeafArgs;

static uint64_t meta_leaf_fn(Qe *q, void *ud) {
  MetaLeafArgs *a = (MetaLeafArgs *)ud;
  if (a->runs != NULL) {
    atomic_fetch_add_explicit(a->runs, 1, memory_order_relaxed);
  }
  uint64_t v = qe_input(q, a->tag);
  return qe_mix((v & 1u) ^ a->salt);
}

typedef struct {
  QeKey dep_key;
  uint32_t dep_kind;
  uint64_t dep_version;
  MetaLeafArgs leaf;
  uint64_t salt;
  _Atomic uint64_t *runs;
} MetaRootArgs;

static uint64_t meta_root_fn(Qe *q, void *ud) {
  MetaRootArgs *a = (MetaRootArgs *)ud;
  if (a->runs != NULL) {
    atomic_fetch_add_explicit(a->runs, 1, memory_order_relaxed);
  }
  uint64_t h = qe_dep_meta(q, a->dep_key, a->dep_kind, a->dep_version,
                           meta_leaf_fn, &a->leaf);
  return qe_mix(h ^ a->salt);
}

static void make_tmp_dir(char *buf, size_t cap, const char *stem) {
  int n = snprintf(buf, cap, "/tmp/%s_XXXXXX", stem);
  if (n < 0 || (size_t)n >= cap) {
    abort();
  }
  if (mkdtemp(buf) == NULL) {
    abort();
  }
}

static int path_file_prefix(const char *dir, const char *prefix, char *out,
                            size_t cap) {
  DIR *d = opendir(dir);
  if (d == NULL) {
    return 0;
  }
  struct dirent *e;
  int found = 0;
  size_t plen = strlen(prefix);
  while ((e = readdir(d)) != NULL) {
    size_t nlen = strlen(e->d_name);
    if (strncmp(e->d_name, prefix, plen) == 0 && nlen > 4u &&
        strcmp(e->d_name + nlen - 4u, ".idx") == 0) {
      int n = snprintf(out, cap, "%s/%s", dir, e->d_name);
      if (n > 0 && (size_t)n < cap) {
        found = 1;
        break;
      }
    }
  }
  closedir(d);
  return found;
}

static int read_file_bytes(const char *path, unsigned char **out,
                           size_t *len) {
  *out = NULL;
  *len = 0;
  FILE *f = fopen(path, "rb");
  if (f == NULL) {
    return -1;
  }
  if (fseek(f, 0, SEEK_END) != 0) {
    fclose(f);
    return -1;
  }
  long sz = ftell(f);
  if (sz < 0 || fseek(f, 0, SEEK_SET) != 0) {
    fclose(f);
    return -1;
  }
  size_t n = (size_t)sz;
  unsigned char *buf = (unsigned char *)malloc(n > 0 ? n : 1u);
  if (buf == NULL) {
    fclose(f);
    return -1;
  }
  if (n > 0 && fread(buf, 1u, n, f) != n) {
    free(buf);
    fclose(f);
    return -1;
  }
  fclose(f);
  *out = buf;
  *len = n;
  return 0;
}

static void cleanup_tree(const char *dir) {
  DIR *d = opendir(dir);
  if (d != NULL) {
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
      if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) {
        continue;
      }
      char path[1024];
      int n = snprintf(path, sizeof(path), "%s/%s", dir, e->d_name);
      if (n > 0 && (size_t)n < sizeof(path)) {
        (void)unlink(path);
      }
    }
    closedir(d);
  }
  (void)rmdir(dir);
}

static uint64_t persist_eval_root(Qe *q, MetaRootArgs *root) {
  return qe_get_meta(q, 100u, 1u, 3u, meta_root_fn, root);
}

static int persist_setup_dir_store(char *dir, size_t cap, Store **out,
                                   const char *stem) {
  make_tmp_dir(dir, cap, stem);
  Store *st = NULL;
  if (store_open(&st, dir, 1) != STORE_OK || st == NULL) {
    fprintf(stderr, "cannot open test store %s\n", dir);
    abort();
  }
  *out = st;
  return 0;
}

static void test_persist_restart_invalidation_and_corruption(void) {
  char dir[512];
  Store *st = NULL;
  (void)persist_setup_dir_store(dir, sizeof(dir), &st, "lang_qe_persist");
  MetaLeafArgs leaf = {.tag = 9u, .salt = 5u, .runs = NULL};
  MetaRootArgs root;
  memset(&root, 0, sizeof(root));
  root.dep_key = 50u;
  root.dep_kind = 2u;
  root.dep_version = 7u;
  root.leaf = leaf;
  root.salt = 11u;

  Qe *q1 = qe_new();
  CHECK_EQ_U64(qe_persist_attach(q1, st, "unit-graph"), 0);
  QePersistStats ps;
  CHECK_EQ_U64(qe_persist_load(q1, &ps), 0);
  CHECK_EQ_U64(ps.nodes_loaded, 0);
  qe_set_input(q1, 9u, 10u);
  uint64_t h1 = persist_eval_root(q1, &root);
  CHECK(h1 != 0);
  CHECK_EQ_U64(qe_stats(q1).recomputed, 2);
  CHECK_EQ_U64(qe_persist_save(q1, &ps), 0);
  CHECK_EQ_U64(ps.nodes_saved, 2);
  CHECK_EQ_U64(ps.entries_written, 2);
  CHECK_EQ_U64(ps.write_errors, 0);
  CHECK_EQ_U64(ps.corrupt_index, 0);
  CHECK_EQ_U64(ps.corrupt_records, 0);
  qe_free(q1);

  /* Restart: loaded graph validates with zero body executions. */
  Qe *q2 = qe_new();
  CHECK_EQ_U64(qe_persist_attach(q2, st, "unit-graph"), 0);
  CHECK_EQ_U64(qe_persist_load(q2, &ps), 0);
  CHECK_EQ_U64(ps.nodes_loaded, 2);
  CHECK_EQ_U64(ps.corrupt_index, 0);
  CHECK_EQ_U64(ps.corrupt_records, 0);
  CHECK_EQ_U64(ps.records_stale, 0);
  _Atomic uint64_t leaf_runs = 0;
  _Atomic uint64_t root_runs = 0;
  root.leaf.runs = &leaf_runs;
  root.runs = &root_runs;
  qe_set_input(q2, 9u, 10u);
  qe_stats_reset(q2);
  uint64_t h2 = persist_eval_root(q2, &root);
  CHECK_EQ_U64(h2, h1);
  CHECK_EQ_U64(qe_stats(q2).recomputed, 0);
  CHECK(qe_stats(q2).hits >= 2);
  CHECK_EQ_U64(atomic_load(&leaf_runs), 0);
  CHECK_EQ_U64(atomic_load(&root_runs), 0);

  /* Parity-preserving input edit recomputes only the leaf; its unchanged hash
   * cuts off the root (early cutoff with loaded node hashes). */
  qe_set_input(q2, 9u, 12u);
  qe_stats_reset(q2);
  uint64_t h3 = persist_eval_root(q2, &root);
  CHECK_EQ_U64(h3, h2);
  CHECK_EQ_U64(qe_stats(q2).recomputed, 2);
  CHECK_EQ_U64(qe_stats(q2).early_cutoffs, 2);
  CHECK_EQ_U64(qe_stats(q2).hits, 0);
  CHECK_EQ_U64(atomic_load(&leaf_runs), 1);
  CHECK_EQ_U64(atomic_load(&root_runs), 1);

  /* Metadata version/kind changes invalidate loaded nodes; the unchanged
   * dependency validates as a hit and cuts off at the root. */
  qe_stats_reset(q2);
  uint64_t h4 = qe_get_meta(q2, 100u, 1u, 4u, meta_root_fn, &root);
  CHECK_EQ_U64(h4, h2);
  CHECK_EQ_U64(qe_stats(q2).recomputed, 1);
  CHECK_EQ_U64(qe_stats(q2).early_cutoffs, 1);
  CHECK_EQ_U64(qe_stats(q2).hits, 1);
  CHECK_EQ_U64(atomic_load(&root_runs), 2);
  qe_stats_reset(q2);
  uint64_t h5 = qe_get_meta(q2, 100u, 2u, 4u, meta_root_fn, &root);
  CHECK_EQ_U64(h5, h2);
  CHECK_EQ_U64(qe_stats(q2).recomputed, 1);
  CHECK_EQ_U64(qe_stats(q2).early_cutoffs, 1);
  CHECK_EQ_U64(qe_stats(q2).hits, 1);
  CHECK_EQ_U64(atomic_load(&root_runs), 3);
  /* Save current graph under explicit metadata again. */
  qe_persist_detach(q2);
  qe_free(q2);
  (void)h4;

  /* Deterministic save: two independent stores produce identical index bytes. */
  char dir_a[512];
  char dir_b[512];
  Store *sa = NULL;
  Store *sb = NULL;
  (void)persist_setup_dir_store(dir_a, sizeof(dir_a), &sa, "lang_qe_det_a");
  (void)persist_setup_dir_store(dir_b, sizeof(dir_b), &sb, "lang_qe_det_b");
  Qe *qa = qe_new();
  Qe *qb = qe_new();
  CHECK_EQ_U64(qe_persist_attach(qa, sa, "unit-det"), 0);
  CHECK_EQ_U64(qe_persist_attach(qb, sb, "unit-det"), 0);
  root.runs = NULL;
  root.leaf.runs = NULL;
  qe_set_input(qa, 9u, 10u);
  qe_set_input(qb, 9u, 10u);
  CHECK_EQ_U64(persist_eval_root(qa, &root), h1);
  CHECK_EQ_U64(persist_eval_root(qb, &root), h1);
  CHECK_EQ_U64(qe_persist_save(qa, &ps), 0);
  CHECK_EQ_U64(qe_persist_save(qb, &ps), 0);
  qe_free(qa);
  qe_free(qb);
  char idx_a[1024];
  char idx_b[1024];
  CHECK(path_file_prefix(dir_a, "qe-graph-", idx_a, sizeof(idx_a)));
  CHECK(path_file_prefix(dir_b, "qe-graph-", idx_b, sizeof(idx_b)));
  unsigned char *ba = NULL;
  unsigned char *bb = NULL;
  size_t la = 0;
  size_t lb = 0;
  CHECK_EQ_U64(read_file_bytes(idx_a, &ba, &la), 0);
  CHECK_EQ_U64(read_file_bytes(idx_b, &bb, &lb), 0);
  CHECK(la > 0 && la == lb);
  CHECK(memcmp(ba, bb, la) == 0);
  free(ba);
  free(bb);
  store_close(sa);
  store_close(sb);
  cleanup_tree(dir_a);
  cleanup_tree(dir_b);

  /* Rebuild a clean saved graph in the first store, then corrupt its index. */
  Qe *q3 = qe_new();
  CHECK_EQ_U64(qe_persist_attach(q3, st, "unit-graph"), 0);
  qe_set_input(q3, 9u, 10u);
  CHECK_EQ_U64(persist_eval_root(q3, &root), h1);
  CHECK_EQ_U64(qe_persist_save(q3, &ps), 0);
  CHECK_EQ_U64(qe_persist_save(q3, &ps), 0);
  qe_free(q3);
  char idx[1024];
  CHECK(path_file_prefix(dir, "qe-graph-", idx, sizeof(idx)));
  FILE *f = fopen(idx, "wb");
  CHECK(f != NULL);
  if (f != NULL) {
    CHECK(fwrite("corrupt-graph", 1u, 13u, f) == 13u);
    fclose(f);
  }
  Qe *q4 = qe_new();
  CHECK_EQ_U64(qe_persist_attach(q4, st, "unit-graph"), 0);
  CHECK_EQ_U64(qe_persist_load(q4, &ps), 0);
  CHECK_EQ_U64(ps.corrupt_index, 1);
  CHECK_EQ_U64(ps.nodes_loaded, 0);
  qe_set_input(q4, 9u, 10u);
  qe_stats_reset(q4);
  CHECK_EQ_U64(persist_eval_root(q4, &root), h1);
  CHECK_EQ_U64(qe_stats(q4).recomputed, 2);
  CHECK_EQ_U64(qe_persist_save(q4, &ps), 0);
  CHECK_EQ_U64(ps.entries_written, 2);
  qe_free(q4);

  /* Remove one persisted store record via its index entry: load detects the
   * stale entry, recomputes the invalidated subgraph safely, and rewrites. */
  CHECK(path_file_prefix(dir, "qe-graph-", idx, sizeof(idx)));
  unsigned char *ibuf = NULL;
  size_t ilen = 0;
  CHECK_EQ_U64(read_file_bytes(idx, &ibuf, &ilen), 0);
  CHECK(ilen >= 32u + 24u + 32u);
  uint64_t node_key0 = 0;
  uint64_t store_key0 = 0;
  for (unsigned i = 0; i < 8u; i++) {
    node_key0 |= ((uint64_t)ibuf[32u + i]) << (i * 8u);
    store_key0 |= ((uint64_t)ibuf[40u + i]) << (i * 8u);
  }
  free(ibuf);
  CHECK(node_key0 != 0 && store_key0 != 0);
  CHECK_EQ_U64(store_remove(st, store_key0), 1);
  Qe *q5 = qe_new();
  CHECK_EQ_U64(qe_persist_attach(q5, st, "unit-graph"), 0);
  CHECK_EQ_U64(qe_persist_load(q5, &ps), 0);
  CHECK_EQ_U64(ps.records_stale, 1);
  CHECK_EQ_U64(ps.nodes_loaded, 1);
  qe_set_input(q5, 9u, 10u);
  qe_stats_reset(q5);
  CHECK_EQ_U64(persist_eval_root(q5, &root), h1);
  CHECK(qe_stats(q5).recomputed >= 1);
  CHECK_EQ_U64(qe_persist_save(q5, &ps), 0);
  CHECK_EQ_U64(ps.records_stale, 0);
  CHECK_EQ_U64(ps.entries_written, 2);
  qe_free(q5);

  /* Final restart after recovery validates the whole graph as a hit. */
  Qe *q6 = qe_new();
  CHECK_EQ_U64(qe_persist_attach(q6, st, "unit-graph"), 0);
  CHECK_EQ_U64(qe_persist_load(q6, &ps), 0);
  CHECK_EQ_U64(ps.nodes_loaded, 2);
  CHECK_EQ_U64(ps.corrupt_index, 0);
  CHECK_EQ_U64(ps.corrupt_records, 0);
  CHECK_EQ_U64(ps.records_stale, 0);
  qe_set_input(q6, 9u, 10u);
  qe_stats_reset(q6);
  CHECK_EQ_U64(persist_eval_root(q6, &root), h1);
  CHECK_EQ_U64(qe_stats(q6).recomputed, 0);
  CHECK(qe_stats(q6).hits >= 2);
  qe_persist_detach(q6);
  qe_free(q6);
  store_close(st);
  cleanup_tree(dir);
}

/* Parallel evaluation + persistence: concurrent workers publish a
 * deterministic graph that saves, reloads, and validates across threads. */
static void test_persist_parallel_determinism(void) {
  enum { N = 64 };
  char dir[512];
  Store *st = NULL;
  (void)persist_setup_dir_store(dir, sizeof(dir), &st, "lang_qe_persist_par");
  MetaLeafArgs leaves[N];
  MetaRootArgs roots[N];
  QeRequest reqs[N];
  uint64_t out[N];
  for (int i = 0; i < N; i++) {
    leaves[i].tag = 9u;
    leaves[i].salt = (uint64_t)i + 3u;
    leaves[i].runs = NULL;
    memset(&roots[i], 0, sizeof(roots[i]));
    roots[i].dep_key = (QeKey)(2000u + (uint64_t)i);
    roots[i].dep_kind = 2u;
    roots[i].dep_version = 7u;
    roots[i].leaf = leaves[i];
    roots[i].salt = (uint64_t)i * 17u + 1u;
    roots[i].runs = NULL;
    reqs[i].key = (QeKey)(1000u + (uint64_t)i);
    reqs[i].fn = meta_root_fn;
    reqs[i].ud = &roots[i];
    reqs[i].kind = 1u;
    reqs[i].version = 3u;
  }
  Qe *qp = qe_new_threads(8);
  CHECK_EQ_U64(qe_persist_attach(qp, st, "unit-par"), 0);
  qe_set_input(qp, 9u, 21u);
  CHECK_EQ_U64(qe_eval_roots(qp, reqs, N, out), 0);
  for (int i = 0; i < N; i++) {
    CHECK(out[i] != 0);
  }
  QePersistStats ps;
  CHECK_EQ_U64(qe_persist_save(qp, &ps), 0);
  CHECK_EQ_U64(ps.nodes_saved, (uint64_t)(2 * N));
  CHECK_EQ_U64(ps.write_errors, 0);
  qe_stats_reset(qp);
  CHECK_EQ_U64(qe_eval_roots(qp, reqs, N, out), 0);
  CHECK_EQ_U64(qe_stats(qp).recomputed, 0);
  CHECK(qe_stats(qp).hits >= (uint64_t)(2 * N));
  qe_free(qp);

  Qe *qr = qe_new_threads(4);
  CHECK_EQ_U64(qe_persist_attach(qr, st, "unit-par"), 0);
  CHECK_EQ_U64(qe_persist_load(qr, &ps), 0);
  CHECK_EQ_U64(ps.nodes_loaded, (uint64_t)(2 * N));
  qe_set_input(qr, 9u, 21u);
  uint64_t out2[N];
  qe_stats_reset(qr);
  CHECK_EQ_U64(qe_eval_roots(qr, reqs, N, out2), 0);
  for (int i = 0; i < N; i++) {
    CHECK_EQ_U64(out2[i], out[i]);
  }
  CHECK_EQ_U64(qe_stats(qr).recomputed, 0);
  CHECK(qe_stats(qr).hits >= (uint64_t)(2 * N));
  qe_persist_detach(qr);
  qe_free(qr);
  store_close(st);
  cleanup_tree(dir);
}

static int sg_write_file(const char *path, const char *data) {
  FILE *f = fopen(path, "wb");
  if (f == NULL) {
    return -1;
  }
  size_t n = strlen(data);
  int ok = fwrite(data, 1u, n, f) == n;
  if (fclose(f) != 0) {
    ok = 0;
  }
  return ok ? 0 : -1;
}

static void test_source_query_graph(void) {
  const char *bases[2] = {"/tmp/opencode", "/tmp"};
  char tmpl[256];
  char *root = NULL;
  for (int i = 0; i < 2; i++) {
    (void)snprintf(tmpl, sizeof(tmpl), "%s/lang_sgraph_XXXXXX", bases[i]);
    root = mkdtemp(tmpl);
    if (root != NULL) {
      break;
    }
  }
  CHECK(root != NULL);
  if (root == NULL) {
    return;
  }
  char store_dir[512];
  char file_path[512];
  (void)snprintf(store_dir, sizeof(store_dir), "%s/store", root);
  (void)snprintf(file_path, sizeof(file_path), "%s/source.lore", root);
  CHECK(sg_write_file(file_path, "fn main() -> i32 { return 1; }\n") == 0);

  char *out = NULL;
  size_t len = 0;
  LangSourceGraph *g = lang_sgraph_new(store_dir, "source-v1");
  CHECK(g != NULL);
  CHECK_EQ_U64(lang_sgraph_read(g, file_path, &out, &len), 0);
  CHECK(len == 31u && out != NULL && strstr(out, "return 1") != NULL);
  free(out);
  out = NULL;
  LangSourceGraphStats st;
  lang_sgraph_stats(g, &st);
  CHECK_EQ_U64(st.query_recomputed, 1);
  CHECK_EQ_U64(st.disk_reads, 1);
  CHECK_EQ_U64(st.query_hits, 0);

  /* Same graph: query hit and in-memory payload, no second disk read. */
  CHECK_EQ_U64(lang_sgraph_read(g, file_path, &out, &len), 0);
  CHECK(out != NULL && strstr(out, "return 1") != NULL);
  free(out);
  out = NULL;
  lang_sgraph_stats(g, &st);
  CHECK_EQ_U64(st.query_recomputed, 1);
  CHECK_EQ_U64(st.disk_reads, 1);
  CHECK_EQ_U64(st.query_hits, 1);
  lang_sgraph_free(g);

  /* Fresh process/graph with unchanged stat: persisted query graph and store
   * payload serve the file with zero disk reads. */
  g = lang_sgraph_new(store_dir, "source-v1");
  CHECK(g != NULL);
  CHECK_EQ_U64(lang_sgraph_read(g, file_path, &out, &len), 0);
  CHECK(out != NULL && strstr(out, "return 1") != NULL);
  free(out);
  out = NULL;
  lang_sgraph_stats(g, &st);
  CHECK_EQ_U64(st.disk_reads, 0);
  CHECK_EQ_U64(st.store_hits, 1);
  CHECK(st.query_hits >= 1);
  CHECK(st.persist_nodes_loaded >= 1);
  lang_sgraph_free(g);

  /* Corrupt the store log: recovery drops the damaged record, recomputes
   * from disk, and still returns the exact bytes. */
  char log_path[1024];
  (void)snprintf(log_path, sizeof(log_path), "%s/store.log", store_dir);
  {
    FILE *f = fopen(log_path, "r+b");
    CHECK(f != NULL);
    if (f != NULL) {
      CHECK(fseek(f, 0, SEEK_END) == 0);
      long sz = ftell(f);
      CHECK(sz > 16);
      CHECK(fseek(f, -1, SEEK_END) == 0);
      int b = fgetc(f);
      CHECK(b != EOF);
      CHECK(fseek(f, -1, SEEK_END) == 0);
      CHECK(fputc(b ^ 0xFF, f) != EOF);
      fclose(f);
    }
  }
  g = lang_sgraph_new(store_dir, "source-v1");
  CHECK(g != NULL);
  CHECK_EQ_U64(lang_sgraph_read(g, file_path, &out, &len), 0);
  CHECK(len == 31u && out != NULL && strstr(out, "return 1") != NULL);
  free(out);
  out = NULL;
  lang_sgraph_stats(g, &st);
  CHECK(st.disk_reads >= 1);
  CHECK(st.persist_records_stale + st.persist_corrupt_records > 0 ||
        st.corrupt_recovered > 0);
  /* Tight budget evicts durable payloads; subsequent reads stay correct and
   * the graph remains usable. */
  CHECK_EQ_U64(lang_sgraph_set_budget(g, 1u), 0);
  CHECK_EQ_U64(lang_sgraph_read(g, file_path, &out, &len), 0);
  CHECK(len == 31u && out != NULL && strstr(out, "return 1") != NULL);
  free(out);
  out = NULL;
  lang_sgraph_free(g);

  g = lang_sgraph_new(store_dir, "source-v1");
  CHECK(g != NULL);
  CHECK_EQ_U64(lang_sgraph_read(g, file_path, &out, &len), 0);
  CHECK(len == 31u && out != NULL && strstr(out, "return 1") != NULL);
  free(out);
  lang_sgraph_free(g);

  /* Content edit is observed (stat fingerprint changes) and returns new
   * bytes; a missing file fails closed. */
  CHECK(sg_write_file(file_path, "fn main() -> i32 { return 2; }\n") == 0);
  g = lang_sgraph_new(store_dir, "source-v1");
  CHECK(g != NULL);
  CHECK_EQ_U64(lang_sgraph_read(g, file_path, &out, &len), 0);
  CHECK(out != NULL && strstr(out, "return 2") != NULL);
  free(out);
  out = NULL;
  lang_sgraph_stats(g, &st);
  CHECK(st.disk_reads >= 1);
  char missing[512];
  (void)snprintf(missing, sizeof(missing), "%s/nope.lore", root);
  CHECK(lang_sgraph_read(g, missing, &out, &len) == -1);
  CHECK(out == NULL && len == 0);
  lang_sgraph_free(g);

  cleanup_tree(root);
}

int main(void) {
  g_main_thread = pthread_self();
  test_hash_helpers();
  test_linear_chain_and_invalidation();
  test_early_cutoff();
  test_diamond();
  test_cycle_detection();
  test_deep_chain();
  test_threads_config();
  test_parallel_chains_equal_sequential();
  test_parallel_diamonds_equal_sequential();
  test_shared_dependency_computed_once();
  test_parallel_cycle_detection();
  test_parallel_invalidation_consistency();
  test_stress_many_threads();
  test_concurrent_input_updates_safe();
  test_work_stealing();
  test_help_on_wait();
  test_cancellation();
  test_cancel_key();
  test_preview();
  test_priority_order();
  test_priority_parallel_determinism();
  test_persist_restart_invalidation_and_corruption();
  test_persist_parallel_determinism();
  test_source_query_graph();
  if (g_failures != 0) {
    fprintf(stderr, "unit: FAILED (%d/%d checks failed)\n", g_failures,
            g_checks);
    return 1;
  }
  printf("unit: OK (%d checks)\n", g_checks);
  return 0;
}
