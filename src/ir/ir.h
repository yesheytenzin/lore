#ifndef LANG_IR_IR_H
#define LANG_IR_IR_H

#include "../frontend/ast.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/* ---------------------------------------------------------------------- */
/* Diagnostics / error list                                               */
/* ---------------------------------------------------------------------- */

typedef struct LangIrIssue {
  char code[8];
  char message[256];
  char function[128];
  size_t instr; /* SIZE_MAX when not tied to an instruction */
} LangIrIssue;

typedef struct LangIrIssueList {
  LangIrIssue *items;
  size_t count;
  size_t cap;
} LangIrIssueList;

void lang_ir_issues_init(LangIrIssueList *list);
void lang_ir_issues_free(LangIrIssueList *list);
/* Append an issue (format string + varargs). Returns 0 on success, -1 on
 * allocation failure. */
int lang_ir_issue_add(LangIrIssueList *list, const char *code,
                      const char *function, size_t instr, const char *fmt, ...);
/* Render the issue list as human text or schema_version 1 JSON. */
void lang_ir_issues_print(FILE *out, const LangIrIssueList *list,
                          const char *path, int json);

/* ---------------------------------------------------------------------- */
/* Typed stack-machine IR                                                 */
/* ---------------------------------------------------------------------- */

/* Primitive type indices are fixed and equal to their kind value; aggregate
 * types are appended to the module type table in first-use order. */
typedef enum LangIrTypeKind {
  LIR_T_VOID = 0,
  LIR_T_BOOL = 1,
  LIR_T_I32 = 2,
  LIR_T_I64 = 3,
  LIR_T_U32 = 4,
  LIR_T_U64 = 5,
  LIR_T_F64 = 6,
  LIR_T_STR = 7,
  LIR_T_ARRAY = 8,
  LIR_T_STRUCT = 9,
  LIR_T_ENUM = 10,
  LIR_T_FN = 11
} LangIrTypeKind;

#define LANG_IR_PRIM_COUNT 8u
#define LANG_IR_CAST_SRC_MASK 0xffu
#define LANG_IR_CAST_UNCHECKED 0x100u
#define LANG_IR_NO_INDEX UINT32_MAX

typedef struct LangIrField {
  char *name;
  uint32_t type;
  uint8_t src_kind;      /* source LangTypeKind (0 when unavailable) */
  uint8_t compact_width; /* compact storage bytes (0 = full IR type) */
} LangIrField;

#define LANG_IR_SRC_KIND_MASK 0x1fu
#define LANG_IR_SRC_NONNULL_HANDLE 0x80u

typedef struct LangIrVariant {
  char *name;
  uint32_t *payload_types;
  uint8_t *payload_kinds; /* source kind bits + nonnull-handle marker */
  uint32_t n_payload;
} LangIrVariant;

/* Compact enum value encodings selected by the layout pass. NONE keeps the
 * declaration/heap representation; BOOL packs a single-bit bool payload and
 * the variant tag into one 64-bit scalar ((tag << 1) | payload); WORD32 packs
 * a single bool/i32/u32 payload with the tag in the upper 32 bits
 * ((tag << 32) | payload); FIELDS packs multi-payload variants by bit fields
 * (bool=1 bit, i32/u32=32 bits) with the tag above all payload bits
 * ((tag << enum_payload_bits) | packed_payload). */
typedef enum LangIrEnumPacking {
  LANG_IR_ENUM_PACK_NONE = 0,
  LANG_IR_ENUM_PACK_BOOL = 1,
  LANG_IR_ENUM_PACK_WORD32 = 2,
  LANG_IR_ENUM_PACK_FIELDS = 3,
  LANG_IR_ENUM_PACK_NICHE64 = 4
} LangIrEnumPacking;

/* One scalar cell slot of a native heap aggregate: byte offset from the cell
 * start, access width in bytes (1, 4 or 8), log2(width), and whether a narrow
 * load must sign-extend to recover the canonical 64-bit operand value. */
typedef struct LangIrNativeSlot {
  uint64_t offset;
  uint8_t width;
  uint8_t shift;
  uint8_t is_signed;
} LangIrNativeSlot;

typedef struct LangIrType {
  LangIrTypeKind kind;
  uint32_t elem;   /* LIR_T_ARRAY */
  int64_t len;     /* LIR_T_ARRAY, >= 0 */
  char *name;      /* LIR_T_STRUCT / LIR_T_ENUM */
  LangIrField *fields;      /* LIR_T_STRUCT */
  uint32_t n_fields;
  LangIrVariant *variants;  /* LIR_T_ENUM */
  uint32_t n_variants;
  uint8_t enum_packing;      /* LangIrEnumPacking; layout pass metadata */
  uint8_t enum_payload_bits; /* FIELDS: total payload bit width */
  uint32_t niche_nullary_variant; /* NICHE64: zero-valued nullary variant */
  uint32_t niche_payload_variant; /* NICHE64: non-null handle variant */
  uint8_t repr_c;            /* source `@repr(c)` fixed C layout */
  uint8_t elem_src_kind;     /* LIR_T_ARRAY: source LangTypeKind */
  uint8_t compact_elem_width; /* LIR_T_ARRAY: compact element bytes (0 = full) */
  /* Compact layout metadata (natural byte offsets/sizes). Populated by the
   * compact layout pass; backends that use the byte-slot model may ignore it
   * while IR dumps/tools/tests and byte-addressable lowerings consume it. */
  uint8_t layout_valid;
  uint64_t layout_size;
  uint64_t layout_align;
  uint64_t layout_stride; /* LIR_T_ARRAY element stride in bytes */
  uint64_t *field_offsets; /* LIR_T_STRUCT: n_fields byte offsets */
  /* Native heap-cell layout used by the direct/fast emitters, where nested
   * aggregates and strings are 8-byte pointers (unlike layout_* above, which
   * models inline LLVM aggregates). native_valid == 0 selects the default
   * 8-byte-slot cells; read it only through the lang_ir_native_* helpers. */
  uint8_t native_valid;
  uint8_t native_elem_width;       /* LIR_T_ARRAY: 1, 4 or 8 */
  uint64_t native_words;           /* LIR_T_STRUCT: cell size / 8 */
  LangIrNativeSlot *native_fields; /* LIR_T_STRUCT: n_fields slots */
  /* LIR_T_FN: non-capturing function pointer (one 64-bit word). */
  uint32_t *fn_params;
  uint32_t n_fn_params;
  uint32_t fn_ret;
} LangIrType;

typedef enum LangIrBuiltin {
  LIR_B_PRINT_STR = 0,
  LIR_B_PRINT_I32,
  LIR_B_PRINT_I64,
  LIR_B_PRINT_U32,
  LIR_B_PRINT_U64,
  LIR_B_PRINT_BOOL,
  LIR_B_PRINT_NL,
  LIR_B_EPRINT_STR,
  LIR_B_EPRINT_NL,
  LIR_B_ASSERT,
  LIR_B_STR_LEN,
  LIR_B_STR_CONCAT,
  LIR_B_OS_ARGS_COUNT,
  LIR_B_OS_ARG,
  LIR_B_OS_ENV,
  LIR_B_OS_ENV_EXISTS,
  LIR_B_OS_EXIT,
  LIR_B_OS_CWD,
  LIR_B_OS_CHDIR,
  LIR_B_OS_FILE_EXISTS,
  LIR_B_OS_FILE_READ,
  LIR_B_OS_FILE_WRITE,
  LIR_B_OS_FILE_REMOVE,
  LIR_B_OS_FILE_APPEND,
  LIR_B_OS_FILE_SIZE,
  LIR_B_OS_FILE_COPY,
  LIR_B_OS_MKDIR,
  LIR_B_OS_RMDIR,
  LIR_B_OS_RENAME,
  LIR_B_OS_DIR_EXISTS,
  LIR_B_OS_SPAWN,
  LIR_B_OS_WAIT,
  LIR_B_OS_WALL_TIME_SECS,
  LIR_B_OS_WALL_TIME_NS,
  LIR_B_OS_FD_OPEN,
  LIR_B_OS_FD_READ,
  LIR_B_OS_FD_WRITE,
  LIR_B_OS_FD_SEEK_SET,
  LIR_B_OS_FD_SEEK_CUR,
  LIR_B_OS_FD_SEEK_END,
  LIR_B_OS_FD_CLOSE,
  LIR_B_OS_FD_STAT,
  LIR_B_OS_STAT,
  LIR_B_OS_LSTAT,
  LIR_B_OS_FD_TRUNCATE,
  LIR_B_OS_TRUNCATE,
  LIR_B_OS_CHMOD,
  LIR_B_OS_FCHMOD,
  LIR_B_OS_SYMLINK,
  LIR_B_OS_READLINK,
  LIR_B_OS_PIPE,
  LIR_B_OS_LIST_DIR,
  LIR_B_OS_ENV_RAW,
  LIR_B_OS_SPAWN_EX,
  LIR_B_OS_NET_SOCKET,
  LIR_B_OS_NET_BIND,
  LIR_B_OS_NET_LISTEN,
  LIR_B_OS_NET_ACCEPT,
  LIR_B_OS_NET_CONNECT,
  LIR_B_OS_NET_SEND,
  LIR_B_OS_NET_RECV,
  LIR_B_OS_NET_SENDTO,
  LIR_B_OS_NET_RECVFROM,
  LIR_B_OS_NET_CLOSE,
  LIR_B_OS_NET_LOCAL_PORT,
  LIR_B_OS_NET_SOCKET6,
  LIR_B_OS_NET_BIND6,
  LIR_B_OS_NET_CONNECT6,
  LIR_B_OS_NET_SENDTO6,
  LIR_B_OS_NET_RECVFROM6,
  LIR_B_OS_NET_UNIX_SOCKET,
  LIR_B_OS_NET_UNIX_BIND,
  LIR_B_OS_NET_UNIX_CONNECT,
  /* Internal: runtime contract check (R0004) on a bool condition. Not part
   * of the source-level prelude builtin table. */
  LIR_B_CONTRACT,
  LIR_B_COUNT
} LangIrBuiltin;

typedef enum LangIrOp {
  LIR_NOP = 0,
  LIR_LABEL,     /* a = label id */
  LIR_PUSH_I32,  /* i64 value, type = I32 */
  LIR_PUSH_I64,  /* i64 value, type = I64 */
  LIR_PUSH_U32,  /* u64 value, type = U32 */
  LIR_PUSH_U64,  /* u64 value, type = U64 */
  LIR_PUSH_BOOL, /* u64 0/1, type = BOOL */
  LIR_PUSH_F64,  /* f64 value, type = F64 */
  LIR_PUSH_STR,  /* a = string index, type = STR */
  LIR_FN_ADDR,   /* a = function index, type = U64; pushes function address */
  LIR_LOAD_LOCAL,  /* a = local index, type = local type */
  LIR_STORE_LOCAL, /* a = local index, type = local type; pops value */
  LIR_LOAD_GLOBAL, /* a = global index, type = global type */
  LIR_STORE_GLOBAL,/* a = global index, type = global type; pops value */
  LIR_ARRAY_NEW,   /* a = element count, type = array type; pops elems */
  LIR_ARRAY_GET,   /* type = array type; pops array,index; pushes elem */
  LIR_ARRAY_SET,   /* type = array type; pops array,index,value; pushes array */
  LIR_STR_LEN,     /* pops STR; pushes U32 */
  LIR_STR_GET,     /* pops STR,index; pushes U32 */
  LIR_CAST,        /* pops numeric/bool; pushes in->type; a = target
                      LangTypeKind, b = source LangTypeKind |
                      LANG_IR_CAST_UNCHECKED when inside unchecked */
  LIR_NEG,         /* type = operand/result type */
  LIR_NOT,         /* type = BOOL */
  LIR_BITNOT,      /* type = integer operand/result type */
  LIR_ADD,
  LIR_SUB,
  LIR_MUL,
  LIR_DIV,
  LIR_MOD,
  LIR_BITAND,
  LIR_BITOR,
  LIR_BITXOR,
  LIR_SHL,
  LIR_SHR,
  LIR_EQ,          /* type = operand type; pushes BOOL */
  LIR_NE,
  LIR_LT,
  LIR_LE,
  LIR_GT,
  LIR_GE,
  LIR_DUP,
  LIR_POP,
  LIR_JMP,         /* a = label id */
  LIR_JZ,          /* a = label id; pops BOOL */
  LIR_JNZ,         /* a = label id; pops BOOL */
  LIR_CALL,        /* a = function index, b = arg count, type = ret type */
  LIR_CALL_BUILTIN,/* a = builtin id, b = arg count, type = builtin ret */
  LIR_RET,         /* type = return type; pops value unless VOID */
  LIR_STRUCT_NEW,  /* type = struct type, a = field count; pops fields */
  LIR_STRUCT_GET,  /* type = struct type, a = field index; pops struct */
  LIR_STRUCT_SET,  /* type = struct type, a = field index; pops struct,val */
  LIR_ENUM_NEW,    /* type = enum type, a = variant, b = payload count */
  LIR_ENUM_TAG,    /* type = enum type; pops enum, pushes i32 tag */
  LIR_ENUM_PAYLOAD,/* type = enum type, a = variant, b = payload index */
  LIR_BOX_NEW,     /* type = element type; pop element, push Box handle (i64) */
  LIR_BOX_GET,     /* type = element type; pop Box handle, push element */
  LIR_BOX_SET,     /* type = element type; pop Box handle + element, push Box */
  LIR_BOX_FREE,    /* pop Box handle; frees the cell, pushes nothing */
  /* Borrowed-view / lvalue addressing operations.  View values are opaque
   * non-null heap descriptors [target_ptr, len, mut] represented as I64. */
  LIR_LADDR_LOCAL,   /* a = local index; pushes I64 address of local slot */
  LIR_LADDR_GLOBAL,  /* a = global index; pushes I64 address of global */
  LIR_LFIELD_ADDR,   /* type = struct, a = field; ptr -> ptr to field */
  LIR_LARRAY_ADDR,   /* type = array; [ptr, idx] -> ptr to element */
  LIR_PTR_LOAD,      /* type = value; [ptr] -> value */
  LIR_PTR_STORE,     /* type = value; [ptr, value] -> value */
  LIR_VIEW_NEW,      /* type = pointee, a = len, b = mut; [ptr] -> handle */
  LIR_VIEW_GET,      /* type = pointee; [handle] -> value */
  LIR_VIEW_SET,      /* type = pointee; [handle, value] -> value */
  LIR_VIEW_TARGET,   /* type = pointee; [handle] -> target I64 ptr */
  LIR_VIEW_INDEX_ADDR, /* type = elem; [handle, idx] -> ptr */
  LIR_VIEW_INDEX_GET,  /* type = elem; [handle, idx] -> value */
  LIR_VIEW_INDEX_SET,  /* type = elem; [handle, idx, value] -> value */
  LIR_CALL_INDIRECT, /* a = fn type index, b = arg count, type = ret type;
                        stack: [callee, args...] -> ret */
  LIR_OP_COUNT
} LangIrOp;

typedef struct LangIrInstr {
  LangIrOp op;
  uint32_t type; /* principal type index (NO_INDEX when unused) */
  uint32_t a;
  uint32_t b;
  int64_t i64;
  uint64_t u64;
  double f64;
  uint32_t line;
  uint32_t col;
} LangIrInstr;

typedef struct LangIrLocal {
  char *name;
  uint32_t type;
} LangIrLocal;

typedef struct LangIrFunction {
  char *name;
  int is_extern;
  uint32_t ret_type;
  uint32_t decl_line; /* 1-based source declaration line; 0 when unknown */
  uint32_t *param_types;
  size_t n_params;
  LangIrLocal *locals; /* parameters are locals 0..n_params-1 */
  size_t n_locals;
  LangIrInstr *instrs;
  size_t n_instrs;
  uint32_t n_labels;
} LangIrFunction;

typedef struct LangIrString {
  unsigned char *data;
  size_t len;
} LangIrString;

typedef struct LangIrGlobal {
  char *name;
  uint32_t type;
} LangIrGlobal;

typedef struct LangIrModule {
  LangIrType *types;
  size_t n_types;
  size_t cap_types;
  LangIrString *strings;
  size_t n_strings;
  size_t cap_strings;
  LangIrGlobal *globals;
  size_t n_globals;
  size_t cap_globals;
  LangIrFunction *funcs;
  size_t n_funcs;
  size_t cap_funcs;
  int has_init;
  uint32_t init_func;
  /* Optional source path attached by build/driver callers (owned copy).
   * Used for deterministic debug line tables; NULL when unknown. */
  char *source_path;
} LangIrModule;

void lang_ir_module_free(LangIrModule *mod);
/* Attach/clear the source path on a module (copies `path`; NULL clears). */
void lang_ir_module_set_source_path(LangIrModule *mod, const char *path);

/* Builtin metadata. */
const char *lang_ir_builtin_name(unsigned id);
/* Runtime ABI symbol for OS/process builtins, or NULL when not one. */
const char *lang_ir_os_builtin_symbol(unsigned id);
int lang_ir_builtin_lookup(const char *name); /* -1 when unknown */
int lang_ir_builtin_arity(unsigned id);
uint32_t lang_ir_builtin_arg_type(unsigned id, unsigned arg);
uint32_t lang_ir_builtin_ret_type(unsigned id);

/* Add synthetic `extern "C" fn print_*` declarations for the print builtins
 * that are not already declared by the module, so the frontend type checker
 * accepts calls to them. Must be called after parsing and before sema. */
int lang_ir_inject_builtins(LangModule *mod);

/* Lower a checked module to IR. `src`/`src_len` are the original source bytes
 * (needed only to recover floating-point literal text); they may be NULL when
 * the module contains no floats. Returns 0 on success, 1 on diagnostics
 * (details in `issues`). */
int lang_ir_lower_module(const LangModule *mod, const char *src, size_t src_len,
                         LangIrModule **out, LangIrIssueList *issues);

/* Lower a checked library module (no `main` required, no "main must ..."
 * validation); used by multi-module Lang source link inputs. */
int lang_ir_lower_library_module(const LangModule *mod, const char *src,
                                 size_t src_len, LangIrModule **out,
                                 LangIrIssueList *issues);

/* Lower a single `test "..." { ... }` declaration as a native executable
 * program: the selected test body becomes a hidden wrapper function and a
 * synthetic `main() -> i32` calls it with default arguments, returning 0 for
 * pass and 1 for a bool test that returned false. */
int lang_ir_lower_test_module(const LangModule *mod, const char *src,
                              size_t src_len, size_t test_item_index,
                              LangIrModule **out, LangIrIssueList *issues);

/* Deterministic textual IR dump. Returns 0 on success, -1 on write error. */
int lang_ir_emit_text(const LangIrModule *mod, FILE *out);
/* Deterministic, versioned JSON serialization used by non-C compiler tools.
 * String constant payloads are hexadecimal byte strings to preserve arbitrary
 * bytes and embedded NULs. Returns 0 on success, -1 on invalid IR/output. */
int lang_ir_emit_json(const LangIrModule *mod, FILE *out);

/* Type table helpers used by verifier and backends. */
/* Enum value packing selected by the compact layout pass (NONE when the
 * declaration representation is in use or `type` is not an enum). */
int lang_ir_enum_packing(const LangIrModule *mod, uint32_t type);
/* Bit-level enum scalar layout helpers (packing == NONE returns 64/0). */
unsigned lang_ir_enum_tag_shift(const LangIrModule *mod, uint32_t type);
unsigned lang_ir_enum_payload_bits(const LangIrModule *mod, uint32_t type);
unsigned lang_ir_enum_payload_width(const LangIrModule *mod, uint32_t type,
                                    uint32_t variant, uint32_t payload);
unsigned lang_ir_enum_payload_shift(const LangIrModule *mod, uint32_t type,
                                    uint32_t variant, uint32_t payload);
/* Packed enum storage width in bytes (1, 2, 4 or 8); unpacked enums are 8. */
unsigned lang_ir_enum_storage_width(const LangIrModule *mod, uint32_t type);
int lang_ir_enum_payload_signed(const LangIrModule *mod, uint32_t type,
                                uint32_t variant, uint32_t payload);
/* NICHE64 helpers: return -1 unless `type` uses NICHE64 packing. */
int lang_ir_enum_niche_nullary(const LangIrModule *mod, uint32_t type);
int lang_ir_enum_niche_payload(const LangIrModule *mod, uint32_t type);
/* Compact layout metadata lookup. Returns 0 when planned, -1 when absent or
 * out of range. */
int lang_ir_layout_field_offset(const LangIrModule *mod, uint32_t struct_type,
                                uint32_t field, uint64_t *out_offset);
/* Extended compact field metadata: byte offset plus the field type's natural
 * size/alignment (for native byte-addressable consumers). Returns 0 when the
 * struct has valid layout metadata and `field` is in range, -1 otherwise. */
int lang_ir_layout_field_span(const LangIrModule *mod, uint32_t struct_type,
                              uint32_t field, uint64_t *out_offset,
                              uint64_t *out_size, uint64_t *out_align);
int lang_ir_layout_type_meta(const LangIrModule *mod, uint32_t type,
                             uint64_t *out_size, uint64_t *out_align,
                             uint64_t *out_stride);
/* Native heap-cell layout queries. Without compact metadata every slot is 8
 * bytes wide, which reproduces the declaration ABI exactly. Cells are always
 * a whole number of 8-byte words, so they can be copied word by word. */
LangIrNativeSlot lang_ir_native_field(const LangIrModule *mod, uint32_t type,
                                      uint32_t field);
LangIrNativeSlot lang_ir_native_elem(const LangIrModule *mod, uint32_t type);
uint64_t lang_ir_native_struct_words(const LangIrModule *mod, uint32_t type);
uint64_t lang_ir_native_array_words(const LangIrModule *mod, uint32_t type,
                                    uint64_t count);
int lang_ir_type_is_integer(const LangIrModule *mod, uint32_t type);
int lang_ir_type_is_signed(const LangIrModule *mod, uint32_t type);
int lang_ir_type_is_float(const LangIrModule *mod, uint32_t type);
int lang_ir_type_is_numeric(const LangIrModule *mod, uint32_t type);
/* Effective source LangTypeKind of a LIR_CAST encoded in `stored` (low 8
 * bits); falls back to the IR primitive `ir_type` when no source kind was
 * recorded. */
LangTypeKind lang_ir_cast_kind(const LangIrModule *mod, uint32_t ir_type,
                               uint32_t stored);
void lang_ir_type_format(const LangIrModule *mod, uint32_t type, char *buf,
                         size_t cap);

#endif /* LANG_IR_IR_H */
