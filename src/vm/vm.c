#include "vm.h"

#include "frontend/frontend.h"
#include "frontend/loader.h"
#include "frontend/mono.h"

#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <inttypes.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* Values                                                              */
/* ------------------------------------------------------------------ */

typedef enum VKind {
  VK_UNIT = 0,
  VK_BOOL,
  VK_I8,
  VK_I16,
  VK_I32,
  VK_I64,
  VK_ISIZE,
  VK_U8,
  VK_U16,
  VK_U32,
  VK_U64,
  VK_USIZE,
  VK_F32,
  VK_F64,
  VK_INT_ANY, /* unsuffixed integer literal, signed 64-bit payload */
  VK_STR,
  VK_ARRAY,
  VK_STRUCT,
  VK_ENUM,
  VK_BOX,
  VK_REF,
  VK_PTR
} VKind;

typedef struct VmBox VmBox;
typedef struct Value Value;
struct Value {
  VKind kind;
  union {
    int b;
    uint64_t u; /* bit pattern; signed values are sign-extended in u */
    double f;
    struct {
      const char *data;
      size_t len;
    } str;
    struct {
      Value *elems;
      size_t len;
      VKind elem_kind;
      const LangType *elem_type;
    } arr;
    struct {
      const LangItem *decl;
      Value *fields;
    } st;
    struct {
      const LangItem *decl;
      int tag;
      Value *payload;
      size_t npayload;
    } en;
    VmBox *box;
    struct {
      Value *place;
      int is_mut;
    } ref;
    struct {
      Value *base;
      int64_t off;
    } ptr;
  } as;
};

struct VmBox {
  Value value;
  int freed;
};

typedef struct Binding {
  const char *name;
  Value val;
  const LangType *decl_type;
  struct Binding *next;
} Binding;

typedef struct VmMsg {
  Value value;
  struct VmMsg *next;
} VmMsg;

typedef struct VmChan {
  VmMsg *head;
  VmMsg *tail;
  int closed;
  uint64_t cap;
  size_t count;
  const LangType *elem_type;
} VmChan;

typedef struct VmLock {
  int kind; /* 0 mutex, 1 rwlock */
  int readers;
  int writer;
} VmLock;

typedef struct VmAtomic {
  const LangType *elem_type;
  uint64_t value;
} VmAtomic;

typedef struct VmTask {
  const LangItem *fn;
  Value *args;
  size_t nargs;
  Value result;
  int state; /* 0 new, 1 running, 2 done */
  int canceled;
  int joined;
  const LangStmt *scope_owner;
  struct VmTask *next;
} VmTask;

typedef struct VmScopeFrame {
  struct VmScopeFrame *prev;
  VmTask **tasks;
  size_t n_tasks;
  size_t cap_tasks;
} VmScopeFrame;

typedef struct LangVm {
  const LangModule *mod;
  const char *path;
  const char *src;
  size_t src_len;
  FILE *out;
  FILE *err;
  int capture;
  int capture_err;
  char *cap_buf;
  size_t cap_len;
  size_t cap_cap;
  char *err_buf;
  size_t err_len;
  size_t err_cap;
  char trap_code[8];
  Binding *env;
  Binding *module_env;
  unsigned const_depth;
  const char *fn_name;
  const LangItem *cur_fn;
  unsigned depth;
  unsigned max_depth;
  uint64_t steps;
  uint64_t max_steps;
  int aborted;
  int result; /* 0 ok, 1 error, 101 trap */
  int pending_flow; /* Flow returned from a block expression */
  int error_exit;   /* early return is via Err/None (runs errdefer) */
  unsigned drop_depth; /* recursive drop-body guard */
  const char *flow_label; /* target label for pending break/continue */
  Value ret_val;
  void **allocs;
  size_t n_allocs;
  size_t cap_allocs;
  VmTask *tasks;
  VmTask *current_task;
  VmScopeFrame *scope_top;
  uint64_t clock_ns;
  int prog_argc;
  const char *const *prog_argv;
  int os_exit;
  int os_exit_code;
} LangVm;

typedef enum Flow {
  FLOW_NORMAL = 0,
  FLOW_RETURN = 1,
  FLOW_BREAK = 2,
  FLOW_CONTINUE = 3,
  FLOW_ABORT = 4
} Flow;

#define EVAL_OK 0
#define EVAL_ABORT (-1)
#define EVAL_FLOW 1

static Flow take_pending(LangVm *vm);

static int eval_expr(LangVm *vm, const LangExpr *e, const LangType *expect,
                     Value *out);
static Flow exec_block(LangVm *vm, const LangBlock *blk);
static Flow exec_stmt(LangVm *vm, const LangStmt *st);
static int vm_coerce(LangVm *vm, Value *v, const LangType *t, LangSpan span);
static int value_copy(LangVm *vm, const Value *src, Value *dst);
static Value zero_value(LangVm *vm, const LangType *raw_t);

static Flow take_pending(LangVm *vm) {
  Flow f = (Flow)vm->pending_flow;
  vm->pending_flow = (int)FLOW_NORMAL;
  return f;
}

/* Return 1 when a break/continue flow targets the loop `st` (an unlabeled
 * flow always targets the innermost enclosing loop). */
static int vm_loop_matches(const LangVm *vm, const LangStmt *st) {
  const char *want = vm->flow_label;
  if (want == NULL) {
    return 1;
  }
  const char *have = NULL;
  if (st->kind == LANG_STMT_WHILE) {
    have = st->as.while_stmt.label;
  } else if (st->kind == LANG_STMT_FOR) {
    have = st->as.for_stmt.label;
  } else if (st->kind == LANG_STMT_LOOP) {
    have = st->as.loop_stmt.label;
  }
  return have != NULL && strcmp(have, want) == 0;
}

static Value unit_value(void) {
  Value v;
  memset(&v, 0, sizeof(v));
  v.kind = VK_UNIT;
  return v;
}

static Value bool_value(int b) {
  Value v;
  memset(&v, 0, sizeof(v));
  v.kind = VK_BOOL;
  v.as.b = b ? 1 : 0;
  return v;
}

static Value int_signed_value(VKind k, int64_t x) {
  Value v;
  memset(&v, 0, sizeof(v));
  v.kind = k;
  v.as.u = (uint64_t)x;
  return v;
}

static Value int_unsigned_value(VKind k, uint64_t x) {
  Value v;
  memset(&v, 0, sizeof(v));
  v.kind = k;
  v.as.u = x;
  return v;
}

static const char *vkind_name(VKind k) {
  switch (k) {
    case VK_UNIT:
      return "void";
    case VK_BOOL:
      return "bool";
    case VK_I8:
      return "i8";
    case VK_I16:
      return "i16";
    case VK_I32:
      return "i32";
    case VK_I64:
      return "i64";
    case VK_ISIZE:
      return "isize";
    case VK_U8:
      return "u8";
    case VK_U16:
      return "u16";
    case VK_U32:
      return "u32";
    case VK_U64:
      return "u64";
    case VK_USIZE:
      return "usize";
    case VK_F32:
      return "f32";
    case VK_F64:
      return "f64";
    case VK_INT_ANY:
      return "integer literal";
    case VK_STR:
      return "str";
    case VK_ARRAY:
      return "array";
    case VK_STRUCT:
      return "struct";
    case VK_ENUM:
      return "enum";
    case VK_BOX:
      return "Box";
    case VK_REF:
      return "view";
    case VK_PTR:
      return "ptr";
  }
  return "value";
}

static int vk_is_signed_int(VKind k) {
  return k == VK_I8 || k == VK_I16 || k == VK_I32 || k == VK_I64 ||
         k == VK_ISIZE || k == VK_INT_ANY;
}

static int vk_is_unsigned_int(VKind k) {
  return k == VK_U8 || k == VK_U16 || k == VK_U32 || k == VK_U64 ||
         k == VK_USIZE;
}

static int vk_is_int(VKind k) {
  return vk_is_signed_int(k) || vk_is_unsigned_int(k);
}

static unsigned vk_int_bits(VKind k) {
  switch (k) {
    case VK_I8:
    case VK_U8:
      return 8;
    case VK_I16:
    case VK_U16:
      return 16;
    case VK_I32:
    case VK_U32:
      return 32;
    case VK_I64:
    case VK_U64:
    case VK_ISIZE:
    case VK_USIZE:
    case VK_INT_ANY:
      return 64;
    default:
      return 0;
  }
}

static unsigned vk_int_bits_checked(VKind k) {
  unsigned b = vk_int_bits(k);
  return b == 0 ? 32u : b;
}

static uint64_t width_mask(VKind k) {
  unsigned bits = vk_int_bits_checked(k);
  if (bits >= 64u) {
    return UINT64_MAX;
  }
  return (1ULL << bits) - 1ULL;
}

static int signed_range_ok(VKind k, int64_t v) {
  unsigned bits = vk_int_bits_checked(k);
  if (bits >= 64u) {
    return 1;
  }
  int64_t min = -(int64_t)(1ULL << (bits - 1u));
  int64_t max = (int64_t)((1ULL << (bits - 1u)) - 1ULL);
  return v >= min && v <= max;
}

static int unsigned_range_ok(VKind k, uint64_t v) {
  unsigned bits = vk_int_bits_checked(k);
  if (bits >= 64u) {
    return 1;
  }
  return v <= ((1ULL << bits) - 1ULL);
}

static int64_t int_min_of(VKind k) {
  unsigned bits = vk_int_bits_checked(k);
  if (bits >= 64u) {
    return INT64_MIN;
  }
  return -(int64_t)(1ULL << (bits - 1u));
}

/* Build an integer value of kind k from a raw bit pattern. */
static Value int_from_bits(VKind k, uint64_t bits) {
  bits &= width_mask(k);
  if (vk_is_signed_int(k) && k != VK_INT_ANY) {
    unsigned b = vk_int_bits_checked(k);
    if (b < 64u && (bits & (1ULL << (b - 1u))) != 0) {
      bits |= ~width_mask(k);
    }
    return int_signed_value(k, (int64_t)bits);
  }
  if (k == VK_INT_ANY) {
    return int_signed_value(k, (int64_t)bits);
  }
  return int_unsigned_value(k, bits);
}

/* ------------------------------------------------------------------ */
/* Diagnostics, traps, allocation                                      */
/* ------------------------------------------------------------------ */

static void vm_err_append(LangVm *vm, const char *text, size_t len) {
  if (!vm->capture_err) {
    return;
  }
  if (vm->err_len > SIZE_MAX - len - 1u) {
    return;
  }
  size_t need = vm->err_len + len + 1u;
  if (need > vm->err_cap) {
    size_t nc = vm->err_cap == 0 ? 128u : vm->err_cap;
    while (nc < need) {
      nc *= 2u;
    }
    char *grown = (char *)realloc(vm->err_buf, nc);
    if (grown == NULL) {
      return;
    }
    vm->err_buf = grown;
    vm->err_cap = nc;
  }
  memcpy(vm->err_buf + vm->err_len, text, len);
  vm->err_len += len;
  vm->err_buf[vm->err_len] = '\0';
}

static void vm_err_printf(LangVm *vm, const char *fmt, ...) {
  char buf[512];
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  if (n < 0) {
    return;
  }
  size_t len = (size_t)n < sizeof(buf) ? (size_t)n : sizeof(buf) - 1u;
  if (vm->capture_err) {
    vm_err_append(vm, buf, len);
  } else {
    (void)fwrite(buf, 1, len, vm->err);
    fflush(vm->err);
  }
}

static void vm_error(LangVm *vm, const char *code, LangSpan span,
                     const char *fmt, ...) {
  if (vm->aborted) {
    return;
  }
  vm->aborted = 1;
  vm->result = 1;
  char msg[256];
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(msg, sizeof(msg), fmt, ap);
  va_end(ap);
  if (n < 0) {
    msg[0] = '\0';
  } else if ((size_t)n >= sizeof(msg)) {
    msg[sizeof(msg) - 1u] = '\0';
  }
  if (span.line == 0) {
    span.line = 1;
  }
  if (span.column == 0) {
    span.column = 1;
  }
  vm_err_printf(vm, "%s:%u:%u: error: %s [%s]\n", vm->path, span.line,
                span.column, msg, code);
}

static void vm_trap(LangVm *vm, const char *code, const char *msg,
                    LangSpan span) {
  if (vm->aborted) {
    return;
  }
  vm->aborted = 1;
  vm->result = 101;
  if (span.line == 0) {
    span.line = 1;
  }
  if (span.column == 0) {
    span.column = 1;
  }
  (void)snprintf(vm->trap_code, sizeof(vm->trap_code), "%s", code);
  vm_err_printf(vm, "trap: %s %s at %s:%u:%u in %s\n", code, msg, vm->path,
                span.line, span.column,
                vm->fn_name != NULL ? vm->fn_name : "main");
}

static void vm_oom(LangVm *vm) {
  if (vm->aborted) {
    return;
  }
  vm->aborted = 1;
  vm->result = 1;
  vm_err_printf(vm, "%s:1:1: error: out of memory [E0001]\n", vm->path);
}

static void *vm_alloc(LangVm *vm, size_t size) {
  if (size == 0) {
    size = 1;
  }
  void *p = malloc(size);
  if (p == NULL) {
    vm_oom(vm);
    return NULL;
  }
  if (vm->n_allocs == vm->cap_allocs) {
    size_t nc = vm->cap_allocs == 0 ? 64u : vm->cap_allocs * 2u;
    if (nc > SIZE_MAX / sizeof(void *)) {
      free(p);
      vm_oom(vm);
      return NULL;
    }
    void **grown = (void **)realloc(vm->allocs, nc * sizeof(void *));
    if (grown == NULL) {
      free(p);
      vm_oom(vm);
      return NULL;
    }
    vm->allocs = grown;
    vm->cap_allocs = nc;
  }
  vm->allocs[vm->n_allocs++] = p;
  return p;
}

static int vm_step(LangVm *vm, LangSpan span) {
  if (vm->aborted) {
    return -1;
  }
  vm->steps++;
  if (vm->steps > vm->max_steps) {
    vm_error(vm, "E0001", span, "execution step limit exceeded (%" PRIu64 ")",
             vm->max_steps);
    return -1;
  }
  return 0;
}

/* ------------------------------------------------------------------ */
/* Environment                                                         */
/* ------------------------------------------------------------------ */

static Binding *env_find(LangVm *vm, const char *name) {
  Binding *b = vm->env;
  while (b != NULL) {
    if (b->name != NULL && strcmp(b->name, name) == 0) {
      return b;
    }
    b = b->next;
  }
  return NULL;
}

static int env_push(LangVm *vm, const char *name, Value val,
                    const LangType *decl_type) {
  Binding *b = (Binding *)malloc(sizeof(Binding));
  if (b == NULL) {
    vm_oom(vm);
    return -1;
  }
  b->name = name;
  b->val = val;
  b->decl_type = decl_type;
  b->next = vm->env;
  vm->env = b;
  return 0;
}

static void env_pop(LangVm *vm, Binding *marker) {
  while (vm->env != marker) {
    Binding *b = vm->env;
    if (b == NULL) {
      break;
    }
    vm->env = b->next;
    free(b);
  }
}

static Binding *module_find(LangVm *vm, const char *name) {
  Binding *b = vm->module_env;
  while (b != NULL) {
    if (b->name != NULL && strcmp(b->name, name) == 0) {
      return b;
    }
    b = b->next;
  }
  return NULL;
}

static Binding *lookup_binding(LangVm *vm, const char *name) {
  Binding *b = env_find(vm, name);
  if (b != NULL) {
    return b;
  }
  return module_find(vm, name);
}

static int module_push(LangVm *vm, const char *name, Value val,
                       const LangType *decl_type) {
  Binding *b = (Binding *)malloc(sizeof(Binding));
  if (b == NULL) {
    vm_oom(vm);
    return -1;
  }
  b->name = name;
  b->val = val;
  b->decl_type = decl_type;
  b->next = vm->module_env;
  vm->module_env = b;
  return 0;
}

/* ------------------------------------------------------------------ */
/* Value copying, coercion helpers                                     */
/* ------------------------------------------------------------------ */

static int value_copy(LangVm *vm, const Value *src, Value *dst) {
  *dst = *src;
  if (src->kind == VK_ARRAY) {
    dst->as.arr.elems = NULL;
    if (src->as.arr.len > 0) {
      if (src->as.arr.len > SIZE_MAX / sizeof(Value)) {
        vm_oom(vm);
        return -1;
      }
      Value *ne = (Value *)vm_alloc(vm, src->as.arr.len * sizeof(Value));
      if (ne == NULL) {
        return -1;
      }
      for (size_t i = 0; i < src->as.arr.len; i++) {
        if (value_copy(vm, &src->as.arr.elems[i], &ne[i]) != 0) {
          return -1;
        }
      }
      dst->as.arr.elems = ne;
    }
  } else if (src->kind == VK_STRUCT) {
    dst->as.st.fields = NULL;
    const LangItem *decl = src->as.st.decl;
    size_t nf = decl != NULL ? decl->as.struct_decl.n_fields : 0;
    if (nf > 0) {
      if (nf > SIZE_MAX / sizeof(Value)) {
        vm_oom(vm);
        return -1;
      }
      Value *nfr = (Value *)vm_alloc(vm, nf * sizeof(Value));
      if (nfr == NULL) {
        return -1;
      }
      for (size_t i = 0; i < nf; i++) {
        if (value_copy(vm, &src->as.st.fields[i], &nfr[i]) != 0) {
          return -1;
        }
      }
      dst->as.st.fields = nfr;
    }
  } else if (src->kind == VK_ENUM) {
    dst->as.en.payload = NULL;
    if (src->as.en.npayload > 0) {
      if (src->as.en.npayload > SIZE_MAX / sizeof(Value)) {
        vm_oom(vm);
        return -1;
      }
      Value *np =
          (Value *)vm_alloc(vm, src->as.en.npayload * sizeof(Value));
      if (np == NULL) {
        return -1;
      }
      for (size_t i = 0; i < src->as.en.npayload; i++) {
        if (value_copy(vm, &src->as.en.payload[i], &np[i]) != 0) {
          return -1;
        }
      }
      dst->as.en.payload = np;
    }
  }
  return 0;
}

static const LangItem *find_item(LangVm *vm, const char *name,
                                 LangItemKind kind) {
  if (name == NULL || vm->mod == NULL) {
    return NULL;
  }
  for (size_t i = 0; i < vm->mod->n_items; i++) {
    const LangItem *it = vm->mod->items[i];
    if (it == NULL) {
      continue;
    }
    if (it->kind != kind || it->name == NULL) {
      continue;
    }
    if (strcmp(it->name, name) == 0) {
      return it;
    }
  }
  return NULL;
}

static const LangItem *find_item_any(LangVm *vm, const char *name) {
  if (name == NULL || vm->mod == NULL) {
    return NULL;
  }
  for (size_t i = 0; i < vm->mod->n_items; i++) {
    const LangItem *it = vm->mod->items[i];
    if (it == NULL || it->name == NULL) {
      continue;
    }
    if (strcmp(it->name, name) == 0) {
      return it;
    }
  }
  return NULL;
}

static const LangType *resolve_type(LangVm *vm, const LangType *t) {
  for (int d = 0; d < 16 && t != NULL; d++) {
    if (t->kind != LANG_TYPE_NAMED) {
      return t;
    }
    if (t->path.count == 0) {
      return t;
    }
    const char *name = t->path.parts[t->path.count - 1u];
    const LangItem *it = find_item_any(vm, name);
    if (it == NULL) {
      return t;
    }
    if (it->kind == LANG_ITEM_TYPE && it->as.type_decl.type != NULL) {
      t = it->as.type_decl.type;
      continue;
    }
    return t;
  }
  return t;
}

/* True when `t` denotes the built-in Box[T] indirection. The VM may execute
 * an un-sema'd AST, so also recognize the source spelling when no user type
 * named Box is present in the module. */
static int vm_is_box_type(const LangVm *vm, const LangType *t) {
  if (t == NULL) {
    return 0;
  }
  if (lang_type_is_box(t, NULL)) {
    return 1;
  }
  if (t->kind != LANG_TYPE_NAMED || t->path.count != 1 ||
      t->path.parts == NULL || t->path.parts[0] == NULL ||
      strcmp(t->path.parts[0], "Box") != 0 || t->n_generic_args != 1) {
    return 0;
  }
  if (vm != NULL && vm->mod != NULL) {
    for (size_t i = 0; i < vm->mod->n_items; i++) {
      const LangItem *it = vm->mod->items[i];
      if (it != NULL && it->name != NULL && strcmp(it->name, "Box") == 0 &&
          (it->kind == LANG_ITEM_STRUCT || it->kind == LANG_ITEM_ENUM ||
           it->kind == LANG_ITEM_TYPE)) {
        return 0;
      }
    }
  }
  return 1;
}

static int vm_type_is_ptr(const LangType *t) {
  if (t == NULL) {
    return 0;
  }
  if (t->is_ptr) {
    return 1;
  }
  return t->kind == LANG_TYPE_NAMED && t->path.count == 1 &&
         t->path.parts != NULL && t->path.parts[0] != NULL &&
         strcmp(t->path.parts[0], "ptr") == 0 && t->n_generic_args == 1;
}

static int langtype_to_vkind(const LangType *t, VKind *out) {
  switch (t->kind) {
    case LANG_TYPE_VOID:
      *out = VK_UNIT;
      return 1;
    case LANG_TYPE_BOOL:
      *out = VK_BOOL;
      return 1;
    case LANG_TYPE_I8:
      *out = VK_I8;
      return 1;
    case LANG_TYPE_I16:
      *out = VK_I16;
      return 1;
    case LANG_TYPE_I32:
      *out = VK_I32;
      return 1;
    case LANG_TYPE_I64:
      *out = VK_I64;
      return 1;
    case LANG_TYPE_ISIZE:
      *out = VK_ISIZE;
      return 1;
    case LANG_TYPE_U8:
      *out = VK_U8;
      return 1;
    case LANG_TYPE_U16:
      *out = VK_U16;
      return 1;
    case LANG_TYPE_U32:
      *out = VK_U32;
      return 1;
    case LANG_TYPE_U64:
      *out = VK_U64;
      return 1;
    case LANG_TYPE_USIZE:
      *out = VK_USIZE;
      return 1;
    case LANG_TYPE_F32:
      *out = VK_F32;
      return 1;
    case LANG_TYPE_F64:
      *out = VK_F64;
      return 1;
    case LANG_TYPE_STR:
      *out = VK_STR;
      return 1;
    case LANG_TYPE_ARRAY:
      *out = VK_ARRAY;
      return 1;
    case LANG_TYPE_NAMED: {
      if (vm_type_is_ptr(t)) {
        *out = VK_PTR;
        return 1;
      }
      if (t->is_box) {
        *out = VK_BOX;
        return 1;
      }
      LangBuiltinGeneric bg = LANG_BG_NONE;
      if (lang_type_is_builtin_generic(t, &bg)) {
        *out = VK_U64;
        return 1;
      }
      return 0;
    }
    default:
      return 0;
  }
}

static int expect_int_kind(LangVm *vm, const LangType *expect, VKind *out) {
  if (expect == NULL) {
    return 0;
  }
  const LangType *t = resolve_type(vm, expect);
  if (t == NULL) {
    return 0;
  }
  VKind k;
  if (!langtype_to_vkind(t, &k)) {
    return 0;
  }
  if (vk_is_int(k)) {
    *out = k;
    return 1;
  }
  return 0;
}

static int expect_float_kind(LangVm *vm, const LangType *expect, VKind *out) {
  if (expect == NULL) {
    return 0;
  }
  const LangType *t = resolve_type(vm, expect);
  if (t == NULL) {
    return 0;
  }
  if (t->kind == LANG_TYPE_F32) {
    *out = VK_F32;
    return 1;
  }
  if (t->kind == LANG_TYPE_F64) {
    *out = VK_F64;
    return 1;
  }
  return 0;
}

static const char *path_last(const LangNamePath *p) {
  if (p == NULL || p->count == 0 || p->parts == NULL) {
    return "";
  }
  return p->parts[p->count - 1u] != NULL ? p->parts[p->count - 1u] : "";
}

static int vm_coerce(LangVm *vm, Value *v, const LangType *raw_t,
                     LangSpan span) {
  const LangType *t = resolve_type(vm, raw_t);
  if (t == NULL) {
    return 0;
  }
  /* `T[]` (unsized, non-view in the AST) is the read-only slice spelling of
   * `view [T]`; the VM may execute an un-sema'd AST, so normalize here. */
  if (t->is_view || (t->kind == LANG_TYPE_ARRAY && t->array_len < 0)) {
    if (v->kind == VK_REF && v->as.ref.place != NULL) {
      return 0;
    }
    char vb[128];
    lang_type_format(raw_t, vb, sizeof(vb));
    vm_error(vm, "E0200", span, "type mismatch: expected %s, found %s", vb,
             vkind_name(v->kind));
    return -1;
  }
  if (vm_type_is_ptr(t)) {
    if (v->kind == VK_PTR) {
      return 0;
    }
    char vb[128];
    lang_type_format(raw_t, vb, sizeof(vb));
    vm_error(vm, "E0200", span, "type mismatch: expected %s, found %s", vb,
             vkind_name(v->kind));
    return -1;
  }
  switch (t->kind) {
    case LANG_TYPE_VOID:
      if (v->kind == VK_UNIT) {
        return 0;
      }
      break;
    case LANG_TYPE_BOOL:
      if (v->kind == VK_BOOL) {
        return 0;
      }
      break;
    case LANG_TYPE_I8:
    case LANG_TYPE_I16:
    case LANG_TYPE_I32:
    case LANG_TYPE_I64:
    case LANG_TYPE_ISIZE:
    case LANG_TYPE_U8:
    case LANG_TYPE_U16:
    case LANG_TYPE_U32:
    case LANG_TYPE_U64:
    case LANG_TYPE_USIZE: {
      VKind tk = VK_I32;
      (void)langtype_to_vkind(t, &tk);
      if (v->kind == tk) {
        return 0;
      }
      if (v->kind == VK_INT_ANY) {
        if (vk_is_signed_int(tk)) {
          int64_t sv = (int64_t)v->as.u;
          if (signed_range_ok(tk, sv)) {
            v->kind = tk;
            v->as.u = (uint64_t)sv;
            return 0;
          }
        } else {
          int64_t sv = (int64_t)v->as.u;
          if (sv >= 0 && unsigned_range_ok(tk, (uint64_t)sv)) {
            v->kind = tk;
            v->as.u = (uint64_t)sv;
            return 0;
          }
        }
        vm_error(vm, "E0001", span, "integer literal out of range for %s",
                 vkind_name(tk));
        return -1;
      }
      break;
    }
    case LANG_TYPE_F32:
    case LANG_TYPE_F64: {
      VKind tk = t->kind == LANG_TYPE_F32 ? VK_F32 : VK_F64;
      if (v->kind == VK_F32 || v->kind == VK_F64) {
        if (tk == VK_F32) {
          v->as.f = (double)(float)v->as.f;
        }
        v->kind = tk;
        return 0;
      }
      break;
    }
    case LANG_TYPE_STR:
      if (v->kind == VK_STR) {
        return 0;
      }
      break;
    case LANG_TYPE_ARRAY: {
      if (v->kind != VK_ARRAY) {
        break;
      }
      if (t->array_len >= 0 &&
          (uint64_t)t->array_len != (uint64_t)v->as.arr.len) {
        vm_error(vm, "E0200", span, "array length mismatch: expected %" PRId64
                                      ", found %zu",
                 t->array_len, v->as.arr.len);
        return -1;
      }
      VKind ek = VK_I32;
      const LangType *et = resolve_type(vm, t->elem);
      if (et != NULL && langtype_to_vkind(et, &ek)) {
        v->as.arr.elem_kind = ek;
      }
      v->as.arr.elem_type = t->elem;
      for (size_t i = 0; i < v->as.arr.len; i++) {
        if (vm_coerce(vm, &v->as.arr.elems[i], t->elem, span) != 0) {
          return -1;
        }
      }
      return 0;
    }
    case LANG_TYPE_NAMED: {
      if (vm_is_box_type(vm, t)) {
        if (v->kind == VK_BOX) {
          return 0;
        }
        break;
      }
      LangBuiltinGeneric bg = LANG_BG_NONE;
      if (lang_type_is_builtin_generic(t, &bg)) {
        if (v->kind == VK_U64) {
          return 0;
        }
        break;
      }
      const char *name = path_last(&t->path);
      const LangItem *it = find_item_any(vm, name);
      if (it == NULL) {
        vm_error(vm, "E0100", span, "undefined type '%s'", name);
        return -1;
      }
      if (it->kind == LANG_ITEM_STRUCT && v->kind == VK_STRUCT &&
          v->as.st.decl == it) {
        return 0;
      }
      if (it->kind == LANG_ITEM_ENUM && v->kind == VK_ENUM &&
          v->as.en.decl == it) {
        return 0;
      }
      break;
    }
    default:
      vm_error(vm, "E0001", span, "unsupported type in this VM");
      return -1;
  }
  char tb[128];
  lang_type_format(raw_t, tb, sizeof(tb));
  vm_error(vm, "E0200", span, "type mismatch: expected %s, found %s", tb,
           vkind_name(v->kind));
  return -1;
}

/* Coerce a value to a runtime kind (used when no static type is available). */
static int coerce_to_kind(LangVm *vm, Value *v, VKind k, LangSpan span) {
  if (v->kind == k) {
    return 0;
  }
  if (v->kind == VK_INT_ANY) {
    if (vk_is_signed_int(k)) {
      int64_t sv = (int64_t)v->as.u;
      if (!signed_range_ok(k, sv)) {
        vm_error(vm, "E0001", span, "integer literal out of range for %s",
                 vkind_name(k));
        return -1;
      }
      v->kind = k;
      v->as.u = (uint64_t)sv;
      return 0;
    }
    if (vk_is_unsigned_int(k)) {
      int64_t sv = (int64_t)v->as.u;
      if (sv < 0 || !unsigned_range_ok(k, (uint64_t)sv)) {
        vm_error(vm, "E0001", span, "integer literal out of range for %s",
                 vkind_name(k));
        return -1;
      }
      v->kind = k;
      v->as.u = (uint64_t)sv;
      return 0;
    }
  }
  if ((v->kind == VK_F32 || v->kind == VK_F64) &&
      (k == VK_F32 || k == VK_F64)) {
    if (k == VK_F32) {
      v->as.f = (double)(float)v->as.f;
    }
    v->kind = k;
    return 0;
  }
  vm_error(vm, "E0200", span, "type mismatch: expected %s, found %s",
           vkind_name(k), vkind_name(v->kind));
  return -1;
}

/* ------------------------------------------------------------------ */
/* Strings and output                                                  */
/* ------------------------------------------------------------------ */

static int concat_strings(LangVm *vm, const char *a, size_t alen,
                          const char *b, size_t blen, Value *out) {
  if (alen > SIZE_MAX - blen) {
    vm_oom(vm);
    return -1;
  }
  size_t total = alen + blen;
  char *p = (char *)vm_alloc(vm, total + 1u);
  if (p == NULL) {
    return -1;
  }
  if (alen > 0) {
    memcpy(p, a, alen);
  }
  if (blen > 0) {
    memcpy(p + alen, b, blen);
  }
  p[total] = '\0';
  memset(out, 0, sizeof(*out));
  out->kind = VK_STR;
  out->as.str.data = p;
  out->as.str.len = total;
  return 0;
}

static int vm_write(LangVm *vm, const char *data, size_t len, int to_err) {
  if (len == 0) {
    return 0;
  }
  if (to_err) {
    if (vm->capture_err) {
      vm_err_append(vm, data, len);
      return 0;
    }
    if (fwrite(data, 1, len, vm->err) != len) {
      return -1;
    }
    fflush(vm->err);
    return 0;
  }
  if (vm->capture) {
    if (vm->cap_len > SIZE_MAX - len - 1u) {
      vm_oom(vm);
      return -1;
    }
    size_t need = vm->cap_len + len + 1u;
    if (need > vm->cap_cap) {
      size_t nc = vm->cap_cap == 0 ? 64u : vm->cap_cap;
      while (nc < need) {
        if (nc > SIZE_MAX / 2u) {
          nc = need;
          break;
        }
        nc *= 2u;
      }
      char *grown = (char *)realloc(vm->cap_buf, nc);
      if (grown == NULL) {
        vm_oom(vm);
        return -1;
      }
      vm->cap_buf = grown;
      vm->cap_cap = nc;
    }
    memcpy(vm->cap_buf + vm->cap_len, data, len);
    vm->cap_len += len;
    vm->cap_buf[vm->cap_len] = '\0';
    return 0;
  }
  if (fwrite(data, 1, len, vm->out) != len) {
    return -1;
  }
  return 0;
}

static int vm_printf_stdout(LangVm *vm, const char *s) {
  return vm_write(vm, s, strlen(s), 0);
}

/* ------------------------------------------------------------------ */
/* Types of expressions / values                                       */
/* ------------------------------------------------------------------ */

static int str_eq(const char *a, const char *b) {
  if (a == NULL || b == NULL) {
    return 0;
  }
  return strcmp(a, b) == 0;
}

static int find_struct_field(const LangItem *decl, const char *name,
                             size_t *out_idx) {
  if (decl == NULL || decl->kind != LANG_ITEM_STRUCT) {
    return 0;
  }
  for (size_t i = 0; i < decl->as.struct_decl.n_fields; i++) {
    if (str_eq(decl->as.struct_decl.fields[i].name, name)) {
      *out_idx = i;
      return 1;
    }
  }
  return 0;
}

static int find_enum_variant(const LangItem *decl, const char *name,
                             int *out_tag) {
  if (decl == NULL || decl->kind != LANG_ITEM_ENUM) {
    return 0;
  }
  for (size_t i = 0; i < decl->as.enum_decl.n_variants; i++) {
    if (str_eq(decl->as.enum_decl.variants[i].name, name)) {
      *out_tag = (int)i;
      return 1;
    }
  }
  return 0;
}

static const LangType *static_target_type(LangVm *vm, const LangExpr *e) {
  if (e == NULL) {
    return NULL;
  }
  if (e->kind == LANG_EXPR_UNARY &&
      e->as.unary.op == LANG_UN_DEREF) {
    const LangType *ot = static_target_type(vm, e->as.unary.operand);
    ot = resolve_type(vm, ot);
    if (vm_is_box_type(vm, ot)) {
      return ot->generic_args[0];
    }
    if (vm_type_is_ptr(ot)) {
      return ot->generic_args[0];
    }
    if (vm_type_is_ptr(e->type)) {
      return e->type->generic_args[0];
    }
    return e->type;
  }
  if (e->kind == LANG_EXPR_IDENT) {
    Binding *b = lookup_binding(vm, e->as.ident.name);
    return b != NULL ? b->decl_type : NULL;
  }
  if (e->kind == LANG_EXPR_INDEX) {
    const LangType *bt = static_target_type(vm, e->as.index.base);
    if (bt == NULL) {
      return NULL;
    }
    bt = resolve_type(vm, bt);
    if (bt != NULL && bt->kind == LANG_TYPE_ARRAY) {
      return bt->elem;
    }
    return NULL;
  }
  if (e->kind == LANG_EXPR_FIELD) {
    const LangType *bt = static_target_type(vm, e->as.field.base);
    if (bt == NULL) {
      return NULL;
    }
    bt = resolve_type(vm, bt);
    if (bt != NULL && bt->kind == LANG_TYPE_NAMED) {
      const LangItem *it = find_item_any(vm, path_last(&bt->path));
      if (it != NULL && it->kind == LANG_ITEM_STRUCT) {
        size_t idx = 0;
        if (find_struct_field(it, e->as.field.field, &idx)) {
          return it->as.struct_decl.fields[idx].type;
        }
      }
    }
    return NULL;
  }
  return NULL;
}

/* Resolve a static return/local type to a canonical Option/Result enum item
 * and shape. Returns 1 on success. */
static int vm_try_type_info(LangVm *vm, const LangType *raw_t,
                            LangTryShape *shape, const LangItem **item) {
  if (shape != NULL) {
    shape->kind = LANG_TRY_ENUM_NONE;
    shape->ok_variant = -1;
    shape->err_variant = -1;
  }
  if (item != NULL) {
    *item = NULL;
  }
  const LangType *t = resolve_type(vm, raw_t);
  if (t == NULL || t->kind != LANG_TYPE_NAMED || t->path.count == 0) {
    return 0;
  }
  const LangItem *it = lang_module_find_enum(vm->mod, &t->path);
  if (it == NULL) {
    it = find_item_any(vm, path_last(&t->path));
  }
  LangTryShape sh;
  if (lang_enum_try_shape(it, &sh) == LANG_TRY_ENUM_NONE) {
    return 0;
  }
  if (shape != NULL) {
    *shape = sh;
  }
  if (item != NULL) {
    *item = it;
  }
  return 1;
}

static int vm_types_equal(LangVm *vm, const LangType *raw_a,
                          const LangType *raw_b) {
  const LangType *a = resolve_type(vm, raw_a);
  const LangType *b = resolve_type(vm, raw_b);
  if (a == NULL || b == NULL) {
    return a == b;
  }
  if (a->is_view != b->is_view || a->view_mut != b->view_mut ||
      a->kind != b->kind) {
    return 0;
  }
  if (a->kind == LANG_TYPE_NAMED) {
    const char *pa = path_last(&a->path);
    const char *pb = path_last(&b->path);
    return pa != NULL && pb != NULL && strcmp(pa, pb) == 0 &&
           a->n_generic_args == b->n_generic_args;
  }
  if (a->kind == LANG_TYPE_ARRAY) {
    return a->array_len == b->array_len &&
           vm_types_equal(vm, a->elem, b->elem);
  }
  if (a->kind == LANG_TYPE_FN) {
    if (a->n_param_types != b->n_param_types) {
      return 0;
    }
    for (size_t i = 0; i < a->n_param_types; i++) {
      if (!vm_types_equal(vm, a->param_types[i], b->param_types[i])) {
        return 0;
      }
    }
    return vm_types_equal(vm, a->return_type, b->return_type);
  }
  return 1;
}

static const LangItem *vm_find_from_method(LangVm *vm, const LangType *src,
                                           const LangType *dst) {
  if (vm == NULL || vm->mod == NULL) {
    return NULL;
  }
  for (size_t i = 0; i < vm->mod->n_items; i++) {
    const LangItem *it = vm->mod->items[i];
    if (it == NULL || it->kind != LANG_ITEM_IMPL || it->name == NULL ||
        strcmp(it->name, "From") != 0 || it->n_generics > 0) {
      continue;
    }
    if (!vm_types_equal(vm, it->as.methods.for_type, dst)) {
      continue;
    }
    for (size_t j = 0; j < it->as.methods.n_methods; j++) {
      const LangItem *m = it->as.methods.methods[j];
      if (m == NULL || m->kind != LANG_ITEM_FN || m->name == NULL ||
          strcmp(m->name, "from") != 0 || m->as.fn.n_params != 1 ||
          m->as.fn.body == NULL) {
        continue;
      }
      if (vm_types_equal(vm, m->as.fn.params[0].type, src) &&
          vm_types_equal(vm, m->as.fn.return_type, dst)) {
        return m;
      }
    }
  }
  return NULL;
}

static const LangItem *vm_find_drop_for_type(LangVm *vm,
                                             const LangType *raw_t) {
  if (vm == NULL || vm->mod == NULL) {
    return NULL;
  }
  for (size_t i = 0; i < vm->mod->n_items; i++) {
    const LangItem *it = vm->mod->items[i];
    if (it == NULL || it->kind != LANG_ITEM_DROP) {
      continue;
    }
    if (vm_types_equal(vm, it->as.drop_decl.type, raw_t)) {
      return it;
    }
  }
  return NULL;
}

/* ------------------------------------------------------------------ */
/* Integer arithmetic                                                  */
/* ------------------------------------------------------------------ */

static int checked_binary_int(LangVm *vm, LangBinaryOp op, VKind k,
                              Value a, Value b, LangSpan span, Value *out) {
  if (vk_is_signed_int(k) && k != VK_INT_ANY) {
    int64_t x = (int64_t)a.as.u;
    int64_t y = (int64_t)b.as.u;
    int64_t r = 0;
    switch (op) {
      case LANG_BIN_ADD:
        if (__builtin_add_overflow(x, y, &r) || !signed_range_ok(k, r)) {
          vm_trap(vm, "R0002", "overflow", span);
          return -1;
        }
        break;
      case LANG_BIN_SUB:
        if (__builtin_sub_overflow(x, y, &r) || !signed_range_ok(k, r)) {
          vm_trap(vm, "R0002", "overflow", span);
          return -1;
        }
        break;
      case LANG_BIN_MUL:
        if (__builtin_mul_overflow(x, y, &r) || !signed_range_ok(k, r)) {
          vm_trap(vm, "R0002", "overflow", span);
          return -1;
        }
        break;
      case LANG_BIN_DIV:
        if (y == 0) {
          vm_trap(vm, "R0003", "divide by zero", span);
          return -1;
        }
        if (x == int_min_of(k) && y == -1) {
          vm_trap(vm, "R0002", "overflow", span);
          return -1;
        }
        r = x / y;
        if (!signed_range_ok(k, r)) {
          vm_trap(vm, "R0002", "overflow", span);
          return -1;
        }
        break;
      case LANG_BIN_MOD:
        if (y == 0) {
          vm_trap(vm, "R0003", "divide by zero", span);
          return -1;
        }
        if (x == int_min_of(k) && y == -1) {
          vm_trap(vm, "R0002", "overflow", span);
          return -1;
        }
        r = x % y;
        break;
      default:
        vm_error(vm, "E0001", span, "unsupported integer operator");
        return -1;
    }
    *out = int_signed_value(k, r);
    return 0;
  }
  if (vk_is_unsigned_int(k)) {
    uint64_t x = a.as.u;
    uint64_t y = b.as.u;
    uint64_t r = 0;
    switch (op) {
      case LANG_BIN_ADD:
        if (__builtin_add_overflow(x, y, &r) || !unsigned_range_ok(k, r)) {
          vm_trap(vm, "R0002", "overflow", span);
          return -1;
        }
        break;
      case LANG_BIN_SUB:
        if (x < y) {
          vm_trap(vm, "R0002", "overflow", span);
          return -1;
        }
        r = x - y;
        if (!unsigned_range_ok(k, r)) {
          vm_trap(vm, "R0002", "overflow", span);
          return -1;
        }
        break;
      case LANG_BIN_MUL:
        if (__builtin_mul_overflow(x, y, &r) || !unsigned_range_ok(k, r)) {
          vm_trap(vm, "R0002", "overflow", span);
          return -1;
        }
        break;
      case LANG_BIN_DIV:
        if (y == 0) {
          vm_trap(vm, "R0003", "divide by zero", span);
          return -1;
        }
        r = x / y;
        break;
      case LANG_BIN_MOD:
        if (y == 0) {
          vm_trap(vm, "R0003", "divide by zero", span);
          return -1;
        }
        r = x % y;
        break;
      default:
        vm_error(vm, "E0001", span, "unsupported integer operator");
        return -1;
    }
    *out = int_unsigned_value(k, r & width_mask(k));
    return 0;
  }
  vm_error(vm, "E0001", span, "unsupported integer type");
  return -1;
}

/* ------------------------------------------------------------------ */
/* Builtins                                                            */
/* ------------------------------------------------------------------ */
/* ------------------------------------------------------------------ */
/* Interpolation format specifiers (mirrors sema helper functions)     */
/* ------------------------------------------------------------------ */

typedef struct VmFmtSpec {
  int align; /* 0 default, 1 '<', 2 '>', 3 '^' */
  int zero;
  int width;
  int prec;
  char conv;
} VmFmtSpec;

static int vm_parse_fmt_spec(const char *sp, size_t n, VmFmtSpec *out) {
  memset(out, 0, sizeof(*out));
  out->prec = -1;
  size_t i = 0;
  if (n == 0) {
    return 0;
  }
  if (sp[i] == '<' || sp[i] == '>' || sp[i] == '^') {
    out->align = sp[i] == '<' ? 1 : (sp[i] == '>' ? 2 : 3);
    i++;
  }
  if (i < n && sp[i] == '0') {
    out->zero = 1;
    i++;
  }
  while (i < n && sp[i] >= '0' && sp[i] <= '9') {
    out->width = out->width * 10 + (sp[i] - '0');
    if (out->width > 256) {
      return 0;
    }
    i++;
  }
  if (i < n && sp[i] == '.') {
    i++;
    int digits = 0, p = 0;
    while (i < n && sp[i] >= '0' && sp[i] <= '9') {
      p = p * 10 + (sp[i] - '0');
      if (p > 64) {
        return 0;
      }
      digits++;
      i++;
    }
    if (digits == 0) {
      return 0;
    }
    out->prec = p;
  }
  if (i < n) {
    char c = sp[i++];
    if (c != 'd' && c != 'x' && c != 'X' && c != 'b' && c != 'o' &&
        c != 'f') {
      return 0;
    }
    out->conv = c;
  }
  if (i != n) {
    return 0;
  }
  if (out->zero && out->align != 0) {
    return 0;
  }
  return 1;
}

typedef struct VmBuf {
  char *data;
  size_t len;
  size_t cap;
} VmBuf;

static void vb_putn(VmBuf *b, const char *s, size_t n) {
  if (b->len + n + 1u > b->cap) {
    size_t want = b->cap == 0 ? 64u : b->cap * 2u;
    while (want < b->len + n + 1u) {
      want *= 2u;
    }
    char *grown = (char *)realloc(b->data, want);
    if (grown == NULL) {
      return;
    }
    b->data = grown;
    b->cap = want;
  }
  memcpy(b->data + b->len, s, n);
  b->len += n;
  b->data[b->len] = '\0';
}
static void vb_puts(VmBuf *b, const char *s) {
  vb_putn(b, s, strlen(s));
}
static void vb_putc(VmBuf *b, char c) { vb_putn(b, &c, 1u); }
static void vb_repeat(VmBuf *b, char c, int n) {
  for (int i = 0; i < n; i++) {
    vb_putc(b, c);
  }
}

static const char *vm_radix_digit(unsigned d, int upper) {
  static const char *lower = "0123456789abcdef";
  static const char *upperd = "0123456789ABCDEF";
  return (upper ? upperd : lower) + (d % 16u);
}

static void vb_u64_radix(VmBuf *b, uint64_t x, uint64_t base, int upper,
                         int prec) {
  char rev[65];
  int n = 0;
  if (x == 0u) {
    rev[n++] = '0';
  } else {
    while (x > 0u && n < 64) {
      unsigned d = (unsigned)(x % base);
      rev[n++] = *vm_radix_digit(d, upper);
      x /= base;
    }
  }
  int total = n < prec ? prec : n;
  for (int i = n; i < total; i++) {
    vb_putc(b, '0');
  }
  for (int i = n - 1; i >= 0; i--) {
    vb_putc(b, rev[i]);
  }
}

static void vb_pad(VmBuf *b, VmBuf *body, int width, char fill, int align) {
  if ((int)body->len >= width) {
    vb_putn(b, body->data != NULL ? body->data : "", body->len);
    return;
  }
  int gap = width - (int)body->len;
  if (align == 1) {
    vb_putn(b, body->data != NULL ? body->data : "", body->len);
    vb_repeat(b, fill, gap);
  } else if (align == 3) {
    int left = gap / 2;
    vb_repeat(b, fill, left);
    vb_putn(b, body->data != NULL ? body->data : "", body->len);
    vb_repeat(b, fill, gap - left);
  } else {
    vb_repeat(b, fill, gap);
    vb_putn(b, body->data != NULL ? body->data : "", body->len);
  }
}

static int vm_fmt_is_finite(double x) {
  return x == x && x <= 1.7976931348623157e308 &&
         x >= -1.7976931348623157e308;
}

static void vm_fmt_frac_digits(VmBuf *b, double frac, int max_digits) {
  char digits[32];
  int nd = 0, keep = 0;
  double f = frac;
  for (int i = 0; i < max_digits && f > 0.0; i++) {
    f = f * 10.0;
    int d = (int)f;
    if (d < 0) {
      d = 0;
    }
    if (d > 9) {
      d = 9;
    }
    digits[nd++] = (char)('0' + d);
    if (d != 0) {
      keep = i + 1;
    }
    f = f - (double)d;
  }
  if (keep > nd) {
    keep = nd;
  }
  vb_putn(b, digits, (size_t)keep);
}

static void vm_fmt_sci_mag(VmBuf *b, double ax) {
  double m = ax;
  int exp = 0;
  while (m >= 10.0) {
    m = m / 10.0;
    exp++;
  }
  while (m < 1.0 && m > 0.0) {
    m = m * 10.0;
    exp--;
  }
  int64_t ip = (int64_t)m;
  vb_u64_radix(b, (uint64_t)ip, 10u, 0, 0);
  VmBuf frac = {0};
  vm_fmt_frac_digits(&frac, m - (double)ip, 9);
  if (frac.len > 0) {
    vb_putc(b, '.');
    vb_putn(b, frac.data, frac.len);
  }
  free(frac.data);
  vb_putc(b, 'e');
  if (exp < 0) {
    vb_putc(b, '-');
    vb_u64_radix(b, (uint64_t)(0 - exp), 10u, 0, 0);
  } else {
    vb_u64_radix(b, (uint64_t)exp, 10u, 0, 0);
  }
}

static void vm_fmt_f64_plain_mag(VmBuf *b, double ax) {
  if (ax >= 9000000000000000000.0 || (ax > 0.0 && ax < 0.000000001)) {
    vm_fmt_sci_mag(b, ax);
    return;
  }
  int64_t ip = (int64_t)ax;
  vb_u64_radix(b, (uint64_t)ip, 10u, 0, 0);
  VmBuf frac = {0};
  vm_fmt_frac_digits(&frac, ax - (double)ip, 9);
  if (frac.len == 0) {
    vb_puts(b, ".0");
  } else {
    vb_putc(b, '.');
    vb_putn(b, frac.data, frac.len);
  }
  free(frac.data);
}

static void vm_fmt_f64_fixed_mag(VmBuf *b, double ax, int d) {
  uint64_t scale = 1u;
  for (int i = 0; i < d; i++) {
    scale *= 10u;
  }
  double scaled = ax * (double)scale;
  if (scaled >= 9000000000000000000.0) {
    vm_fmt_f64_plain_mag(b, ax);
    return;
  }
  int64_t rounded = (int64_t)(scaled + 0.5);
  uint64_t total = (uint64_t)rounded;
  uint64_t ip = total / scale;
  uint64_t fp = total % scale;
  vb_u64_radix(b, ip, 10u, 0, 0);
  if (d > 0) {
    VmBuf frac = {0};
    vb_u64_radix(&frac, fp, 10u, 0, 0);
    int need = d - (int)frac.len;
    if (need < 0) {
      need = 0;
    }
    vb_putc(b, '.');
    vb_repeat(b, '0', need);
    vb_putn(b, frac.data, frac.len);
    free(frac.data);
  }
}

static int vm_format_spec_value(LangVm *vm, const Value *v,
                                const VmFmtSpec *spec, const char *spec_src,
                                size_t spec_len, LangSpan span, Value *out) {
  (void)spec_src;
  (void)spec_len;
  VmBuf result = {0};
  if (v->kind == VK_STR) {
    if (spec->conv != 0) {
      vm_error(vm, "E0200", span,
               "format type '%c' cannot be applied to str", spec->conv);
      free(result.data);
      return -1;
    }
    if (spec->prec >= 0) {
      vm_error(vm, "E0001", span,
               "precision is not supported for str interpolation");
      free(result.data);
      return -1;
    }
    if (spec->zero) {
      vm_error(vm, "E0001", span, "zero padding requires a number");
      free(result.data);
      return -1;
    }
    VmBuf body = {0};
    vb_putn(&body, v->as.str.data, v->as.str.len);
    vb_pad(&result, &body, spec->width, ' ', spec->align);
    free(body.data);
  } else if (v->kind == VK_BOOL) {
    if (spec->conv != 0 || spec->prec >= 0 || spec->zero) {
      vm_error(vm, "E0200", span,
               "bool interpolation only supports alignment and width");
      free(result.data);
      return -1;
    }
    VmBuf body = {0};
    vb_puts(&body, v->as.b ? "true" : "false");
    vb_pad(&result, &body, spec->width, ' ', spec->align);
    free(body.data);
  } else if (vk_is_int(v->kind)) {
    if (spec->conv == 'f') {
      vm_error(vm, "E0200", span,
               "format type 'f' requires f64, found %s", vkind_name(v->kind));
      free(result.data);
      return -1;
    }
    int is_signed = vk_is_signed_int(v->kind);
    uint64_t base = 10u;
    int upper = 0;
    if (spec->conv == 'x') {
      base = 16u;
    } else if (spec->conv == 'X') {
      base = 16u;
      upper = 1;
    } else if (spec->conv == 'b') {
      base = 2u;
    } else if (spec->conv == 'o') {
      base = 8u;
    }
    int prec = spec->prec < 0 ? 0 : spec->prec;
    VmBuf body = {0};
    if (is_signed) {
      int64_t x = (int64_t)v->as.u;
      int neg = x < 0;
      uint64_t mag;
      if (neg) {
        if (x == INT64_MIN) {
          mag = 9223372036854775808ULL;
        } else {
          mag = (uint64_t)(-x);
        }
      } else {
        mag = (uint64_t)x;
      }
      VmBuf digits = {0};
      vb_u64_radix(&digits, mag, base, upper, prec);
      if (spec->zero && spec->align == 0) {
        int total = (int)digits.len + neg;
        if (neg) {
          vb_putc(&body, '-');
        }
        if (spec->width > total) {
          vb_repeat(&body, '0', spec->width - total);
        }
        vb_putn(&body, digits.data, digits.len);
      } else {
        if (neg) {
          vb_putc(&body, '-');
        }
        vb_putn(&body, digits.data, digits.len);
        VmBuf padded = {0};
        vb_pad(&padded, &body, spec->width, ' ', spec->align);
        free(body.data);
        body = padded;
      }
      free(digits.data);
    } else {
      VmBuf digits = {0};
      vb_u64_radix(&digits, v->as.u, base, upper, prec);
      if (spec->zero && spec->align == 0) {
        vb_pad(&body, &digits, spec->width, '0', 2);
      } else {
        vb_pad(&body, &digits, spec->width, ' ', spec->align);
      }
      free(digits.data);
    }
    vb_putn(&result, body.data != NULL ? body.data : "", body.len);
    free(body.data);
  } else if (v->kind == VK_F64) {
    if (spec->conv != 0 && spec->conv != 'f') {
      vm_error(vm, "E0200", span,
               "format type '%c' cannot be applied to f64", spec->conv);
      free(result.data);
      return -1;
    }
    int prec = spec->prec;
    if (spec->conv == 'f' && prec < 0) {
      prec = 6;
    }
    if (prec > 9) {
      vm_error(vm, "E0001", span,
               "f64 precision exceeds the supported maximum of 9");
      free(result.data);
      return -1;
    }
    double x = v->as.f;
    const char *sign = "";
    VmBuf mag = {0};
    if (x != x) {
      vb_puts(&mag, "nan");
    } else if (!vm_fmt_is_finite(x)) {
      if (x < 0.0) {
        sign = "-";
      }
      vb_puts(&mag, "inf");
    } else {
      double ax = x;
      if (x < 0.0) {
        sign = "-";
        ax = 0.0 - x;
      }
      if (prec >= 0) {
        vm_fmt_f64_fixed_mag(&mag, ax, prec);
      } else {
        vm_fmt_f64_plain_mag(&mag, ax);
      }
    }
    VmBuf body = {0};
    if (spec->zero && spec->align == 0) {
      vb_puts(&body, sign);
      int total = (int)mag.len + (int)strlen(sign);
      if (spec->width > total) {
        vb_repeat(&body, '0', spec->width - total);
      }
      vb_putn(&body, mag.data != NULL ? mag.data : "", mag.len);
      vb_putn(&result, body.data, body.len);
    } else {
      vb_puts(&body, sign);
      vb_putn(&body, mag.data != NULL ? mag.data : "", mag.len);
      vb_pad(&result, &body, spec->width, ' ', spec->align);
    }
    free(body.data);
    free(mag.data);
  } else {
    vm_error(vm, "E0200", span,
             "cannot interpolate a value of type '%s'; expected str, bool, "
             "an integer or f64",
             vkind_name(v->kind));
    free(result.data);
    return -1;
  }
  int rc = concat_strings(vm, result.data != NULL ? result.data : "",
                          result.len, "", 0, out);
  free(result.data);
  return rc;
}


typedef enum Builtin {
  BI_NONE = -1,
  BI_PRINT_STR = 0,
  BI_PRINT_I32,
  BI_PRINT_I64,
  BI_PRINT_U32,
  BI_PRINT_U64,
  BI_PRINT_BOOL,
  BI_PRINT_NL,
  BI_EPRINT_STR,
  BI_EPRINT_NL,
  BI_ASSERT,
  BI_STR_LEN,
  BI_STR_CONCAT,
  BI_INTERP_TO_STR,
  BI_OS_ARGS_COUNT,
  BI_OS_ARG,
  BI_OS_ENV,
  BI_OS_ENV_EXISTS,
  BI_OS_EXIT,
  BI_OS_CWD,
  BI_OS_CHDIR,
  BI_OS_FILE_EXISTS,
  BI_OS_FILE_READ,
  BI_OS_FILE_WRITE,
  BI_OS_FILE_REMOVE,
  BI_OS_WALL_TIME_SECS,
  BI_OS_WALL_TIME_NS
} Builtin;

static Builtin builtin_id(const char *name) {
  if (name == NULL) {
    return BI_NONE;
  }
  if (strcmp(name, "print_str") == 0) {
    return BI_PRINT_STR;
  }
  if (strcmp(name, "print_i32") == 0) {
    return BI_PRINT_I32;
  }
  if (strcmp(name, "print_i64") == 0) {
    return BI_PRINT_I64;
  }
  if (strcmp(name, "print_u32") == 0) {
    return BI_PRINT_U32;
  }
  if (strcmp(name, "print_u64") == 0) {
    return BI_PRINT_U64;
  }
  if (strcmp(name, "print_bool") == 0) {
    return BI_PRINT_BOOL;
  }
  if (strcmp(name, "print_nl") == 0) {
    return BI_PRINT_NL;
  }
  if (strcmp(name, "eprint_str") == 0) {
    return BI_EPRINT_STR;
  }
  if (strcmp(name, "eprint_nl") == 0) {
    return BI_EPRINT_NL;
  }
  if (strcmp(name, "assert") == 0) {
    return BI_ASSERT;
  }
  if (strcmp(name, "str_len") == 0) {
    return BI_STR_LEN;
  }
  if (strcmp(name, "str_concat") == 0) {
    return BI_STR_CONCAT;
  }
  if (strcmp(name, LANG_INTERP_TO_STR) == 0) {
    return BI_INTERP_TO_STR;
  }
  if (strcmp(name, "os_args_count") == 0) {
    return BI_OS_ARGS_COUNT;
  }
  if (strcmp(name, "os_arg") == 0) {
    return BI_OS_ARG;
  }
  if (strcmp(name, "os_env") == 0) {
    return BI_OS_ENV;
  }
  if (strcmp(name, "os_env_exists") == 0) {
    return BI_OS_ENV_EXISTS;
  }
  if (strcmp(name, "os_exit") == 0) {
    return BI_OS_EXIT;
  }
  if (strcmp(name, "os_cwd") == 0) {
    return BI_OS_CWD;
  }
  if (strcmp(name, "os_chdir") == 0) {
    return BI_OS_CHDIR;
  }
  if (strcmp(name, "os_file_exists") == 0) {
    return BI_OS_FILE_EXISTS;
  }
  if (strcmp(name, "os_file_read") == 0) {
    return BI_OS_FILE_READ;
  }
  if (strcmp(name, "os_file_write") == 0) {
    return BI_OS_FILE_WRITE;
  }
  if (strcmp(name, "os_file_remove") == 0) {
    return BI_OS_FILE_REMOVE;
  }
  if (strcmp(name, "os_wall_time_secs") == 0) {
    return BI_OS_WALL_TIME_SECS;
  }
  if (strcmp(name, "os_wall_time_ns") == 0) {
    return BI_OS_WALL_TIME_NS;
  }
  return BI_NONE;
}

static int print_integer(LangVm *vm, Builtin bi, const Value *v,
                         LangSpan span) {
  if (!vk_is_int(v->kind)) {
    vm_error(vm, "E0200", span, "%s expects an integer, found %s",
             bi == BI_PRINT_I32   ? "print_i32"
             : bi == BI_PRINT_I64 ? "print_i64"
             : bi == BI_PRINT_U32 ? "print_u32"
                                  : "print_u64",
             vkind_name(v->kind));
    return -1;
  }
  int is_signed_print = (bi == BI_PRINT_I32 || bi == BI_PRINT_I64 ||
                         bi == BI_PRINT_U32 || bi == BI_PRINT_U64);
  (void)is_signed_print;
  char buf[64];
  int n = 0;
  if (bi == BI_PRINT_I32 || bi == BI_PRINT_I64) {
    if (vk_is_unsigned_int(v->kind)) {
      n = snprintf(buf, sizeof(buf), "%" PRIu64, v->as.u);
    } else {
      n = snprintf(buf, sizeof(buf), "%" PRId64, (int64_t)v->as.u);
    }
  } else {
    uint64_t uv = v->as.u;
    if (vk_is_signed_int(v->kind)) {
      uv = (uint64_t)v->as.u;
    }
    if (bi == BI_PRINT_U32) {
      uv &= 0xFFFFFFFFULL;
    }
    n = snprintf(buf, sizeof(buf), "%" PRIu64, uv);
  }
  if (n < 0) {
    return -1;
  }
  size_t len = (size_t)n < sizeof(buf) ? (size_t)n : sizeof(buf) - 1u;
  return vm_write(vm, buf, len, 0);
}

static int eval_builtin(LangVm *vm, Builtin bi, const LangExpr *call,
                        const Value *args, size_t nargs, Value *out) {
  LangSpan span = call->span;
  switch (bi) {
    case BI_PRINT_STR:
    case BI_EPRINT_STR: {
      if (nargs != 1) {
        vm_error(vm, "E0201", span, "expected 1 argument, got %zu", nargs);
        return -1;
      }
      if (args[0].kind != VK_STR) {
        vm_error(vm, "E0200", span, "expected str, found %s",
                 vkind_name(args[0].kind));
        return -1;
      }
      int to_err = bi == BI_EPRINT_STR ? 1 : 0;
      if (vm_write(vm, args[0].as.str.data, args[0].as.str.len, to_err) != 0) {
        return -1;
      }
      *out = unit_value();
      return 0;
    }
    case BI_PRINT_I32:
    case BI_PRINT_I64:
    case BI_PRINT_U32:
    case BI_PRINT_U64: {
      if (nargs != 1) {
        vm_error(vm, "E0201", span, "expected 1 argument, got %zu", nargs);
        return -1;
      }
      if (print_integer(vm, bi, &args[0], span) != 0) {
        return -1;
      }
      *out = unit_value();
      return 0;
    }
    case BI_PRINT_BOOL: {
      if (nargs != 1) {
        vm_error(vm, "E0201", span, "expected 1 argument, got %zu", nargs);
        return -1;
      }
      if (args[0].kind != VK_BOOL) {
        vm_error(vm, "E0200", span, "expected bool, found %s",
                 vkind_name(args[0].kind));
        return -1;
      }
      if (vm_printf_stdout(vm, args[0].as.b ? "true" : "false") != 0) {
        return -1;
      }
      *out = unit_value();
      return 0;
    }
    case BI_PRINT_NL:
    case BI_EPRINT_NL: {
      if (nargs != 0) {
        vm_error(vm, "E0201", span, "expected 0 arguments, got %zu", nargs);
        return -1;
      }
      if (vm_write(vm, "\n", 1, bi == BI_EPRINT_NL ? 1 : 0) != 0) {
        return -1;
      }
      *out = unit_value();
      return 0;
    }
    case BI_ASSERT: {
      if (nargs != 1) {
        vm_error(vm, "E0201", span, "expected 1 argument, got %zu", nargs);
        return -1;
      }
      if (args[0].kind != VK_BOOL) {
        vm_error(vm, "E0200", span, "expected bool, found %s",
                 vkind_name(args[0].kind));
        return -1;
      }
      if (!args[0].as.b) {
        vm_error(vm, "E0001", span, "assertion failed");
        return -1;
      }
      *out = unit_value();
      return 0;
    }
    case BI_STR_LEN: {
      if (nargs != 1) {
        vm_error(vm, "E0201", span, "expected 1 argument, got %zu", nargs);
        return -1;
      }
      if (args[0].kind != VK_STR) {
        vm_error(vm, "E0200", span, "expected str, found %s",
                 vkind_name(args[0].kind));
        return -1;
      }
      *out = int_unsigned_value(VK_USIZE, (uint64_t)args[0].as.str.len);
      return 0;
    }
    case BI_STR_CONCAT: {
      if (nargs != 2) {
        vm_error(vm, "E0201", span, "expected 2 arguments, got %zu", nargs);
        return -1;
      }
      if (args[0].kind != VK_STR || args[1].kind != VK_STR) {
        vm_error(vm, "E0200", span, "expected str, found %s",
                 args[0].kind != VK_STR ? vkind_name(args[0].kind)
                                        : vkind_name(args[1].kind));
        return -1;
      }
      if (concat_strings(vm, args[0].as.str.data, args[0].as.str.len,
                         args[1].as.str.data, args[1].as.str.len,
                         out) != 0) {
        return -1;
      }
      return 0;
    }
    case BI_INTERP_TO_STR: {
      if (nargs != 1 && nargs != 2) {
        vm_error(vm, "E0201", span, "expected 1 argument, got %zu", nargs);
        return -1;
      }
      const Value *v = &args[0];
      VmFmtSpec spec;
      memset(&spec, 0, sizeof(spec));
      spec.prec = -1;
      const char *spec_src = NULL;
      size_t spec_len = 0;
      if (nargs == 2) {
        if (args[1].kind != VK_STR) {
          vm_error(vm, "E0001", span,
                   "invalid interpolation format specifier");
          return -1;
        }
        spec_src = args[1].as.str.data;
        spec_len = args[1].as.str.len;
        if (!vm_parse_fmt_spec(spec_src, spec_len, &spec)) {
          vm_error(vm, "E0001", span,
                   "invalid format specifier '%.*s'; expected "
                   "[<|>|^][0][width][.precision][d|x|X|b|o|f]",
                   (int)spec_len, spec_src);
          return -1;
        }
        return vm_format_spec_value(vm, v, &spec, spec_src, spec_len, span,
                                    out);
      }
      if (v->kind == VK_STR) {
        *out = *v;
        return 0;
      }
      if (v->kind == VK_F64) {
        VmBuf mag = {0};
        const char *sign = "";
        double x = v->as.f;
        if (x != x) {
          vb_puts(&mag, "nan");
        } else if (!vm_fmt_is_finite(x)) {
          if (x < 0.0) {
            sign = "-";
          }
          vb_puts(&mag, "inf");
        } else {
          double ax = x;
          if (x < 0.0) {
            sign = "-";
            ax = 0.0 - x;
          }
          vm_fmt_f64_plain_mag(&mag, ax);
        }
        VmBuf body = {0};
        vb_puts(&body, sign);
        vb_putn(&body, mag.data != NULL ? mag.data : "", mag.len);
        int rc = concat_strings(vm, body.data != NULL ? body.data : "",
                                body.len, "", 0, out);
        free(body.data);
        free(mag.data);
        return rc;
      }
      char buf[32];
      int n = 0;
      if (v->kind == VK_BOOL) {
        n = snprintf(buf, sizeof(buf), "%s", v->as.b ? "true" : "false");
      } else if (vk_is_unsigned_int(v->kind)) {
        n = snprintf(buf, sizeof(buf), "%" PRIu64, v->as.u);
      } else if (vk_is_signed_int(v->kind)) {
        n = snprintf(buf, sizeof(buf), "%" PRId64, (int64_t)v->as.u);
      } else {
        vm_error(vm, "E0200", span,
                 "cannot interpolate a value of type '%s'; expected str, "
                 "bool, an integer or f64",
                 vkind_name(v->kind));
        return -1;
      }
      if (n < 0) {
        return -1;
      }
      /* Concatenating with "" copies the digits into VM-owned storage. */
      return concat_strings(vm, buf, (size_t)n, "", 0, out);
    }
    case BI_OS_ARGS_COUNT: {
      if (nargs != 0) { vm_error(vm, "E0201", span, "expected 0 arguments"); return -1; }
      *out = int_from_bits(VK_I32, (uint64_t)(uint32_t)vm->prog_argc);
      return 0;
    }
    case BI_OS_ARG: {
      if (nargs != 1 || !vk_is_int(args[0].kind)) {
        vm_error(vm, "E0200", span, "os_arg expects an integer");
        return -1;
      }
      int64_t idx = vk_is_signed_int(args[0].kind) ? (int64_t)args[0].as.u
                                                   : (int64_t)args[0].as.u;
      const char *s = "";
      size_t len = 0;
      if (idx >= 0 && idx < (int64_t)vm->prog_argc && vm->prog_argv != NULL) {
        s = vm->prog_argv[idx];
        len = strlen(s);
      }
      char *p = (char *)vm_alloc(vm, len + 1u);
      if (p == NULL) return -1;
      memcpy(p, s, len);
      p[len] = '\0';
      memset(out, 0, sizeof(*out));
      out->kind = VK_STR;
      out->as.str.data = p;
      out->as.str.len = len;
      return 0;
    }
    case BI_OS_ENV:
    case BI_OS_ENV_EXISTS: {
      if (nargs != 1 || args[0].kind != VK_STR) {
        vm_error(vm, "E0200", span, "os_env expects a str");
        return -1;
      }
      size_t nlen = args[0].as.str.len;
      char *name = (char *)vm_alloc(vm, nlen + 1u);
      if (name == NULL) return -1;
      memcpy(name, args[0].as.str.data, nlen);
      name[nlen] = '\0';
      const char *v = getenv(name);
      if (bi == BI_OS_ENV_EXISTS) {
        *out = bool_value(v != NULL);
        return 0;
      }
      size_t len = v != NULL ? strlen(v) : 0u;
      char *p = (char *)vm_alloc(vm, len + 1u);
      if (p == NULL) return -1;
      if (len > 0u) memcpy(p, v, len);
      p[len] = '\0';
      memset(out, 0, sizeof(*out));
      out->kind = VK_STR;
      out->as.str.data = p;
      out->as.str.len = len;
      return 0;
    }
    case BI_OS_EXIT: {
      if (nargs != 1 || !vk_is_int(args[0].kind)) {
        vm_error(vm, "E0200", span, "os_exit expects an integer");
        return -1;
      }
      int code = (int)(args[0].as.u & 0xffu);
      vm->os_exit = 1;
      vm->os_exit_code = code;
      vm->aborted = 1;
      vm->result = 0;
      *out = unit_value();
      return -1;
    }
    case BI_OS_CWD: {
      if (nargs != 0) { vm_error(vm, "E0201", span, "expected 0 arguments"); return -1; }
      char buf[4096];
      if (getcwd(buf, sizeof(buf)) == NULL) {
        char *p = (char *)vm_alloc(vm, 1u);
        if (p == NULL) return -1;
        p[0] = '\0';
        memset(out, 0, sizeof(*out));
        out->kind = VK_STR;
        out->as.str.data = p;
        out->as.str.len = 0;
        return 0;
      }
      size_t len = strlen(buf);
      char *p = (char *)vm_alloc(vm, len + 1u);
      if (p == NULL) return -1;
      memcpy(p, buf, len + 1u);
      memset(out, 0, sizeof(*out));
      out->kind = VK_STR;
      out->as.str.data = p;
      out->as.str.len = len;
      return 0;
    }
    case BI_OS_CHDIR:
    case BI_OS_FILE_EXISTS:
    case BI_OS_FILE_READ:
    case BI_OS_FILE_REMOVE: {
      if (nargs != 1 || args[0].kind != VK_STR) {
        vm_error(vm, "E0200", span, "path argument must be str");
        return -1;
      }
      size_t nlen = args[0].as.str.len;
      char *path = (char *)vm_alloc(vm, nlen + 1u);
      if (path == NULL) return -1;
      memcpy(path, args[0].as.str.data, nlen);
      path[nlen] = '\0';
      if (bi == BI_OS_FILE_EXISTS) {
        *out = bool_value(access(path, F_OK) == 0);
        return 0;
      }
      if (bi == BI_OS_CHDIR) {
        if (chdir(path) == 0) {
          *out = int_from_bits(VK_I32, 0);
        } else {
          *out = int_from_bits(VK_I32, (uint64_t)(int64_t)(-errno));
        }
        return 0;
      }
      if (bi == BI_OS_FILE_REMOVE) {
        if (unlink(path) == 0) {
          *out = int_from_bits(VK_I32, 0);
        } else {
          *out = int_from_bits(VK_I32, (uint64_t)(int64_t)(-errno));
        }
        return 0;
      }
      FILE *f = fopen(path, "rb");
      char *data = NULL;
      size_t len = 0;
      if (f != NULL) {
        if (fseek(f, 0, SEEK_END) == 0) {
          long sz = ftell(f);
          if (sz >= 0 && fseek(f, 0, SEEK_SET) == 0) {
            size_t cap = (size_t)sz;
            if (cap > 65536u) cap = 65536u;
            data = (char *)vm_alloc(vm, cap + 1u);
            if (data == NULL) { fclose(f); return -1; }
            if (cap > 0u) len = fread(data, 1, cap, f);
          }
        }
        fclose(f);
      }
      if (data == NULL) {
        data = (char *)vm_alloc(vm, 1u);
        if (data == NULL) return -1;
      }
      data[len] = '\0';
      memset(out, 0, sizeof(*out));
      out->kind = VK_STR;
      out->as.str.data = data;
      out->as.str.len = len;
      return 0;
    }
    case BI_OS_FILE_WRITE: {
      if (nargs != 2 || args[0].kind != VK_STR || args[1].kind != VK_STR) {
        vm_error(vm, "E0200", span, "os_file_write expects str, str");
        return -1;
      }
      size_t nlen = args[0].as.str.len;
      char *path = (char *)vm_alloc(vm, nlen + 1u);
      if (path == NULL) return -1;
      memcpy(path, args[0].as.str.data, nlen);
      path[nlen] = '\0';
      FILE *f = fopen(path, "wb");
      if (f == NULL) {
        *out = int_from_bits(VK_I32, (uint64_t)(int64_t)(-errno));
        return 0;
      }
      size_t want = args[1].as.str.len;
      size_t got = want > 0u ? fwrite(args[1].as.str.data, 1, want, f) : 0u;
      int bad = ferror(f) != 0;
      if (fclose(f) != 0) bad = 1;
      if (bad && got == want) {
        *out = int_from_bits(VK_I32, (uint64_t)(int64_t)(-EIO));
      } else {
        *out = int_from_bits(VK_I32, (uint64_t)(uint32_t)got);
      }
      return 0;
    }
    case BI_OS_WALL_TIME_SECS:
    case BI_OS_WALL_TIME_NS: {
      if (nargs != 0) { vm_error(vm, "E0201", span, "expected 0 arguments"); return -1; }
      struct timespec ts;
      if (clock_gettime(CLOCK_REALTIME, &ts) != 0) {
        *out = int_from_bits(VK_I64, (uint64_t)(int64_t)(-errno));
        return 0;
      }
      int64_t v = (int64_t)ts.tv_sec;
      if (bi == BI_OS_WALL_TIME_NS) {
        v = v * 1000000000LL + (int64_t)ts.tv_nsec;
      }
      *out = int_from_bits(VK_I64, (uint64_t)v);
      return 0;
    }
    case BI_NONE:
      break;
  }
  vm_error(vm, "E0001", span, "unknown builtin");
  return -1;
}

/* ------------------------------------------------------------------ */
/* Function invocation                                                 */
/* ------------------------------------------------------------------ */

static Flow exec_block(LangVm *vm, const LangBlock *blk);

static int vm_check_contract_clause(LangVm *vm,
                                    const LangContractClause *cl) {
  const char *kw = cl->keyword != NULL ? cl->keyword : "requires";
  if (cl->expr == NULL) {
    return 0;
  }
  Value v;
  int rc = eval_expr(vm, cl->expr, NULL, &v);
  if (rc != EVAL_OK) {
    return -1;
  }
  if (strcmp(kw, "decreases") == 0) {
    if (!vk_is_int(v.kind)) {
      vm_error(vm, "E0200", cl->expr->span,
               "'decreases' clause must be an integer expression");
      return -1;
    }
    if (vk_is_signed_int(v.kind) && (int64_t)v.as.u < 0) {
      vm_trap(vm, "R0004", "contract violation", cl->span);
      return -1;
    }
    return 0;
  }
  if (v.kind != VK_BOOL) {
    vm_error(vm, "E0200", cl->expr->span,
             "'%s' contract clause must be 'bool'", kw);
    return -1;
  }
  if (!v.as.b) {
    vm_trap(vm, "R0004", "contract violation", cl->span);
    return -1;
  }
  return 0;
}

static int item_is_callable(const LangItem *fn) {
  return fn != NULL && (fn->kind == LANG_ITEM_FN || fn->kind == LANG_ITEM_TEST);
}

static const LangParam *item_call_params(const LangItem *fn, size_t *n) {
  if (fn == NULL) {
    if (n != NULL) {
      *n = 0;
    }
    return NULL;
  }
  if (fn->kind == LANG_ITEM_TEST) {
    if (n != NULL) {
      *n = fn->as.test_decl.n_params;
    }
    return fn->as.test_decl.params;
  }
  if (n != NULL) {
    *n = fn->as.fn.n_params;
  }
  return fn->as.fn.params;
}

static const LangBlock *item_call_body(const LangItem *fn) {
  if (fn == NULL) {
    return NULL;
  }
  return fn->kind == LANG_ITEM_TEST ? fn->as.test_decl.body : fn->as.fn.body;
}

static const LangType *item_call_ret(const LangItem *fn) {
  if (fn == NULL) {
    return NULL;
  }
  return fn->kind == LANG_ITEM_TEST ? fn->as.test_decl.return_type
                                    : fn->as.fn.return_type;
}

static size_t item_call_n_contracts(const LangItem *fn) {
  return fn != NULL && fn->kind == LANG_ITEM_FN ? fn->as.fn.n_contracts : 0;
}

static int visa_contract_kind(const LangItem *fn, const char *kw) {
  if (fn == NULL || fn->kind != LANG_ITEM_FN) {
    return 0;
  }
  for (size_t i = 0; i < fn->as.fn.n_contracts; i++) {
    const char *k = fn->as.fn.contracts[i].keyword;
    if (k != NULL && strcmp(k, kw) == 0) {
      return 1;
    }
  }
  return 0;
}

static int invoke_function(LangVm *vm, const LangItem *fn, const LangExpr *call,
                           const Value *args, size_t nargs, Value *out) {
  LangSpan span = call != NULL ? call->span : fn->name_span;
  if (!item_is_callable(fn) || item_call_body(fn) == NULL) {
    vm_error(vm, "E0100", span, "function '%s' has no body",
             fn->name != NULL ? fn->name : "?");
    return -1;
  }
  size_t fn_nparams = 0;
  const LangParam *fn_params = item_call_params(fn, &fn_nparams);
  if (nargs != fn_nparams) {
    vm_error(vm, "E0201", span, "function '%s' expects %zu arguments, got %zu",
             fn->name != NULL ? fn->name : "?", fn_nparams, nargs);
    return -1;
  }
  if (vm->depth >= vm->max_depth) {
    vm_error(vm, "E0001", span, "call depth limit exceeded (%u)",
             vm->max_depth);
    return -1;
  }
  vm->depth++;
  Binding *saved_env = vm->env;
  const char *saved_fn = vm->fn_name;
  const LangItem *saved_cur = vm->cur_fn;
  Value saved_ret = vm->ret_val;
  const char *saved_flow_label = vm->flow_label;
  int saved_error_exit = vm->error_exit;
  vm->env = NULL;
  vm->fn_name = fn->name != NULL ? fn->name : "?";
  vm->cur_fn = fn;
  vm->flow_label = NULL;
  vm->error_exit = 0;

  for (size_t i = 0; i < nargs; i++) {
    Value copy;
    if (value_copy(vm, &args[i], &copy) != 0) {
      goto fail;
    }
    if (env_push(vm, fn_params[i].name, copy,
                 fn_params[i].type) != 0) {
      goto fail;
    }
  }
  for (size_t ci = 0; ci < item_call_n_contracts(fn); ci++) {
    const LangContractClause *cl = &fn->as.fn.contracts[ci];
    const char *kw = cl->keyword != NULL ? cl->keyword : "requires";
    if (strcmp(kw, "requires") == 0 || strcmp(kw, "invariant") == 0 ||
        strcmp(kw, "decreases") == 0) {
      if (vm_check_contract_clause(vm, cl) != 0) {
        goto fail;
      }
    }
  }
  const LangType *fn_ret = item_call_ret(fn);
  Flow flow = exec_block(vm, item_call_body(fn));
  Value result = unit_value();
  if (flow == FLOW_ABORT || vm->aborted) {
    goto fail;
  }
  if (flow == FLOW_RETURN) {
    result = vm->ret_val;
    vm->ret_val = unit_value();
    if (fn_ret != NULL && fn_ret->kind != LANG_TYPE_VOID) {
      if (vm_coerce(vm, &result, fn_ret, span) != 0) {
        goto fail;
      }
    } else {
      result = unit_value();
    }
  } else if (flow == FLOW_NORMAL) {
    if (fn_ret != NULL && fn_ret->kind != LANG_TYPE_VOID) {
      vm_error(vm, "E0001", span,
               "function '%s' reached end without returning a value",
               fn->name != NULL ? fn->name : "?");
      goto fail;
    }
    result = unit_value();
  } else {
    vm_error(vm, "E0001", span, "'break'/'continue' outside a loop");
    goto fail;
  }
  if (visa_contract_kind(fn, "invariant") ||
      visa_contract_kind(fn, "ensures")) {
    for (size_t ci = 0; ci < item_call_n_contracts(fn); ci++) {
      const LangContractClause *cl = &fn->as.fn.contracts[ci];
      const char *kw = cl->keyword != NULL ? cl->keyword : "requires";
      if (strcmp(kw, "invariant") == 0) {
        if (vm_check_contract_clause(vm, cl) != 0) {
          goto fail;
        }
      }
    }
    if (visa_contract_kind(fn, "ensures")) {
      Binding *marker = vm->env;
      Value rcopy;
      if (value_copy(vm, &result, &rcopy) != 0) {
        goto fail;
      }
      if (env_push(vm, "result", rcopy, fn_ret) != 0) {
        goto fail;
      }
      for (size_t ci = 0; ci < item_call_n_contracts(fn); ci++) {
        const LangContractClause *cl = &fn->as.fn.contracts[ci];
        const char *kw = cl->keyword != NULL ? cl->keyword : "requires";
        if (strcmp(kw, "ensures") == 0) {
          if (vm_check_contract_clause(vm, cl) != 0) {
            goto fail;
          }
        }
      }
      env_pop(vm, marker);
    }
  }
  env_pop(vm, NULL);
  vm->env = saved_env;
  vm->fn_name = saved_fn;
  vm->cur_fn = saved_cur;
  vm->depth--;
  vm->ret_val = saved_ret;
  vm->flow_label = saved_flow_label;
  vm->error_exit = saved_error_exit;
  if (value_copy(vm, &result, out) != 0) {
    return -1;
  }
  return 0;

fail:
  env_pop(vm, NULL);
  vm->env = saved_env;
  vm->fn_name = saved_fn;
  vm->cur_fn = saved_cur;
  vm->depth--;
  vm->error_exit = saved_error_exit;
  return -1;
}


/* ------------------------------------------------------------------ */
/* Concurrency runtime (deterministic VM emulation)                    */
/* ------------------------------------------------------------------ */

static Value vm_scalar_from_bits(LangVm *vm, const LangType *raw_t,
                                 uint64_t bits) {
  const LangType *t = resolve_type(vm, raw_t);
  Value v;
  memset(&v, 0, sizeof(v));
  if (t == NULL) {
    v.kind = VK_U64;
    v.as.u = bits;
    return v;
  }
  if (t->kind == LANG_TYPE_BOOL) {
    v.kind = VK_BOOL;
    v.as.b = bits != 0u ? 1 : 0;
    return v;
  }
  VKind k = VK_U64;
  if (langtype_to_vkind(t, &k)) {
    if (k == VK_BOOL) {
      v.kind = VK_BOOL;
      v.as.b = bits != 0u ? 1 : 0;
      return v;
    }
    return int_from_bits(k, bits);
  }
  v.kind = VK_U64;
  v.as.u = bits;
  return v;
}

static Value vm_default_scalar(LangVm *vm, const LangType *raw_t) {
  return vm_scalar_from_bits(vm, raw_t, 0u);
}

static int vm_validate_ordering(LangVm *vm, uint64_t ord, int is_load,
                                int is_store) {
  if (ord == 0u || ord == 4u) {
    return 1;
  }
  if (is_load && ord == 1u) {
    return 1;
  }
  if (is_store && ord == 2u) {
    return 1;
  }
  if (!is_load && !is_store && (ord == 1u || ord == 2u || ord == 3u)) {
    return 1;
  }
  vm_error(vm, "E0200", (LangSpan){0}, "invalid atomic ordering %llu",
           (unsigned long long)ord);
  return 0;
}

static VmTask *vm_task_find(LangVm *vm, uint64_t handle) {
  if (handle == 0u) {
    return NULL;
  }
  VmTask *want = (VmTask *)(uintptr_t)handle;
  for (VmTask *t = vm->tasks; t != NULL; t = t->next) {
    if (t == want) {
      return t;
    }
  }
  return NULL;
}

static int vm_run_task(LangVm *vm, VmTask *t) {
  if (t == NULL || t->state == 2 || t->state == 1) {
    return 0;
  }
  t->state = 1;
  VmTask *saved = vm->current_task;
  vm->current_task = t;
  Value ret = unit_value();
  int rc = invoke_function(vm, t->fn, NULL, t->args, t->nargs, &ret);
  vm->current_task = saved;
  if (rc == 0) {
    if (value_copy(vm, &ret, &t->result) != 0) {
      return -1;
    }
  }
  t->state = 2;
  return rc;
}

static int vm_drain_pending(LangVm *vm) {
  for (;;) {
    if (vm->aborted) {
      return -1;
    }
    VmTask *pick = NULL;
    for (VmTask *t = vm->tasks; t != NULL; t = t->next) {
      if (t->state == 0) {
        pick = t;
        break;
      }
    }
    if (pick == NULL) {
      return 0;
    }
    if (vm_run_task(vm, pick) != 0) {
      return -1;
    }
  }
}

static int vm_scope_push(LangVm *vm, VmScopeFrame *frame) {
  frame->prev = vm->scope_top;
  frame->tasks = NULL;
  frame->n_tasks = 0;
  frame->cap_tasks = 0;
  vm->scope_top = frame;
  return 0;
}

static int vm_scope_track(LangVm *vm, VmTask *t) {
  VmScopeFrame *f = vm->scope_top;
  if (f == NULL) {
    return 0;
  }
  if (f->n_tasks == f->cap_tasks) {
    size_t nc = f->cap_tasks == 0 ? 8u : f->cap_tasks * 2u;
    VmTask **grown =
        (VmTask **)realloc(f->tasks, nc * sizeof(VmTask *));
    if (grown == NULL) {
      vm_oom(vm);
      return -1;
    }
    f->tasks = grown;
    f->cap_tasks = nc;
  }
  f->tasks[f->n_tasks++] = t;
  return 0;
}

static int vm_scope_exit(LangVm *vm, VmScopeFrame *frame) {
  vm->scope_top = frame->prev;
  int rc = vm_drain_pending(vm);
  for (size_t i = 0; i < frame->n_tasks; i++) {
    if (frame->tasks[i] != NULL) {
      frame->tasks[i]->joined = 1;
    }
  }
  free(frame->tasks);
  frame->tasks = NULL;
  frame->n_tasks = 0;
  frame->cap_tasks = 0;
  return rc;
}

static int vm_spawn_task(LangVm *vm, const LangItem *fn, Value *args,
                         size_t nargs, uint64_t *out_handle) {
  VmTask *t = (VmTask *)vm_alloc(vm, sizeof(VmTask));
  if (t == NULL) {
    return -1;
  }
  memset(t, 0, sizeof(*t));
  t->fn = fn;
  if (nargs > 0) {
    Value *copy = (Value *)vm_alloc(vm, nargs * sizeof(Value));
    if (copy == NULL) {
      return -1;
    }
    for (size_t i = 0; i < nargs; i++) {
      if (value_copy(vm, &args[i], &copy[i]) != 0) {
        return -1;
      }
    }
    t->args = copy;
    t->nargs = nargs;
  }
  t->result = unit_value();
  t->state = 0;
  VmTask *tail = vm->tasks;
  if (tail == NULL) {
    vm->tasks = t;
  } else {
    while (tail->next != NULL) {
      tail = tail->next;
    }
    tail->next = t;
  }
  if (vm_scope_track(vm, t) != 0) {
    return -1;
  }
  *out_handle = (uint64_t)(uintptr_t)t;
  return 0;
}

static int vm_eval_arg(LangVm *vm, const LangExpr *e, Value *out) {
  int rc = eval_expr(vm, e, NULL, out);
  if (rc == EVAL_OK) {
    return 0;
  }
  if (rc == EVAL_FLOW) {
    return 1;
  }
  return -1;
}

static const LangType *vm_generic_arg_of(const LangType *t) {
  if (t == NULL) {
    return NULL;
  }
  LangBuiltinGeneric bg = LANG_BG_NONE;
  if (lang_type_is_builtin_generic(t, &bg) && t->n_generic_args == 1) {
    return t->generic_args[0];
  }
  return NULL;
}

static const LangType *vm_call_type_arg(const LangExpr *e, size_t idx,
                                        const LangType *expect,
                                        const char *expect_name) {
  if (e != NULL && idx < e->as.call.n_type_args &&
      e->as.call.type_args != NULL) {
    return e->as.call.type_args[idx];
  }
  if (expect != NULL && expect->kind == LANG_TYPE_NAMED &&
      expect->path.count == 1 && expect->path.parts != NULL &&
      expect_name != NULL && expect->path.parts[0] != NULL &&
      strcmp(expect->path.parts[0], expect_name) == 0 &&
      expect->n_generic_args == 1) {
    return expect->generic_args[0];
  }
  return NULL;
}

static int vm_eval_concurrency(LangVm *vm, const char *name,
                               const LangExpr *e, const LangType *expect,
                               Value *out, int *handled) {
  *handled = 0;
  size_t n = e->as.call.n_args;
  *handled = 1;
  if (strcmp(name, "chan_new") == 0) {
    Value capv;
    int rc = vm_eval_arg(vm, e->as.call.args[0], &capv);
    if (rc != 0) {
      return rc > 0 ? EVAL_FLOW : EVAL_ABORT;
    }
    (void)capv;
    VmChan *c = (VmChan *)vm_alloc(vm, sizeof(VmChan));
    if (c == NULL) {
      return EVAL_ABORT;
    }
    memset(c, 0, sizeof(*c));
    const LangType *elem = vm_call_type_arg(e, 0, expect, "chan");
    if (elem == NULL) {
      elem = vm_generic_arg_of(expect);
    }
    c->elem_type = elem;
    c->cap = vk_is_int(capv.kind) ? capv.as.u : 0u;
    out->kind = VK_U64;
    out->as.u = (uint64_t)(uintptr_t)c;
    return EVAL_OK;
  }
  if (strcmp(name, "chan_send") == 0 || strcmp(name, "chan_try_send") == 0 ||
      strcmp(name, "chan_send_timeout") == 0) {
    Value chv, valv;
    int rc = vm_eval_arg(vm, e->as.call.args[0], &chv);
    if (rc != 0) {
      return rc > 0 ? EVAL_FLOW : EVAL_ABORT;
    }
    rc = vm_eval_arg(vm, e->as.call.args[1], &valv);
    if (rc != 0) {
      return rc > 0 ? EVAL_FLOW : EVAL_ABORT;
    }
    if (strcmp(name, "chan_send_timeout") == 0) {
      Value tv;
      rc = vm_eval_arg(vm, e->as.call.args[2], &tv);
      if (rc != 0) {
        return rc > 0 ? EVAL_FLOW : EVAL_ABORT;
      }
    }
    VmChan *c = (VmChan *)(uintptr_t)chv.as.u;
    if (c == NULL || c->closed) {
      out->kind = VK_BOOL;
      out->as.b = 0;
      return EVAL_OK;
    }
    int is_try = strcmp(name, "chan_try_send") == 0;
    if (c->cap > 0 && (uint64_t)c->count >= c->cap) {
      if (!is_try) {
        if (vm_drain_pending(vm) != 0) {
          return EVAL_ABORT;
        }
      }
      if (c->cap > 0 && (uint64_t)c->count >= c->cap) {
        out->kind = VK_BOOL;
        out->as.b = 0;
        return EVAL_OK;
      }
    }
    VmMsg *m = (VmMsg *)vm_alloc(vm, sizeof(VmMsg));
    if (m == NULL) {
      return EVAL_ABORT;
    }
    memset(m, 0, sizeof(*m));
    if (value_copy(vm, &valv, &m->value) != 0) {
      return EVAL_ABORT;
    }
    m->next = NULL;
    if (c->tail != NULL) {
      c->tail->next = m;
    } else {
      c->head = m;
    }
    c->tail = m;
    c->count++;
    out->kind = VK_BOOL;
    out->as.b = 1;
    return EVAL_OK;
  }
  if (strcmp(name, "chan_recv") == 0) {
    Value chv;
    int rc = vm_eval_arg(vm, e->as.call.args[0], &chv);
    if (rc != 0) {
      return rc > 0 ? EVAL_FLOW : EVAL_ABORT;
    }
    VmChan *c = (VmChan *)(uintptr_t)chv.as.u;
    const LangType *et = c != NULL && c->elem_type != NULL ? c->elem_type
                                                           : expect;
    if (c == NULL) {
      *out = vm_default_scalar(vm, expect);
      return EVAL_OK;
    }
    if (c->head == NULL) {
      if (vm_drain_pending(vm) != 0) {
        return EVAL_ABORT;
      }
    }
    if (c->head == NULL) {
      *out = zero_value(vm, et);
      if (vm_coerce(vm, out, et, e->span) != 0) {
        return EVAL_ABORT;
      }
      return EVAL_OK;
    }
    VmMsg *m = c->head;
    c->head = m->next;
    if (c->head == NULL) {
      c->tail = NULL;
    }
    if (c->count > 0) {
      c->count--;
    }
    if (value_copy(vm, &m->value, out) != 0) {
      return EVAL_ABORT;
    }
    return EVAL_OK;
  }
  if (strcmp(name, "chan_try_recv") == 0 ||
      strcmp(name, "chan_recv_timeout") == 0) {
    int timed = strcmp(name, "chan_recv_timeout") == 0;
    Value chv;
    int rc = vm_eval_arg(vm, e->as.call.args[0], &chv);
    if (rc != 0) {
      return rc > 0 ? EVAL_FLOW : EVAL_ABORT;
    }
    if (timed) {
      Value tv;
      rc = vm_eval_arg(vm, e->as.call.args[1], &tv);
      if (rc != 0) {
        return rc > 0 ? EVAL_FLOW : EVAL_ABORT;
      }
    }
    const LangExpr *oute = e->as.call.args[timed ? 2u : 1u];
    VmChan *c = (VmChan *)(uintptr_t)chv.as.u;
    if (c == NULL) {
      out->kind = VK_BOOL;
      out->as.b = 0;
      return EVAL_OK;
    }
    if (c->head == NULL && (timed || strcmp(name, "chan_recv_timeout") == 0)) {
      if (vm_drain_pending(vm) != 0) {
        return EVAL_ABORT;
      }
    }
    if (c->head == NULL) {
      out->kind = VK_BOOL;
      out->as.b = 0;
      return EVAL_OK;
    }
    VmMsg *m = c->head;
    c->head = m->next;
    if (c->head == NULL) {
      c->tail = NULL;
    }
    if (c->count > 0) {
      c->count--;
    }
    Binding *b = oute->kind == LANG_EXPR_IDENT
                     ? lookup_binding(vm, oute->as.ident.name)
                     : NULL;
    if (b == NULL) {
      vm_error(vm, "E0200", oute->span,
               "receive output variable is not bound");
      return EVAL_ABORT;
    }
    const LangType *ot = c->elem_type != NULL ? c->elem_type
                                              : (b->decl_type != NULL
                                                     ? b->decl_type
                                                     : oute->type);
    (void)ot;
    if (value_copy(vm, &m->value, &b->val) != 0) {
      return EVAL_ABORT;
    }
    out->kind = VK_BOOL;
    out->as.b = 1;
    return EVAL_OK;
  }
  if (strcmp(name, "chan_close") == 0 || strcmp(name, "chan_destroy") == 0) {
    Value chv;
    int rc = vm_eval_arg(vm, e->as.call.args[0], &chv);
    if (rc != 0) {
      return rc > 0 ? EVAL_FLOW : EVAL_ABORT;
    }
    VmChan *c = (VmChan *)(uintptr_t)chv.as.u;
    if (c != NULL) {
      c->closed = 1;
    }
    out->kind = VK_BOOL;
    out->as.b = c != NULL ? 1 : 0;
    return EVAL_OK;
  }
  if (strcmp(name, "mutex_new") == 0 || strcmp(name, "rwlock_new") == 0) {
    VmLock *l = (VmLock *)vm_alloc(vm, sizeof(VmLock));
    if (l == NULL) {
      return EVAL_ABORT;
    }
    memset(l, 0, sizeof(*l));
    l->kind = strcmp(name, "mutex_new") == 0 ? 0 : 1;
    out->kind = VK_U64;
    out->as.u = (uint64_t)(uintptr_t)l;
    return EVAL_OK;
  }
  if (strcmp(name, "mutex_lock") == 0 || strcmp(name, "mutex_trylock") == 0 ||
      strcmp(name, "mutex_unlock") == 0 ||
      strcmp(name, "mutex_destroy") == 0) {
    Value hv;
    int rc = vm_eval_arg(vm, e->as.call.args[0], &hv);
    if (rc != 0) {
      return rc > 0 ? EVAL_FLOW : EVAL_ABORT;
    }
    VmLock *l = hv.kind == VK_U64 ? (VmLock *)(uintptr_t)hv.as.u : NULL;
    int ok = 0;
    if (l != NULL) {
      if (strcmp(name, "mutex_unlock") == 0) {
        ok = l->writer != 0;
        l->writer = 0;
      } else if (strcmp(name, "mutex_destroy") == 0) {
        ok = l->writer == 0;
      } else if (l->writer == 0) {
        l->writer = 1;
        ok = 1;
      }
    }
    out->kind = VK_BOOL;
    out->as.b = ok;
    return EVAL_OK;
  }
  if (strcmp(name, "mutex_lock_timeout") == 0) {
    Value hv, tv;
    int rc = vm_eval_arg(vm, e->as.call.args[0], &hv);
    if (rc != 0) {
      return rc > 0 ? EVAL_FLOW : EVAL_ABORT;
    }
    rc = vm_eval_arg(vm, e->as.call.args[1], &tv);
    if (rc != 0) {
      return rc > 0 ? EVAL_FLOW : EVAL_ABORT;
    }
    VmLock *l = hv.kind == VK_U64 ? (VmLock *)(uintptr_t)hv.as.u : NULL;
    int ok = 0;
    if (l != NULL && l->writer == 0) {
      l->writer = 1;
      ok = 1;
    }
    out->kind = VK_BOOL;
    out->as.b = ok;
    return EVAL_OK;
  }
  if (strncmp(name, "rwlock_", 7) == 0) {
    Value hv;
    int rc = vm_eval_arg(vm, e->as.call.args[0], &hv);
    if (rc != 0) {
      return rc > 0 ? EVAL_FLOW : EVAL_ABORT;
    }
    if (strstr(name, "_timeout") != NULL && n > 1) {
      Value tv;
      rc = vm_eval_arg(vm, e->as.call.args[1], &tv);
      if (rc != 0) {
        return rc > 0 ? EVAL_FLOW : EVAL_ABORT;
      }
    }
    VmLock *l = hv.kind == VK_U64 ? (VmLock *)(uintptr_t)hv.as.u : NULL;
    int ok = 0;
    if (l != NULL) {
      int is_read = strstr(name, "read") != NULL;
      int is_unlock = strstr(name, "unlock") != NULL;
      if (is_unlock) {
        if (is_read) {
          if (l->readers > 0) {
            l->readers--;
            ok = 1;
          }
        } else if (l->writer != 0) {
          l->writer = 0;
          ok = 1;
        }
      } else if (strstr(name, "destroy") != NULL) {
        ok = l->readers == 0 && l->writer == 0;
      } else if (is_read) {
        if (l->writer == 0) {
          l->readers++;
          ok = 1;
        }
      } else if (l->writer == 0 && l->readers == 0) {
        l->writer = 1;
        ok = 1;
      }
    }
    out->kind = VK_BOOL;
    out->as.b = ok;
    return EVAL_OK;
  }
  if (strcmp(name, "atomic_new") == 0) {
    Value initv;
    int rc = vm_eval_arg(vm, e->as.call.args[0], &initv);
    if (rc != 0) {
      return rc > 0 ? EVAL_FLOW : EVAL_ABORT;
    }
    VmAtomic *a = (VmAtomic *)vm_alloc(vm, sizeof(VmAtomic));
    if (a == NULL) {
      return EVAL_ABORT;
    }
    const LangType *at = vm_call_type_arg(e, 0, expect, "atomic");
    if (at == NULL) {
      at = vm_generic_arg_of(expect);
    }
    a->elem_type = at;
    a->value = initv.as.u;
    out->kind = VK_U64;
    out->as.u = (uint64_t)(uintptr_t)a;
    return EVAL_OK;
  }
  if (strcmp(name, "atomic_load") == 0 ||
      strcmp(name, "atomic_store") == 0 ||
      strcmp(name, "atomic_swap") == 0 ||
      strcmp(name, "atomic_fetch_add") == 0 ||
      strcmp(name, "atomic_fetch_sub") == 0 ||
      strcmp(name, "atomic_fetch_and") == 0 ||
      strcmp(name, "atomic_fetch_or") == 0 ||
      strcmp(name, "atomic_fetch_xor") == 0 ||
      strcmp(name, "atomic_cas") == 0) {
    Value av;
    int rc = vm_eval_arg(vm, e->as.call.args[0], &av);
    if (rc != 0) {
      return rc > 0 ? EVAL_FLOW : EVAL_ABORT;
    }
    int is_load = strcmp(name, "atomic_load") == 0;
    int is_store = strcmp(name, "atomic_store") == 0;
    int is_cas = strcmp(name, "atomic_cas") == 0;
    Value vals[2];
    size_t nv = is_load ? 0u : (is_cas ? 2u : 1u);
    for (size_t i = 0; i < nv; i++) {
      rc = vm_eval_arg(vm, e->as.call.args[1u + i], &vals[i]);
      if (rc != 0) {
        return rc > 0 ? EVAL_FLOW : EVAL_ABORT;
      }
    }
    Value ordv;
    rc = vm_eval_arg(vm, e->as.call.args[n - 1u], &ordv);
    if (rc != 0) {
      return rc > 0 ? EVAL_FLOW : EVAL_ABORT;
    }
    if (!vm_validate_ordering(vm, ordv.as.u, is_load, is_store)) {
      return EVAL_ABORT;
    }
    VmAtomic *a = (VmAtomic *)(uintptr_t)av.as.u;
    if (a == NULL) {
      vm_error(vm, "E0200", e->span, "invalid atomic handle");
      return EVAL_ABORT;
    }
    uint64_t old = a->value;
    if (is_load) {
      *out = vm_scalar_from_bits(vm, a->elem_type != NULL ? a->elem_type
                                                          : expect,
                                 old);
      return EVAL_OK;
    }
    if (is_store) {
      a->value = vals[0].as.u;
      out->kind = VK_BOOL;
      out->as.b = 1;
      return EVAL_OK;
    }
    if (strcmp(name, "atomic_swap") == 0) {
      a->value = vals[0].as.u;
    } else if (strcmp(name, "atomic_fetch_add") == 0) {
      a->value = old + vals[0].as.u;
    } else if (strcmp(name, "atomic_fetch_sub") == 0) {
      a->value = old - vals[0].as.u;
    } else if (strcmp(name, "atomic_fetch_and") == 0) {
      a->value = old & vals[0].as.u;
    } else if (strcmp(name, "atomic_fetch_or") == 0) {
      a->value = old | vals[0].as.u;
    } else if (strcmp(name, "atomic_fetch_xor") == 0) {
      a->value = old ^ vals[0].as.u;
    } else if (is_cas) {
      if (old == vals[0].as.u) {
        a->value = vals[1].as.u;
      }
    }
    *out = vm_scalar_from_bits(vm, a->elem_type != NULL ? a->elem_type
                                                        : expect,
                               old);
    return EVAL_OK;
  }
  if (strcmp(name, "join") == 0 || strcmp(name, "cancel") == 0) {
    Value hv;
    int rc = vm_eval_arg(vm, e->as.call.args[0], &hv);
    if (rc != 0) {
      return rc > 0 ? EVAL_FLOW : EVAL_ABORT;
    }
    VmTask *t = hv.kind == VK_U64 ? vm_task_find(vm, hv.as.u) : NULL;
    if (t == NULL) {
      out->kind = VK_BOOL;
      out->as.b = 0;
      return EVAL_OK;
    }
    if (strcmp(name, "cancel") == 0) {
      t->canceled = 1;
      out->kind = VK_BOOL;
      out->as.b = 1;
      return EVAL_OK;
    }
    if (t->joined) {
      out->kind = VK_BOOL;
      out->as.b = 0;
      return EVAL_OK;
    }
    if (vm_run_task(vm, t) != 0) {
      return EVAL_ABORT;
    }
    t->joined = 1;
    out->kind = VK_BOOL;
    out->as.b = t->canceled ? 0 : 1;
    return EVAL_OK;
  }
  if (strcmp(name, "join_timeout") == 0) {
    Value hv, tv;
    int rc = vm_eval_arg(vm, e->as.call.args[0], &hv);
    if (rc != 0) {
      return rc > 0 ? EVAL_FLOW : EVAL_ABORT;
    }
    rc = vm_eval_arg(vm, e->as.call.args[1], &tv);
    if (rc != 0) {
      return rc > 0 ? EVAL_FLOW : EVAL_ABORT;
    }
    VmTask *t = hv.kind == VK_U64 ? vm_task_find(vm, hv.as.u) : NULL;
    if (t == NULL || t->joined) {
      out->kind = VK_BOOL;
      out->as.b = 0;
      return EVAL_OK;
    }
    if (vm_run_task(vm, t) != 0) {
      return EVAL_ABORT;
    }
    t->joined = 1;
    out->kind = VK_BOOL;
    out->as.b = t->canceled ? 0 : 1;
    return EVAL_OK;
  }
  if (strcmp(name, "join_value") == 0 ||
      strcmp(name, "join_timeout_value") == 0) {
    int timed = strcmp(name, "join_timeout_value") == 0;
    Value hv;
    int rc = vm_eval_arg(vm, e->as.call.args[0], &hv);
    if (rc != 0) {
      return rc > 0 ? EVAL_FLOW : EVAL_ABORT;
    }
    if (timed) {
      Value tv;
      rc = vm_eval_arg(vm, e->as.call.args[1], &tv);
      if (rc != 0) {
        return rc > 0 ? EVAL_FLOW : EVAL_ABORT;
      }
    }
    const LangExpr *oute = e->as.call.args[timed ? 2u : 1u];
    VmTask *t = hv.kind == VK_U64 ? vm_task_find(vm, hv.as.u) : NULL;
    if (t == NULL || t->joined) {
      out->kind = VK_BOOL;
      out->as.b = 0;
      return EVAL_OK;
    }
    if (vm_run_task(vm, t) != 0) {
      return EVAL_ABORT;
    }
    t->joined = 1;
    if (t->canceled) {
      out->kind = VK_BOOL;
      out->as.b = 0;
      return EVAL_OK;
    }
    Binding *b = oute->kind == LANG_EXPR_IDENT
                     ? lookup_binding(vm, oute->as.ident.name)
                     : NULL;
    if (b == NULL) {
      vm_error(vm, "E0200", oute->span,
               "join output variable is not bound");
      return EVAL_ABORT;
    }
    if (value_copy(vm, &t->result, &b->val) != 0) {
      return EVAL_ABORT;
    }
    out->kind = VK_BOOL;
    out->as.b = 1;
    return EVAL_OK;
  }
  if (strcmp(name, "task_cancelled") == 0) {
    out->kind = VK_BOOL;
    out->as.b = vm->current_task != NULL && vm->current_task->canceled;
    return EVAL_OK;
  }
  if (strcmp(name, "task_yield") == 0) {
    if (vm_drain_pending(vm) != 0) {
      return EVAL_ABORT;
    }
    out->kind = VK_BOOL;
    out->as.b = 1;
    return EVAL_OK;
  }
  if (strcmp(name, "sleep_ns") == 0) {
    Value tv;
    int rc = vm_eval_arg(vm, e->as.call.args[0], &tv);
    if (rc != 0) {
      return rc > 0 ? EVAL_FLOW : EVAL_ABORT;
    }
    if (vk_is_int(tv.kind)) {
      vm->clock_ns += tv.as.u;
    }
    out->kind = VK_BOOL;
    out->as.b = 1;
    return EVAL_OK;
  }
  if (strcmp(name, "monotonic_ns") == 0) {
    out->kind = VK_I64;
    out->as.u = vm->clock_ns;
    return EVAL_OK;
  }
  *handled = 0;
  return EVAL_OK;
}

/* ------------------------------------------------------------------ */
/* Indexing / places                                                   */
/* ------------------------------------------------------------------ */

static int index_value(LangVm *vm, const Value *idx, size_t len,
                       LangSpan span, size_t *out) {
  if (!vk_is_int(idx->kind)) {
    vm_error(vm, "E0200", span, "index must be an integer, found %s",
             vkind_name(idx->kind));
    return -1;
  }
  if (vk_is_signed_int(idx->kind)) {
    int64_t sv = (int64_t)idx->as.u;
    if (sv < 0) {
      vm_trap(vm, "R0001", "bounds error", span);
      return -1;
    }
    uint64_t uv = (uint64_t)sv;
    if (uv >= (uint64_t)len) {
      vm_trap(vm, "R0001", "bounds error", span);
      return -1;
    }
    *out = (size_t)uv;
    return 0;
  }
  uint64_t uv = idx->as.u;
  if (uv >= (uint64_t)len) {
    vm_trap(vm, "R0001", "bounds error", span);
    return -1;
  }
  *out = (size_t)uv;
  return 0;
}

/* Follow a view reference to the borrowed storage.  Returns NULL for a
 * dangling/invalid view so callers can report a deterministic runtime error. */
static Value *deref_view_place(Value *p) {
  while (p != NULL && p->kind == VK_REF) {
    if (p->as.ref.place == NULL) {
      return NULL;
    }
    p = p->as.ref.place;
  }
  return p;
}

static int resolve_place(LangVm *vm, const LangExpr *e, Value **out) {
  if (e->kind == LANG_EXPR_IDENT) {
    Binding *b = lookup_binding(vm, e->as.ident.name);
    if (b == NULL) {
      if (find_item(vm, e->as.ident.name, LANG_ITEM_CONST) != NULL) {
        vm_error(vm, "E0200", e->span, "cannot assign to constant '%s'",
                 e->as.ident.name);
      } else {
        vm_error(vm, "E0100", e->span, "undefined name '%s'",
                 e->as.ident.name);
      }
      return -1;
    }
    *out = &b->val;
    return 0;
  }
  if (e->kind == LANG_EXPR_FIELD) {
    Value *base = NULL;
    if (resolve_place(vm, e->as.field.base, &base) != 0) {
      return -1;
    }
    base = deref_view_place(base);
    if (base == NULL) {
      vm_error(vm, "E0305", e->span, "dangling view reference");
      return -1;
    }
    if (base->kind != VK_STRUCT) {
      vm_error(vm, "E0200", e->span, "field access requires a struct, found %s",
               vkind_name(base->kind));
      return -1;
    }
    size_t idx = 0;
    if (!find_struct_field(base->as.st.decl, e->as.field.field, &idx)) {
      vm_error(vm, "E0001", e->span, "unknown field '%s'",
               e->as.field.field);
      return -1;
    }
    *out = &base->as.st.fields[idx];
    return 0;
  }
  if (e->kind == LANG_EXPR_INDEX) {
    Value *base = NULL;
    if (resolve_place(vm, e->as.index.base, &base) != 0) {
      return -1;
    }
    base = deref_view_place(base);
    if (base == NULL) {
      vm_error(vm, "E0305", e->span, "dangling view reference");
      return -1;
    }
    if (base->kind != VK_ARRAY) {
      vm_error(vm, "E0200", e->span,
               "cannot assign to index of %s", vkind_name(base->kind));
      return -1;
    }
    Value idx;
    int rc = eval_expr(vm, e->as.index.index, NULL, &idx);
    if (rc == EVAL_FLOW) {
      return EVAL_FLOW;
    }
    if (rc != EVAL_OK) {
      return -1;
    }
    size_t pos = 0;
    if (index_value(vm, &idx, base->as.arr.len, e->span, &pos) != 0) {
      return -1;
    }
    *out = &base->as.arr.elems[pos];
    return 0;
  }
  if (e->kind == LANG_EXPR_UNARY && e->as.unary.op == LANG_UN_DEREF) {
    Value boxv;
    int rc = eval_expr(vm, e->as.unary.operand, NULL, &boxv);
    if (rc == EVAL_FLOW) {
      return EVAL_FLOW;
    }
    if (rc != EVAL_OK) {
      return -1;
    }
    if (boxv.kind == VK_PTR) {
      if (boxv.as.ptr.base == NULL) {
        vm_trap(vm, "R0005", "null pointer dereference", e->span);
        return -1;
      }
      *out = boxv.as.ptr.base + boxv.as.ptr.off;
      return 0;
    }
    if (boxv.kind == VK_REF) {
      if (boxv.as.ref.place == NULL) {
        vm_error(vm, "E0305", e->span, "dangling view reference");
        return -1;
      }
      if (!boxv.as.ref.is_mut) {
        vm_error(vm, "E0302", e->span,
                 "cannot mutate through read-only view");
        return -1;
      }
      *out = boxv.as.ref.place;
      return 0;
    }
    if (boxv.kind != VK_BOX || boxv.as.box == NULL) {
      vm_error(vm, "E0200", e->span,
               "cannot assign through %s value", vkind_name(boxv.kind));
      return -1;
    }
    if (boxv.as.box->freed) {
      vm_error(vm, "E0301", e->span, "use of freed Box value");
      return -1;
    }
    *out = &boxv.as.box->value;
    return 0;
  }
  vm_error(vm, "E0001", e->span, "invalid assignment target");
  return -1;
}

/* ------------------------------------------------------------------ */
/* Expression evaluation                                               */
/* ------------------------------------------------------------------ */

static int parse_float_literal(LangVm *vm, const LangExpr *e, double *out) {
  (void)vm;
  *out = e->as.float_lit.value;
  return 0;
}

static int eval_int_literal(LangVm *vm, const LangExpr *e,
                            const LangType *expect, Value *out) {
  uint64_t raw = e->as.int_lit.value;
  LangIntSuffix suf = e->as.int_lit.suffix;
  if (suf != LANG_INT_SUFFIX_NONE) {
    VKind k = VK_I32;
    switch (suf) {
      case LANG_INT_SUFFIX_I8:
        k = VK_I8;
        break;
      case LANG_INT_SUFFIX_I16:
        k = VK_I16;
        break;
      case LANG_INT_SUFFIX_I32:
        k = VK_I32;
        break;
      case LANG_INT_SUFFIX_I64:
        k = VK_I64;
        break;
      case LANG_INT_SUFFIX_U8:
        k = VK_U8;
        break;
      case LANG_INT_SUFFIX_U16:
        k = VK_U16;
        break;
      case LANG_INT_SUFFIX_U32:
        k = VK_U32;
        break;
      case LANG_INT_SUFFIX_U64:
        k = VK_U64;
        break;
      case LANG_INT_SUFFIX_ISIZE:
        k = VK_ISIZE;
        break;
      case LANG_INT_SUFFIX_USIZE:
        k = VK_USIZE;
        break;
      case LANG_INT_SUFFIX_NONE:
      default:
        k = VK_I32;
        break;
    }
    if (vk_is_signed_int(k)) {
      int64_t sv = (int64_t)raw;
      if (raw > (uint64_t)INT64_MAX || !signed_range_ok(k, sv)) {
        vm_error(vm, "E0001", e->span, "integer literal out of range for %s",
                 vkind_name(k));
        return -1;
      }
      *out = int_signed_value(k, sv);
    } else {
      if (!unsigned_range_ok(k, raw)) {
        vm_error(vm, "E0001", e->span, "integer literal out of range for %s",
                 vkind_name(k));
        return -1;
      }
      *out = int_unsigned_value(k, raw);
    }
    return 0;
  }
  VKind hint = VK_I32;
  if (expect_int_kind(vm, expect, &hint)) {
    if (vk_is_signed_int(hint)) {
      if (raw > (uint64_t)INT64_MAX) {
        vm_error(vm, "E0001", e->span, "integer literal out of range for %s",
                 vkind_name(hint));
        return -1;
      }
      int64_t sv = (int64_t)raw;
      if (!signed_range_ok(hint, sv)) {
        vm_error(vm, "E0001", e->span, "integer literal out of range for %s",
                 vkind_name(hint));
        return -1;
      }
      *out = int_signed_value(hint, sv);
      return 0;
    }
    if (!unsigned_range_ok(hint, raw)) {
      vm_error(vm, "E0001", e->span, "integer literal out of range for %s",
               vkind_name(hint));
      return -1;
    }
    *out = int_unsigned_value(hint, raw);
    return 0;
  }
  if (raw > (uint64_t)INT64_MAX) {
    vm_error(vm, "E0001", e->span, "integer literal out of range");
    return -1;
  }
  *out = int_signed_value(VK_INT_ANY, (int64_t)raw);
  return 0;
}

static int eval_unary(LangVm *vm, const LangExpr *e, const LangType *expect,
                      Value *out) {
  const LangExpr *operand = e->as.unary.operand;
  switch (e->as.unary.op) {
    case LANG_UN_NEG: {
      Value v;
      int rc = eval_expr(vm, operand, NULL, &v);
      if (rc != EVAL_OK) {
        return rc == EVAL_FLOW ? EVAL_FLOW : -1;
      }
      if (v.kind == VK_INT_ANY) {
        int64_t sv = (int64_t)v.as.u;
        if (sv == INT64_MIN) {
          vm_trap(vm, "R0002", "overflow", e->span);
          return -1;
        }
        int64_t r = -sv;
        VKind hint = VK_I32;
        if (expect_int_kind(vm, expect, &hint)) {
          if (vk_is_signed_int(hint)) {
            if (!signed_range_ok(hint, r)) {
              vm_error(vm, "E0001", e->span,
                       "integer literal out of range for %s",
                       vkind_name(hint));
              return -1;
            }
            *out = int_signed_value(hint, r);
          } else {
            if (r < 0 || !unsigned_range_ok(hint, (uint64_t)r)) {
              vm_error(vm, "E0001", e->span,
                       "integer literal out of range for %s",
                       vkind_name(hint));
              return -1;
            }
            *out = int_unsigned_value(hint, (uint64_t)r);
          }
          return 0;
        }
        *out = int_signed_value(VK_INT_ANY, r);
        return 0;
      }
      if (vk_is_int(v.kind)) {
        if (vk_is_signed_int(v.kind)) {
          int64_t x = (int64_t)v.as.u;
          VKind k = v.kind;
          if (k == VK_INT_ANY) {
            k = VK_I32;
          }
          if (x == int_min_of(k)) {
            vm_trap(vm, "R0002", "overflow", e->span);
            return -1;
          }
          *out = int_signed_value(k, -x);
          return 0;
        }
        if (v.as.u != 0) {
          vm_trap(vm, "R0002", "overflow", e->span);
          return -1;
        }
        *out = int_unsigned_value(v.kind, 0);
        return 0;
      }
      if (v.kind == VK_F32 || v.kind == VK_F64) {
        Value r = v;
        r.as.f = -v.as.f;
        *out = r;
        return 0;
      }
      vm_error(vm, "E0200", e->span,
               "unary '-' requires a numeric operand, found %s",
               vkind_name(v.kind));
      return -1;
    }
    case LANG_UN_NOT: {
      Value v;
      int rc = eval_expr(vm, operand, NULL, &v);
      if (rc != EVAL_OK) {
        return rc == EVAL_FLOW ? EVAL_FLOW : -1;
      }
      if (v.kind != VK_BOOL) {
        vm_error(vm, "E0200", e->span, "'!' requires bool, found %s",
                 vkind_name(v.kind));
        return -1;
      }
      *out = bool_value(!v.as.b);
      return 0;
    }
    case LANG_UN_BITNOT: {
      Value v;
      int rc = eval_expr(vm, operand, NULL, &v);
      if (rc != EVAL_OK) {
        return rc == EVAL_FLOW ? EVAL_FLOW : -1;
      }
      if (!vk_is_int(v.kind)) {
        vm_error(vm, "E0200", e->span, "'~' requires an integer, found %s",
                 vkind_name(v.kind));
        return -1;
      }
      VKind k = v.kind == VK_INT_ANY ? VK_I32 : v.kind;
      *out = int_from_bits(k, ~v.as.u);
      return 0;
    }
    case LANG_UN_MOVE: {
      return eval_expr(vm, operand, expect, out);
    }
    case LANG_UN_MUT: {
      return eval_expr(vm, operand, expect, out);
    }
    case LANG_UN_DEREF: {
      Value bv;
      int rc = eval_expr(vm, operand, NULL, &bv);
      if (rc != EVAL_OK) {
        return rc == EVAL_FLOW ? EVAL_FLOW : -1;
      }
      if (bv.kind == VK_PTR) {
        if (bv.as.ptr.base == NULL) {
          vm_trap(vm, "R0005", "null pointer dereference", e->span);
          return -1;
        }
        return value_copy(vm, bv.as.ptr.base + bv.as.ptr.off, out);
      }
      if (bv.kind == VK_REF) {
        if (bv.as.ref.place == NULL) {
          vm_error(vm, "E0305", e->span, "dangling view reference");
          return -1;
        }
        return value_copy(vm, bv.as.ref.place, out);
      }
      if (bv.kind != VK_BOX || bv.as.box == NULL) {
        vm_error(vm, "E0200", e->span,
                 "cannot dereference %s value", vkind_name(bv.kind));
        return -1;
      }
      if (bv.as.box->freed) {
        vm_error(vm, "E0301", e->span, "use of freed Box value");
        return -1;
      }
      return value_copy(vm, &bv.as.box->value, out);
    }
    case LANG_UN_ADDR:
    case LANG_UN_ADDR_MUT: {
      Value *place = NULL;
      if (resolve_place(vm, operand, &place) != 0) {
        return -1;
      }
      if (place == NULL) {
        vm_error(vm, "E0200", e->span,
                 "cannot take the address of a temporary value");
        return -1;
      }
      memset(out, 0, sizeof(*out));
      if (vm_type_is_ptr(e->type) || vm_type_is_ptr(expect)) {
        out->kind = VK_PTR;
        out->as.ptr.base = place;
        out->as.ptr.off = 0;
        return 0;
      }
      out->kind = VK_REF;
      out->as.ref.place = place;
      out->as.ref.is_mut = e->as.unary.op == LANG_UN_ADDR_MUT ? 1 : 0;
      return 0;
    }
    default:
      vm_error(vm, "E0001", e->span, "unsupported unary operator in VM");
      return -1;
  }
}

static int unify_int_pair(LangVm *vm, Value *a, Value *b, LangSpan span,
                          VKind *out_kind) {
  if (a->kind == VK_INT_ANY && b->kind == VK_INT_ANY) {
    *out_kind = VK_I32;
    if (coerce_to_kind(vm, a, VK_I32, span) != 0 ||
        coerce_to_kind(vm, b, VK_I32, span) != 0) {
      return -1;
    }
    return 0;
  }
  if (a->kind == VK_INT_ANY) {
    if (coerce_to_kind(vm, a, b->kind, span) != 0) {
      return -1;
    }
    *out_kind = b->kind;
    return 0;
  }
  if (b->kind == VK_INT_ANY) {
    if (coerce_to_kind(vm, b, a->kind, span) != 0) {
      return -1;
    }
    *out_kind = a->kind;
    return 0;
  }
  if (a->kind != b->kind) {
    vm_error(vm, "E0200", span, "type mismatch in binary operator: %s and %s",
             vkind_name(a->kind), vkind_name(b->kind));
    return -1;
  }
  *out_kind = a->kind;
  return 0;
}

static int eval_binary(LangVm *vm, const LangExpr *e, const LangType *expect,
                       Value *out) {
  LangBinaryOp op = e->as.binary.op;
  LangSpan span = e->span;
  if (op == LANG_BIN_AND || op == LANG_BIN_OR) {
    Value l;
    int rc = eval_expr(vm, e->as.binary.lhs, NULL, &l);
    if (rc != EVAL_OK) {
      return rc == EVAL_FLOW ? EVAL_FLOW : -1;
    }
    if (l.kind != VK_BOOL) {
      vm_error(vm, "E0200", span, "logical operator requires bool, found %s",
               vkind_name(l.kind));
      return -1;
    }
    if (op == LANG_BIN_AND && !l.as.b) {
      *out = bool_value(0);
      return 0;
    }
    if (op == LANG_BIN_OR && l.as.b) {
      *out = bool_value(1);
      return 0;
    }
    Value r;
    rc = eval_expr(vm, e->as.binary.rhs, NULL, &r);
    if (rc != EVAL_OK) {
      return rc == EVAL_FLOW ? EVAL_FLOW : -1;
    }
    if (r.kind != VK_BOOL) {
      vm_error(vm, "E0200", span, "logical operator requires bool, found %s",
               vkind_name(r.kind));
      return -1;
    }
    *out = bool_value(op == LANG_BIN_AND ? r.as.b : r.as.b);
    (void)out;
    return 0;
  }

  int is_arith = op == LANG_BIN_ADD || op == LANG_BIN_SUB ||
                 op == LANG_BIN_MUL || op == LANG_BIN_DIV ||
                 op == LANG_BIN_MOD || op == LANG_BIN_BITAND ||
                 op == LANG_BIN_BITOR || op == LANG_BIN_BITXOR;
  const LangType *hint = is_arith ? expect : NULL;
  if (op == LANG_BIN_SHL || op == LANG_BIN_SHR) {
    hint = expect;
  }
  Value l;
  Value r;
  int rc = eval_expr(vm, e->as.binary.lhs, hint, &l);
  if (rc != EVAL_OK) {
    return rc == EVAL_FLOW ? EVAL_FLOW : -1;
  }
  rc = eval_expr(vm, e->as.binary.rhs, op == LANG_BIN_SHL || op == LANG_BIN_SHR
                                              ? NULL
                                              : hint,
                 &r);
  if (rc != EVAL_OK) {
    return rc == EVAL_FLOW ? EVAL_FLOW : -1;
  }

  if (op == LANG_BIN_SHL || op == LANG_BIN_SHR) {
    if (!vk_is_int(l.kind) || !vk_is_int(r.kind)) {
      vm_error(vm, "E0200", span, "shift requires integer operands, found %s "
                                  "and %s",
               vkind_name(l.kind), vkind_name(r.kind));
      return -1;
    }
    VKind k = l.kind == VK_INT_ANY ? VK_I32 : l.kind;
    if (l.kind == VK_INT_ANY) {
      if (coerce_to_kind(vm, &l, k, span) != 0) {
        return -1;
      }
    }
    uint64_t shift = 0;
    if (vk_is_signed_int(r.kind)) {
      int64_t sv = (int64_t)r.as.u;
      if (sv < 0) {
        vm_trap(vm, "R0002", "overflow", span);
        return -1;
      }
      shift = (uint64_t)sv;
    } else {
      shift = r.as.u;
    }
    unsigned bits = vk_int_bits_checked(k);
    if (shift >= (uint64_t)bits) {
      vm_trap(vm, "R0002", "overflow", span);
      return -1;
    }
    uint64_t lbits = l.as.u & width_mask(k);
    uint64_t res = 0;
    if (op == LANG_BIN_SHL) {
      res = (lbits << (unsigned)shift) & width_mask(k);
    } else {
      int negative = vk_is_signed_int(k) && (int64_t)l.as.u < 0;
      res = lbits >> (unsigned)shift;
      if (negative && shift > 0 && bits <= 64u) {
        unsigned sh = (unsigned)shift;
        uint64_t fill = ~((1ULL << (bits - sh)) - 1ULL);
        if (bits == 64u && sh == 64u) {
          fill = UINT64_MAX;
        }
        res |= fill & width_mask(k);
      }
    }
    *out = int_from_bits(k, res);
    return 0;
  }

  if (op == LANG_BIN_ADD && l.kind == VK_STR && r.kind == VK_STR) {
    if (concat_strings(vm, l.as.str.data, l.as.str.len, r.as.str.data,
                       r.as.str.len, out) != 0) {
      return -1;
    }
    return 0;
  }

  if (l.kind == VK_PTR || r.kind == VK_PTR) {
    if (op == LANG_BIN_EQ || op == LANG_BIN_NE) {
      int eq = 0;
      if (l.kind == VK_PTR && r.kind == VK_PTR) {
        eq = l.as.ptr.base == r.as.ptr.base &&
             (l.as.ptr.base == NULL || l.as.ptr.off == r.as.ptr.off);
      } else if (l.kind == VK_PTR && r.kind == VK_U64 && r.as.u == 0) {
        eq = l.as.ptr.base == NULL;
      } else if (r.kind == VK_PTR && l.kind == VK_U64 && l.as.u == 0) {
        eq = r.as.ptr.base == NULL;
      } else {
        vm_error(vm, "E0200", span,
                 "type mismatch in binary operator: %s and %s",
                 vkind_name(l.kind), vkind_name(r.kind));
        return -1;
      }
      *out = bool_value(op == LANG_BIN_EQ ? eq : !eq);
      return 0;
    }
    if (op == LANG_BIN_ADD || op == LANG_BIN_SUB) {
      const Value *pv = &l;
      const Value *iv = &r;
      int sub = op == LANG_BIN_SUB;
      if (l.kind != VK_PTR && op == LANG_BIN_ADD) {
        pv = &r;
        iv = &l;
      }
      if (pv->kind != VK_PTR || iv->kind == VK_PTR ||
          !(vk_is_int(iv->kind) || iv->kind == VK_INT_ANY)) {
        vm_error(vm, "E0200", span,
                 "pointer arithmetic requires pointer and integer");
        return -1;
      }
      if (pv->as.ptr.base == NULL) {
        vm_trap(vm, "R0005", "null pointer dereference", span);
        return -1;
      }
      int64_t delta = (int64_t)iv->as.u;
      int64_t off = sub ? pv->as.ptr.off - delta : pv->as.ptr.off + delta;
      memset(out, 0, sizeof(*out));
      out->kind = VK_PTR;
      out->as.ptr.base = pv->as.ptr.base;
      out->as.ptr.off = off;
      return 0;
    }
    if (op == LANG_BIN_ADD && l.kind == VK_STR) {
      /* unreachable */
    }
    vm_error(vm, "E0200", span, "operator not supported for ptr");
    return -1;
  }

  int is_cmp = op == LANG_BIN_EQ || op == LANG_BIN_NE || op == LANG_BIN_LT ||
               op == LANG_BIN_LE || op == LANG_BIN_GT || op == LANG_BIN_GE;

  if (l.kind == VK_STR || r.kind == VK_STR) {
    if (l.kind != VK_STR || r.kind != VK_STR) {
      vm_error(vm, "E0200", span, "type mismatch in binary operator: %s and %s",
               vkind_name(l.kind), vkind_name(r.kind));
      return -1;
    }
    if (!is_cmp) {
      vm_error(vm, "E0200", span, "operator not supported for str");
      return -1;
    }
    size_t minlen = l.as.str.len < r.as.str.len ? l.as.str.len : r.as.str.len;
    int c = minlen > 0 ? memcmp(l.as.str.data, r.as.str.data, minlen) : 0;
    if (c == 0) {
      if (l.as.str.len < r.as.str.len) {
        c = -1;
      } else if (l.as.str.len > r.as.str.len) {
        c = 1;
      }
    }
    int res = 0;
    switch (op) {
      case LANG_BIN_EQ:
        res = c == 0;
        break;
      case LANG_BIN_NE:
        res = c != 0;
        break;
      case LANG_BIN_LT:
        res = c < 0;
        break;
      case LANG_BIN_LE:
        res = c <= 0;
        break;
      case LANG_BIN_GT:
        res = c > 0;
        break;
      case LANG_BIN_GE:
        res = c >= 0;
        break;
      default:
        break;
    }
    *out = bool_value(res);
    return 0;
  }

  if (l.kind == VK_BOOL || r.kind == VK_BOOL) {
    if (l.kind != VK_BOOL || r.kind != VK_BOOL ||
        (op != LANG_BIN_EQ && op != LANG_BIN_NE)) {
      vm_error(vm, "E0200", span, "type mismatch in binary operator: %s and %s",
               vkind_name(l.kind), vkind_name(r.kind));
      return -1;
    }
    int eq = l.as.b == r.as.b;
    *out = bool_value(op == LANG_BIN_EQ ? eq : !eq);
    return 0;
  }

  if ((l.kind == VK_F32 || l.kind == VK_F64) ||
      (r.kind == VK_F32 || r.kind == VK_F64)) {
    if (!((l.kind == VK_F32 || l.kind == VK_F64) &&
          (r.kind == VK_F32 || r.kind == VK_F64))) {
      vm_error(vm, "E0200", span, "type mismatch in binary operator: %s and %s",
               vkind_name(l.kind), vkind_name(r.kind));
      return -1;
    }
    if (l.kind != r.kind) {
      VKind target = l.kind == VK_F64 || r.kind == VK_F64 ? VK_F64 : VK_F32;
      if (coerce_to_kind(vm, &l, target, span) != 0 ||
          coerce_to_kind(vm, &r, target, span) != 0) {
        return -1;
      }
    }
    double x = l.as.f;
    double y = r.as.f;
    if (op == LANG_BIN_ADD) {
      l.as.f = x + y;
      *out = l;
      return 0;
    }
    if (op == LANG_BIN_SUB) {
      l.as.f = x - y;
      *out = l;
      return 0;
    }
    if (op == LANG_BIN_MUL) {
      l.as.f = x * y;
      *out = l;
      return 0;
    }
    if (op == LANG_BIN_DIV) {
      l.as.f = x / y;
      *out = l;
      return 0;
    }
    if (is_cmp) {
      int res = 0;
      switch (op) {
        case LANG_BIN_EQ:
          res = x == y;
          break;
        case LANG_BIN_NE:
          res = x != y;
          break;
        case LANG_BIN_LT:
          res = x < y;
          break;
        case LANG_BIN_LE:
          res = x <= y;
          break;
        case LANG_BIN_GT:
          res = x > y;
          break;
        case LANG_BIN_GE:
          res = x >= y;
          break;
        default:
          break;
      }
      *out = bool_value(res);
      return 0;
    }
    vm_error(vm, "E0200", span, "operator not supported for floating point");
    return -1;
  }

  if (!vk_is_int(l.kind) || !vk_is_int(r.kind)) {
    vm_error(vm, "E0200", span, "type mismatch in binary operator: %s and %s",
             vkind_name(l.kind), vkind_name(r.kind));
    return -1;
  }

  VKind k = VK_I32;
  if (unify_int_pair(vm, &l, &r, span, &k) != 0) {
    return -1;
  }
  if (is_cmp) {
    int res = 0;
    int c = 0;
    if (vk_is_signed_int(k)) {
      int64_t x = (int64_t)l.as.u;
      int64_t y = (int64_t)r.as.u;
      c = x < y ? -1 : (x > y ? 1 : 0);
    } else {
      uint64_t x = l.as.u;
      uint64_t y = r.as.u;
      c = x < y ? -1 : (x > y ? 1 : 0);
    }
    switch (op) {
      case LANG_BIN_EQ:
        res = c == 0;
        break;
      case LANG_BIN_NE:
        res = c != 0;
        break;
      case LANG_BIN_LT:
        res = c < 0;
        break;
      case LANG_BIN_LE:
        res = c <= 0;
        break;
      case LANG_BIN_GT:
        res = c > 0;
        break;
      case LANG_BIN_GE:
        res = c >= 0;
        break;
      default:
        break;
    }
    *out = bool_value(res);
    return 0;
  }
  if (op == LANG_BIN_BITAND) {
    *out = int_from_bits(k, l.as.u & r.as.u);
    return 0;
  }
  if (op == LANG_BIN_BITOR) {
    *out = int_from_bits(k, l.as.u | r.as.u);
    return 0;
  }
  if (op == LANG_BIN_BITXOR) {
    *out = int_from_bits(k, l.as.u ^ r.as.u);
    return 0;
  }
  if (checked_binary_int(vm, op, k, l, r, span, out) != 0) {
    return -1;
  }
  return 0;
}

static int eval_array_literal(LangVm *vm, const LangExpr *e,
                              const LangType *expect, Value *out) {
  const LangType *at = expect != NULL ? resolve_type(vm, expect) : NULL;
  size_t count = e->as.array.count;
  Value *elems = NULL;
  if (count > 0) {
    if (count > SIZE_MAX / sizeof(Value)) {
      vm_oom(vm);
      return -1;
    }
    elems = (Value *)vm_alloc(vm, count * sizeof(Value));
    if (elems == NULL) {
      return -1;
    }
  }
  VKind ek = VK_I32;
  const LangType *et = NULL;
  if (at != NULL && at->kind == LANG_TYPE_ARRAY) {
    if (at->array_len >= 0 && (uint64_t)at->array_len != (uint64_t)count) {
      vm_error(vm, "E0200", e->span,
               "array length mismatch: expected %" PRId64 ", found %zu",
               at->array_len, count);
      return -1;
    }
    et = at->elem;
    const LangType *ret = resolve_type(vm, et);
    VKind tmp;
    if (ret != NULL && langtype_to_vkind(ret, &tmp)) {
      ek = tmp;
    }
    for (size_t i = 0; i < count; i++) {
      int rc = eval_expr(vm, e->as.array.elems[i], et, &elems[i]);
      if (rc == EVAL_FLOW) {
        return EVAL_FLOW;
      }
      if (rc != EVAL_OK) {
        return -1;
      }
      if (vm_coerce(vm, &elems[i], et, e->as.array.elems[i]->span) != 0) {
        return -1;
      }
    }
  } else {
    int have_kind = 0;
    for (size_t i = 0; i < count; i++) {
      int rc = eval_expr(vm, e->as.array.elems[i], NULL, &elems[i]);
      if (rc == EVAL_FLOW) {
        return EVAL_FLOW;
      }
      if (rc != EVAL_OK) {
        return -1;
      }
      if (!vk_is_int(elems[i].kind)) {
        if (!have_kind) {
          ek = elems[i].kind;
          have_kind = 1;
        } else if (ek != elems[i].kind) {
          vm_error(vm, "E0200", e->as.array.elems[i]->span,
                   "array element type mismatch: %s and %s",
                   vkind_name(ek), vkind_name(elems[i].kind));
          return -1;
        }
      } else if (elems[i].kind != VK_INT_ANY) {
        if (!have_kind) {
          ek = elems[i].kind;
          have_kind = 1;
        } else if (ek != elems[i].kind) {
          vm_error(vm, "E0200", e->as.array.elems[i]->span,
                   "array element type mismatch: %s and %s",
                   vkind_name(ek), vkind_name(elems[i].kind));
          return -1;
        }
      }
    }
    if (!have_kind) {
      ek = VK_I32;
    }
    for (size_t i = 0; i < count; i++) {
      if (elems[i].kind != ek) {
        if (coerce_to_kind(vm, &elems[i], ek, e->as.array.elems[i]->span) !=
            0) {
          return -1;
        }
      }
    }
  }
  memset(out, 0, sizeof(*out));
  out->kind = VK_ARRAY;
  out->as.arr.elems = elems;
  out->as.arr.len = count;
  out->as.arr.elem_kind = ek;
  out->as.arr.elem_type = et;
  return 0;
}

static int vm_value_matches_type(LangVm *vm, const LangType *raw_t,
                                 const Value *v) {
  const LangType *t = resolve_type(vm, raw_t);
  if (t == NULL || v == NULL) {
    return 0;
  }
  {
    LangBuiltinGeneric bg = LANG_BG_NONE;
    if (lang_type_is_builtin_generic(t, &bg)) {
      return v->kind == VK_U64;
    }
  }
  if (v->kind == VK_STRUCT) {
    return t->kind == LANG_TYPE_NAMED && t->path.count > 0 &&
           t->path.parts != NULL && v->as.st.decl != NULL &&
           v->as.st.decl->name != NULL &&
           strcmp(path_last(&t->path), v->as.st.decl->name) == 0;
  }
  if (v->kind == VK_ENUM) {
    return t->kind == LANG_TYPE_NAMED && t->path.count > 0 &&
           t->path.parts != NULL && v->as.en.decl != NULL &&
           v->as.en.decl->name != NULL &&
           strcmp(path_last(&t->path), v->as.en.decl->name) == 0;
  }
  LangTypeKind tk = LANG_TYPE_ERROR;
  if (t->kind == LANG_TYPE_NAMED && t->path.count > 0 &&
      t->path.parts != NULL) {
    LangTypeKind bk;
    if (lang_builtin_type_kind(path_last(&t->path), &bk)) {
      tk = bk;
    }
  } else {
    tk = t->kind;
  }
  switch (v->kind) {
    case VK_UNIT:
      return tk == LANG_TYPE_VOID;
    case VK_BOOL:
      return tk == LANG_TYPE_BOOL;
    case VK_I8:
      return tk == LANG_TYPE_I8;
    case VK_I16:
      return tk == LANG_TYPE_I16;
    case VK_I32:
    case VK_INT_ANY:
      return tk == LANG_TYPE_I32;
    case VK_I64:
      return tk == LANG_TYPE_I64;
    case VK_ISIZE:
      return tk == LANG_TYPE_ISIZE;
    case VK_U8:
      return tk == LANG_TYPE_U8;
    case VK_U16:
      return tk == LANG_TYPE_U16;
    case VK_U32:
      return tk == LANG_TYPE_U32;
    case VK_U64:
      return tk == LANG_TYPE_U64;
    case VK_USIZE:
      return tk == LANG_TYPE_USIZE;
    case VK_F32:
      return tk == LANG_TYPE_F32;
    case VK_F64:
      return tk == LANG_TYPE_F64;
    case VK_STR:
      return tk == LANG_TYPE_STR;
    default:
      return 0;
  }
}

/* Substitute trait generic parameters and associated-type names in a trait
 * default method signature with the concrete impl's bindings. */
static LangType *vm_clone_ltype(LangVm *vm, const LangType *t) {
  if (t == NULL) return NULL;
  LangType *c = (LangType *)vm_alloc(vm, sizeof(LangType));
  if (c == NULL) return NULL;
  *c = *t;
  return c;
}

static LangType *vm_subst_trait_type(LangVm *vm, const LangType *t,
                                     const LangItem *trait,
                                     const LangItem *impl,
                                     unsigned depth) {
  if (t == NULL || trait == NULL || impl == NULL || depth > 32u) {
    return vm_clone_ltype(vm, t);
  }
  if (t->kind == LANG_TYPE_NAMED) {
    if (t->path.count == 1 && t->path.parts != NULL &&
        t->path.parts[0] != NULL) {
      const char *nm = t->path.parts[0];
      for (size_t i = 0; i < trait->n_generics; i++) {
        if (trait->generics[i].name != NULL &&
            strcmp(trait->generics[i].name, nm) == 0) {
          if (i < impl->as.methods.n_trait_args)
            return impl->as.methods.trait_args[i];
          return vm_clone_ltype(vm, t);
        }
      }
      for (size_t i = 0; i < trait->as.methods.n_assoc; i++) {
        if (trait->as.methods.assoc[i].name != NULL &&
            strcmp(trait->as.methods.assoc[i].name, nm) == 0) {
          for (size_t j = 0; j < impl->as.methods.n_assoc; j++) {
            if (impl->as.methods.assoc[j].name != NULL &&
                strcmp(impl->as.methods.assoc[j].name, nm) == 0 &&
                impl->as.methods.assoc[j].type != NULL) {
              return impl->as.methods.assoc[j].type;
            }
          }
          return vm_clone_ltype(vm, t);
        }
      }
    }
    if (t->n_generic_args > 0) {
      LangType *c = (LangType *)vm_alloc(vm, sizeof(LangType));
      if (c == NULL) return vm_clone_ltype(vm, t);
      *c = *t;
      LangType **args = (LangType **)vm_alloc(
          vm, sizeof(LangType *) * t->n_generic_args);
      if (args == NULL) return vm_clone_ltype(vm, t);
      for (size_t i = 0; i < t->n_generic_args; i++) {
        args[i] = vm_subst_trait_type(vm, t->generic_args[i], trait, impl,
                                      depth + 1u);
      }
      c->generic_args = args;
      return c;
    }
    return vm_clone_ltype(vm, t);
  }
  if (t->kind == LANG_TYPE_ARRAY) {
    LangType *elem = vm_subst_trait_type(vm, t->elem, trait, impl,
                                         depth + 1u);
    if (elem == t->elem) return vm_clone_ltype(vm, t);
    LangType *c = (LangType *)vm_alloc(vm, sizeof(LangType));
    if (c == NULL) return vm_clone_ltype(vm, t);
    *c = *t;
    c->elem = elem;
    return c;
  }
  if (t->kind == LANG_TYPE_FN) {
    LangType *c = (LangType *)vm_alloc(vm, sizeof(LangType));
    if (c == NULL) return vm_clone_ltype(vm, t);
    *c = *t;
    if (t->n_param_types > 0) {
      LangType **ps = (LangType **)vm_alloc(
          vm, sizeof(LangType *) * t->n_param_types);
      if (ps == NULL) return vm_clone_ltype(vm, t);
      for (size_t i = 0; i < t->n_param_types; i++) {
        ps[i] = vm_subst_trait_type(vm, t->param_types[i], trait, impl,
                                    depth + 1u);
      }
      c->param_types = ps;
    }
    c->return_type = vm_subst_trait_type(vm, t->return_type, trait, impl,
                                         depth + 1u);
    return c;
  }
  return vm_clone_ltype(vm, t);
}

static const LangItem *vm_subst_trait_default_method(LangVm *vm,
                                                     const LangItem *trait,
                                                     const LangItem *impl,
                                                     const LangItem *tm) {
  if (vm == NULL || trait == NULL || impl == NULL || tm == NULL) {
    return tm;
  }
  if (trait->n_generics == 0 && trait->as.methods.n_assoc == 0) {
    return tm;
  }
  LangItem *copy = (LangItem *)vm_alloc(vm, sizeof(LangItem));
  if (copy == NULL) {
    return tm;
  }
  *copy = *tm;
  if (tm->as.fn.n_params > 0 && tm->as.fn.params != NULL) {
    LangParam *ps = (LangParam *)vm_alloc(
        vm, sizeof(LangParam) * tm->as.fn.n_params);
    if (ps == NULL) {
      return tm;
    }
    for (size_t i = 0; i < tm->as.fn.n_params; i++) {
      ps[i] = tm->as.fn.params[i];
      ps[i].type = vm_subst_trait_type(vm, ps[i].type, trait, impl, 0);
    }
    copy->as.fn.params = ps;
  }
  copy->as.fn.return_type =
      vm_subst_trait_type(vm, tm->as.fn.return_type, trait, impl, 0);
  return copy;
}

static const LangItem *vm_find_impl_method(LangVm *vm, const Value *recv,
                                           const char *name,
                                           const LangItem **out_impl,
                                           int *out_ambiguous) {
  const LangItem *found = NULL;
  const LangItem *found_impl = NULL;
  int count = 0;
  if (out_ambiguous != NULL) {
    *out_ambiguous = 0;
  }
  if (out_impl != NULL) {
    *out_impl = NULL;
  }
  if (vm == NULL || vm->mod == NULL || name == NULL) {
    return NULL;
  }
  for (size_t i = 0; i < vm->mod->n_items; i++) {
    const LangItem *it = vm->mod->items[i];
    if (it == NULL || it->kind != LANG_ITEM_IMPL || it->name == NULL ||
        strcmp(it->name, "From") == 0 || it->n_generics > 0) {
      continue;
    }
    if (!vm_value_matches_type(vm, it->as.methods.for_type, recv)) {
      continue;
    }
    const LangItem *impl_method = NULL;
    for (size_t m = 0; m < it->as.methods.n_methods; m++) {
      const LangItem *mi = it->as.methods.methods[m];
      if (mi == NULL || mi->kind != LANG_ITEM_FN || mi->name == NULL ||
          strcmp(mi->name, name) != 0) {
        continue;
      }
      impl_method = mi;
      count++;
    }
    if (impl_method == NULL) {
      /* Fall back to a default method body from the trait declaration. */
      const LangItem *trait = find_item(vm, it->name, LANG_ITEM_TRAIT);
      if (trait != NULL) {
        for (size_t m = 0; m < trait->as.methods.n_methods; m++) {
          const LangItem *tm = trait->as.methods.methods[m];
          if (tm == NULL || tm->kind != LANG_ITEM_FN ||
              tm->name == NULL || strcmp(tm->name, name) != 0 ||
              tm->as.fn.body == NULL) {
            continue;
          }
          if (trait->n_generics > 0 || trait->as.methods.n_assoc > 0) {
            impl_method =
                vm_subst_trait_default_method(vm, trait, it, tm);
          } else {
            impl_method = tm;
          }
          break;
        }
      }
    }
    if (impl_method != NULL) {
      found = impl_method;
      found_impl = it;
      int impl_counted = 0;
      for (size_t m = 0; m < it->as.methods.n_methods; m++) {
        const LangItem *mi = it->as.methods.methods[m];
        if (mi == impl_method) {
          impl_counted = 1;
          break;
        }
      }
      if (!impl_counted) {
        count++;
      }
    }
  }
  if (count > 1) {
    if (out_ambiguous != NULL) {
      *out_ambiguous = 1;
    }
    return NULL;
  }
  if (count == 1 && out_impl != NULL) {
    *out_impl = found_impl;
  }
  return found;
}

static int eval_call(LangVm *vm, const LangExpr *e, const LangType *expect,
                     Value *out) {
  const LangExpr *callee = e->as.call.callee;
  size_t nargs = e->as.call.n_args;

  if (callee != NULL && callee->kind == LANG_EXPR_FIELD) {
    Value recv;
    int rrc = eval_expr(vm, callee->as.field.base, NULL, &recv);
    if (rrc == EVAL_FLOW) {
      return EVAL_FLOW;
    }
    if (rrc != EVAL_OK) {
      return -1;
    }
    const LangItem *impl_item = NULL;
    int ambiguous = 0;
    const LangItem *method = vm_find_impl_method(
        vm, &recv, callee->as.field.field, &impl_item, &ambiguous);
    if (ambiguous) {
      vm_error(vm, "E0200", e->span,
               "ambiguous method '%s' (multiple trait impls)",
               callee->as.field.field);
      return -1;
    }
    if (method == NULL || impl_item == NULL) {
      vm_error(vm, "E0100", e->span, "no method '%s' for receiver value",
               callee->as.field.field);
      return -1;
    }
    int has_self = method->as.fn.n_params > 0 &&
                   method->as.fn.params != NULL &&
                   method->as.fn.params[0].name != NULL &&
                   strcmp(method->as.fn.params[0].name, "self") == 0;
    size_t explicit_n = method->as.fn.n_params - (has_self ? 1u : 0u);
    if (nargs != explicit_n) {
      vm_error(vm, "E0201", e->span,
               "method '%s' expects %zu argument(s), got %zu",
               callee->as.field.field, explicit_n, nargs);
      return -1;
    }
    size_t total = explicit_n + 1u;
    Value *args = NULL;
    LangParam *synthetic = NULL;
    if (total > 0) {
      if (total > SIZE_MAX / sizeof(Value) ||
          total > SIZE_MAX / sizeof(LangParam)) {
        vm_oom(vm);
        return -1;
      }
      args = (Value *)malloc(total * sizeof(Value));
      if (args == NULL) {
        vm_oom(vm);
        return -1;
      }
      memset(args, 0, total * sizeof(Value));
    }
    args[0] = recv;
    const LangType *self_t = has_self ? method->as.fn.params[0].type
                                      : impl_item->as.methods.for_type;
    if (self_t != NULL &&
        vm_coerce(vm, &args[0], self_t, e->span) != 0) {
      free(args);
      return -1;
    }
    for (size_t i = 0; i < nargs; i++) {
      const LangType *pt =
          method->as.fn.params[(has_self ? 1u : 0u) + i].type;
      int arc = eval_expr(vm, e->as.call.args[i], pt, &args[i + 1u]);
      if (arc == EVAL_FLOW) {
        free(args);
        return EVAL_FLOW;
      }
      if (arc != EVAL_OK) {
        free(args);
        return -1;
      }
      if (pt != NULL &&
          vm_coerce(vm, &args[i + 1u], pt, e->as.call.args[i]->span) != 0) {
        free(args);
        return -1;
      }
    }
    int rc = 0;
    if (has_self) {
      rc = invoke_function(vm, method, e, args, total, out);
    } else {
      synthetic = (LangParam *)malloc(total * sizeof(LangParam));
      if (synthetic == NULL) {
        vm_oom(vm);
        free(args);
        return -1;
      }
      memset(synthetic, 0, total * sizeof(LangParam));
      synthetic[0].name = "self";
      synthetic[0].span = method->name_span;
      synthetic[0].type = impl_item->as.methods.for_type;
      for (size_t i = 0; i < method->as.fn.n_params; i++) {
        synthetic[i + 1u] = method->as.fn.params[i];
      }
      LangItem tfn = *method;
      tfn.as.fn.params = synthetic;
      tfn.as.fn.n_params = total;
      rc = invoke_function(vm, &tfn, e, args, total, out);
      free(synthetic);
    }
    free(args);
    return rc;
  }

  if (callee->kind == LANG_EXPR_PATH) {
    const LangNamePath *p = &callee->as.path.path;
    if (p->count < 2) {
      vm_error(vm, "E0001", e->span, "invalid enum path call");
      return -1;
    }
    const char *ename = p->parts[p->count - 2u];
    const char *vname = p->parts[p->count - 1u];
    const LangItem *en = find_item(vm, ename, LANG_ITEM_ENUM);
    if (en == NULL) {
      vm_error(vm, "E0100", e->span, "undefined enum '%s'", ename);
      return -1;
    }
    int tag = -1;
    if (!find_enum_variant(en, vname, &tag)) {
      vm_error(vm, "E0100", e->span, "undefined enum variant '%s::%s'", ename,
               vname);
      return -1;
    }
    const LangVariant *var = &en->as.enum_decl.variants[(size_t)tag];
    if (var->n_payload != nargs) {
      vm_error(vm, "E0201", e->span,
               "enum variant '%s::%s' expects %zu payload values, got %zu",
               ename, vname, var->n_payload, nargs);
      return -1;
    }
    Value *payload = NULL;
    if (nargs > 0) {
      if (nargs > SIZE_MAX / sizeof(Value)) {
        vm_oom(vm);
        return -1;
      }
      payload = (Value *)vm_alloc(vm, nargs * sizeof(Value));
      if (payload == NULL) {
        return -1;
      }
      for (size_t i = 0; i < nargs; i++) {
        int rc = eval_expr(vm, e->as.call.args[i], var->payload[i],
                           &payload[i]);
        if (rc == EVAL_FLOW) {
          return EVAL_FLOW;
        }
        if (rc != EVAL_OK) {
          return -1;
        }
        if (vm_coerce(vm, &payload[i], var->payload[i],
                      e->as.call.args[i]->span) != 0) {
          return -1;
        }
      }
    }
    memset(out, 0, sizeof(*out));
    out->kind = VK_ENUM;
    out->as.en.decl = en;
    out->as.en.tag = tag;
    out->as.en.payload = payload;
    out->as.en.npayload = nargs;
    return 0;
  }

  if (callee->kind != LANG_EXPR_IDENT) {
    vm_error(vm, "E0001", e->span,
             "unsupported call target (method/indirect calls are not in the VM)");
    return -1;
  }
  const char *name = callee->as.ident.name;
  const LangItem *ext_decl = find_item(vm, name, LANG_ITEM_EXTERN);
  if (ext_decl != NULL) {
    const char *abi = ext_decl->as.extern_decl.extern_name;
    int is_lang_abi =
        abi != NULL &&
        (strcmp(abi, "lang") == 0 || strcmp(abi, "\"lang\"") == 0);
    if (!is_lang_abi) {
      vm_error(vm, "E0200", e->span,
               "extern function '%s' has no body and cannot be called by the "
               "VM",
               name);
      return -1;
    }
  }
  const LangItem *fn = find_item(vm, name, LANG_ITEM_FN);
  if (fn != NULL && fn->as.fn.body != NULL) {
    if (nargs != fn->as.fn.n_params) {
      vm_error(vm, "E0201", e->span,
               "function '%s' expects %zu arguments, got %zu", name,
               fn->as.fn.n_params, nargs);
      return -1;
    }
    Value *args = NULL;
    if (nargs > 0) {
      if (nargs > SIZE_MAX / sizeof(Value)) {
        vm_oom(vm);
        return -1;
      }
      args = (Value *)vm_alloc(vm, nargs * sizeof(Value));
      if (args == NULL) {
        return -1;
      }
      for (size_t i = 0; i < nargs; i++) {
        const LangType *pt = fn->as.fn.params[i].type;
        int rc = eval_expr(vm, e->as.call.args[i], pt, &args[i]);
        if (rc == EVAL_FLOW) {
          return EVAL_FLOW;
        }
        if (rc != EVAL_OK) {
          return -1;
        }
        if (vm_coerce(vm, &args[i], pt, e->as.call.args[i]->span) != 0) {
          return -1;
        }
      }
    }
    return invoke_function(vm, fn, e, args, nargs, out);
  }

  if (strcmp(name, "ptr_null") == 0) {
    if (nargs != 0) {
      vm_error(vm, "E0201", e->span, "'ptr_null' expects 0 arguments");
      return -1;
    }
    memset(out, 0, sizeof(*out));
    out->kind = VK_PTR;
    out->as.ptr.base = NULL;
    out->as.ptr.off = 0;
    return 0;
  }
  if (strcmp(name, "box") == 0) {
    if (nargs != 1) {
      vm_error(vm, "E0201", e->span, "'box' expects 1 argument");
      return -1;
    }
    Value v;
    int rc = eval_expr(vm, e->as.call.args[0], NULL, &v);
    if (rc == EVAL_FLOW) {
      return EVAL_FLOW;
    }
    if (rc != EVAL_OK) {
      return -1;
    }
    VmBox *cell = (VmBox *)vm_alloc(vm, sizeof(VmBox));
    if (cell == NULL) {
      return -1;
    }
    memset(cell, 0, sizeof(*cell));
    if (value_copy(vm, &v, &cell->value) != 0) {
      return -1;
    }
    memset(out, 0, sizeof(*out));
    out->kind = VK_BOX;
    out->as.box = cell;
    return 0;
  }
  if (strcmp(name, "box_free") == 0) {
    if (nargs != 1) {
      vm_error(vm, "E0201", e->span, "'box_free' expects 1 argument");
      return -1;
    }
    Value v;
    int rc = eval_expr(vm, e->as.call.args[0], NULL, &v);
    if (rc == EVAL_FLOW) {
      return EVAL_FLOW;
    }
    if (rc != EVAL_OK) {
      return -1;
    }
    if (v.kind != VK_BOX || v.as.box == NULL) {
      vm_error(vm, "E0200", e->span, "'box_free' expects Box[T], found %s",
               vkind_name(v.kind));
      return -1;
    }
    if (v.as.box->freed) {
      vm_error(vm, "E0301", e->span, "double free of Box value");
      return -1;
    }
    v.as.box->freed = 1;
    v.as.box->value = unit_value();
    *out = unit_value();
    return 0;
  }

  {
    int handled = 0;
    int crc = vm_eval_concurrency(vm, name, e, expect, out, &handled);
    if (handled) {
      return crc;
    }
  }

  Builtin bi = builtin_id(name);
  if (bi != BI_NONE) {
    Value *args = NULL;
    if (nargs > 0) {
      if (nargs > SIZE_MAX / sizeof(Value)) {
        vm_oom(vm);
        return -1;
      }
      args = (Value *)vm_alloc(vm, nargs * sizeof(Value));
      if (args == NULL) {
        return -1;
      }
      for (size_t i = 0; i < nargs; i++) {
        int rc = eval_expr(vm, e->as.call.args[i], NULL, &args[i]);
        if (rc == EVAL_FLOW) {
          return EVAL_FLOW;
        }
        if (rc != EVAL_OK) {
          return -1;
        }
      }
    }
    return eval_builtin(vm, bi, e, args, nargs, out);
  }

  const LangItem *st = find_item(vm, name, LANG_ITEM_STRUCT);
  if (st != NULL) {
    if (nargs != st->as.struct_decl.n_fields) {
      vm_error(vm, "E0201", e->span,
               "struct '%s' expects %zu field values, got %zu", name,
               st->as.struct_decl.n_fields, nargs);
      return -1;
    }
    size_t nf = st->as.struct_decl.n_fields;
    Value *fields = NULL;
    if (nf > 0) {
      if (nf > SIZE_MAX / sizeof(Value)) {
        vm_oom(vm);
        return -1;
      }
      fields = (Value *)vm_alloc(vm, nf * sizeof(Value));
      if (fields == NULL) {
        return -1;
      }
      for (size_t i = 0; i < nf; i++) {
        const LangType *ft = st->as.struct_decl.fields[i].type;
        int rc = eval_expr(vm, e->as.call.args[i], ft, &fields[i]);
        if (rc == EVAL_FLOW) {
          return EVAL_FLOW;
        }
        if (rc != EVAL_OK) {
          return -1;
        }
        if (vm_coerce(vm, &fields[i], ft, e->as.call.args[i]->span) != 0) {
          return -1;
        }
      }
    }
    memset(out, 0, sizeof(*out));
    out->kind = VK_STRUCT;
    out->as.st.decl = st;
    out->as.st.fields = fields;
    return 0;
  }

  vm_error(vm, "E0100", e->span, "undefined function '%s'", name);
  return -1;
}

static int vk_to_lang_kind(VKind k, LangTypeKind *out) {
  switch (k) {
    case VK_I8:
      *out = LANG_TYPE_I8;
      return 1;
    case VK_I16:
      *out = LANG_TYPE_I16;
      return 1;
    case VK_I32:
    case VK_INT_ANY:
      *out = LANG_TYPE_I32;
      return 1;
    case VK_I64:
      *out = LANG_TYPE_I64;
      return 1;
    case VK_ISIZE:
      *out = LANG_TYPE_ISIZE;
      return 1;
    case VK_U8:
      *out = LANG_TYPE_U8;
      return 1;
    case VK_U16:
      *out = LANG_TYPE_U16;
      return 1;
    case VK_U32:
      *out = LANG_TYPE_U32;
      return 1;
    case VK_U64:
      *out = LANG_TYPE_U64;
      return 1;
    case VK_USIZE:
      *out = LANG_TYPE_USIZE;
      return 1;
    default:
      return 0;
  }
}

static int eval_cast(LangVm *vm, const LangExpr *e, Value *out) {
  Value v;
  int rc = eval_expr(vm, e->as.cast.operand, NULL, &v);
  if (rc != EVAL_OK) {
    return rc;
  }
  const LangType *tt = resolve_type(vm, e->as.cast.type);
  if (tt == NULL) {
    vm_error(vm, "E0200", e->span, "invalid cast target type");
    return EVAL_ABORT;
  }
  VKind tk = VK_I32;
  if (tt->kind == LANG_TYPE_BOOL) {
    if (v.kind != VK_BOOL) {
      vm_error(vm, "E0200", e->span, "cast to bool requires bool operand");
      return EVAL_ABORT;
    }
    *out = v;
    return EVAL_OK;
  }
  if (!langtype_to_vkind(tt, &tk)) {
    vm_error(vm, "E0200", e->span,
             "only numeric and bool casts are supported by the VM");
    return EVAL_ABORT;
  }
  if (v.kind == VK_F32 || v.kind == VK_F64) {
    double d = v.as.f;
    if (tk == VK_F32 || tk == VK_F64) {
      if (tk == VK_F32) {
        d = (double)(float)d;
      }
      *out = v;
      out->kind = tk;
      out->as.f = d;
      return EVAL_OK;
    }
    if (!isfinite(d) || d < -9223372036854775808.0 ||
        d >= 18446744073709551616.0) {
      vm_trap(vm, "R0002", "cast out of range", e->span);
      return EVAL_ABORT;
    }
    if (vk_is_signed_int(tk)) {
      int64_t sv = (int64_t)d;
      *out = int_from_bits(tk, (uint64_t)sv);
    } else {
      uint64_t uv = d < 0.0 ? 0u : (uint64_t)d;
      *out = int_from_bits(tk, uv);
    }
    return EVAL_OK;
  }
  if (vk_is_int(v.kind)) {
    if (tk == VK_F32 || tk == VK_F64) {
      double d = vk_is_signed_int(v.kind) ? (double)(int64_t)v.as.u
                                          : (double)v.as.u;
      if (tk == VK_F32) {
        d = (double)(float)d;
      }
      memset(out, 0, sizeof(*out));
      out->kind = tk;
      out->as.f = d;
      return EVAL_OK;
    }
    LangTypeKind src_kind = LANG_TYPE_VOID;
    LangTypeKind dst_kind = tt->kind;
    if (!e->as.cast.unchecked && lang_type_kind_is_integer(dst_kind) &&
        vk_to_lang_kind(v.kind, &src_kind) &&
        !lang_integer_cast_lossless(src_kind, dst_kind)) {
      int64_t min_s = 0;
      uint64_t max_u = 0;
      int dst_signed = 0;
      lang_type_kind_int_bounds(dst_kind, &min_s, &max_u, &dst_signed);
      int bad = 0;
      if (vk_is_signed_int(v.kind)) {
        int64_t sv = (int64_t)v.as.u;
        if (dst_signed) {
          int64_t max_s = (int64_t)max_u;
          bad = sv < min_s || sv > max_s;
        } else {
          bad = sv < 0 || (uint64_t)sv > max_u;
        }
      } else {
        uint64_t uv = v.as.u;
        bad = uv > max_u;
      }
      if (bad) {
        vm_trap(vm, "R0002", "cast out of range", e->span);
        return EVAL_ABORT;
      }
    }
    *out = int_from_bits(tk, v.as.u);
    return EVAL_OK;
  }
  if (v.kind == VK_BOOL) {
    if (vk_is_int(tk)) {
      *out = int_from_bits(tk, v.as.b != 0 ? 1u : 0u);
      return EVAL_OK;
    }
  }
  vm_error(vm, "E0200", e->span, "unsupported cast operand");
  return EVAL_ABORT;
}

static int eval_const_item(LangVm *vm, const LangItem *ci,
                           const LangExpr *use, Value *out) {
  if (ci == NULL || ci->as.const_decl.init == NULL) {
    vm_error(vm, "E0001", use->span, "constant '%s' has no initializer",
             ci != NULL && ci->name != NULL ? ci->name : "?");
    return -1;
  }
  if (vm->const_depth >= 64u) {
    vm_error(vm, "E0200", use->span,
             "constant expression nesting too deep");
    return -1;
  }
  vm->const_depth++;
  Binding *saved_env = vm->env;
  vm->env = NULL;
  Value v = unit_value();
  int rc = eval_expr(vm, ci->as.const_decl.init, ci->as.const_decl.type, &v);
  if (rc == EVAL_OK) {
    if (vm_coerce(vm, &v, ci->as.const_decl.type,
                  ci->as.const_decl.init->span) != 0) {
      rc = EVAL_ABORT;
    }
  } else if (rc == EVAL_FLOW) {
    rc = EVAL_ABORT;
  }
  vm->env = saved_env;
  vm->const_depth--;
  if (rc != EVAL_OK) {
    return -1;
  }
  *out = v;
  return 0;
}

static int eval_expr(LangVm *vm, const LangExpr *e, const LangType *expect,
                     Value *out) {
  if (vm->aborted) {
    return EVAL_ABORT;
  }
  if (vm_step(vm, e->span) != 0) {
    return EVAL_ABORT;
  }
  switch (e->kind) {
    case LANG_EXPR_INT:
      return eval_int_literal(vm, e, expect, out) == 0 ? EVAL_OK : EVAL_ABORT;
    case LANG_EXPR_FLOAT: {
      double d = 0.0;
      if (parse_float_literal(vm, e, &d) != 0) {
        return EVAL_ABORT;
      }
      VKind fk = VK_F64;
      VKind hk = VK_F64;
      if (e->as.float_lit.suffix == LANG_FLOAT_SUFFIX_F32) {
        fk = VK_F32;
      } else if (e->as.float_lit.suffix == LANG_FLOAT_SUFFIX_F64) {
        fk = VK_F64;
      } else if (expect_float_kind(vm, expect, &hk)) {
        fk = hk;
      }
      if (fk == VK_F32) {
        d = (double)(float)d;
      }
      memset(out, 0, sizeof(*out));
      out->kind = fk;
      out->as.f = d;
      return EVAL_OK;
    }
    case LANG_EXPR_BOOL:
      *out = bool_value(e->as.bool_lit.value != 0);
      return EVAL_OK;
    case LANG_EXPR_STRING:
      memset(out, 0, sizeof(*out));
      out->kind = VK_STR;
      out->as.str.data = e->as.string_lit.data;
      out->as.str.len = e->as.string_lit.length;
      return EVAL_OK;
    case LANG_EXPR_IDENT: {
      Binding *b = lookup_binding(vm, e->as.ident.name);
      if (b != NULL) {
        if (value_copy(vm, &b->val, out) != 0) {
          return EVAL_ABORT;
        }
        return EVAL_OK;
      }
      const LangItem *ci = find_item(vm, e->as.ident.name, LANG_ITEM_CONST);
      if (ci != NULL) {
        if (eval_const_item(vm, ci, e, out) != 0) {
          return EVAL_ABORT;
        }
        return EVAL_OK;
      }
      vm_error(vm, "E0100", e->span, "undefined name '%s'",
               e->as.ident.name);
      return EVAL_ABORT;
    }
    case LANG_EXPR_PATH: {
      const LangNamePath *p = &e->as.path.path;
      if (p->count < 2) {
        vm_error(vm, "E0100", e->span, "undefined name");
        return EVAL_ABORT;
      }
      const char *ename = p->parts[p->count - 2u];
      const char *vname = p->parts[p->count - 1u];
      const LangItem *en = find_item(vm, ename, LANG_ITEM_ENUM);
      if (en == NULL) {
        vm_error(vm, "E0100", e->span, "undefined enum '%s'", ename);
        return EVAL_ABORT;
      }
      int tag = -1;
      if (!find_enum_variant(en, vname, &tag)) {
        vm_error(vm, "E0100", e->span, "undefined enum variant '%s::%s'",
                 ename, vname);
        return EVAL_ABORT;
      }
      const LangVariant *var = &en->as.enum_decl.variants[(size_t)tag];
      if (var->n_payload != 0) {
        vm_error(vm, "E0201", e->span,
                 "enum variant '%s::%s' requires %zu payload values", ename,
                 vname, var->n_payload);
        return EVAL_ABORT;
      }
      memset(out, 0, sizeof(*out));
      out->kind = VK_ENUM;
      out->as.en.decl = en;
      out->as.en.tag = tag;
      out->as.en.payload = NULL;
      out->as.en.npayload = 0;
      return EVAL_OK;
    }
    case LANG_EXPR_UNARY: {
      int rc = eval_unary(vm, e, expect, out);
      return rc == EVAL_FLOW ? EVAL_FLOW : (rc == 0 ? EVAL_OK : EVAL_ABORT);
    }
    case LANG_EXPR_CAST:
      return eval_cast(vm, e, out);
    case LANG_EXPR_BINARY: {
      int rc = eval_binary(vm, e, expect, out);
      return rc == EVAL_FLOW ? EVAL_FLOW : (rc == 0 ? EVAL_OK : EVAL_ABORT);
    }
    case LANG_EXPR_ASSIGN: {
      LangType ttbuf;
      const LangType *tt = static_target_type(vm, e->as.assign.target);
      const LangExpr *target = e->as.assign.target;
      int target_is_view_var =
          target != NULL && target->kind == LANG_EXPR_IDENT;
      if (tt != NULL && tt->is_view && !target_is_view_var) {
        /* Assignment through `*view` targets the viewed value, not the view
         * handle itself. Rebinding an identifier of view type (`s = &other`)
         * assigns the handle and keeps the declared view type. */
        ttbuf = *tt;
        ttbuf.is_view = 0;
        ttbuf.view_mut = 0;
        tt = &ttbuf;
      }
      Value rhs;
      int rc = eval_expr(vm, e->as.assign.value, tt, &rhs);
      if (rc != EVAL_OK) {
        return rc;
      }
      Value *slot = NULL;
      int prc = resolve_place(vm, e->as.assign.target, &slot);
      if (prc == EVAL_FLOW) {
        return EVAL_FLOW;
      }
      if (prc != 0) {
        return EVAL_ABORT;
      }
      if (tt != NULL) {
        if (vm_coerce(vm, &rhs, tt, e->span) != 0) {
          return EVAL_ABORT;
        }
      } else {
        if (slot->kind != VK_UNIT) {
          if (coerce_to_kind(vm, &rhs, slot->kind, e->span) != 0) {
            return EVAL_ABORT;
          }
        }
      }
      Value copy;
      if (value_copy(vm, &rhs, &copy) != 0) {
        return EVAL_ABORT;
      }
      *slot = copy;
      *out = unit_value();
      return EVAL_OK;
    }
    case LANG_EXPR_CALL: {
      int rc = eval_call(vm, e, expect, out);
      return rc == EVAL_FLOW ? EVAL_FLOW : (rc == 0 ? EVAL_OK : EVAL_ABORT);
    }
    case LANG_EXPR_INDEX: {
      Value base;
      int rc = eval_expr(vm, e->as.index.base, NULL, &base);
      if (rc != EVAL_OK) {
        return rc;
      }
      Value idx;
      rc = eval_expr(vm, e->as.index.index, NULL, &idx);
      if (rc != EVAL_OK) {
        return rc;
      }
      const Value *bp = &base;
      if (base.kind == VK_REF) {
        bp = deref_view_place(&base);
        if (bp == NULL) {
          vm_error(vm, "E0305", e->span, "dangling view reference");
          return EVAL_ABORT;
        }
      }
      if (bp->kind == VK_ARRAY) {
        size_t pos = 0;
        if (index_value(vm, &idx, bp->as.arr.len, e->span, &pos) != 0) {
          return EVAL_ABORT;
        }
        if (value_copy(vm, &bp->as.arr.elems[pos], out) != 0) {
          return EVAL_ABORT;
        }
        return EVAL_OK;
      }
      if (bp->kind == VK_STR) {
        size_t pos = 0;
        if (index_value(vm, &idx, bp->as.str.len, e->span, &pos) != 0) {
          return EVAL_ABORT;
        }
        unsigned char b = (unsigned char)bp->as.str.data[pos];
        *out = int_unsigned_value(VK_U8, (uint64_t)b);
        return EVAL_OK;
      }
      vm_error(vm, "E0200", e->span, "cannot index a value of type %s",
               vkind_name(bp->kind));
      return EVAL_ABORT;
    }
    case LANG_EXPR_FIELD: {
      Value base;
      int rc = eval_expr(vm, e->as.field.base, NULL, &base);
      if (rc != EVAL_OK) {
        return rc;
      }
      const Value *bp = &base;
      if (base.kind == VK_REF) {
        bp = deref_view_place(&base);
        if (bp == NULL) {
          vm_error(vm, "E0305", e->span, "dangling view reference");
          return EVAL_ABORT;
        }
      }
      if (bp->kind != VK_STRUCT) {
        vm_error(vm, "E0200", e->span,
                 "field access requires a struct, found %s",
                 vkind_name(bp->kind));
        return EVAL_ABORT;
      }
      size_t idx = 0;
      if (!find_struct_field(bp->as.st.decl, e->as.field.field, &idx)) {
        vm_error(vm, "E0001", e->span, "unknown field '%s'",
                 e->as.field.field);
        return EVAL_ABORT;
      }
      if (value_copy(vm, &bp->as.st.fields[idx], out) != 0) {
        return EVAL_ABORT;
      }
      return EVAL_OK;
    }
    case LANG_EXPR_ARRAY: {
      int rc = eval_array_literal(vm, e, expect, out);
      return rc == EVAL_FLOW ? EVAL_FLOW : (rc == 0 ? EVAL_OK : EVAL_ABORT);
    }
    case LANG_EXPR_BLOCK: {
      Flow flow = exec_block(vm, e->as.block.block);
      if (flow == FLOW_ABORT || vm->aborted) {
        return EVAL_ABORT;
      }
      if (flow != FLOW_NORMAL) {
        vm->pending_flow = flow;
        return EVAL_FLOW;
      }
      *out = unit_value();
      return EVAL_OK;
    }
    case LANG_EXPR_TRY: {
      Value v;
      int rc = eval_expr(vm, e->as.try_expr.operand, NULL, &v);
      if (rc != EVAL_OK) {
        return rc;
      }
      LangTryShape sh;
      if (v.kind != VK_ENUM ||
          lang_enum_try_shape(v.as.en.decl, &sh) == LANG_TRY_ENUM_NONE) {
        vm_error(vm, "E0200", e->span,
                 "operator '?' requires a Result or Option value");
        return EVAL_ABORT;
      }
      if (v.as.en.tag == sh.ok_variant) {
        if (v.as.en.npayload < 1) {
          vm_error(vm, "E0001", e->span, "malformed success enum payload");
          return EVAL_ABORT;
        }
        if (value_copy(vm, &v.as.en.payload[0], out) != 0) {
          return EVAL_ABORT;
        }
        return EVAL_OK;
      }
      if (vm->cur_fn == NULL ||
          item_call_ret(vm->cur_fn) == NULL) {
        vm_error(vm, "E0200", e->span,
                 "cannot use '?' outside a returning function");
        return EVAL_ABORT;
      }
      LangTryShape rsh;
      const LangItem *ritem = NULL;
      if (!vm_try_type_info(vm, item_call_ret(vm->cur_fn), &rsh,
                            &ritem) ||
          rsh.kind != sh.kind) {
        vm_error(vm, "E0200", e->span,
                 "cannot use '?' in a function without a compatible return "
                 "type");
        return EVAL_ABORT;
      }
      Value ret;
      memset(&ret, 0, sizeof(ret));
      ret.kind = VK_ENUM;
      ret.as.en.decl = ritem;
      ret.as.en.tag = rsh.err_variant;
      if (sh.kind == LANG_TRY_ENUM_RESULT) {
        if (v.as.en.npayload < 1) {
          vm_error(vm, "E0001", e->span, "malformed error enum payload");
          return EVAL_ABORT;
        }
        const LangType *src_err =
            v.as.en.decl->as.enum_decl.variants[(size_t)sh.err_variant]
                .payload[0];
        const LangType *dst_err =
            ritem->as.enum_decl.variants[(size_t)rsh.err_variant].payload[0];
        Value converted;
        memset(&converted, 0, sizeof(converted));
        const Value *src_val = &v.as.en.payload[0];
        if (!vm_types_equal(vm, src_err, dst_err)) {
          const LangItem *conv = vm_find_from_method(vm, src_err, dst_err);
          if (conv == NULL) {
            vm_error(vm, "E0200", e->span,
                     "no From conversion between these error types");
            return EVAL_ABORT;
          }
          if (invoke_function(vm, conv, e, src_val, 1, &converted) != 0) {
            return EVAL_ABORT;
          }
          src_val = &converted;
        }
        Value *payload = (Value *)vm_alloc(vm, sizeof(Value));
        if (payload == NULL) {
          return EVAL_ABORT;
        }
        if (value_copy(vm, src_val, &payload[0]) != 0) {
          return EVAL_ABORT;
        }
        ret.as.en.payload = payload;
        ret.as.en.npayload = 1;
      }
      vm->ret_val = ret;
      vm->error_exit = 1;
      vm->pending_flow = FLOW_RETURN;
      return EVAL_FLOW;
    }
    case LANG_EXPR_SPAWN: {
      const LangExpr *call = e->as.spawn.call;
      if (call == NULL || call->kind != LANG_EXPR_CALL ||
          call->as.call.callee == NULL ||
          call->as.call.callee->kind != LANG_EXPR_IDENT) {
        vm_error(vm, "E0200", e->span, "malformed spawn expression");
        return EVAL_ABORT;
      }
      const char *fname = call->as.call.callee->as.ident.name;
      const LangItem *fn = find_item(vm, fname, LANG_ITEM_FN);
      if (fn == NULL || fn->as.fn.body == NULL) {
        vm_error(vm, "E0100", e->span,
                 "spawn target '%s' is not a function with a body", fname);
        return EVAL_ABORT;
      }
      size_t nargs = call->as.call.n_args;
      Value *args = NULL;
      if (nargs > 0) {
        args = (Value *)vm_alloc(vm, nargs * sizeof(Value));
        if (args == NULL) {
          return EVAL_ABORT;
        }
        for (size_t ai = 0; ai < nargs; ai++) {
          const LangType *pt = ai < fn->as.fn.n_params
                                   ? fn->as.fn.params[ai].type
                                   : NULL;
          int rc = eval_expr(vm, call->as.call.args[ai], pt, &args[ai]);
          if (rc != EVAL_OK) {
            return rc;
          }
          if (pt != NULL &&
              vm_coerce(vm, &args[ai], pt,
                        call->as.call.args[ai]->span) != 0) {
            return EVAL_ABORT;
          }
        }
      }
      uint64_t handle = 0;
      if (vm_spawn_task(vm, fn, args, nargs, &handle) != 0) {
        return EVAL_ABORT;
      }
      memset(out, 0, sizeof(*out));
      out->kind = VK_U64;
      out->as.u = handle;
      return EVAL_OK;
    }
    case LANG_EXPR_COALESCE: {
      Value v;
      int rc = eval_expr(vm, e->as.coalesce.lhs, NULL, &v);
      if (rc != EVAL_OK) {
        return rc;
      }
      LangTryShape sh;
      if (v.kind != VK_ENUM ||
          lang_enum_try_shape(v.as.en.decl, &sh) == LANG_TRY_ENUM_NONE) {
        vm_error(vm, "E0200", e->span,
                 "operator ?? requires a Result or Option value");
        return EVAL_ABORT;
      }
      if (v.as.en.tag == sh.ok_variant) {
        if (v.as.en.npayload < 1) {
          vm_error(vm, "E0001", e->span, "malformed success enum payload");
          return EVAL_ABORT;
        }
        if (value_copy(vm, &v.as.en.payload[0], out) != 0) {
          return EVAL_ABORT;
        }
        return EVAL_OK;
      }
      return eval_expr(vm, e->as.coalesce.rhs, e->type, out);
    }
  }
  vm_error(vm, "E0001", e->span, "unsupported expression kind");
  return EVAL_ABORT;
}

/* ------------------------------------------------------------------ */
/* Patterns and match                                                  */
/* ------------------------------------------------------------------ */

static int match_pattern(LangVm *vm, const LangPattern *pat, const Value *val,
                         int *matched) {
  *matched = 0;
  if (pat == NULL || val == NULL) {
    return 0;
  }
  switch (pat->kind) {
    case LANG_PAT_WILD:
      *matched = 1;
      return 0;
    case LANG_PAT_IDENT: {
      Value copy;
      if (value_copy(vm, val, &copy) != 0) {
        return -1;
      }
      if (env_push(vm, pat->name, copy, NULL) != 0) {
        return -1;
      }
      *matched = 1;
      return 0;
    }
    case LANG_PAT_BOOL:
      if (val->kind == VK_BOOL &&
          (val->as.b != 0) == (pat->bool_value != 0)) {
        *matched = 1;
      }
      return 0;
    case LANG_PAT_INT:
      if (vk_is_int(val->kind)) {
        if (vk_is_signed_int(val->kind)) {
          *matched = (uint64_t)(int64_t)val->as.u == pat->int_value;
        } else {
          *matched = val->as.u == pat->int_value;
        }
      }
      return 0;
    case LANG_PAT_FLOAT:
      if (val->kind == VK_F32 || val->kind == VK_F64) {
        double actual = val->as.f;
        if (val->kind == VK_F32) {
          actual = (double)(float)actual;
        }
        *matched = actual == pat->float_value;
      }
      return 0;
    case LANG_PAT_STRUCT: {
      if (val->kind != VK_STRUCT || val->as.st.decl == NULL) {
        return 0;
      }
      const LangItem *decl = val->as.st.decl;
      if (!str_eq(decl->name, pat->name)) {
        return 0;
      }
      if (pat->n_subpatterns != decl->as.struct_decl.n_fields) {
        return 0;
      }
      for (size_t i = 0; i < pat->n_subpatterns; i++) {
        int sub = 0;
        const Value *fv =
            val->as.st.fields != NULL ? &val->as.st.fields[i] : NULL;
        if (fv == NULL ||
            match_pattern(vm, &pat->subpatterns[i], fv, &sub) != 0) {
          return -1;
        }
        if (!sub) {
          *matched = 0;
          return 0;
        }
      }
      *matched = 1;
      return 0;
    }
    case LANG_PAT_STRING: {
      if (val->kind != VK_STR) {
        return 0;
      }
      const char *pdata = pat->string_data != NULL ? pat->string_data : "";
      size_t plen = pat->string_length;
      if (val->as.str.len == plen &&
          (plen == 0 || memcmp(val->as.str.data, pdata, plen) == 0)) {
        *matched = 1;
      }
      return 0;
    }
    case LANG_PAT_PATH: {
      if (val->kind != VK_ENUM || val->as.en.decl == NULL) {
        return 0;
      }
      const LangNamePath *p = &pat->path;
      if (p->count < 2 || p->parts == NULL) {
        return 0;
      }
      const char *ename = p->parts[p->count - 2u];
      const char *vname = p->parts[p->count - 1u];
      if (!str_eq(val->as.en.decl->name, ename)) {
        return 0;
      }
      int tag = val->as.en.tag;
      if (tag < 0 ||
          (size_t)tag >= val->as.en.decl->as.enum_decl.n_variants) {
        return 0;
      }
      const LangVariant *var =
          &val->as.en.decl->as.enum_decl.variants[(size_t)tag];
      if (!str_eq(var->name, vname)) {
        return 0;
      }
      *matched = 1;
      if (pat->n_subpatterns == 0) {
        return 0;
      }
      if (pat->n_subpatterns != var->n_payload ||
          val->as.en.npayload < pat->n_subpatterns) {
        *matched = 0;
        return 0;
      }
      for (size_t i = 0; i < pat->n_subpatterns; i++) {
        int sub = 0;
        if (match_pattern(vm, &pat->subpatterns[i],
                          &val->as.en.payload[i], &sub) != 0) {
          return -1;
        }
        if (!sub) {
          *matched = 0;
          return 0;
        }
      }
      *matched = 1;
      return 0;
    }
  }
  return 0;
}

/* ------------------------------------------------------------------ */
/* Statements and blocks                                               */
/* ------------------------------------------------------------------ */

typedef struct DeferEntry {
  const LangStmt *st;
} DeferEntry;

static int vm_run_drop_body(LangVm *vm, const LangItem *drop,
                            const Binding *b) {
  if (drop == NULL || drop->kind != LANG_ITEM_DROP ||
      drop->as.drop_decl.body == NULL || b == NULL) {
    return 0;
  }
  if (vm->drop_depth >= 64u) {
    vm_error(vm, "E0001", drop->span,
             "drop recursion limit exceeded");
    return -1;
  }
  Value selfcopy;
  if (value_copy(vm, &b->val, &selfcopy) != 0) {
    return -1;
  }
  Binding *marker = vm->env;
  if (env_push(vm, "self", selfcopy, b->decl_type) != 0) {
    return -1;
  }
  vm->drop_depth++;
  Flow df = exec_block(vm, drop->as.drop_decl.body);
  vm->drop_depth--;
  env_pop(vm, marker);
  if (df == FLOW_ABORT || vm->aborted) {
    return -1;
  }
  if (df != FLOW_NORMAL) {
    vm_error(vm, "E0001", drop->span,
             "control flow inside a drop body is not allowed");
    return -1;
  }
  return 0;
}

static Flow exec_block(LangVm *vm, const LangBlock *blk) {
  if (vm->aborted) {
    return FLOW_ABORT;
  }
  Binding *marker = vm->env;
  DeferEntry *defers = NULL;
  size_t n_defers = 0;
  size_t cap_defers = 0;
  Binding **locals = NULL;
  size_t n_locals = 0;
  size_t cap_locals = 0;
  Flow flow = FLOW_NORMAL;
  for (size_t i = 0; blk != NULL && i < blk->count; i++) {
    if (vm_step(vm, blk->stmts[i]->span) != 0) {
      flow = FLOW_ABORT;
      break;
    }
    const LangStmt *st = blk->stmts[i];
    if (st->kind == LANG_STMT_DEFER) {
      if (n_defers == cap_defers) {
        size_t nc = cap_defers == 0 ? 8u : cap_defers * 2u;
        if (nc > SIZE_MAX / sizeof(DeferEntry)) {
          vm_oom(vm);
          flow = FLOW_ABORT;
          break;
        }
        DeferEntry *grown =
            (DeferEntry *)realloc(defers, nc * sizeof(DeferEntry));
        if (grown == NULL) {
          vm_oom(vm);
          flow = FLOW_ABORT;
          break;
        }
        defers = grown;
        cap_defers = nc;
      }
      defers[n_defers].st = st;
      n_defers++;
      continue;
    }
    Binding *before = vm->env;
    flow = exec_stmt(vm, st);
    if (st->kind == LANG_STMT_LOCAL && flow == FLOW_NORMAL &&
        vm->env != before) {
      if (n_locals == cap_locals) {
        size_t nc = cap_locals == 0 ? 8u : cap_locals * 2u;
        if (nc > SIZE_MAX / sizeof(Binding *)) {
          vm_oom(vm);
          flow = FLOW_ABORT;
          break;
        }
        Binding **grown =
            (Binding **)realloc(locals, nc * sizeof(Binding *));
        if (grown == NULL) {
          vm_oom(vm);
          flow = FLOW_ABORT;
          break;
        }
        locals = grown;
        cap_locals = nc;
      }
      locals[n_locals++] = vm->env;
    }
    if (flow != FLOW_NORMAL) {
      break;
    }
  }
  if (flow != FLOW_ABORT && !vm->aborted) {
    int err_path = (flow == FLOW_RETURN && vm->error_exit);
    for (size_t i = n_defers; i > 0; i--) {
      const LangStmt *dst = defers[i - 1u].st;
      if (dst->as.defer_stmt.is_errdefer && !err_path) {
        continue;
      }
      Flow dflow = exec_block(vm, dst->as.defer_stmt.body);
      if (dflow == FLOW_ABORT || vm->aborted) {
        flow = FLOW_ABORT;
        break;
      }
      if (dflow != FLOW_NORMAL) {
        vm_error(vm, "E0001", dst->span,
                 "control flow inside a defer block is not allowed");
        flow = FLOW_ABORT;
        break;
      }
    }
    if (flow != FLOW_ABORT && !vm->aborted) {
      for (size_t i = n_locals; i > 0; i--) {
        Binding *b = locals[i - 1u];
        const LangItem *drop = vm_find_drop_for_type(vm, b->decl_type);
        if (drop != NULL && vm_run_drop_body(vm, drop, b) != 0) {
          flow = FLOW_ABORT;
          break;
        }
      }
    }
  }
  free(locals);
  free(defers);
  env_pop(vm, marker);
  return flow;
}

static Flow exec_stmt(LangVm *vm, const LangStmt *st) {
  if (vm->aborted) {
    return FLOW_ABORT;
  }
  if (vm_step(vm, st->span) != 0) {
    return FLOW_ABORT;
  }
  switch (st->kind) {
    case LANG_STMT_LOCAL: {
      const LangType *lt = st->as.local.type;
      if (st->as.local.init == NULL) {
        vm_error(vm, "E0001", st->span,
                 "local declaration requires an initializer");
        return FLOW_ABORT;
      }
      Value v;
      int rc = eval_expr(vm, st->as.local.init, lt, &v);
      if (rc == EVAL_FLOW) {
        return take_pending(vm);
      }
      if (rc != EVAL_OK) {
        return FLOW_ABORT;
      }
      if (vm_coerce(vm, &v, lt, st->as.local.init->span) != 0) {
        return FLOW_ABORT;
      }
      Value copy;
      if (value_copy(vm, &v, &copy) != 0) {
        return FLOW_ABORT;
      }
      if (env_push(vm, st->as.local.name, copy, lt) != 0) {
        return FLOW_ABORT;
      }
      return FLOW_NORMAL;
    }
    case LANG_STMT_EXPR: {
      Value v;
      int rc = eval_expr(vm, st->as.expr_stmt.expr, NULL, &v);
      if (rc == EVAL_FLOW) {
        return take_pending(vm);
      }
      if (rc != EVAL_OK) {
        return FLOW_ABORT;
      }
      return FLOW_NORMAL;
    }
    case LANG_STMT_IF: {
      Value cond;
      int rc = eval_expr(vm, st->as.if_stmt.cond, NULL, &cond);
      if (rc == EVAL_FLOW) {
        return take_pending(vm);
      }
      if (rc != EVAL_OK) {
        return FLOW_ABORT;
      }
      if (cond.kind != VK_BOOL) {
        vm_error(vm, "E0200", st->as.if_stmt.cond->span,
                 "if condition must be bool, found %s",
                 vkind_name(cond.kind));
        return FLOW_ABORT;
      }
      if (cond.as.b) {
        return exec_block(vm, st->as.if_stmt.then_block);
      }
      if (st->as.if_stmt.else_if != NULL) {
        return exec_stmt(vm, st->as.if_stmt.else_if);
      }
      if (st->as.if_stmt.else_block != NULL) {
        return exec_block(vm, st->as.if_stmt.else_block);
      }
      return FLOW_NORMAL;
    }
    case LANG_STMT_WHILE: {
      for (;;) {
        if (vm_step(vm, st->span) != 0) {
          return FLOW_ABORT;
        }
        Value cond;
        int rc = eval_expr(vm, st->as.while_stmt.cond, NULL, &cond);
        if (rc == EVAL_FLOW) {
          return take_pending(vm);
        }
        if (rc != EVAL_OK) {
          return FLOW_ABORT;
        }
        if (cond.kind != VK_BOOL) {
          vm_error(vm, "E0200", st->as.while_stmt.cond->span,
                   "while condition must be bool, found %s",
                   vkind_name(cond.kind));
          return FLOW_ABORT;
        }
        if (!cond.as.b) {
          return FLOW_NORMAL;
        }
        Flow f = exec_block(vm, st->as.while_stmt.body);
        if (f == FLOW_RETURN) {
          return FLOW_RETURN;
        }
        if (f == FLOW_BREAK) {
          if (!vm_loop_matches(vm, st)) {
            return f;
          }
          vm->flow_label = NULL;
          return FLOW_NORMAL;
        }
        if (f == FLOW_CONTINUE) {
          if (!vm_loop_matches(vm, st)) {
            return f;
          }
          vm->flow_label = NULL;
          continue;
        }
        if (f == FLOW_ABORT) {
          return FLOW_ABORT;
        }
      }
    }
    case LANG_STMT_LOOP: {
      for (;;) {
        if (vm_step(vm, st->span) != 0) {
          return FLOW_ABORT;
        }
        Flow f = exec_block(vm, st->as.loop_stmt.body);
        if (f == FLOW_RETURN) {
          return FLOW_RETURN;
        }
        if (f == FLOW_BREAK) {
          if (!vm_loop_matches(vm, st)) {
            return f;
          }
          vm->flow_label = NULL;
          return FLOW_NORMAL;
        }
        if (f == FLOW_CONTINUE) {
          if (!vm_loop_matches(vm, st)) {
            return f;
          }
          vm->flow_label = NULL;
          continue;
        }
        if (f == FLOW_ABORT) {
          return FLOW_ABORT;
        }
      }
    }
    case LANG_STMT_FOR: {
      Value iter;
      int rc = eval_expr(vm, st->as.for_stmt.iter, NULL, &iter);
      if (rc == EVAL_FLOW) {
        return take_pending(vm);
      }
      if (rc != EVAL_OK) {
        return FLOW_ABORT;
      }
      if (iter.kind == VK_ARRAY) {
        for (size_t i = 0; i < iter.as.arr.len; i++) {
          if (vm_step(vm, st->span) != 0) {
            return FLOW_ABORT;
          }
          Binding *marker = vm->env;
          Value elem;
          if (value_copy(vm, &iter.as.arr.elems[i], &elem) != 0) {
            env_pop(vm, marker);
            return FLOW_ABORT;
          }
          if (env_push(vm, st->as.for_stmt.var, elem,
                       iter.as.arr.elem_type) != 0) {
            env_pop(vm, marker);
            return FLOW_ABORT;
          }
          Flow f = exec_block(vm, st->as.for_stmt.body);
          env_pop(vm, marker);
          if (f == FLOW_RETURN) {
            return FLOW_RETURN;
          }
          if (f == FLOW_BREAK) {
            if (!vm_loop_matches(vm, st)) {
              return f;
            }
            vm->flow_label = NULL;
            return FLOW_NORMAL;
          }
          if (f == FLOW_CONTINUE) {
            if (!vm_loop_matches(vm, st)) {
              return f;
            }
            vm->flow_label = NULL;
            continue;
          }
          if (f == FLOW_ABORT) {
            return FLOW_ABORT;
          }
        }
        return FLOW_NORMAL;
      }
      if (iter.kind == VK_STR) {
        for (size_t i = 0; i < iter.as.str.len; i++) {
          if (vm_step(vm, st->span) != 0) {
            return FLOW_ABORT;
          }
          Binding *marker = vm->env;
          unsigned char b = (unsigned char)iter.as.str.data[i];
          if (env_push(vm, st->as.for_stmt.var,
                       int_unsigned_value(VK_U8, (uint64_t)b), NULL) != 0) {
            env_pop(vm, marker);
            return FLOW_ABORT;
          }
          Flow f = exec_block(vm, st->as.for_stmt.body);
          env_pop(vm, marker);
          if (f == FLOW_RETURN) {
            return FLOW_RETURN;
          }
          if (f == FLOW_BREAK) {
            if (!vm_loop_matches(vm, st)) {
              return f;
            }
            vm->flow_label = NULL;
            return FLOW_NORMAL;
          }
          if (f == FLOW_CONTINUE) {
            if (!vm_loop_matches(vm, st)) {
              return f;
            }
            vm->flow_label = NULL;
            continue;
          }
          if (f == FLOW_ABORT) {
            return FLOW_ABORT;
          }
        }
        return FLOW_NORMAL;
      }
      if (vk_is_int(iter.kind)) {
        int64_t n = 0;
        if (vk_is_signed_int(iter.kind)) {
          n = (int64_t)iter.as.u;
        } else {
          if (iter.as.u > (uint64_t)INT64_MAX) {
            vm_error(vm, "E0001", st->as.for_stmt.iter->span,
                     "for loop bound out of range");
            return FLOW_ABORT;
          }
          n = (int64_t)iter.as.u;
        }
        if (n < 0) {
          vm_error(vm, "E0001", st->as.for_stmt.iter->span,
                   "for loop bound must be non-negative");
          return FLOW_ABORT;
        }
        for (int64_t i = 0; i < n; i++) {
          if (vm_step(vm, st->span) != 0) {
            return FLOW_ABORT;
          }
          Binding *marker = vm->env;
          if (env_push(vm, st->as.for_stmt.var,
                       int_signed_value(VK_I64, i), NULL) != 0) {
            env_pop(vm, marker);
            return FLOW_ABORT;
          }
          Flow f = exec_block(vm, st->as.for_stmt.body);
          env_pop(vm, marker);
          if (f == FLOW_RETURN) {
            return FLOW_RETURN;
          }
          if (f == FLOW_BREAK) {
            if (!vm_loop_matches(vm, st)) {
              return f;
            }
            vm->flow_label = NULL;
            return FLOW_NORMAL;
          }
          if (f == FLOW_CONTINUE) {
            if (!vm_loop_matches(vm, st)) {
              return f;
            }
            vm->flow_label = NULL;
            continue;
          }
          if (f == FLOW_ABORT) {
            return FLOW_ABORT;
          }
        }
        return FLOW_NORMAL;
      }
      vm_error(vm, "E0200", st->as.for_stmt.iter->span,
               "for loop requires an array, str, or integer iterable, found %s",
               vkind_name(iter.kind));
      return FLOW_ABORT;
    }
    case LANG_STMT_RETURN: {
      const LangType *ret_t = NULL;
      if (vm->cur_fn != NULL) {
        ret_t = item_call_ret(vm->cur_fn);
      }
      vm->error_exit = 0;
      if (st->as.return_stmt.value != NULL) {
        Value v;
        int rc = eval_expr(vm, st->as.return_stmt.value, ret_t, &v);
        if (rc == EVAL_FLOW) {
          return take_pending(vm);
        }
        if (rc != EVAL_OK) {
          return FLOW_ABORT;
        }
        if (ret_t != NULL && ret_t->kind != LANG_TYPE_VOID) {
          if (vm_coerce(vm, &v, ret_t,
                        st->as.return_stmt.value->span) != 0) {
            return FLOW_ABORT;
          }
          LangTryShape rsh;
          const LangItem *ritem = NULL;
          if (v.kind == VK_ENUM &&
              vm_try_type_info(vm, ret_t, &rsh, &ritem) &&
              v.as.en.decl == ritem &&
              v.as.en.tag == rsh.err_variant) {
            vm->error_exit = 1;
          }
        }
        vm->ret_val = v;
      } else {
        vm->ret_val = unit_value();
      }
      return FLOW_RETURN;
    }
    case LANG_STMT_BREAK:
      vm->error_exit = 0;
      vm->flow_label = st->as.break_continue.label;
      return FLOW_BREAK;
    case LANG_STMT_CONTINUE:
      vm->error_exit = 0;
      vm->flow_label = st->as.break_continue.label;
      return FLOW_CONTINUE;
    case LANG_STMT_UNCHECKED: {
      const LangExpr *req = st->as.unchecked_stmt.requires;
      if (req != NULL) {
        Value rv;
        int rc = eval_expr(vm, req, NULL, &rv);
        if (rc == EVAL_FLOW) {
          return take_pending(vm);
        }
        if (rc != EVAL_OK) {
          return FLOW_ABORT;
        }
        if (rv.kind != VK_BOOL) {
          vm_error(vm, "E0200", req->span,
                   "unchecked requires condition must be bool");
          return FLOW_ABORT;
        }
        if (!rv.as.b) {
          vm_trap(vm, "R0004", "contract violation", req->span);
          return FLOW_ABORT;
        }
      }
      return exec_block(vm, st->as.unchecked_stmt.body);
    }
    case LANG_STMT_DEFER:
      return FLOW_NORMAL;
    case LANG_STMT_SCOPE: {
      VmScopeFrame frame;
      vm_scope_push(vm, &frame);
      Flow f = exec_block(vm, st->as.scope_stmt.body);
      int src = vm_scope_exit(vm, &frame);
      if (src != 0 || vm->aborted) {
        return FLOW_ABORT;
      }
      return f;
    }
    case LANG_STMT_MATCH: {
      Value scrut;
      int rc = eval_expr(vm, st->as.match_stmt.scrutinee, NULL, &scrut);
      if (rc == EVAL_FLOW) {
        return take_pending(vm);
      }
      if (rc != EVAL_OK) {
        return FLOW_ABORT;
      }
      for (size_t i = 0; i < st->as.match_stmt.n_arms; i++) {
        const LangMatchArm *arm = &st->as.match_stmt.arms[i];
        Binding *marker = vm->env;
        int matched = 0;
        if (match_pattern(vm, &arm->pattern, &scrut, &matched) != 0) {
          env_pop(vm, marker);
          return FLOW_ABORT;
        }
        if (matched && arm->guard != NULL) {
          Value g;
          int grc = eval_expr(vm, arm->guard, NULL, &g);
          if (grc == EVAL_FLOW) {
            Flow f = take_pending(vm);
            env_pop(vm, marker);
            return f;
          }
          if (grc != EVAL_OK) {
            env_pop(vm, marker);
            return FLOW_ABORT;
          }
          if (g.kind != VK_BOOL) {
            vm_error(vm, "E0200", arm->guard->span,
                     "match guard must be bool, found %s",
                     vkind_name(g.kind));
            env_pop(vm, marker);
            return FLOW_ABORT;
          }
          if (!g.as.b) {
            matched = 0;
          }
        }
        if (matched) {
          Flow f = FLOW_NORMAL;
          if (arm->block != NULL) {
            f = exec_block(vm, arm->block);
          } else if (arm->expr != NULL) {
            Value discarded;
            int erc = eval_expr(vm, arm->expr, NULL, &discarded);
            if (erc == EVAL_FLOW) {
              f = take_pending(vm);
            } else if (erc != EVAL_OK) {
              f = FLOW_ABORT;
            }
          }
          env_pop(vm, marker);
          return f;
        }
        env_pop(vm, marker);
      }
      vm_error(vm, "E0001", st->span, "non-exhaustive match");
      return FLOW_ABORT;
    }
  }
  vm_error(vm, "E0001", st->span, "unsupported statement kind");
  return FLOW_ABORT;
}

/* ------------------------------------------------------------------ */
/* Program entry and public API                                        */
/* ------------------------------------------------------------------ */

static int find_main(LangVm *vm, const LangItem **out_fn, int *out_kind,
                     int *out_void) {
  const LangItem *main_fn = find_item(vm, "main", LANG_ITEM_FN);
  if (main_fn == NULL || main_fn->as.fn.body == NULL) {
    LangSpan sp;
    memset(&sp, 0, sizeof(sp));
    sp.line = 1;
    sp.column = 1;
    vm_error(vm, "E0001", sp, "no top-level 'fn main()' found");
    return -1;
  }
  if (main_fn->as.fn.n_params != 0) {
    vm_error(vm, "E0001", main_fn->name_span,
             "'main' must not take parameters in this VM");
    return -1;
  }
  *out_void = 0;
  *out_kind = VK_UNIT;
  if (main_fn->as.fn.return_type == NULL ||
      main_fn->as.fn.return_type->kind == LANG_TYPE_VOID) {
    *out_void = 1;
    *out_fn = main_fn;
    return 0;
  }
  const LangType *rt = resolve_type(vm, main_fn->as.fn.return_type);
  if (rt == NULL || rt->kind == LANG_TYPE_NAMED) {
    vm_error(vm, "E0001", main_fn->name_span,
             "'main' must return i32, i64, u32, u64, isize, usize, or void");
    return -1;
  }
  VKind k = VK_UNIT;
  if (!langtype_to_vkind(rt, &k) || !vk_is_int(k) || k == VK_INT_ANY) {
    vm_error(vm, "E0001", main_fn->name_span,
             "'main' must return i32, i64, u32, u64, isize, usize, or void");
    return -1;
  }
  *out_kind = k;
  *out_fn = main_fn;
  return 0;
}

static Value zero_value(LangVm *vm, const LangType *raw_t) {
  const LangType *t = resolve_type(vm, raw_t);
  if (t != NULL) {
    VKind k = VK_UNIT;
    if (langtype_to_vkind(t, &k)) {
      if (k == VK_BOOL) {
        return bool_value(0);
      }
      if (k == VK_F32 || k == VK_F64) {
        Value v;
        memset(&v, 0, sizeof(v));
        v.kind = k;
        v.as.f = 0.0;
        return v;
      }
      if (vk_is_int(k)) {
        return int_from_bits(k, 0);
      }
      if (k == VK_STR) {
        Value v;
        memset(&v, 0, sizeof(v));
        v.kind = VK_STR;
        v.as.str.data = "";
        v.as.str.len = 0;
        return v;
      }
    }
  }
  return unit_value();
}

static int vm_init_module(LangVm *vm) {
  /* Create zeroed bindings for all globals first so forward references see
   * the same default as the native initializer. */
  for (size_t i = 0; i < vm->mod->n_items; i++) {
    const LangItem *it = vm->mod->items[i];
    if (it == NULL || it->kind != LANG_ITEM_GLOBAL || it->name == NULL) {
      continue;
    }
    Value zero = zero_value(vm, it->as.const_decl.type);
    if (module_push(vm, it->name, zero, it->as.const_decl.type) != 0) {
      return -1;
    }
  }
  for (size_t i = 0; i < vm->mod->n_items; i++) {
    const LangItem *it = vm->mod->items[i];
    if (it == NULL || it->kind != LANG_ITEM_GLOBAL || it->name == NULL) {
      continue;
    }
    Binding *b = module_find(vm, it->name);
    if (b == NULL || it->as.const_decl.init == NULL) {
      continue;
    }
    Value v = unit_value();
    int rc = eval_expr(vm, it->as.const_decl.init, it->as.const_decl.type,
                       &v);
    if (rc == EVAL_FLOW) {
      rc = EVAL_ABORT;
    }
    if (rc != EVAL_OK) {
      return -1;
    }
    if (vm_coerce(vm, &v, it->as.const_decl.type,
                  it->as.const_decl.init->span) != 0) {
      return -1;
    }
    Value copy;
    if (value_copy(vm, &v, &copy) != 0) {
      return -1;
    }
    b->val = copy;
  }
  return 0;
}

static int vm_execute(LangVm *vm, int *out_exit_code) {
  const LangItem *main_fn = NULL;
  int main_kind = VK_UNIT;
  int main_void = 0;
  if (find_main(vm, &main_fn, &main_kind, &main_void) != 0) {
    *out_exit_code = 1;
    return 1;
  }
  if (vm_init_module(vm) != 0) {
    *out_exit_code = vm->result == 101 ? 101 : 1;
    return vm->result == 101 ? 101 : 1;
  }
  Value result = unit_value();
  int invoke_rc = invoke_function(vm, main_fn, NULL, NULL, 0, &result);
  if (vm->os_exit) {
    *out_exit_code = vm->os_exit_code & 0xff;
    return 0;
  }
  if (invoke_rc != 0) {
    *out_exit_code = vm->result == 101 ? 101 : 1;
    return vm->result == 101 ? 101 : 1;
  }
  if (vm->aborted) {
    *out_exit_code = vm->result == 101 ? 101 : 1;
    return vm->result == 101 ? 101 : 1;
  }
  int exit_code = 0;
  if (!main_void) {
    if (vm_coerce(vm, &result, main_fn->as.fn.return_type,
                  main_fn->name_span) != 0) {
      *out_exit_code = 1;
      return 1;
    }
    if (vk_is_signed_int(main_kind)) {
      exit_code = (int)((uint64_t)(int64_t)result.as.u & 0xFFu);
    } else {
      exit_code = (int)(result.as.u & 0xFFu);
    }
  }
  *out_exit_code = exit_code;
  return 0;
}

static void vm_init(LangVm *vm, const LangModule *mod, const char *path,
                    const char *src, size_t src_len, int capture) {
  memset(vm, 0, sizeof(*vm));
  vm->mod = mod;
  vm->path = path != NULL ? path : "<input>";
  vm->src = src;
  vm->src_len = src_len;
  vm->out = stdout;
  vm->err = stderr;
  vm->capture = capture;
  vm->max_depth = LANG_VM_MAX_CALL_DEPTH;
  vm->max_steps = LANG_VM_MAX_STEPS;
  vm->fn_name = "main";
  vm->ret_val = unit_value();
  vm->prog_argc = 0;
  vm->prog_argv = NULL;
  vm->os_exit = 0;
  vm->os_exit_code = 0;
}

static void vm_cleanup(LangVm *vm) {
  env_pop(vm, NULL);
  while (vm->module_env != NULL) {
    Binding *b = vm->module_env;
    vm->module_env = b->next;
    free(b);
  }
  for (size_t i = 0; i < vm->n_allocs; i++) {
    free(vm->allocs[i]);
  }
  free(vm->allocs);
  free(vm->err_buf);
  vm->err_buf = NULL;
  vm->err_len = 0;
  vm->err_cap = 0;
  vm->allocs = NULL;
  vm->n_allocs = 0;
  vm->cap_allocs = 0;
}

/* Read whole file; returns 0 ok, -1 I/O, -2 too large. */
static int read_source_file(const char *path, char **out_buf, size_t *out_len) {
  *out_buf = NULL;
  *out_len = 0;
  FILE *f = fopen(path, "rb");
  if (f == NULL) {
    return -1;
  }
  if (fseek(f, 0, SEEK_END) != 0) {
    fclose(f);
    return -1;
  }
  long sz = ftell(f);
  if (sz < 0) {
    fclose(f);
    return -1;
  }
  if ((unsigned long long)sz > (unsigned long long)LANG_MAX_FILE_SIZE) {
    fclose(f);
    return -2;
  }
  if (fseek(f, 0, SEEK_SET) != 0) {
    fclose(f);
    return -1;
  }
  size_t len = (size_t)sz;
  char *buf = (char *)malloc(len + 1u);
  if (buf == NULL) {
    fclose(f);
    return -1;
  }
  size_t got = 0;
  if (len > 0) {
    got = fread(buf, 1, len, f);
  }
  if (got != len || ferror(f)) {
    free(buf);
    fclose(f);
    return -1;
  }
  fclose(f);
  buf[len] = '\0';
  *out_buf = buf;
  *out_len = len;
  return 0;
}

static int vm_test_param_supported(LangVm *vm, const LangType *raw) {
  const LangType *t = resolve_type(vm, raw);
  if (t == NULL) {
    return 0;
  }
  switch (t->kind) {
    case LANG_TYPE_BOOL:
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
    case LANG_TYPE_F32:
    case LANG_TYPE_F64:
    case LANG_TYPE_STR:
      return 1;
    default:
      return 0;
  }
}

int lang_vm_run_test_item(const struct LangModule *mod, const char *path,
                          const char *src, size_t src_len, size_t item_index,
                          LangVmTestOutcome *out) {
  if (out != NULL) {
    memset(out, 0, sizeof(*out));
    out->status = 2;
  }
  if (mod == NULL || out == NULL || item_index >= mod->n_items) {
    return 2;
  }
  const LangItem *test = mod->items[item_index];
  if (test == NULL || test->kind != LANG_ITEM_TEST ||
      test->as.test_decl.body == NULL) {
    return 2;
  }
  LangVm vm;
  vm_init(&vm, mod, path, src, src_len, 1);
  vm.capture_err = 1;
  size_t n_params = test->as.test_decl.n_params;
  Value *args = NULL;
  if (n_params > 0) {
    args = (Value *)calloc(n_params, sizeof(Value));
    if (args == NULL) {
      vm_cleanup(&vm);
      out->status = 2;
      return 2;
    }
  }
  for (size_t i = 0; i < n_params; i++) {
    const LangType *pt = test->as.test_decl.params[i].type;
    if (!vm_test_param_supported(&vm, pt)) {
      free(args);
      vm_cleanup(&vm);
      out->status = 2;
      (void)snprintf(out->message, sizeof(out->message),
                     "unsupported test parameter type");
      return 2;
    }
    args[i] = zero_value(&vm, pt);
  }
  int status = 0;
  int init_rc = vm_init_module(&vm);
  if (init_rc != 0) {
    status = vm.result == 101 ? 101 : 1;
  } else {
    Value result = unit_value();
    int rc = invoke_function(&vm, test, NULL, args, n_params, &result);
    if (rc != 0 || vm.aborted) {
      status = vm.result == 101 ? 101 : 1;
    } else {
      const LangType *rt = item_call_ret(test);
      if (rt != NULL && rt->kind == LANG_TYPE_BOOL) {
        if (vm_coerce(&vm, &result, rt, test->name_span) != 0) {
          status = 1;
        } else {
          out->returned_bool = 1;
          out->bool_value = result.kind == VK_BOOL && result.as.b ? 1 : 0;
          status = out->bool_value ? 0 : 1;
          if (status == 1) {
            (void)snprintf(out->message, sizeof(out->message),
                           "test returned false");
          }
        }
      }
    }
  }
  out->status = status;
  out->exit_code = status == 101 ? 101 : (status == 0 ? 0 : 1);
  if (status == 101) {
    (void)snprintf(out->trap_code, sizeof(out->trap_code), "%s",
                   vm.trap_code[0] != '\0' ? vm.trap_code : "R0001");
  }
  if (status != 0 && out->message[0] == '\0') {
    const char *eb = vm.err_buf != NULL ? vm.err_buf : "";
    const char *nl = strchr(eb, '\n');
    size_t n = nl != NULL ? (size_t)(nl - eb) : strlen(eb);
    if (n >= sizeof(out->message)) {
      n = sizeof(out->message) - 1u;
    }
    memcpy(out->message, eb, n);
    out->message[n] = '\0';
    if (out->message[0] == '\0' && status == 101) {
      (void)snprintf(out->message, sizeof(out->message), "runtime trap");
    }
  }
  char *captured = vm.cap_buf;
  if (captured == NULL) {
    captured = (char *)malloc(1);
    if (captured != NULL) {
      captured[0] = '\0';
    }
  } else if (vm.cap_cap > vm.cap_len) {
    captured[vm.cap_len] = '\0';
  }
  vm.cap_buf = NULL;
  free(args);
  vm_cleanup(&vm);
  out->stdout_text = captured;
  return out->status;
}

int lang_vm_run_source(const char *path, const char *src, size_t len,
                       int *out_exit_code, char **out_stdout) {
  if (out_exit_code != NULL) {
    *out_exit_code = 1;
  }
  if (out_stdout != NULL) {
    *out_stdout = NULL;
  }
  if ((src == NULL && len > 0) || (path == NULL)) {
    fprintf(stderr, "lang: error: invalid source buffer or path\n");
    if (out_exit_code != NULL) {
      *out_exit_code = 2;
    }
    return 2;
  }
  if (src == NULL) {
    src = "";
    len = 0;
  }
  LangProgram *prog = NULL;
  LangDiag diag;
  lang_diag_init(&diag);
  int pr = lang_program_load_source(path, src, len, &prog, &diag);
  if (pr != 0) {
    if (diag.has_error) {
      lang_diag_print(stderr, &diag, src, len, 0);
    } else {
      fprintf(stderr, "%s: error: parse failed\n", path);
    }
    if (out_exit_code != NULL) {
      *out_exit_code = 1;
    }
    if (out_stdout != NULL) {
      char *empty = (char *)malloc(1);
      if (empty != NULL) {
        empty[0] = '\0';
      }
      *out_stdout = empty;
    }
    return 1;
  }
  LangModule *mod = lang_program_module(prog);
  LangDiag mdiag;
  lang_diag_init(&mdiag);
  size_t created = 0;
  if (lang_monomorphize_module(mod, 0, &created, &mdiag) != 0) {
    if (mdiag.has_error) {
      lang_diag_print(stderr, &mdiag, src, len, 0);
    } else {
      fprintf(stderr, "%s: error: generic instantiation failed\n", path);
    }
    if (out_exit_code != NULL) {
      *out_exit_code = 1;
    }
    if (out_stdout != NULL) {
      char *empty = (char *)malloc(1);
      if (empty != NULL) {
        empty[0] = '\0';
      }
      *out_stdout = empty;
    }
    lang_program_free(prog);
    return 1;
  }
  LangVm vm;
  const char *default_argv[1];
  default_argv[0] = path != NULL ? path : "";
  vm_init(&vm, mod, path, src, len, 1);
  vm.prog_argc = 1;
  vm.prog_argv = default_argv;
  int exit_code = 0;
  int status = vm_execute(&vm, &exit_code);
  char *captured = vm.cap_buf;
  if (captured == NULL) {
    captured = (char *)malloc(1);
    if (captured != NULL) {
      captured[0] = '\0';
    }
  } else if (vm.cap_cap > vm.cap_len) {
    captured[vm.cap_len] = '\0';
  }
  vm.cap_buf = NULL;
  vm_cleanup(&vm);
  lang_program_free(prog);
  if (out_stdout != NULL) {
    *out_stdout = captured;
  } else {
    free(captured);
  }
  if (out_exit_code != NULL) {
    *out_exit_code = exit_code;
  }
  return status;
}

static int vm_run_file_ex_args(const char *path, int json,
                               int *out_exit_code, int prog_argc,
                               const char *const *prog_argv) {
  if (out_exit_code != NULL) {
    *out_exit_code = 1;
  }
  if (path == NULL) {
    fprintf(stderr, "lang: error: missing input file\n");
    if (out_exit_code != NULL) {
      *out_exit_code = 2;
    }
    return 2;
  }
  char *src = NULL;
  size_t len = 0;
  int rr = read_source_file(path, &src, &len);
  if (rr == -1) {
    fprintf(stderr, "lang: error: cannot read '%s': %s\n", path,
            strerror(errno));
    if (out_exit_code != NULL) {
      *out_exit_code = 2;
    }
    return 2;
  }
  if (rr == -2) {
    LangModule *mod = NULL;
    LangDiag diag;
    lang_diag_init(&diag);
    int pr = lang_parse_file(path, &mod, &diag);
    if (pr == 1 && diag.has_error) {
      if (json) {
        lang_diag_render_json(stdout, &diag);
      } else {
        lang_diag_print(stderr, &diag, NULL, 0, 0);
      }
    }
    if (mod != NULL) {
      lang_module_free(mod);
    }
    if (out_exit_code != NULL) {
      *out_exit_code = 1;
    }
    return 1;
  }
  LangProgram *prog = NULL;
  LangDiag diag;
  lang_diag_init(&diag);
  int pr = lang_program_load_source(path, src, len, &prog, &diag);
  if (pr == 2) {
    free(src);
    fprintf(stderr, "lang: error: cannot read '%s'\n", path);
    if (out_exit_code != NULL) {
      *out_exit_code = 2;
    }
    return 2;
  }
  if (pr != 0) {
    if (diag.has_error) {
      if (json) {
        lang_diag_render_json(stdout, &diag);
      } else {
        lang_diag_print(stderr, &diag, src, len, 0);
      }
    }
    free(src);
    if (out_exit_code != NULL) {
      *out_exit_code = 1;
    }
    return 1;
  }
  LangModule *mod = lang_program_module(prog);
  LangDiag mdiag;
  lang_diag_init(&mdiag);
  size_t created = 0;
  if (lang_monomorphize_module(mod, 0, &created, &mdiag) != 0) {
    if (mdiag.has_error) {
      if (json) {
        lang_diag_render_json(stdout, &mdiag);
      } else {
        lang_diag_print(stderr, &mdiag, src, len, 0);
      }
    }
    lang_program_free(prog);
    free(src);
    if (out_exit_code != NULL) {
      *out_exit_code = 1;
    }
    return 1;
  }
  LangVm vm;
  vm_init(&vm, mod, path, src, len, 0);
  vm.prog_argc = prog_argc;
  vm.prog_argv = prog_argv;
  int exit_code = 0;
  int status = vm_execute(&vm, &exit_code);
  vm_cleanup(&vm);
  lang_program_free(prog);
  free(src);
  if (out_exit_code != NULL) {
    *out_exit_code = exit_code;
  }
  return status;
}

int lang_vm_run_file_ex(const char *path, int json, int *out_exit_code) {
  const char *default_argv[1];
  default_argv[0] = path != NULL ? path : "";
  return vm_run_file_ex_args(path, json, out_exit_code, 1, default_argv);
}

int lang_vm_run_file_args(const char *path, int json, int argc,
                          const char *const *argv) {
  if (argc < 0 || (argc > 0 && argv == NULL)) {
    return 2;
  }
  int exit_code = 1;
  int status = vm_run_file_ex_args(path, json, &exit_code, argc, argv);
  if (status == 0) {
    return exit_code & 0xff;
  }
  return status;
}

int lang_vm_run_file(const char *path, int json) {
  int exit_code = 1;
  int status = lang_vm_run_file_ex(path, json, &exit_code);
  if (status == 0) {
    return exit_code & 0xFF;
  }
  return status;
}
