#include "ast.h"

#include <pthread.h>
#include <stdalign.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct LangArenaBlock {
  LangArenaBlock *next;
  size_t used;
  size_t cap;
  unsigned char *data;
};

#define ARENA_MIN_CAP 4096u
#define ARENA_MAX_CLASS_CAP 65536u
#define ARENA_CLASS_COUNT 5u
#define ARENA_POOL_PER_CLASS 4u

static pthread_mutex_t g_arena_pool_mu = PTHREAD_MUTEX_INITIALIZER;
static LangArenaBlock *g_arena_pool[ARENA_CLASS_COUNT];
static size_t g_arena_pool_n[ARENA_CLASS_COUNT];
static _Atomic uint64_t g_arena_blocks_allocated;
static _Atomic uint64_t g_arena_blocks_reused;
static _Atomic uint64_t g_arena_blocks_freed;
static _Atomic uint64_t g_arena_bytes_live;
static _Atomic uint64_t g_arena_bytes_peak;
static _Atomic uint64_t g_arena_oversized;

static size_t align_up(size_t n) {
  size_t a = _Alignof(max_align_t);
  return (n + a - 1u) & ~(a - 1u);
}

static int arena_size_class(size_t cap) {
  for (unsigned k = 0; k < ARENA_CLASS_COUNT; k++) {
    if (cap == ((size_t)ARENA_MIN_CAP << k)) {
      return (int)k;
    }
  }
  return -1;
}

static void arena_note_peak(uint64_t live) {
  uint64_t peak = atomic_load_explicit(&g_arena_bytes_peak,
                                       memory_order_relaxed);
  while (live > peak &&
         !atomic_compare_exchange_weak_explicit(
             &g_arena_bytes_peak, &peak, live, memory_order_relaxed,
             memory_order_relaxed)) {
  }
}

static LangArenaBlock *arena_block_new(size_t cap, int cls) {
  LangArenaBlock *nb = (LangArenaBlock *)malloc(sizeof(LangArenaBlock));
  if (nb == NULL) {
    return NULL;
  }
  unsigned char *data = (unsigned char *)malloc(cap);
  if (data == NULL) {
    free(nb);
    return NULL;
  }
  nb->next = NULL;
  nb->used = 0;
  nb->cap = cap;
  nb->data = data;
  atomic_fetch_add_explicit(&g_arena_blocks_allocated, 1,
                            memory_order_relaxed);
  if (cls < 0) {
    atomic_fetch_add_explicit(&g_arena_oversized, 1, memory_order_relaxed);
  }
  return nb;
}

static LangArenaBlock *arena_block_acquire(size_t cap) {
  int cls = arena_size_class(cap);
  LangArenaBlock *nb = NULL;
  if (cls >= 0) {
    pthread_mutex_lock(&g_arena_pool_mu);
    if (g_arena_pool_n[cls] > 0) {
      nb = g_arena_pool[cls];
      g_arena_pool[cls] = nb->next;
      g_arena_pool_n[cls]--;
      nb->next = NULL;
      nb->used = 0;
    }
    pthread_mutex_unlock(&g_arena_pool_mu);
    if (nb != NULL) {
      atomic_fetch_add_explicit(&g_arena_blocks_reused, 1,
                                memory_order_relaxed);
    }
  }
  if (nb == NULL) {
    nb = arena_block_new(cap, cls);
    if (nb == NULL) {
      return NULL;
    }
  }
  uint64_t live = atomic_fetch_add_explicit(&g_arena_bytes_live, cap,
                                            memory_order_relaxed) + cap;
  arena_note_peak(live);
  return nb;
}

static void arena_block_release(LangArenaBlock *nb) {
  size_t cap = nb->cap;
  atomic_fetch_sub_explicit(&g_arena_bytes_live, cap, memory_order_relaxed);
  int cls = arena_size_class(cap);
  if (cls >= 0) {
    pthread_mutex_lock(&g_arena_pool_mu);
    if (g_arena_pool_n[cls] < ARENA_POOL_PER_CLASS) {
      nb->next = g_arena_pool[cls];
      g_arena_pool[cls] = nb;
      g_arena_pool_n[cls]++;
      pthread_mutex_unlock(&g_arena_pool_mu);
      return;
    }
    pthread_mutex_unlock(&g_arena_pool_mu);
  }
  free(nb->data);
  free(nb);
  atomic_fetch_add_explicit(&g_arena_blocks_freed, 1, memory_order_relaxed);
}

void lang_arena_init(LangArena *arena) {
  if (arena != NULL) {
    arena->head = NULL;
  }
}

void *lang_arena_alloc(LangArena *arena, size_t size) {
  if (arena == NULL) {
    return NULL;
  }
  if (size == 0) {
    size = 1;
  }
  size_t aligned = align_up(size);
  if (aligned < size) {
    return NULL;
  }
  LangArenaBlock *blk = arena->head;
  if (blk == NULL || blk->cap - blk->used < aligned) {
    size_t cap = ARENA_MIN_CAP;
    if (blk != NULL && blk->cap >= ARENA_MIN_CAP &&
        blk->cap < ARENA_MAX_CLASS_CAP) {
      cap = blk->cap * 2u;
      if (cap > ARENA_MAX_CLASS_CAP) {
        cap = ARENA_MAX_CLASS_CAP;
      }
    }
    if (aligned > cap) {
      cap = aligned;
    }
    LangArenaBlock *nb = arena_block_acquire(cap);
    if (nb == NULL) {
      return NULL;
    }
    nb->next = arena->head;
    arena->head = nb;
    blk = nb;
  }
  void *ptr = blk->data + blk->used;
  blk->used += aligned;
  memset(ptr, 0, aligned);
  return ptr;
}

char *lang_arena_strndup(LangArena *arena, const char *s, size_t n) {
  char *out = (char *)lang_arena_alloc(arena, n + 1u);
  if (out == NULL) {
    return NULL;
  }
  if (n > 0 && s != NULL) {
    memcpy(out, s, n);
  }
  out[n] = '\0';
  return out;
}

void lang_arena_free(LangArena *arena) {
  if (arena == NULL) {
    return;
  }
  LangArenaBlock *blk = arena->head;
  while (blk != NULL) {
    LangArenaBlock *next = blk->next;
    arena_block_release(blk);
    blk = next;
  }
  arena->head = NULL;
}

void lang_arena_adopt(LangArena *dst, LangArena *src) {
  if (dst == NULL || src == NULL || src->head == NULL) {
    return;
  }
  /* Append at the tail so dst keeps allocating from its current block. */
  LangArenaBlock **tail = &dst->head;
  while (*tail != NULL) {
    tail = &(*tail)->next;
  }
  *tail = src->head;
  src->head = NULL;
}

void lang_arena_stats(LangArenaStats *out) {
  if (out == NULL) {
    return;
  }
  memset(out, 0, sizeof(*out));
  out->blocks_allocated =
      (uint64_t)atomic_load_explicit(&g_arena_blocks_allocated,
                                     memory_order_relaxed);
  out->blocks_reused =
      (uint64_t)atomic_load_explicit(&g_arena_blocks_reused,
                                     memory_order_relaxed);
  out->blocks_freed =
      (uint64_t)atomic_load_explicit(&g_arena_blocks_freed,
                                     memory_order_relaxed);
  out->bytes_live =
      (uint64_t)atomic_load_explicit(&g_arena_bytes_live,
                                     memory_order_relaxed);
  out->bytes_peak =
      (uint64_t)atomic_load_explicit(&g_arena_bytes_peak,
                                     memory_order_relaxed);
  out->oversized_blocks =
      (uint64_t)atomic_load_explicit(&g_arena_oversized,
                                     memory_order_relaxed);
  pthread_mutex_lock(&g_arena_pool_mu);
  for (unsigned k = 0; k < ARENA_CLASS_COUNT; k++) {
    out->blocks_pooled += (uint64_t)g_arena_pool_n[k];
  }
  pthread_mutex_unlock(&g_arena_pool_mu);
}

void lang_arena_stats_reset(void) {
  atomic_store_explicit(&g_arena_blocks_allocated, 0, memory_order_relaxed);
  atomic_store_explicit(&g_arena_blocks_reused, 0, memory_order_relaxed);
  atomic_store_explicit(&g_arena_blocks_freed, 0, memory_order_relaxed);
  atomic_store_explicit(&g_arena_oversized, 0, memory_order_relaxed);
  uint64_t live =
      (uint64_t)atomic_load_explicit(&g_arena_bytes_live,
                                     memory_order_relaxed);
  atomic_store_explicit(&g_arena_bytes_peak, live, memory_order_relaxed);
}

static const LangBuiltinFnSig k_builtin_fns[] = {
    {"print_str", 1, LANG_TYPE_STR, LANG_TYPE_VOID, LANG_TYPE_VOID},
    {"print_i32", 1, LANG_TYPE_I32, LANG_TYPE_VOID, LANG_TYPE_VOID},
    {"print_i64", 1, LANG_TYPE_I64, LANG_TYPE_VOID, LANG_TYPE_VOID},
    {"print_u32", 1, LANG_TYPE_U32, LANG_TYPE_VOID, LANG_TYPE_VOID},
    {"print_u64", 1, LANG_TYPE_U64, LANG_TYPE_VOID, LANG_TYPE_VOID},
    {"print_bool", 1, LANG_TYPE_BOOL, LANG_TYPE_VOID, LANG_TYPE_VOID},
    {"print_nl", 0, LANG_TYPE_VOID, LANG_TYPE_VOID, LANG_TYPE_VOID},
    {"eprint_str", 1, LANG_TYPE_STR, LANG_TYPE_VOID, LANG_TYPE_VOID},
    {"eprint_nl", 0, LANG_TYPE_VOID, LANG_TYPE_VOID, LANG_TYPE_VOID},
    {"assert", 1, LANG_TYPE_BOOL, LANG_TYPE_VOID, LANG_TYPE_VOID},
    {"str_len", 1, LANG_TYPE_STR, LANG_TYPE_VOID, LANG_TYPE_USIZE},
    {"str_concat", 2, LANG_TYPE_STR, LANG_TYPE_STR, LANG_TYPE_STR},
    {"os_args_count", 0, LANG_TYPE_VOID, LANG_TYPE_VOID, LANG_TYPE_I32},
    {"os_arg", 1, LANG_TYPE_I32, LANG_TYPE_VOID, LANG_TYPE_STR},
    {"os_env", 1, LANG_TYPE_STR, LANG_TYPE_VOID, LANG_TYPE_STR},
    {"os_env_exists", 1, LANG_TYPE_STR, LANG_TYPE_VOID, LANG_TYPE_BOOL},
    {"os_exit", 1, LANG_TYPE_I32, LANG_TYPE_VOID, LANG_TYPE_VOID},
    {"os_cwd", 0, LANG_TYPE_VOID, LANG_TYPE_VOID, LANG_TYPE_STR},
    {"os_chdir", 1, LANG_TYPE_STR, LANG_TYPE_VOID, LANG_TYPE_I32},
    {"os_file_exists", 1, LANG_TYPE_STR, LANG_TYPE_VOID, LANG_TYPE_BOOL},
    {"os_file_read", 1, LANG_TYPE_STR, LANG_TYPE_VOID, LANG_TYPE_STR},
    {"os_file_write", 2, LANG_TYPE_STR, LANG_TYPE_STR, LANG_TYPE_I32},
    {"os_file_remove", 1, LANG_TYPE_STR, LANG_TYPE_VOID, LANG_TYPE_I32},
    {"os_file_append", 2, LANG_TYPE_STR, LANG_TYPE_STR, LANG_TYPE_I32},
    {"os_file_size", 1, LANG_TYPE_STR, LANG_TYPE_VOID, LANG_TYPE_I64},
    {"os_file_copy", 2, LANG_TYPE_STR, LANG_TYPE_STR, LANG_TYPE_I32},
    {"os_mkdir", 1, LANG_TYPE_STR, LANG_TYPE_VOID, LANG_TYPE_I32},
    {"os_rmdir", 1, LANG_TYPE_STR, LANG_TYPE_VOID, LANG_TYPE_I32},
    {"os_rename", 2, LANG_TYPE_STR, LANG_TYPE_STR, LANG_TYPE_I32},
    {"os_dir_exists", 1, LANG_TYPE_STR, LANG_TYPE_VOID, LANG_TYPE_BOOL},
    {"os_spawn", 2, LANG_TYPE_STR, LANG_TYPE_STR, LANG_TYPE_I32},
    {"os_wait", 1, LANG_TYPE_I32, LANG_TYPE_VOID, LANG_TYPE_I32},
    {"os_wall_time_secs", 0, LANG_TYPE_VOID, LANG_TYPE_VOID, LANG_TYPE_I64},
    {"os_wall_time_ns", 0, LANG_TYPE_VOID, LANG_TYPE_VOID, LANG_TYPE_I64},
    {"os_fd_open", 2, LANG_TYPE_STR, LANG_TYPE_I32, LANG_TYPE_I32},
    {"os_fd_read", 2, LANG_TYPE_I32, LANG_TYPE_I32, LANG_TYPE_STR},
    {"os_fd_write", 2, LANG_TYPE_I32, LANG_TYPE_STR, LANG_TYPE_I64},
    {"os_fd_seek_set", 2, LANG_TYPE_I32, LANG_TYPE_I64, LANG_TYPE_I64},
    {"os_fd_seek_cur", 2, LANG_TYPE_I32, LANG_TYPE_I64, LANG_TYPE_I64},
    {"os_fd_seek_end", 2, LANG_TYPE_I32, LANG_TYPE_I64, LANG_TYPE_I64},
    {"os_fd_close", 1, LANG_TYPE_I32, LANG_TYPE_VOID, LANG_TYPE_I32},
    {"os_fd_stat", 1, LANG_TYPE_I32, LANG_TYPE_VOID, LANG_TYPE_STR},
    {"os_stat", 1, LANG_TYPE_STR, LANG_TYPE_VOID, LANG_TYPE_STR},
    {"os_lstat", 1, LANG_TYPE_STR, LANG_TYPE_VOID, LANG_TYPE_STR},
    {"os_fd_truncate", 2, LANG_TYPE_I32, LANG_TYPE_I64, LANG_TYPE_I32},
    {"os_truncate", 2, LANG_TYPE_STR, LANG_TYPE_I64, LANG_TYPE_I32},
    {"os_chmod", 2, LANG_TYPE_STR, LANG_TYPE_I32, LANG_TYPE_I32},
    {"os_fchmod", 2, LANG_TYPE_I32, LANG_TYPE_I32, LANG_TYPE_I32},
    {"os_symlink", 2, LANG_TYPE_STR, LANG_TYPE_STR, LANG_TYPE_I32},
    {"os_readlink", 1, LANG_TYPE_STR, LANG_TYPE_VOID, LANG_TYPE_STR},
    {"os_pipe", 0, LANG_TYPE_VOID, LANG_TYPE_VOID, LANG_TYPE_I64},
    {"os_list_dir", 1, LANG_TYPE_STR, LANG_TYPE_VOID, LANG_TYPE_STR},
    {"os_env_raw", 0, LANG_TYPE_VOID, LANG_TYPE_VOID, LANG_TYPE_STR},
    {"os_spawn_ex", 2, LANG_TYPE_STR, LANG_TYPE_STR, LANG_TYPE_I32},
    {"os_net_socket", 1, LANG_TYPE_I32, LANG_TYPE_VOID, LANG_TYPE_I32},
    {"os_net_bind", 2, LANG_TYPE_I32, LANG_TYPE_I64, LANG_TYPE_I32},
    {"os_net_listen", 2, LANG_TYPE_I32, LANG_TYPE_I32, LANG_TYPE_I32},
    {"os_net_accept", 2, LANG_TYPE_I32, LANG_TYPE_I32, LANG_TYPE_I32},
    {"os_net_connect", 2, LANG_TYPE_I32, LANG_TYPE_I64, LANG_TYPE_I32},
    {"os_net_send", 2, LANG_TYPE_I32, LANG_TYPE_STR, LANG_TYPE_I64},
    {"os_net_recv", 2, LANG_TYPE_I32, LANG_TYPE_STR, LANG_TYPE_STR},
    {"os_net_sendto", 2, LANG_TYPE_I32, LANG_TYPE_STR, LANG_TYPE_I64},
    {"os_net_recvfrom", 2, LANG_TYPE_I32, LANG_TYPE_STR, LANG_TYPE_STR},
    {"os_net_close", 1, LANG_TYPE_I32, LANG_TYPE_VOID, LANG_TYPE_I32},
    {"os_net_local_port", 1, LANG_TYPE_I32, LANG_TYPE_VOID, LANG_TYPE_I32},
    {"os_net_socket6", 1, LANG_TYPE_I32, LANG_TYPE_VOID, LANG_TYPE_I32},
    {"os_net_bind6", 2, LANG_TYPE_I32, LANG_TYPE_STR, LANG_TYPE_I32},
    {"os_net_connect6", 2, LANG_TYPE_I32, LANG_TYPE_STR, LANG_TYPE_I32},
    {"os_net_sendto6", 2, LANG_TYPE_I32, LANG_TYPE_STR, LANG_TYPE_I64},
    {"os_net_recvfrom6", 2, LANG_TYPE_I32, LANG_TYPE_STR, LANG_TYPE_STR},
    {"os_net_unix_socket", 1, LANG_TYPE_I32, LANG_TYPE_VOID, LANG_TYPE_I32},
    {"os_net_unix_bind", 2, LANG_TYPE_I32, LANG_TYPE_STR, LANG_TYPE_I32},
    {"os_net_unix_connect", 2, LANG_TYPE_I32, LANG_TYPE_STR, LANG_TYPE_I32},
};

int lang_builtin_fn_count(void) {
  return (int)(sizeof(k_builtin_fns) / sizeof(k_builtin_fns[0]));
}

const LangBuiltinFnSig *lang_builtin_fn(unsigned index) {
  if (index >= (unsigned)lang_builtin_fn_count()) {
    return NULL;
  }
  return &k_builtin_fns[index];
}

int lang_builtin_type_kind(const char *name, LangTypeKind *out) {
  if (name == NULL) {
    return 0;
  }
  LangTypeKind k;
  if (strcmp(name, "void") == 0) {
    k = LANG_TYPE_VOID;
  } else if (strcmp(name, "bool") == 0) {
    k = LANG_TYPE_BOOL;
  } else if (strcmp(name, "i8") == 0) {
    k = LANG_TYPE_I8;
  } else if (strcmp(name, "i16") == 0) {
    k = LANG_TYPE_I16;
  } else if (strcmp(name, "i32") == 0) {
    k = LANG_TYPE_I32;
  } else if (strcmp(name, "i64") == 0) {
    k = LANG_TYPE_I64;
  } else if (strcmp(name, "u8") == 0) {
    k = LANG_TYPE_U8;
  } else if (strcmp(name, "u16") == 0) {
    k = LANG_TYPE_U16;
  } else if (strcmp(name, "u32") == 0) {
    k = LANG_TYPE_U32;
  } else if (strcmp(name, "u64") == 0) {
    k = LANG_TYPE_U64;
  } else if (strcmp(name, "isize") == 0) {
    k = LANG_TYPE_ISIZE;
  } else if (strcmp(name, "usize") == 0) {
    k = LANG_TYPE_USIZE;
  } else if (strcmp(name, "f32") == 0) {
    k = LANG_TYPE_F32;
  } else if (strcmp(name, "f64") == 0) {
    k = LANG_TYPE_F64;
  } else if (strcmp(name, "str") == 0) {
    k = LANG_TYPE_STR;
  } else {
    return 0;
  }
  if (out != NULL) {
    *out = k;
  }
  return 1;
}

LangBuiltinGeneric lang_builtin_generic_kind(const char *name) {
  if (name == NULL) {
    return LANG_BG_NONE;
  }
  if (strcmp(name, "chan") == 0) {
    return LANG_BG_CHAN;
  }
  if (strcmp(name, "mutex") == 0) {
    return LANG_BG_MUTEX;
  }
  if (strcmp(name, "atomic") == 0) {
    return LANG_BG_ATOMIC;
  }
  if (strcmp(name, "rwlock") == 0) {
    return LANG_BG_RWLOCK;
  }
  if (strcmp(name, "Task") == 0 || strcmp(name, "task") == 0) {
    return LANG_BG_TASK;
  }
  if (strcmp(name, "MutexGuard") == 0) {
    return LANG_BG_MUTEX_GUARD;
  }
  if (strcmp(name, "RwLockGuard") == 0) {
    return LANG_BG_RWLOCK_GUARD;
  }
  return LANG_BG_NONE;
}

int lang_type_is_box(const LangType *t, const LangType **elem) {
  if (t == NULL || !t->is_box || t->n_generic_args != 1 ||
      t->generic_args == NULL) {
    return 0;
  }
  if (elem != NULL) {
    *elem = t->generic_args[0];
  }
  return 1;
}

int lang_type_is_ptr(const LangType *t, const LangType **elem) {
  if (t == NULL || !t->is_ptr || t->n_generic_args != 1 ||
      t->generic_args == NULL) {
    return 0;
  }
  if (elem != NULL) {
    *elem = t->generic_args[0];
  }
  return 1;
}

int lang_type_is_timer(const LangType *t) {
  return t != NULL && t->kind == LANG_TYPE_NAMED && t->path.count == 1 &&
         t->path.parts != NULL && t->path.parts[0] != NULL &&
         strcmp(t->path.parts[0], "Timer") == 0 && t->n_generic_args == 0;
}

int lang_type_is_builtin_generic(const LangType *t, LangBuiltinGeneric *out) {
  if (t == NULL || t->kind != LANG_TYPE_NAMED || t->path.count != 1 ||
      t->path.parts == NULL || t->path.parts[0] == NULL) {
    return 0;
  }
  LangBuiltinGeneric k = lang_builtin_generic_kind(t->path.parts[0]);
  if (k == LANG_BG_NONE) {
    return 0;
  }
  if (out != NULL) {
    *out = k;
  }
  return 1;
}

void lang_type_format(const LangType *type, char *buf, size_t cap) {
  if (cap == 0) {
    return;
  }
  if (type == NULL) {
    snprintf(buf, cap, "<unknown>");
    return;
  }
  const char *prim = NULL;
  switch (type->kind) {
    case LANG_TYPE_VOID:
      prim = "void";
      break;
    case LANG_TYPE_BOOL:
      prim = "bool";
      break;
    case LANG_TYPE_I8:
      prim = "i8";
      break;
    case LANG_TYPE_I16:
      prim = "i16";
      break;
    case LANG_TYPE_I32:
      prim = "i32";
      break;
    case LANG_TYPE_I64:
      prim = "i64";
      break;
    case LANG_TYPE_U8:
      prim = "u8";
      break;
    case LANG_TYPE_U16:
      prim = "u16";
      break;
    case LANG_TYPE_U32:
      prim = "u32";
      break;
    case LANG_TYPE_U64:
      prim = "u64";
      break;
    case LANG_TYPE_ISIZE:
      prim = "isize";
      break;
    case LANG_TYPE_USIZE:
      prim = "usize";
      break;
    case LANG_TYPE_F32:
      prim = "f32";
      break;
    case LANG_TYPE_F64:
      prim = "f64";
      break;
    case LANG_TYPE_STR:
      prim = "str";
      break;
    case LANG_TYPE_ERROR:
      prim = "<error>";
      break;
    default:
      break;
  }
  const char *lin = type->is_linear ? "linear " : "";
  const char *cp = type->is_copy ? "copy " : "";
  const char *vw = type->is_view ? (type->view_mut ? "view mut " : "view ") : "";
  if (type->is_dyn) {
    size_t du = 0;
    int pn = snprintf(buf, cap, "%s%s%sdyn ", lin, cp, vw);
    if (pn > 0) {
      du = (size_t)pn < cap ? (size_t)pn : cap - 1u;
    }
    for (size_t i = 0; i < type->path.count && du < cap - 1u; i++) {
      const char *part =
          type->path.parts[i] != NULL ? type->path.parts[i] : "?";
      int n = snprintf(buf + du, cap - du, "%s%s", i == 0 ? "" : "::", part);
      if (n > 0) {
        size_t add = (size_t)n;
        du = du + add < cap ? du + add : cap - 1u;
      }
    }
    if ((type->n_generic_args > 0 || type->n_assoc_bindings > 0) &&
        du < cap - 1u) {
      int n = snprintf(buf + du, cap - du, "[");
      if (n > 0) {
        du = du + (size_t)n < cap ? du + (size_t)n : cap - 1u;
      }
      int first = 1;
      for (size_t i = 0; i < type->n_generic_args && du < cap - 1u; i++) {
        char arg[128];
        lang_type_format(type->generic_args[i], arg, sizeof(arg));
        n = snprintf(buf + du, cap - du, "%s%s", first ? "" : ", ", arg);
        first = 0;
        if (n > 0) {
          size_t add = (size_t)n;
          du = du + add < cap ? du + add : cap - 1u;
        }
      }
      for (size_t i = 0; i < type->n_assoc_bindings && du < cap - 1u; i++) {
        char arg[128];
        lang_type_format(type->assoc_bindings[i].type, arg, sizeof(arg));
        const char *an = type->assoc_bindings[i].name != NULL
                             ? type->assoc_bindings[i].name
                             : "?";
        n = snprintf(buf + du, cap - du, "%s%s = %s", first ? "" : ", ", an,
                     arg);
        first = 0;
        if (n > 0) {
          size_t add = (size_t)n;
          du = du + add < cap ? du + add : cap - 1u;
        }
      }
      if (du < cap - 1u) {
        int cn = snprintf(buf + du, cap - du, "]");
        if (cn > 0) {
          du = du + (size_t)cn < cap ? du + (size_t)cn : cap - 1u;
        }
      }
    }
    if (type->dyn_proj_assoc != NULL && du < cap - 1u) {
      snprintf(buf + du, cap - du, "::%s", type->dyn_proj_assoc);
    }
    return;
  }
  if (prim != NULL) {
    snprintf(buf, cap, "%s%s%s%s", lin, cp,
             vw, prim);
    return;
  }
  if (type->kind == LANG_TYPE_NAMED && lang_tuple_type_arity(type) > 0) {
    LangType **elems = NULL;
    size_t nelems = 0;
    (void)lang_tuple_type_elements(type, &elems, &nelems);
    size_t used = 0;
    int pn = snprintf(buf, cap, "%s%s%s(", lin, cp, vw);
    if (pn > 0) {
      used = (size_t)pn < cap ? (size_t)pn : cap - 1u;
    }
    for (size_t i = 0; i < nelems && used < cap - 1u; i++) {
      char eb[128];
      lang_type_format(elems[i], eb, sizeof(eb));
      int n = snprintf(buf + used, cap - used, "%s%s", i == 0 ? "" : ", ",
                       eb);
      if (n > 0) {
        size_t add = (size_t)n;
        used = used + add < cap ? used + add : cap - 1u;
      }
    }
    if (used < cap - 1u) {
      (void)snprintf(buf + used, cap - used, ")");
    }
    return;
  }
  if (type->kind == LANG_TYPE_NAMED) {
    size_t used = 0;
    int pn = snprintf(buf, cap, "%s%s%s", lin, cp,
                      vw);
    if (pn > 0) {
      used = (size_t)pn < cap ? (size_t)pn : cap - 1u;
    }
    for (size_t i = 0; i < type->path.count; i++) {
      const char *part = type->path.parts[i] != NULL ? type->path.parts[i] : "?";
      int n = snprintf(buf + used, cap - used, "%s%s", i == 0 ? "" : "::",
                       part);
      if (n > 0) {
        size_t add = (size_t)n;
        used = used + add < cap ? used + add : cap - 1u;
      }
      if (used >= cap - 1u) {
        break;
      }
    }
    if (type->n_generic_args > 0 && used < cap - 1u) {
      int n = snprintf(buf + used, cap - used, "[");
      if (n > 0) {
        used = used + (size_t)n < cap ? used + (size_t)n : cap - 1u;
      }
      for (size_t i = 0; i < type->n_generic_args && used < cap - 1u; i++) {
        char arg[128];
        lang_type_format(type->generic_args[i], arg, sizeof(arg));
        n = snprintf(buf + used, cap - used, "%s%s", i == 0 ? "" : ", ", arg);
        if (n > 0) {
          size_t add = (size_t)n;
          used = used + add < cap ? used + add : cap - 1u;
        }
      }
      if (used < cap - 1u) {
        (void)snprintf(buf + used, cap - used, "]");
      }
    }
    return;
  }
  if (type->kind == LANG_TYPE_ARRAY) {
    char elem[128];
    lang_type_format(type->elem, elem, sizeof(elem));
    if (type->array_len < 0) {
      snprintf(buf, cap, "%s%s%s[%s]", lin, cp,
               vw, elem);
    } else {
      snprintf(buf, cap, "%s%s%s%s[%lld]", lin, cp,
               vw, elem,
               (long long)type->array_len);
    }
    return;
  }
  if (type->kind == LANG_TYPE_FN) {
    size_t used = 0;
    int n = snprintf(buf, cap, "%s%s%s(", lin, cp,
                     type->is_view ? "view fn" : "fn");
    if (n > 0) {
      used = (size_t)n < cap ? (size_t)n : cap - 1u;
    }
    for (size_t i = 0; i < type->n_param_types && used < cap - 1u; i++) {
      char pt[128];
      lang_type_format(type->param_types[i], pt, sizeof(pt));
      n = snprintf(buf + used, cap - used, "%s%s", i == 0 ? "" : ", ", pt);
      if (n > 0) {
        size_t add = (size_t)n;
        used = used + add < cap ? used + add : cap - 1u;
      }
    }
    if (used < cap - 1u &&
        (type->return_type == NULL ||
         type->return_type->kind == LANG_TYPE_VOID)) {
      (void)snprintf(buf + used, cap - used, ")");
    } else if (used < cap - 1u) {
      char rt[128];
      lang_type_format(type->return_type, rt, sizeof(rt));
      (void)snprintf(buf + used, cap - used, ") -> %s", rt);
    }
    buf[cap - 1u] = '\0';
    return;
  }
  snprintf(buf, cap, "<type>");
}

int lang_type_is_integer(const LangType *type) {
  if (type == NULL) {
    return 0;
  }
  switch (type->kind) {
    case LANG_TYPE_I8:
    case LANG_TYPE_I16:
    case LANG_TYPE_I32:
    case LANG_TYPE_I64:
    case LANG_TYPE_U8:
    case LANG_TYPE_U16:
    case LANG_TYPE_U32:
    case LANG_TYPE_U64:
    case LANG_TYPE_ISIZE:
    case LANG_TYPE_USIZE:
      return 1;
    default:
      return 0;
  }
}

int lang_type_is_float(const LangType *type) {
  if (type == NULL) {
    return 0;
  }
  return type->kind == LANG_TYPE_F32 || type->kind == LANG_TYPE_F64;
}

int lang_type_is_numeric(const LangType *type) {
  return lang_type_is_integer(type) || lang_type_is_float(type);
}

int lang_type_kind_is_integer(LangTypeKind kind) {
  switch (kind) {
    case LANG_TYPE_I8:
    case LANG_TYPE_I16:
    case LANG_TYPE_I32:
    case LANG_TYPE_I64:
    case LANG_TYPE_ISIZE:
    case LANG_TYPE_U8:
    case LANG_TYPE_U16:
    case LANG_TYPE_U32:
    case LANG_TYPE_U64:
    case LANG_TYPE_USIZE:
      return 1;
    default:
      return 0;
  }
}

int lang_type_kind_is_signed_integer(LangTypeKind kind) {
  switch (kind) {
    case LANG_TYPE_I8:
    case LANG_TYPE_I16:
    case LANG_TYPE_I32:
    case LANG_TYPE_I64:
    case LANG_TYPE_ISIZE:
      return 1;
    default:
      return 0;
  }
}

unsigned lang_type_kind_int_bits(LangTypeKind kind) {
  switch (kind) {
    case LANG_TYPE_I8:
    case LANG_TYPE_U8:
      return 8u;
    case LANG_TYPE_I16:
    case LANG_TYPE_U16:
      return 16u;
    case LANG_TYPE_I32:
    case LANG_TYPE_U32:
      return 32u;
    case LANG_TYPE_I64:
    case LANG_TYPE_U64:
    case LANG_TYPE_ISIZE:
    case LANG_TYPE_USIZE:
      return 64u;
    default:
      return 0u;
  }
}

void lang_type_kind_int_bounds(LangTypeKind kind, int64_t *min_signed,
                               uint64_t *max_unsigned, int *is_signed) {
  int s = lang_type_kind_is_signed_integer(kind);
  unsigned bits = lang_type_kind_int_bits(kind);
  if (is_signed != NULL) {
    *is_signed = s;
  }
  if (bits == 0u) {
    if (min_signed != NULL) {
      *min_signed = 0;
    }
    if (max_unsigned != NULL) {
      *max_unsigned = 0;
    }
    return;
  }
  if (s) {
    int64_t lo;
    int64_t hi;
    if (bits == 64u) {
      lo = INT64_MIN;
      hi = INT64_MAX;
    } else {
      lo = -((int64_t)1 << (bits - 1u));
      hi = ((int64_t)1 << (bits - 1u)) - 1;
    }
    if (min_signed != NULL) {
      *min_signed = lo;
    }
    if (max_unsigned != NULL) {
      *max_unsigned = (uint64_t)hi;
    }
  } else {
    uint64_t hi = bits == 64u ? UINT64_MAX : (((uint64_t)1 << bits) - 1u);
    if (min_signed != NULL) {
      *min_signed = 0;
    }
    if (max_unsigned != NULL) {
      *max_unsigned = hi;
    }
  }
}

int lang_integer_cast_lossless(LangTypeKind src, LangTypeKind dst) {
  if (!lang_type_kind_is_integer(src) ||
      !lang_type_kind_is_integer(dst)) {
    return 0;
  }
  if (src == dst) {
    return 1;
  }
  unsigned sb = lang_type_kind_int_bits(src);
  unsigned db = lang_type_kind_int_bits(dst);
  int ss = lang_type_kind_is_signed_integer(src);
  int ds = lang_type_kind_is_signed_integer(dst);
  if (ss && ds) {
    return sb <= db;
  }
  if (!ss && !ds) {
    return sb <= db;
  }
  if (!ss && ds) {
    /* unsigned -> signed requires one extra value bit for the sign */
    return sb < db;
  }
  /* signed -> unsigned is never lossless: negative values may occur */
  return 0;
}

LangTryEnumKind lang_enum_try_shape(const LangItem *item, LangTryShape *out) {
  if (out != NULL) {
    out->kind = LANG_TRY_ENUM_NONE;
    out->ok_variant = -1;
    out->err_variant = -1;
  }
  if (item == NULL || item->kind != LANG_ITEM_ENUM) {
    return LANG_TRY_ENUM_NONE;
  }
  const LangItem *en = item;
  if (en->as.enum_decl.n_variants != 2) {
    return LANG_TRY_ENUM_NONE;
  }
  int some = -1;
  int none = -1;
  int ok = -1;
  int err = -1;
  for (size_t i = 0; i < en->as.enum_decl.n_variants; i++) {
    const LangVariant *v = &en->as.enum_decl.variants[i];
    if (v->name == NULL) {
      return LANG_TRY_ENUM_NONE;
    }
    if (strcmp(v->name, "Some") == 0 && v->n_payload == 1) {
      some = (int)i;
    } else if (strcmp(v->name, "None") == 0 && v->n_payload == 0) {
      none = (int)i;
    } else if (strcmp(v->name, "Ok") == 0 && v->n_payload == 1) {
      ok = (int)i;
    } else if (strcmp(v->name, "Err") == 0 && v->n_payload == 1) {
      err = (int)i;
    } else {
      return LANG_TRY_ENUM_NONE;
    }
  }
  if (some >= 0 && none >= 0) {
    if (out != NULL) {
      out->kind = LANG_TRY_ENUM_OPTION;
      out->ok_variant = some;
      out->err_variant = none;
    }
    return LANG_TRY_ENUM_OPTION;
  }
  if (ok >= 0 && err >= 0) {
    if (out != NULL) {
      out->kind = LANG_TRY_ENUM_RESULT;
      out->ok_variant = ok;
      out->err_variant = err;
    }
    return LANG_TRY_ENUM_RESULT;
  }
  return LANG_TRY_ENUM_NONE;
}

const LangItem *lang_module_find_enum(const LangModule *mod,
                                      const LangNamePath *path) {
  if (mod == NULL || path == NULL || path->count == 0 ||
      path->parts == NULL) {
    return NULL;
  }
  const char *name = path->parts[path->count - 1u];
  if (name == NULL) {
    return NULL;
  }
  for (size_t i = 0; i < mod->n_items; i++) {
    const LangItem *it = mod->items[i];
    if (it != NULL && it->kind == LANG_ITEM_ENUM && it->name != NULL &&
        strcmp(it->name, name) == 0) {
      return it;
    }
  }
  return NULL;
}

/* ---------------------------------------------------------------------- */
/* Tuples: internal representation and template preparation               */
/* ---------------------------------------------------------------------- */

int lang_tuple_template_arity(const char *name) {
  const char *prefix = "__lang_tuple";
  size_t plen = strlen(prefix);
  if (name == NULL || strncmp(name, prefix, plen) != 0) {
    return 0;
  }
  const char *p = name + plen;
  if (*p < '1' || *p > '9') {
    return 0;
  }
  unsigned long v = 0;
  while (*p >= '0' && *p <= '9') {
    v = v * 10u + (unsigned long)(*p - '0');
    if (v > 1024u) {
      return 0;
    }
    p++;
  }
  if (*p != '\0' || v < 2ul) {
    return 0;
  }
  return (int)v;
}

int lang_tuple_name_arity(const char *name) {
  const char *prefix = "__lang_tuple";
  size_t plen = strlen(prefix);
  if (name == NULL || strncmp(name, prefix, plen) != 0) {
    return 0;
  }
  const char *p = name + plen;
  if (*p < '1' || *p > '9') {
    return 0;
  }
  unsigned long v = 0;
  while (*p >= '0' && *p <= '9') {
    v = v * 10u + (unsigned long)(*p - '0');
    if (v > 1024u) {
      return 0;
    }
    p++;
  }
  if (v < 2ul) {
    return 0;
  }
  if (*p == '\0') {
    return (int)v;
  }
  if (strncmp(p, "__mono_", 7u) == 0) {
    return (int)v;
  }
  return 0;
}

int lang_tuple_type_arity(const LangType *type) {
  if (type == NULL || type->kind != LANG_TYPE_NAMED) {
    return 0;
  }
  if (type->mono_template != NULL) {
    return lang_tuple_template_arity(type->mono_template);
  }
  if (type->path.count == 1 && type->path.parts != NULL) {
    return lang_tuple_name_arity(type->path.parts[0]);
  }
  return 0;
}

int lang_tuple_type_elements(const LangType *type,
                             LangType ***out_elems,
                             size_t *out_count) {
  int arity = lang_tuple_type_arity(type);
  if (arity <= 0) {
    return 0;
  }
  size_t n = (size_t)arity;
  if (type->mono_template != NULL && type->n_mono_args == n &&
      type->mono_args != NULL) {
    if (out_elems != NULL) {
      *out_elems = (LangType **)type->mono_args;
    }
    if (out_count != NULL) {
      *out_count = n;
    }
    return 1;
  }
  if (type->n_generic_args == n && type->generic_args != NULL) {
    if (out_elems != NULL) {
      *out_elems = (LangType **)type->generic_args;
    }
    if (out_count != NULL) {
      *out_count = n;
    }
    return 1;
  }
  return 0;
}

void lang_tuple_type_name(size_t arity, char *buf, size_t cap) {
  if (cap == 0) {
    return;
  }
  (void)snprintf(buf, cap, "__lang_tuple%zu", arity);
}

static int tuple_ensure_template(LangModule *mod, size_t arity) {
  char namebuf[64];
  lang_tuple_type_name(arity, namebuf, sizeof(namebuf));
  for (size_t i = 0; i < mod->n_items; i++) {
    LangItem *it = mod->items[i];
    if (it != NULL && it->name != NULL &&
        strcmp(it->name, namebuf) == 0) {
      return 0;
    }
  }
  if (mod->n_items == SIZE_MAX / sizeof(LangItem *)) {
    return -1;
  }
  LangItem *item = (LangItem *)lang_arena_alloc(&mod->arena,
                                                sizeof(LangItem));
  if (item == NULL) {
    return -1;
  }
  item->kind = LANG_ITEM_STRUCT;
  item->name = lang_arena_strndup(&mod->arena, namebuf, strlen(namebuf));
  if (item->name == NULL) {
    return -1;
  }
  item->is_pub = 0;
  item->n_generics = arity;
  item->generics = (LangGenericParam *)lang_arena_alloc(
      &mod->arena, sizeof(LangGenericParam) * arity);
  if (item->generics == NULL) {
    return -1;
  }
  item->as.struct_decl.n_fields = arity;
  item->as.struct_decl.fields =
      (LangField *)lang_arena_alloc(&mod->arena, sizeof(LangField) * arity);
  if (item->as.struct_decl.fields == NULL) {
    return -1;
  }
  for (size_t i = 0; i < arity; i++) {
    char gbuf[32];
    char fbuf[32];
    (void)snprintf(gbuf, sizeof(gbuf), "T%zu", i);
    (void)snprintf(fbuf, sizeof(fbuf), "%zu", i);
    LangGenericParam *gp = &item->generics[i];
    gp->name = lang_arena_strndup(&mod->arena, gbuf, strlen(gbuf));
    if (gp->name == NULL) {
      return -1;
    }
    LangField *f = &item->as.struct_decl.fields[i];
    f->name = lang_arena_strndup(&mod->arena, fbuf, strlen(fbuf));
    if (f->name == NULL) {
      return -1;
    }
    LangType *ft = (LangType *)lang_arena_alloc(&mod->arena,
                                                sizeof(LangType));
    if (ft == NULL) {
      return -1;
    }
    const char **parts = (const char **)lang_arena_alloc(
        &mod->arena, sizeof(const char *));
    if (parts == NULL) {
      return -1;
    }
    parts[0] = gp->name;
    ft->kind = LANG_TYPE_NAMED;
    ft->array_len = -1;
    ft->path.parts = parts;
    ft->path.count = 1;
    f->type = ft;
  }
  LangItem **grown = (LangItem **)lang_arena_alloc(
      &mod->arena, sizeof(LangItem *) * (mod->n_items + 1u));
  if (grown == NULL) {
    return -1;
  }
  for (size_t i = 0; i < mod->n_items; i++) {
    grown[i] = mod->items[i];
  }
  grown[mod->n_items] = item;
  mod->items = grown;
  mod->n_items++;
  return 0;
}

typedef struct TupleAritySet {
  size_t *items;
  size_t count;
  size_t cap;
} TupleAritySet;

static int tuple_arity_add(TupleAritySet *set, size_t arity) {
  if (arity < 2u) {
    return 0;
  }
  for (size_t i = 0; i < set->count; i++) {
    if (set->items[i] == arity) {
      return 0;
    }
  }
  if (set->count == set->cap) {
    size_t nc = set->cap == 0 ? 8u : set->cap * 2u;
    size_t *grown = (size_t *)realloc(set->items, nc * sizeof(size_t));
    if (grown == NULL) {
      return -1;
    }
    set->items = grown;
    set->cap = nc;
  }
  set->items[set->count++] = arity;
  return 0;
}

static int tuple_scan_type(const LangType *t, TupleAritySet *set) {
  if (t == NULL) {
    return 0;
  }
  int arity = lang_tuple_type_arity(t);
  if (arity > 0) {
    if (tuple_arity_add(set, (size_t)arity) != 0) {
      return -1;
    }
  }
  if (tuple_scan_type(t->elem, set) != 0) {
    return -1;
  }
  for (size_t i = 0; i < t->n_generic_args; i++) {
    if (tuple_scan_type(t->generic_args[i], set) != 0) {
      return -1;
    }
  }
  for (size_t i = 0; i < t->n_param_types; i++) {
    if (tuple_scan_type(t->param_types[i], set) != 0) {
      return -1;
    }
  }
  if (tuple_scan_type(t->return_type, set) != 0) {
    return -1;
  }
  return 0;
}

static int tuple_scan_expr(const LangExpr *e, TupleAritySet *set);
static int tuple_scan_block(const LangBlock *b, TupleAritySet *set);
static int tuple_scan_pattern(const LangPattern *p, TupleAritySet *set) {
  if (p == NULL) {
    return 0;
  }
  if (p->kind == LANG_PAT_TUPLE) {
    if (tuple_arity_add(set, p->n_subpatterns) != 0) {
      return -1;
    }
  }
  for (size_t i = 0; i < p->n_subpatterns; i++) {
    if (tuple_scan_pattern(&p->subpatterns[i], set) != 0) {
      return -1;
    }
  }
  return 0;
}

static int tuple_scan_expr(const LangExpr *e, TupleAritySet *set) {
  if (e == NULL) {
    return 0;
  }
  if (tuple_scan_type(e->type, set) != 0) {
    return -1;
  }
  switch (e->kind) {
    case LANG_EXPR_INT:
    case LANG_EXPR_FLOAT:
    case LANG_EXPR_BOOL:
    case LANG_EXPR_STRING:
    case LANG_EXPR_IDENT:
    case LANG_EXPR_PATH:
      return 0;
    case LANG_EXPR_UNARY:
      return tuple_scan_expr(e->as.unary.operand, set);
    case LANG_EXPR_BINARY:
      if (tuple_scan_expr(e->as.binary.lhs, set) != 0) {
        return -1;
      }
      return tuple_scan_expr(e->as.binary.rhs, set);
    case LANG_EXPR_ASSIGN:
      if (tuple_scan_expr(e->as.assign.target, set) != 0) {
        return -1;
      }
      return tuple_scan_expr(e->as.assign.value, set);
    case LANG_EXPR_CALL: {
      if (tuple_scan_expr(e->as.call.callee, set) != 0) {
        return -1;
      }
      for (size_t i = 0; i < e->as.call.n_type_args; i++) {
        if (tuple_scan_type(e->as.call.type_args[i], set) != 0) {
          return -1;
        }
      }
      for (size_t i = 0; i < e->as.call.n_args; i++) {
        if (tuple_scan_expr(e->as.call.args[i], set) != 0) {
          return -1;
        }
      }
      return 0;
    }
    case LANG_EXPR_INDEX:
      if (tuple_scan_expr(e->as.index.base, set) != 0) {
        return -1;
      }
      return tuple_scan_expr(e->as.index.index, set);
    case LANG_EXPR_FIELD:
      return tuple_scan_expr(e->as.field.base, set);
    case LANG_EXPR_ARRAY:
      for (size_t i = 0; i < e->as.array.count; i++) {
        if (tuple_scan_expr(e->as.array.elems[i], set) != 0) {
          return -1;
        }
      }
      return 0;
    case LANG_EXPR_TUPLE:
      if (tuple_arity_add(set, e->as.tuple.count) != 0) {
        return -1;
      }
      for (size_t i = 0; i < e->as.tuple.count; i++) {
        if (tuple_scan_expr(e->as.tuple.elems[i], set) != 0) {
          return -1;
        }
      }
      return 0;
    case LANG_EXPR_BLOCK:
      return tuple_scan_block(e->as.block.block, set);
    case LANG_EXPR_CAST:
      if (tuple_scan_type(e->as.cast.type, set) != 0) {
        return -1;
      }
      return tuple_scan_expr(e->as.cast.operand, set);
    case LANG_EXPR_TRY:
      return tuple_scan_expr(e->as.try_expr.operand, set);
    case LANG_EXPR_COALESCE:
      if (tuple_scan_expr(e->as.coalesce.lhs, set) != 0) {
        return -1;
      }
      return tuple_scan_expr(e->as.coalesce.rhs, set);
    case LANG_EXPR_SPAWN:
      if (tuple_scan_expr(e->as.spawn.delay, set) != 0) {
        return -1;
      }
      return tuple_scan_expr(e->as.spawn.call, set);
    case LANG_EXPR_TIMER:
      return tuple_scan_expr(e->as.timer.call, set);
  }
  return 0;
}

static int tuple_scan_stmt(const LangStmt *st, TupleAritySet *set) {
  if (st == NULL) {
    return 0;
  }
  switch (st->kind) {
    case LANG_STMT_LOCAL:
      if (tuple_scan_type(st->as.local.type, set) != 0) {
        return -1;
      }
      return tuple_scan_expr(st->as.local.init, set);
    case LANG_STMT_EXPR:
      return tuple_scan_expr(st->as.expr_stmt.expr, set);
    case LANG_STMT_IF:
      if (tuple_scan_expr(st->as.if_stmt.cond, set) != 0 ||
          tuple_scan_block(st->as.if_stmt.then_block, set) != 0 ||
          tuple_scan_stmt(st->as.if_stmt.else_if, set) != 0) {
        return -1;
      }
      return tuple_scan_block(st->as.if_stmt.else_block, set);
    case LANG_STMT_WHILE:
      if (tuple_scan_expr(st->as.while_stmt.cond, set) != 0) {
        return -1;
      }
      return tuple_scan_block(st->as.while_stmt.body, set);
    case LANG_STMT_FOR:
      if (tuple_scan_expr(st->as.for_stmt.iter, set) != 0) {
        return -1;
      }
      return tuple_scan_block(st->as.for_stmt.body, set);
    case LANG_STMT_LOOP:
      return tuple_scan_block(st->as.loop_stmt.body, set);
    case LANG_STMT_RETURN:
      return tuple_scan_expr(st->as.return_stmt.value, set);
    case LANG_STMT_BREAK:
    case LANG_STMT_CONTINUE:
      return 0;
    case LANG_STMT_DEFER:
      return tuple_scan_block(st->as.defer_stmt.body, set);
    case LANG_STMT_MATCH:
      if (tuple_scan_expr(st->as.match_stmt.scrutinee, set) != 0) {
        return -1;
      }
      for (size_t i = 0; i < st->as.match_stmt.n_arms; i++) {
        const LangMatchArm *arm = &st->as.match_stmt.arms[i];
        if (tuple_scan_pattern(&arm->pattern, set) != 0 ||
            tuple_scan_expr(arm->guard, set) != 0 ||
            tuple_scan_block(arm->block, set) != 0 ||
            tuple_scan_expr(arm->expr, set) != 0) {
          return -1;
        }
      }
      return 0;
    case LANG_STMT_UNCHECKED:
      if (tuple_scan_expr(st->as.unchecked_stmt.requires, set) != 0) {
        return -1;
      }
      return tuple_scan_block(st->as.unchecked_stmt.body, set);
    case LANG_STMT_SCOPE:
      return tuple_scan_block(st->as.scope_stmt.body, set);
  }
  return 0;
}

static int tuple_scan_block(const LangBlock *b, TupleAritySet *set) {
  if (b == NULL) {
    return 0;
  }
  for (size_t i = 0; i < b->count; i++) {
    if (tuple_scan_stmt(b->stmts[i], set) != 0) {
      return -1;
    }
  }
  return 0;
}

static int tuple_scan_item(const LangItem *it, TupleAritySet *set) {
  if (it == NULL) {
    return 0;
  }
  switch (it->kind) {
    case LANG_ITEM_FN:
    case LANG_ITEM_EXTERN: {
      const LangParam *params = it->kind == LANG_ITEM_FN
                                    ? it->as.fn.params
                                    : it->as.extern_decl.params;
      size_t n = it->kind == LANG_ITEM_FN ? it->as.fn.n_params
                                         : it->as.extern_decl.n_params;
      for (size_t i = 0; i < n; i++) {
        if (tuple_scan_type(params[i].type, set) != 0) {
          return -1;
        }
      }
      if (it->kind == LANG_ITEM_FN) {
        if (tuple_scan_type(it->as.fn.return_type, set) != 0 ||
            tuple_scan_block(it->as.fn.body, set) != 0) {
          return -1;
        }
        for (size_t i = 0; i < it->as.fn.n_contracts; i++) {
          if (tuple_scan_expr(it->as.fn.contracts[i].expr, set) != 0) {
            return -1;
          }
        }
      } else if (tuple_scan_type(it->as.extern_decl.return_type, set) != 0) {
        return -1;
      }
      return 0;
    }
    case LANG_ITEM_STRUCT:
      for (size_t i = 0; i < it->as.struct_decl.n_fields; i++) {
        if (tuple_scan_type(it->as.struct_decl.fields[i].type, set) != 0) {
          return -1;
        }
      }
      return 0;
    case LANG_ITEM_ENUM:
      for (size_t v = 0; v < it->as.enum_decl.n_variants; v++) {
        const LangVariant *var = &it->as.enum_decl.variants[v];
        for (size_t p = 0; p < var->n_payload; p++) {
          if (tuple_scan_type(var->payload[p], set) != 0) {
            return -1;
          }
        }
      }
      return 0;
    case LANG_ITEM_TRAIT:
    case LANG_ITEM_IMPL:
      if (it->kind == LANG_ITEM_IMPL &&
          tuple_scan_type(it->as.methods.for_type, set) != 0) {
        return -1;
      }
      for (size_t m = 0; m < it->as.methods.n_methods; m++) {
        if (tuple_scan_item(it->as.methods.methods[m], set) != 0) {
          return -1;
        }
      }
      for (size_t a = 0; a < it->as.methods.n_assoc; a++) {
        if (tuple_scan_type(it->as.methods.assoc[a].type, set) != 0) {
          return -1;
        }
      }
      return 0;
    case LANG_ITEM_TYPE:
      return tuple_scan_type(it->as.type_decl.type, set);
    case LANG_ITEM_CONST:
    case LANG_ITEM_GLOBAL:
      if (tuple_scan_type(it->as.const_decl.type, set) != 0) {
        return -1;
      }
      return tuple_scan_expr(it->as.const_decl.init, set);
    case LANG_ITEM_DROP:
      if (tuple_scan_type(it->as.drop_decl.type, set) != 0) {
        return -1;
      }
      return tuple_scan_block(it->as.drop_decl.body, set);
    case LANG_ITEM_TEST:
      for (size_t i = 0; i < it->as.test_decl.n_params; i++) {
        if (tuple_scan_type(it->as.test_decl.params[i].type, set) != 0) {
          return -1;
        }
      }
      if (tuple_scan_type(it->as.test_decl.return_type, set) != 0) {
        return -1;
      }
      return tuple_scan_block(it->as.test_decl.body, set);
    case LANG_ITEM_SERVICE:
      for (size_t m = 0; m < it->as.service_decl.n_methods; m++) {
        if (tuple_scan_item(it->as.service_decl.methods[m], set) != 0) {
          return -1;
        }
      }
      return 0;
    case LANG_ITEM_PROVIDER:
      for (size_t m = 0; m < it->as.provider_decl.n_methods; m++) {
        if (tuple_scan_item(it->as.provider_decl.methods[m], set) != 0) {
          return -1;
        }
      }
      return 0;
  }
  return 0;
}

int lang_module_prepare_tuples(LangModule *module) {
  if (module == NULL) {
    return 0;
  }
  TupleAritySet set;
  memset(&set, 0, sizeof(set));
  size_t n = module->n_items;
  for (size_t i = 0; i < n; i++) {
    if (tuple_scan_item(module->items[i], &set) != 0) {
      free(set.items);
      return -1;
    }
  }
  int rc = 0;
  for (size_t i = 0; i < set.count; i++) {
    if (tuple_ensure_template(module, set.items[i]) != 0) {
      rc = -1;
      break;
    }
  }
  free(set.items);
  return rc;
}
