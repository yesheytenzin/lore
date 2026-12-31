/* tsan_protocol_harness.c — pthread/TSan protocol stress harness.
 *
 * The real librt (src/runtime/librt_x64.S) is freestanding hand-written
 * assembly using raw clone/futex syscalls: it cannot be instrumented by
 * ThreadSanitizer and must not clobber %fs inside a glibc process.  This
 * harness therefore provides a documented pthread/condvar model of the same
 * ABI v6 task-scheduler protocol (bounded N-worker pool, per-worker local
 * FIFO queues with work stealing, delayed tasks, timers, extended 65536-slot
 * handle tables, join/cancel/timeout/duplicate-join, pooled
 * task stacks, graceful shutdown) and validates C-visible ABI header
 * invariants plus concurrency-safety of those protocol rules under TSan.
 * The freestanding assembly implementation is tested separately by
 * tests/runtime/test_librt.py (selftest/stress/v4/v5 modes).
 *
 * Build/run: python3 tests/runtime/test_tsan.py
 */
#define _POSIX_C_SOURCE 200809L

#include <assert.h>
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "runtime/librt.h"

/* ---- deterministic ABI/header layout checks -------------------------- */
_Static_assert(LANG_RT_ABI_VERSION == 6u, "ABI version");
_Static_assert(LANG_RT_ABI_VERSION_MAJOR == 6u, "ABI major");
_Static_assert(LANG_RT_ABI_VERSION_MINOR == 0u, "ABI minor");
_Static_assert(LANG_RT_HANDLE_SLOTS == 65536u, "handle slots");
_Static_assert(LANG_RT_TASK_DEFAULT_WORKERS == 4u, "default workers");
_Static_assert(LANG_RT_TASK_MAX_WORKERS == 64u, "max workers");
_Static_assert(LANG_RT_TASK_STACK_BYTES == 524288u, "stack bytes");
_Static_assert(LANG_RT_TASK_STACK_GUARD_BYTES == 4096u, "guard bytes");
_Static_assert(LANG_RT_TASK_STATS_BYTES == 96u, "stats bytes");
_Static_assert(LANG_RT_EINVAL == 22, "EINVAL");
_Static_assert(LANG_RT_EBUSY == 16, "EBUSY");
_Static_assert(LANG_RT_EDEADLK == 35, "EDEADLK");
_Static_assert(LANG_RT_ETIMEDOUT == 110, "ETIMEDOUT");
_Static_assert(LANG_RT_ECANCELED == 125, "ECANCELED");
_Static_assert(LANG_RT_ORDERING_SEQCST == 4u, "ordering");
_Static_assert(sizeof(LangStr) == 16u, "LangStr size");
_Static_assert(offsetof(LangStr, data) == 0u, "LangStr.data");
_Static_assert(offsetof(LangStr, len) == 8u, "LangStr.len");
_Static_assert(sizeof(LangRtFrame) == 32u, "LangRtFrame size");
_Static_assert(offsetof(LangRtFrame, func) == 0u, "LangRtFrame.func");
_Static_assert(offsetof(LangRtFrame, file) == 8u, "LangRtFrame.file");
_Static_assert(offsetof(LangRtFrame, module) == 16u, "LangRtFrame.module");
_Static_assert(offsetof(LangRtFrame, line) == 24u, "LangRtFrame.line");
_Static_assert(offsetof(LangRtFrame, column) == 28u, "LangRtFrame.column");
_Static_assert(sizeof(LangRtTaskStats) == 96u, "stats struct size");
_Static_assert(offsetof(LangRtTaskStats, workers_configured) == 0u, "stat0");
_Static_assert(offsetof(LangRtTaskStats, worker_threads) == 8u, "stat1");
_Static_assert(offsetof(LangRtTaskStats, queue_depth) == 16u, "stat2");
_Static_assert(offsetof(LangRtTaskStats, active_tasks) == 24u, "stat3");
_Static_assert(offsetof(LangRtTaskStats, delayed_tasks) == 32u, "stat4");
_Static_assert(offsetof(LangRtTaskStats, tasks_submitted) == 40u, "stat5");
_Static_assert(offsetof(LangRtTaskStats, tasks_completed) == 48u, "stat6");
_Static_assert(offsetof(LangRtTaskStats, task_stacks_cached) == 56u,
               "stat7");
_Static_assert(offsetof(LangRtTaskStats, task_stacks_created) == 64u,
               "stat8");
_Static_assert(offsetof(LangRtTaskStats, task_tcbs_cached) == 72u,
               "stat9");
_Static_assert(offsetof(LangRtTaskStats, timers_armed) == 80u, "stat10");
_Static_assert(offsetof(LangRtTaskStats, reserved) == 88u, "stat11");
_Static_assert(sizeof(LangRtHeapStats) == 80u, "heap stats size");
_Static_assert(LANG_RT_HEAP_STATS_BYTES == 80u, "heap stats bytes");
_Static_assert(offsetof(LangRtHeapStats, chunk_bytes) == 0u, "hstat0");
_Static_assert(offsetof(LangRtHeapStats, live_bytes) == 8u, "hstat1");
_Static_assert(offsetof(LangRtHeapStats, peak_live_bytes) == 16u, "hstat2");
_Static_assert(offsetof(LangRtHeapStats, alloc_count) == 24u, "hstat3");
_Static_assert(offsetof(LangRtHeapStats, free_count) == 32u, "hstat4");
_Static_assert(offsetof(LangRtHeapStats, realloc_count) == 40u, "hstat5");
_Static_assert(offsetof(LangRtHeapStats, coalesce_count) == 48u, "hstat6");
_Static_assert(offsetof(LangRtHeapStats, double_free_count) == 56u, "hstat7");
_Static_assert(offsetof(LangRtHeapStats, chunk_count) == 64u, "hstat8");
_Static_assert(offsetof(LangRtHeapStats, reserved) == 72u, "hstat9");

/* ---- model scheduler -------------------------------------------------- */
#define MODEL_MAX_WORKERS 64
#define MODEL_SLOTS 65536
#define MODEL_BASE_SLOTS 4096u
#define MODEL_HANDLE_SLOT_MASK (MODEL_BASE_SLOTS - 1u)
#define MODEL_HANDLE_EXT_SHIFT 43u
#define MODEL_HANDLE_GEN_MASK 0x7fffffffu
#define MODEL_STACK_POOL_MAX 64

typedef struct ModelTask {
  void (*entry)(void *);
  void *arg;
  struct ModelTask *next;
  struct ModelTask *delay_next;
  struct ModelTask *all_next;
  uint64_t deadline;
  int state; /* 0 pending/running, 1 finished; protected by sched_mu */
  int exit_cancel;
  atomic_int cancel;
} ModelTask;

typedef struct ModelTimer {
  void (*cb)(void *);
  void *arg;
  struct ModelTimer *next;
  struct ModelTimer *all_next;
  uint64_t deadline;
  int state; /* 0 idle, 1 armed, 2 running, 3 destroyed */
} ModelTimer;

typedef struct ModelStack {
  unsigned char bytes[64];
  struct ModelStack *next;
} ModelStack;

static pthread_mutex_t sched_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t sched_cv;
static pthread_mutex_t handle_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t stack_mu = PTHREAD_MUTEX_INITIALIZER;

typedef struct Slot {
  void *obj;
  uint32_t gen;
} Slot;

static Slot task_slots[MODEL_SLOTS];
static Slot timer_slots[MODEL_SLOTS];

static pthread_t workers[MODEL_MAX_WORKERS];
static int worker_count = LANG_RT_TASK_DEFAULT_WORKERS;
static int started;
static int stopping;
static int shutdown_flag;

static ModelTask *lq_head[MODEL_MAX_WORKERS];
static ModelTask *lq_tail[MODEL_MAX_WORKERS];
static int lq_depth[MODEL_MAX_WORKERS];
static int rr_next;
static int q_depth; /* global sum of runnable tasks across local queues */
static ModelTask *delay_head;
static ModelTask *delay_tail;
static int delay_depth;
static int active_tasks;
static int submitted;
static int completed;
static ModelTimer *timer_head;
static int timers_armed;
static ModelTask *all_tasks;

static ModelStack *stack_head;
static int stack_cached;
static int stack_created;

static _Thread_local ModelTask *tls_current_task;
static _Thread_local int tls_is_worker;
static _Thread_local ModelStack *tls_stack;

static uint64_t now_ns(void) {
  struct timespec ts;
  if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) abort();
  return (uint64_t)ts.tv_sec * 1000000000u + (uint64_t)ts.tv_nsec;
}

static void deadline_to_ts(uint64_t deadline, struct timespec *ts) {
  ts->tv_sec = (time_t)(deadline / 1000000000u);
  ts->tv_nsec = (long)(deadline % 1000000000u);
}

static int64_t timeout_deadline(int64_t timeout_ns) {
  if (timeout_ns < 0) return INT64_MAX;
  uint64_t now = now_ns();
  uint64_t add = (uint64_t)timeout_ns;
  if (now > UINT64_MAX - add) return (int64_t)UINT64_MAX;
  uint64_t d = now + add;
  return d > (uint64_t)INT64_MAX ? INT64_MAX : (int64_t)d;
}

static void sleep_ms(int ms) {
  struct timespec ts;
  ts.tv_sec = ms / 1000;
  ts.tv_nsec = (long)(ms % 1000) * 1000000L;
  while (nanosleep(&ts, &ts) != 0) {
  }
}

/* generic handle table helpers (caller holds handle_mu).  Handle encoding
 * matches librt_x64.S/librt_arm64.S: low 12 bits slot[11:0], bits 12..42
 * generation, bits 43..46 slot[15:12] (base slots encode unchanged). */
static uint32_t slot_hint;

static int64_t slot_encode(uint32_t idx, uint32_t gen) {
  uint64_t low = idx & MODEL_HANDLE_SLOT_MASK;
  uint64_t ext = (uint64_t)(idx >> 12) << MODEL_HANDLE_EXT_SHIFT;
  return (int64_t)(((uint64_t)gen << 12) | low | ext);
}

static uint32_t slot_decode_index(int64_t handle) {
  uint64_t h = (uint64_t)handle;
  uint64_t low = h & MODEL_HANDLE_SLOT_MASK;
  uint64_t ext = (h >> MODEL_HANDLE_EXT_SHIFT) & 15u;
  return (uint32_t)(low | (ext << 12));
}

static uint32_t slot_decode_gen(int64_t handle) {
  return (uint32_t)(((uint64_t)handle >> 12) & MODEL_HANDLE_GEN_MASK);
}

static int64_t slot_insert_locked(Slot *slots, void *obj) {
  for (uint32_t n = 0; n < MODEL_SLOTS; n++) {
    uint32_t i = (slot_hint + n) & (MODEL_SLOTS - 1u);
    if (slots[i].obj == NULL) {
      slots[i].obj = obj;
      slot_hint = (i + 1u) & (MODEL_SLOTS - 1u);
      return slot_encode(i, slots[i].gen);
    }
  }
  return -LANG_RT_EAGAIN;
}

static void *slot_lookup_locked(Slot *slots, int64_t handle) {
  if (handle < 0) return NULL;
  uint32_t idx = slot_decode_index(handle);
  uint32_t gen = slot_decode_gen(handle);
  if (idx >= MODEL_SLOTS) return NULL;
  if (slots[idx].obj == NULL || slots[idx].gen != gen) return NULL;
  return slots[idx].obj;
}

static int slot_unlink_locked(Slot *slots, int64_t handle, void *obj) {
  if (handle < 0) return -LANG_RT_EINVAL;
  uint32_t idx = slot_decode_index(handle);
  uint32_t gen = slot_decode_gen(handle);
  if (idx >= MODEL_SLOTS) return -LANG_RT_EINVAL;
  if (slots[idx].obj != obj || slots[idx].gen != gen)
    return -LANG_RT_EINVAL;
  slots[idx].obj = NULL;
  slots[idx].gen = (slots[idx].gen + 1u) & MODEL_HANDLE_GEN_MASK;
  return 0;
}

/* ---- model stack pool ------------------------------------------------ */
static ModelStack *model_stack_acquire(void) {
  pthread_mutex_lock(&stack_mu);
  ModelStack *s = stack_head;
  if (s != NULL) {
    stack_head = s->next;
    stack_cached--;
  } else {
    s = (ModelStack *)calloc(1, sizeof(*s));
    assert(s != NULL);
    stack_created++;
  }
  pthread_mutex_unlock(&stack_mu);
  assert(s != NULL);
  s->next = NULL;
  return s;
}

static void model_stack_release(ModelStack *s) {
  pthread_mutex_lock(&stack_mu);
  if (stack_cached < MODEL_STACK_POOL_MAX) {
    s->next = stack_head;
    stack_head = s;
    stack_cached++;
    pthread_mutex_unlock(&stack_mu);
  } else {
    pthread_mutex_unlock(&stack_mu);
    free(s);
  }
}

static void model_stack_drain(void) {
  pthread_mutex_lock(&stack_mu);
  ModelStack *s = stack_head;
  stack_head = NULL;
  stack_cached = 0;
  stack_created = 0;
  pthread_mutex_unlock(&stack_mu);
  while (s != NULL) {
    ModelStack *next = s->next;
    free(s);
    s = next;
  }
}

static int model_stack_cached_count(void) {
  pthread_mutex_lock(&stack_mu);
  int c = stack_cached;
  pthread_mutex_unlock(&stack_mu);
  return c;
}

static int model_stack_created_count(void) {
  pthread_mutex_lock(&stack_mu);
  int c = stack_created;
  pthread_mutex_unlock(&stack_mu);
  return c;
}

/* ---- model timers ---------------------------------------------------- */
static void timer_unlink_locked(ModelTimer *tm) {
  ModelTimer **pp = &timer_head;
  while (*pp != NULL) {
    if (*pp == tm) {
      *pp = tm->next;
      tm->next = NULL;
      return;
    }
    pp = &(*pp)->next;
  }
}

static ModelTimer *timer_due_locked(uint64_t now, uint64_t *min_deadline) {
  ModelTimer *best = NULL;
  uint64_t min = UINT64_MAX;
  for (ModelTimer *tm = timer_head; tm != NULL; tm = tm->next) {
    if (tm->deadline < min) min = tm->deadline;
    if (tm->deadline <= now && best == NULL) best = tm;
  }
  if (min_deadline != NULL) *min_deadline = min;
  return best;
}

/* ---- model worker loop ----------------------------------------------- */
static void *model_worker_main(void *arg) {
  int widx = (int)(intptr_t)arg;
  tls_is_worker = 1;
  for (;;) {
    ModelTask *task = NULL;
    ModelTimer *timer = NULL;
    pthread_mutex_lock(&sched_mu);
    for (;;) {
      if (shutdown_flag) {
        pthread_mutex_unlock(&sched_mu);
        tls_is_worker = 0;
        return NULL;
      }
      int victim = -1;
      if (lq_head[widx] != NULL) {
        victim = widx;
      } else {
        for (int k = 1; k < worker_count; k++) {
          int v = (widx + k) % worker_count;
          if (lq_head[v] != NULL) {
            victim = v;
            break;
          }
        }
      }
      if (victim >= 0) {
        task = lq_head[victim];
        lq_head[victim] = task->next;
        if (lq_head[victim] == NULL) lq_tail[victim] = NULL;
        task->next = NULL;
        lq_depth[victim]--;
        q_depth--;
        active_tasks++;
        break;
      }
      uint64_t now = now_ns();
      if (delay_head != NULL && delay_head->deadline <= now) {
        task = delay_head;
        delay_head = task->delay_next;
        if (delay_head == NULL) delay_tail = NULL;
        task->delay_next = NULL;
        delay_depth--;
        active_tasks++;
        break;
      }
      uint64_t timer_min = UINT64_MAX;
      timer = timer_due_locked(now, &timer_min);
      if (timer != NULL) {
        timer_unlink_locked(timer);
        timers_armed--;
        timer->state = 2; /* running */
        break;
      }
      uint64_t min = timer_min;
      if (delay_head != NULL && delay_head->deadline < min)
        min = delay_head->deadline;
      if (min == UINT64_MAX) {
        pthread_cond_wait(&sched_cv, &sched_mu);
      } else if (min > now) {
        struct timespec ts;
        deadline_to_ts(min, &ts);
        (void)pthread_cond_timedwait(&sched_cv, &sched_mu, &ts);
      }
    }
    pthread_mutex_unlock(&sched_mu);

    if (task != NULL) {
      ModelStack *st = model_stack_acquire();
      tls_stack = st;
      tls_current_task = task;
      memset(st->bytes, 0x5a, sizeof(st->bytes));
      task->entry(task->arg);
      assert(st->bytes[0] == 0x5a);
      tls_current_task = NULL;
      tls_stack = NULL;
      model_stack_release(st);
      pthread_mutex_lock(&sched_mu);
      task->exit_cancel = atomic_load(&task->cancel) ? 1 : 0;
      task->state = 1;
      active_tasks--;
      completed++;
      pthread_cond_broadcast(&sched_cv);
      pthread_mutex_unlock(&sched_mu);
    } else if (timer != NULL) {
      timer->cb(timer->arg);
      pthread_mutex_lock(&sched_mu);
      timer->state = 0;
      pthread_cond_broadcast(&sched_cv);
      pthread_mutex_unlock(&sched_mu);
    }
  }
}

static int model_ensure_locked(void) {
  if (stopping) return -LANG_RT_EBUSY;
  if (started) return 0;
  for (int i = 0; i < MODEL_MAX_WORKERS; i++) {
    lq_head[i] = lq_tail[i] = NULL;
    lq_depth[i] = 0;
  }
  rr_next = 0;
  q_depth = 0;
  delay_head = delay_tail = NULL;
  delay_depth = 0;
  active_tasks = 0;
  submitted = 0;
  completed = 0;
  stack_created = 0;
  started = 1;
  for (int i = 0; i < worker_count; i++) {
    if (pthread_create(&workers[i], NULL, model_worker_main,
                       (void *)(intptr_t)i) != 0) {
      shutdown_flag = 1;
      return -LANG_RT_ENOMEM;
    }
  }
  return 0;
}

static int64_t model_init(int64_t n) {
  if (n < 0 || n > MODEL_MAX_WORKERS) return -LANG_RT_EINVAL;
  if (n == 0) n = LANG_RT_TASK_DEFAULT_WORKERS;
  pthread_mutex_lock(&sched_mu);
  if (started || stopping) {
    pthread_mutex_unlock(&sched_mu);
    return -LANG_RT_EBUSY;
  }
  worker_count = (int)n;
  int rc = model_ensure_locked();
  pthread_mutex_unlock(&sched_mu);
  return rc;
}

static int64_t model_spawn_delayed(void (*entry)(void *), void *arg,
                                   int64_t delay_ns) {
  if (entry == NULL || delay_ns < 0) return -LANG_RT_EINVAL;
  ModelTask *t = (ModelTask *)calloc(1, sizeof(*t));
  if (t == NULL) return -LANG_RT_ENOMEM;
  t->entry = entry;
  t->arg = arg;
  t->deadline = delay_ns > 0 ? now_ns() + (uint64_t)delay_ns : 0;
  atomic_init(&t->cancel, 0);
  pthread_mutex_lock(&handle_mu);
  int64_t h = slot_insert_locked(task_slots, t);
  pthread_mutex_unlock(&handle_mu);
  if (h < 0) {
    free(t);
    return h;
  }
  pthread_mutex_lock(&sched_mu);
  int rc = model_ensure_locked();
  if (rc < 0) {
    pthread_mutex_unlock(&sched_mu);
    pthread_mutex_lock(&handle_mu);
    (void)slot_unlink_locked(task_slots, h, t);
    pthread_mutex_unlock(&handle_mu);
    free(t);
    return rc;
  }
  t->all_next = all_tasks;
  all_tasks = t;
  submitted++;
  if (delay_ns > 0) {
    ModelTask *cur = delay_head;
    ModelTask *prev = NULL;
    while (cur != NULL && cur->deadline <= t->deadline) {
      prev = cur;
      cur = cur->delay_next;
    }
    t->delay_next = cur;
    if (prev == NULL)
      delay_head = t;
    else
      prev->delay_next = t;
    if (cur == NULL) delay_tail = t;
    delay_depth++;
  } else {
    int target = worker_count > 0 ? (rr_next++ % worker_count) : 0;
    t->next = NULL;
    if (lq_tail[target] == NULL) {
      lq_head[target] = lq_tail[target] = t;
    } else {
      lq_tail[target]->next = t;
      lq_tail[target] = t;
    }
    lq_depth[target]++;
    q_depth++;
  }
  pthread_cond_broadcast(&sched_cv);
  pthread_mutex_unlock(&sched_mu);
  return h;
}

static int64_t model_spawn(void (*entry)(void *), void *arg) {
  return model_spawn_delayed(entry, arg, 0);
}

static int64_t model_join_timeout(int64_t handle, int64_t timeout_ns) {
  pthread_mutex_lock(&handle_mu);
  ModelTask *t = (ModelTask *)slot_lookup_locked(task_slots, handle);
  pthread_mutex_unlock(&handle_mu);
  if (t == NULL) return -LANG_RT_EINVAL;
  if (tls_current_task == t) return -LANG_RT_EDEADLK;
  int64_t deadline = timeout_deadline(timeout_ns);
  pthread_mutex_lock(&sched_mu);
  while (t->state == 0) {
    if (timeout_ns < 0) {
      pthread_cond_wait(&sched_cv, &sched_mu);
    } else {
      uint64_t now = now_ns();
      if (now >= (uint64_t)deadline) {
        pthread_mutex_unlock(&sched_mu);
        return -LANG_RT_ETIMEDOUT;
      }
      struct timespec ts;
      deadline_to_ts((uint64_t)deadline, &ts);
      int rc = pthread_cond_timedwait(&sched_cv, &sched_mu, &ts);
      if (rc != 0 && now_ns() >= (uint64_t)deadline) {
        pthread_mutex_unlock(&sched_mu);
        return -LANG_RT_ETIMEDOUT;
      }
    }
  }
  int ec = t->exit_cancel;
  pthread_mutex_unlock(&sched_mu);
  pthread_mutex_lock(&handle_mu);
  int urc = slot_unlink_locked(task_slots, handle, t);
  pthread_mutex_unlock(&handle_mu);
  if (urc != 0) return -LANG_RT_EINVAL;
  return ec ? -LANG_RT_ECANCELED : 0;
}

static int64_t model_join(int64_t handle) {
  return model_join_timeout(handle, -1);
}

static int64_t model_cancel(int64_t handle) {
  pthread_mutex_lock(&handle_mu);
  ModelTask *t = (ModelTask *)slot_lookup_locked(task_slots, handle);
  pthread_mutex_unlock(&handle_mu);
  if (t == NULL) return -LANG_RT_EINVAL;
  atomic_store(&t->cancel, 1);
  return 0;
}

static int64_t model_task_cancelled(void) {
  ModelTask *t = tls_current_task;
  if (t == NULL) return 0;
  return atomic_load(&t->cancel) ? 1 : 0;
}

static int64_t model_yield(void) {
  sched_yield();
  return 0;
}

static int64_t model_shutdown(int64_t timeout_ns) {
  if (tls_is_worker) return -LANG_RT_EDEADLK;
  pthread_mutex_lock(&sched_mu);
  if (stopping) {
    pthread_mutex_unlock(&sched_mu);
    return -LANG_RT_EBUSY;
  }
  if (!started) {
    pthread_mutex_unlock(&sched_mu);
    return 0;
  }
  stopping = 1;
  int64_t deadline = timeout_deadline(timeout_ns);
  while (q_depth + delay_depth + active_tasks > 0) {
    if (timeout_ns < 0) {
      pthread_cond_wait(&sched_cv, &sched_mu);
    } else {
      uint64_t now = now_ns();
      if (now >= (uint64_t)deadline) {
        stopping = 0;
        pthread_mutex_unlock(&sched_mu);
        return -LANG_RT_ETIMEDOUT;
      }
      struct timespec ts;
      deadline_to_ts((uint64_t)deadline, &ts);
      int rc = pthread_cond_timedwait(&sched_cv, &sched_mu, &ts);
      if (rc != 0 && now_ns() >= (uint64_t)deadline) {
        stopping = 0;
        pthread_mutex_unlock(&sched_mu);
        return -LANG_RT_ETIMEDOUT;
      }
    }
  }
  shutdown_flag = 1;
  pthread_cond_broadcast(&sched_cv);
  pthread_mutex_unlock(&sched_mu);
  for (int i = 0; i < worker_count; i++)
    (void)pthread_join(workers[i], NULL);
  pthread_mutex_lock(&sched_mu);
  started = 0;
  stopping = 0;
  shutdown_flag = 0;
  for (int i = 0; i < MODEL_MAX_WORKERS; i++) {
    lq_head[i] = lq_tail[i] = NULL;
    lq_depth[i] = 0;
  }
  rr_next = 0;
  q_depth = 0;
  delay_head = delay_tail = NULL;
  delay_depth = 0;
  active_tasks = 0;
  pthread_mutex_unlock(&sched_mu);
  model_stack_drain();
  return 0;
}

/* ---- model timer API ------------------------------------------------- */
static int64_t model_timer_create(void (*cb)(void *), void *arg) {
  if (cb == NULL) return -LANG_RT_EINVAL;
  ModelTimer *tm = (ModelTimer *)calloc(1, sizeof(*tm));
  if (tm == NULL) return -LANG_RT_ENOMEM;
  tm->cb = cb;
  tm->arg = arg;
  pthread_mutex_lock(&handle_mu);
  int64_t h = slot_insert_locked(timer_slots, tm);
  pthread_mutex_unlock(&handle_mu);
  if (h < 0) {
    free(tm);
    return h;
  }
  return h;
}

static int64_t model_timer_arm(int64_t handle, int64_t delay_ns) {
  if (delay_ns < 0) return -LANG_RT_EINVAL;
  pthread_mutex_lock(&handle_mu);
  ModelTimer *tm = (ModelTimer *)slot_lookup_locked(timer_slots, handle);
  pthread_mutex_unlock(&handle_mu);
  if (tm == NULL) return -LANG_RT_EINVAL;
  uint64_t deadline = now_ns() + (uint64_t)delay_ns;
  pthread_mutex_lock(&sched_mu);
  int rc = model_ensure_locked();
  if (rc < 0) {
    pthread_mutex_unlock(&sched_mu);
    return rc;
  }
  if (tm->state == 3) {
    pthread_mutex_unlock(&sched_mu);
    return -LANG_RT_EINVAL;
  }
  if (tm->state == 2) {
    pthread_mutex_unlock(&sched_mu);
    return -LANG_RT_EBUSY;
  }
  if (tm->state == 1) timer_unlink_locked(tm);
  tm->deadline = deadline;
  tm->state = 1;
  tm->next = timer_head;
  timer_head = tm;
  timers_armed++;
  pthread_cond_broadcast(&sched_cv);
  pthread_mutex_unlock(&sched_mu);
  return 0;
}

static int64_t model_timer_cancel(int64_t handle) {
  pthread_mutex_lock(&handle_mu);
  ModelTimer *tm = (ModelTimer *)slot_lookup_locked(timer_slots, handle);
  pthread_mutex_unlock(&handle_mu);
  if (tm == NULL) return -LANG_RT_EINVAL;
  pthread_mutex_lock(&sched_mu);
  if (tm->state == 3) {
    pthread_mutex_unlock(&sched_mu);
    return -LANG_RT_EINVAL;
  }
  if (tm->state == 2) {
    pthread_mutex_unlock(&sched_mu);
    return -LANG_RT_EBUSY;
  }
  if (tm->state == 1) {
    timer_unlink_locked(tm);
    timers_armed--;
    tm->state = 0;
  }
  pthread_mutex_unlock(&sched_mu);
  return 0;
}

static int64_t model_timer_destroy(int64_t handle) {
  pthread_mutex_lock(&handle_mu);
  ModelTimer *tm = (ModelTimer *)slot_lookup_locked(timer_slots, handle);
  pthread_mutex_unlock(&handle_mu);
  if (tm == NULL) return -LANG_RT_EINVAL;
  pthread_mutex_lock(&sched_mu);
  if (tm->state == 3) {
    pthread_mutex_unlock(&sched_mu);
    return -LANG_RT_EINVAL;
  }
  if (tm->state == 1 || tm->state == 2) {
    pthread_mutex_unlock(&sched_mu);
    return -LANG_RT_EBUSY;
  }
  tm->state = 3;
  pthread_mutex_unlock(&sched_mu);
  pthread_mutex_lock(&handle_mu);
  int rc = slot_unlink_locked(timer_slots, handle, tm);
  pthread_mutex_unlock(&handle_mu);
  return rc == 0 ? 0 : -LANG_RT_EINVAL;
}

/* ---- test helpers ---------------------------------------------------- */
static void fail(const char *msg, long line) {
  fprintf(stderr, "tsan_harness: FAIL line %ld: %s\n", line, msg);
  exit(1);
}

#define CHECK(cond)                                                          \
  do {                                                                       \
    if (!(cond)) fail(#cond, __LINE__);                                      \
  } while (0)

static atomic_int shared_counter;
static atomic_int gate_ready;
static atomic_int gate_flag;

static void gate_task(void *arg) {
  (void)arg;
  atomic_fetch_add_explicit(&gate_ready, 1, memory_order_release);
  while (atomic_load_explicit(&gate_flag, memory_order_acquire) == 0)
    (void)model_yield();
}

static void inc10_task(void *arg) {
  (void)arg;
  for (int i = 0; i < 10; i++)
    atomic_fetch_add_explicit(&shared_counter, 1, memory_order_relaxed);
}

static void wait_gate_ready(int target) {
  for (int i = 0; i < 5000000; i++) {
    if (atomic_load_explicit(&gate_ready, memory_order_acquire) >= target)
      return;
    (void)model_yield();
  }
  CHECK(0 && "gate_ready timeout");
}

static atomic_int order_pos;
static long order_log[16];

static void order_task(void *arg) {
  long id = (long)(intptr_t)arg;
  long pos = atomic_fetch_add_explicit(&order_pos, 1, memory_order_relaxed);
  if (pos < 16) order_log[pos] = id;
}

static atomic_int self_ready;
static atomic_llong self_handle_i64;
static atomic_int self_result_i64;

static atomic_llong g_self_result;

static void self_join_task(void *arg) {
  (void)arg;
  atomic_store_explicit(&self_ready, 1, memory_order_release);
  long long hv;
  while ((hv = atomic_load_explicit(&self_handle_i64,
                                    memory_order_acquire)) == 0)
    (void)model_yield();
  int64_t rc = model_join_timeout((int64_t)hv, -1);
  atomic_store_explicit(&g_self_result, (long long)rc, memory_order_release);
  atomic_store_explicit(&self_result_i64, 1, memory_order_release);
}

static void spin_until_cancelled(void *arg) {
  atomic_int *started = (atomic_int *)arg;
  atomic_store_explicit(started, 1, memory_order_release);
  while (model_task_cancelled() == 0) (void)model_yield();
}

static void shutdown_task(void *arg) {
  int64_t *result = (int64_t *)arg;
  *result = model_shutdown(0);
}

typedef struct JoinArg {
  int64_t handle;
  atomic_int ok;
  atomic_int einval;
  atomic_int other;
} JoinArg;

static void *joiner_thread(void *varg) {
  JoinArg *a = (JoinArg *)varg;
  int64_t rc = model_join(a->handle);
  if (rc == 0)
    atomic_fetch_add(&a->ok, 1);
  else if (rc == -LANG_RT_EINVAL)
    atomic_fetch_add(&a->einval, 1);
  else
    atomic_fetch_add(&a->other, 1);
  return NULL;
}

static atomic_int cancel_race_result;

static void *cancel_racer_thread(void *varg) {
  int64_t h = *(int64_t *)varg;
  int64_t rc = model_cancel(h);
  atomic_store(&cancel_race_result, (int)rc);
  return NULL;
}

static atomic_int timer_counter;

static void timer_cb(void *arg) {
  (void)arg;
  atomic_fetch_add_explicit(&timer_counter, 1, memory_order_relaxed);
}

static void wait_timer_count(int target, int max_ms) {
  int waited = 0;
  while (atomic_load_explicit(&timer_counter, memory_order_acquire) < target) {
    if (waited >= max_ms) CHECK(0 && "timer timeout");
    sleep_ms(1);
    waited++;
  }
}

/* ---- protocol tests -------------------------------------------------- */
static void test_many_tasks_on_few_workers(void) {
  CHECK(model_init(2) == 0);
  atomic_store(&shared_counter, 0);
  atomic_store(&gate_ready, 0);
  atomic_store(&gate_flag, 0);
  int64_t g1 = model_spawn(gate_task, NULL);
  int64_t g2 = model_spawn(gate_task, NULL);
  CHECK(g1 >= 0 && g2 >= 0);
  wait_gate_ready(2);
  atomic_store_explicit(&gate_flag, 1, memory_order_release);
  CHECK(model_join(g1) == 0);
  CHECK(model_join(g2) == 0);
  CHECK(model_stack_created_count() <= 2);

  int64_t handles[100];
  for (int i = 0; i < 100; i++) {
    handles[i] = model_spawn(inc10_task, NULL);
    CHECK(handles[i] >= 0);
  }
  for (int i = 0; i < 100; i++) CHECK(model_join(handles[i]) == 0);
  CHECK(atomic_load(&shared_counter) == 1000);
  CHECK(model_stack_created_count() <= 2);
  CHECK(model_stack_cached_count() >= 1);
  CHECK(model_shutdown(0) == 0);
  CHECK(model_stack_cached_count() == 0);
  CHECK(model_stack_created_count() == 0);
}

static void test_ordering_and_join_edges(void) {
  CHECK(model_init(1) == 0);
  atomic_store(&order_pos, 0);
  int64_t hs[3];
  for (long i = 0; i < 3; i++) {
    hs[i] = model_spawn(order_task, (void *)(intptr_t)(10 + i));
    CHECK(hs[i] >= 0);
  }
  for (int i = 0; i < 3; i++) CHECK(model_join(hs[i]) == 0);
  CHECK(atomic_load(&order_pos) == 3);
  CHECK(order_log[0] == 10 && order_log[1] == 11 && order_log[2] == 12);
  CHECK(model_join(hs[0]) == -LANG_RT_EINVAL);
  CHECK(model_join(999) == -LANG_RT_EINVAL);
  CHECK(model_cancel(999) == -LANG_RT_EINVAL);
  CHECK(model_shutdown(0) == 0);
}

static void test_timeout_cancel_self_shutdown(void) {
  CHECK(model_init(2) == 0);
  atomic_store(&gate_ready, 0);
  atomic_store(&gate_flag, 0);
  int64_t gate = model_spawn(gate_task, NULL);
  CHECK(gate >= 0);
  wait_gate_ready(1);
  CHECK(model_join_timeout(gate, 5 * 1000000) == -LANG_RT_ETIMEDOUT);
  atomic_store_explicit(&gate_flag, 1, memory_order_release);
  CHECK(model_join(gate) == 0);
  CHECK(model_join(gate) == -LANG_RT_EINVAL);

  atomic_int started = 0;
  int64_t canc = model_spawn(spin_until_cancelled, &started);
  CHECK(canc >= 0);
  for (int i = 0; i < 5000000; i++) {
    if (atomic_load_explicit(&started, memory_order_acquire)) break;
    (void)model_yield();
  }
  CHECK(model_cancel(canc) == 0);
  CHECK(model_join(canc) == -LANG_RT_ECANCELED);
  CHECK(model_cancel(canc) == -LANG_RT_EINVAL);

  atomic_store(&self_ready, 0);
  atomic_store(&self_result_i64, 0);
  atomic_store(&self_handle_i64, 0);
  atomic_store(&g_self_result, 12345);
  int64_t self = model_spawn(self_join_task, NULL);
  CHECK(self >= 0);
  atomic_store_explicit(&self_handle_i64, (long long)self,
                        memory_order_release);
  for (int i = 0; i < 5000000; i++) {
    if (atomic_load_explicit(&self_ready, memory_order_acquire) &&
        atomic_load_explicit(&self_result_i64, memory_order_acquire))
      break;
    (void)model_yield();
  }
  CHECK(atomic_load_explicit(&self_result_i64, memory_order_acquire) == 1);
  CHECK(atomic_load_explicit(&g_self_result, memory_order_acquire) ==
        -LANG_RT_EDEADLK);
  CHECK(model_join(self) == 0);

  /* duplicate concurrent joins: exactly one winner */
  for (int iter = 0; iter < 20; iter++) {
    atomic_store(&gate_ready, 0);
    atomic_store(&gate_flag, 0);
    int64_t t = model_spawn(gate_task, NULL);
    CHECK(t >= 0);
    wait_gate_ready(1);
    pthread_t jt[4];
    JoinArg ja;
    memset(&ja, 0, sizeof(ja));
    ja.handle = t;
    atomic_init(&ja.ok, 0);
    atomic_init(&ja.einval, 0);
    atomic_init(&ja.other, 0);
    for (int i = 0; i < 4; i++)
      CHECK(pthread_create(&jt[i], NULL, joiner_thread, &ja) == 0);
    sleep_ms(2);
    atomic_store_explicit(&gate_flag, 1, memory_order_release);
    for (int i = 0; i < 4; i++) (void)pthread_join(jt[i], NULL);
    CHECK(atomic_load(&ja.ok) == 1);
    CHECK(atomic_load(&ja.einval) == 3);
    CHECK(atomic_load(&ja.other) == 0);
  }

  /* cancel racing join: either order is valid and memory-safe */
  for (int iter = 0; iter < 60; iter++) {
    atomic_int started = 0;
    int64_t c = model_spawn(spin_until_cancelled, &started);
    CHECK(c >= 0);
    for (int i = 0; i < 5000000; i++) {
      if (atomic_load_explicit(&started, memory_order_acquire)) break;
      (void)model_yield();
    }
    pthread_t ct;
    atomic_store(&cancel_race_result, -999);
    CHECK(pthread_create(&ct, NULL, cancel_racer_thread, &c) == 0);
    int64_t jr = model_join(c);
    (void)pthread_join(ct, NULL);
    CHECK(jr == 0 || jr == -LANG_RT_ECANCELED);
    int cr = atomic_load(&cancel_race_result);
    CHECK(cr == 0 || cr == -LANG_RT_EINVAL);
  }

  /* shutdown from a worker is refused without self-deadlock */
  int64_t sres = 12345;
  int64_t st = model_spawn(shutdown_task, &sres);
  CHECK(st >= 0);
  CHECK(model_join(st) == 0);
  CHECK(sres == -LANG_RT_EDEADLK);

  CHECK(model_shutdown(0) == 0);
}

static void test_timers(void) {
  CHECK(model_init(2) == 0);
  CHECK(model_timer_create(NULL, NULL) == -LANG_RT_EINVAL);
  atomic_store(&timer_counter, 0);
  int64_t tm = model_timer_create(timer_cb, NULL);
  CHECK(tm >= 0);
  uint64_t t0 = now_ns();
  CHECK(model_timer_arm(tm, 15 * 1000000) == 0);
  wait_timer_count(1, 2000);
  uint64_t elapsed = now_ns() - t0;
  CHECK(elapsed >= 10u * 1000000u);
  CHECK(atomic_load(&timer_counter) == 1);
  CHECK(model_timer_destroy(tm) == 0);
  CHECK(model_timer_destroy(tm) == -LANG_RT_EINVAL);
  CHECK(model_timer_arm(tm, 1000000) == -LANG_RT_EINVAL);

  atomic_store(&timer_counter, 0);
  int64_t tm2 = model_timer_create(timer_cb, NULL);
  CHECK(tm2 >= 0);
  CHECK(model_timer_arm(tm2, 20 * 1000000) == 0);
  CHECK(model_timer_destroy(tm2) == -LANG_RT_EBUSY);
  CHECK(model_timer_cancel(tm2) == 0);
  sleep_ms(30);
  CHECK(atomic_load(&timer_counter) == 0);
  CHECK(model_timer_destroy(tm2) == 0);
  CHECK(model_timer_cancel(tm2) == -LANG_RT_EINVAL);

  /* re-arm replaces the deadline */
  atomic_store(&timer_counter, 0);
  int64_t tm3 = model_timer_create(timer_cb, NULL);
  CHECK(tm3 >= 0);
  CHECK(model_timer_arm(tm3, 500 * 1000000) == 0);
  t0 = now_ns();
  CHECK(model_timer_arm(tm3, 5 * 1000000) == 0);
  wait_timer_count(1, 2000);
  elapsed = now_ns() - t0;
  CHECK(elapsed < 100u * 1000000u);
  CHECK(model_timer_destroy(tm3) == 0);
  CHECK(model_shutdown(0) == 0);
}

static atomic_int delayed_hits;

static void delayed_task(void *arg) {
  (void)arg;
  atomic_fetch_add(&delayed_hits, 1);
}

static atomic_int ws_counter;

static void ws_inc_task(void *arg) {
  (void)arg;
  atomic_fetch_add_explicit(&ws_counter, 1, memory_order_relaxed);
}

static void test_work_stealing(void) {
  CHECK(model_init(2) == 0);
  atomic_store(&ws_counter, 0);
  atomic_store(&gate_ready, 0);
  atomic_store(&gate_flag, 0);
  int64_t gate = model_spawn(gate_task, NULL);
  CHECK(gate >= 0);
  wait_gate_ready(1);
  int64_t hs[16];
  for (int i = 0; i < 16; i++) {
    hs[i] = model_spawn(ws_inc_task, NULL);
    CHECK(hs[i] >= 0);
  }
  for (int waited = 0; waited < 2000; waited++) {
    if (atomic_load_explicit(&ws_counter, memory_order_acquire) >= 16) break;
    sleep_ms(1);
  }
  CHECK(atomic_load_explicit(&ws_counter, memory_order_acquire) == 16);
  CHECK(atomic_load_explicit(&gate_flag, memory_order_acquire) == 0);
  atomic_store_explicit(&gate_flag, 1, memory_order_release);
  CHECK(model_join(gate) == 0);
  for (int i = 0; i < 16; i++) CHECK(model_join(hs[i]) == 0);
  CHECK(model_shutdown(0) == 0);
}

static void test_shutdown_and_delayed(void) {
  CHECK(model_init(1) == 0);
  atomic_store(&gate_ready, 0);
  atomic_store(&gate_flag, 0);
  int64_t gate = model_spawn(gate_task, NULL);
  CHECK(gate >= 0);
  wait_gate_ready(1);
  CHECK(model_shutdown(10 * 1000000) == -LANG_RT_ETIMEDOUT);
  atomic_store_explicit(&gate_flag, 1, memory_order_release);
  CHECK(model_join(gate) == 0);
  CHECK(model_shutdown(0) == 0);

  CHECK(model_init(1) == 0);
  atomic_store(&delayed_hits, 0);
  int64_t dt = model_spawn_delayed(delayed_task, NULL, 25 * 1000000);
  CHECK(dt >= 0);
  CHECK(model_shutdown(0) == -LANG_RT_ETIMEDOUT);
  CHECK(model_shutdown(-1) == 0);
  CHECK(atomic_load(&delayed_hits) == 1);
  CHECK(model_join(dt) == 0);
  CHECK(model_stack_cached_count() == 0);
  CHECK(model_stack_created_count() == 0);
}

int main(void) {
  pthread_condattr_t ca;
  CHECK(pthread_condattr_init(&ca) == 0);
  if (pthread_condattr_setclock(&ca, CLOCK_MONOTONIC) != 0) {
    /* fallback: default clock still supports timed waits */
  }
  CHECK(pthread_cond_init(&sched_cv, &ca) == 0);
  pthread_condattr_destroy(&ca);
  CHECK(model_shutdown(0) == 0);
  for (int rep = 0; rep < 2; rep++) {
    test_many_tasks_on_few_workers();
    test_ordering_and_join_edges();
    test_timeout_cancel_self_shutdown();
    test_timers();
    test_work_stealing();
    test_shutdown_and_delayed();
  }
  printf("tsan-ok reps=2 tests=6 abi=6\n");
  return 0;
}
