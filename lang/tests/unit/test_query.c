#include "query/qe.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>

static int g_checks;
static int g_failures;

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

int main(void) {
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
  if (g_failures != 0) {
    fprintf(stderr, "unit: FAILED (%d/%d checks failed)\n", g_failures,
            g_checks);
    return 1;
  }
  printf("unit: OK (%d checks)\n", g_checks);
  return 0;
}
