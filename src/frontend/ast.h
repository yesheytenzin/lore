#ifndef LANG_FRONTEND_AST_H
#define LANG_FRONTEND_AST_H

#include "diag.h"
#include "lexer.h"

#include <stddef.h>
#include <stdint.h>

typedef struct LangArenaBlock LangArenaBlock;
typedef struct LangArena {
  LangArenaBlock *head;
} LangArena;

void lang_arena_init(LangArena *arena);
void *lang_arena_alloc(LangArena *arena, size_t size);
char *lang_arena_strndup(LangArena *arena, const char *s, size_t n);
void lang_arena_free(LangArena *arena);
/* Move every block of `src` into `dst`; pointers into `src` stay valid and
 * `src` is left empty. */
void lang_arena_adopt(LangArena *dst, LangArena *src);

/* Compiler-reserved conversion the parser wraps around each `$"...{expr}..."`
 * hole. Sema resolves it to a concrete formatter from the operand type; the
 * VM (which also runs un-sema'd ASTs) formats the runtime value directly. */
#define LANG_INTERP_TO_STR "__lang_to_str"

typedef struct LangType LangType;
typedef struct LangAssocType LangAssocType;
typedef struct LangExpr LangExpr;
typedef struct LangStmt LangStmt;
typedef struct LangBlock LangBlock;
typedef struct LangItem LangItem;
typedef struct LangModule LangModule;
typedef struct LangPattern LangPattern;
typedef struct LangMatchArm LangMatchArm;

typedef struct LangNamePath {
  const char **parts;
  size_t count;
  LangSpan span;
} LangNamePath;

typedef enum LangTypeKind {
  LANG_TYPE_VOID,
  LANG_TYPE_BOOL,
  LANG_TYPE_I8,
  LANG_TYPE_I16,
  LANG_TYPE_I32,
  LANG_TYPE_I64,
  LANG_TYPE_U8,
  LANG_TYPE_U16,
  LANG_TYPE_U32,
  LANG_TYPE_U64,
  LANG_TYPE_ISIZE,
  LANG_TYPE_USIZE,
  LANG_TYPE_F32,
  LANG_TYPE_F64,
  LANG_TYPE_STR,
  LANG_TYPE_NAMED,
  LANG_TYPE_ARRAY,
  LANG_TYPE_FN,
  LANG_TYPE_ERROR
} LangTypeKind;

struct LangType {
  LangTypeKind kind;
  LangSpan span;
  int is_view;
  int view_mut;
  int is_linear; /* `linear T` marker (native AST flag) */
  int is_copy;   /* `copy T` marker (native AST flag) */
  int is_box;    /* resolved built-in Box[T] heap indirection */
  int is_ptr;    /* resolved built-in ptr[T] nullable raw pointer */
  int is_dyn;    /* `dyn Trait` object / dynamic dispatch type */
  int is_deferred; /* generic-template assoc-projection pattern binding */
  LangNamePath path; /* LANG_TYPE_NAMED */
  LangType *elem;    /* LANG_TYPE_ARRAY */
  int64_t array_len; /* -1 means unsized */
  LangType **generic_args;
  size_t n_generic_args;
  LangAssocType *assoc_bindings; /* `dyn Trait[Item = T]` bindings */
  size_t n_assoc_bindings;
  const char *dyn_proj_assoc; /* `dyn Trait[Item = T]::Item` projection */
  LangType **param_types; /* LANG_TYPE_FN */
  size_t n_param_types;
  LangType *return_type; /* LANG_TYPE_FN, NULL means void */
};

typedef struct LangBound {
  LangNamePath path;
  LangSpan span;
  LangType **type_args; /* `Trait[A, B]` bound/impl trait arguments */
  size_t n_type_args;
} LangBound;

struct LangAssocType {
  const char *name;
  LangSpan span;
  LangType *type; /* NULL in traits; bound type in impls */
};

typedef struct LangGenericParam {
  const char *name;
  LangSpan span;
  LangBound *bounds;
  size_t n_bounds;
} LangGenericParam;

typedef struct LangParam {
  const char *name;
  LangSpan span;
  int is_mut;
  int is_move;
  LangType *type;
} LangParam;

typedef struct LangField {
  const char *name;
  LangSpan span;
  LangType *type;
} LangField;

typedef struct LangVariant {
  const char *name;
  LangSpan span;
  LangType **payload;
  size_t n_payload;
} LangVariant;

typedef enum LangUnaryOp {
  LANG_UN_NEG,
  LANG_UN_NOT,
  LANG_UN_BITNOT,
  LANG_UN_ADDR,
  LANG_UN_ADDR_MUT,
  LANG_UN_DEREF,
  LANG_UN_MUT,
  LANG_UN_MOVE
} LangUnaryOp;

typedef enum LangBinaryOp {
  LANG_BIN_ADD,
  LANG_BIN_SUB,
  LANG_BIN_MUL,
  LANG_BIN_DIV,
  LANG_BIN_MOD,
  LANG_BIN_BITAND,
  LANG_BIN_BITOR,
  LANG_BIN_BITXOR,
  LANG_BIN_SHL,
  LANG_BIN_SHR,
  LANG_BIN_EQ,
  LANG_BIN_NE,
  LANG_BIN_LT,
  LANG_BIN_LE,
  LANG_BIN_GT,
  LANG_BIN_GE,
  LANG_BIN_AND,
  LANG_BIN_OR
} LangBinaryOp;

typedef enum LangExprKind {
  LANG_EXPR_INT,
  LANG_EXPR_FLOAT,
  LANG_EXPR_BOOL,
  LANG_EXPR_STRING,
  LANG_EXPR_IDENT,
  LANG_EXPR_PATH,
  LANG_EXPR_UNARY,
  LANG_EXPR_BINARY,
  LANG_EXPR_ASSIGN,
  LANG_EXPR_CALL,
  LANG_EXPR_INDEX,
  LANG_EXPR_FIELD,
  LANG_EXPR_ARRAY,
  LANG_EXPR_BLOCK,
  LANG_EXPR_CAST,
  LANG_EXPR_TRY,
  LANG_EXPR_COALESCE,
  LANG_EXPR_SPAWN
} LangExprKind;

struct LangExpr {
  LangExprKind kind;
  LangSpan span;
  LangType *type; /* filled by sema */
  LangType *dyn_coerce; /* sema: implicit coercion to `dyn Trait` */
  union {
    struct {
      uint64_t value;
      LangIntSuffix suffix;
    } int_lit;
    struct {
      LangFloatSuffix suffix;
      double value;
    } float_lit;
    struct {
      int value;
    } bool_lit;
    struct {
      const char *data;
      size_t length;
      int is_byte;
    } string_lit;
    struct {
      const char *name;
    } ident;
    struct {
      LangNamePath path;
    } path;
    struct {
      LangUnaryOp op;
      LangExpr *operand;
    } unary;
    struct {
      LangBinaryOp op;
      LangExpr *lhs;
      LangExpr *rhs;
    } binary;
    struct {
      LangExpr *target;
      LangExpr *value;
    } assign;
    struct {
      LangExpr *callee;
      LangType **type_args;
      size_t n_type_args;
      LangExpr **args;
      size_t n_args;
    } call;
    struct {
      LangExpr *base;
      LangExpr *index;
    } index;
    struct {
      LangExpr *base;
      const char *field;
    } field;
    struct {
      LangExpr **elems;
      size_t count;
    } array;
    struct {
      LangBlock *block;
    } block;
    struct {
      LangExpr *operand;
      LangType *type;
      int unchecked; /* cast appeared inside an unchecked block */
    } cast;
    struct {
      LangExpr *operand;
    } try_expr;
    struct {
      LangExpr *lhs;
      LangExpr *rhs;
    } coalesce;
    struct {
      LangExpr *call; /* LANG_EXPR_CALL for `f(args)` */
    } spawn;
  } as;
};

typedef enum LangStmtKind {
  LANG_STMT_LOCAL,
  LANG_STMT_EXPR,
  LANG_STMT_IF,
  LANG_STMT_WHILE,
  LANG_STMT_FOR,
  LANG_STMT_LOOP,
  LANG_STMT_RETURN,
  LANG_STMT_BREAK,
  LANG_STMT_CONTINUE,
  LANG_STMT_DEFER,
  LANG_STMT_MATCH,
  LANG_STMT_UNCHECKED,
  LANG_STMT_SCOPE
} LangStmtKind;

typedef enum LangPatternKind {
  LANG_PAT_WILD,
  LANG_PAT_IDENT,
  LANG_PAT_PATH,
  LANG_PAT_INT,
  LANG_PAT_FLOAT,
  LANG_PAT_BOOL,
  LANG_PAT_STRING,
  LANG_PAT_STRUCT
} LangPatternKind;

struct LangPattern {
  LangPatternKind kind;
  LangSpan span;
  const char *name; /* binding for LANG_PAT_IDENT, struct name for STRUCT */
  LangNamePath path;
  uint64_t int_value;
  LangIntSuffix int_suffix;
  double float_value;
  LangFloatSuffix float_suffix;
  int bool_value;
  /* Decoded literal bytes for LANG_PAT_STRING (escapes resolved). */
  const char *string_data;
  size_t string_length;
  int string_is_byte;
  /* Sub-patterns for LANG_PAT_PATH payload patterns, e.g. Circle(r) /
   * Rect(w, h); n_subpatterns == 0 is a tag-only variant pattern. */
  LangPattern *subpatterns;
  size_t n_subpatterns;
};

struct LangMatchArm {
  LangPattern pattern;
  LangExpr *guard; /* NULL when absent */
  LangBlock *block; /* one of block/expr is non-NULL */
  LangExpr *expr;
  LangSpan span;
};

struct LangStmt {
  LangStmtKind kind;
  LangSpan span;
  union {
    struct {
      LangType *type;
      const char *name;
      LangSpan name_span;
      LangExpr *init; /* NULL when absent (sema rejects) */
    } local;
    struct {
      LangExpr *expr;
    } expr_stmt;
    struct {
      LangExpr *cond;
      LangBlock *then_block;
      LangStmt *else_if; /* LANG_STMT_IF or NULL */
      LangBlock *else_block;
    } if_stmt;
    struct {
      LangExpr *cond;
      LangBlock *body;
      const char *label; /* NULL when unlabeled */
    } while_stmt;
    struct {
      const char *var;
      LangSpan var_span;
      LangExpr *iter;
      LangBlock *body;
      const char *label; /* NULL when unlabeled */
    } for_stmt;
    struct {
      LangBlock *body;
      const char *label; /* NULL when unlabeled */
    } loop_stmt;
    struct {
      LangExpr *value; /* NULL for bare return */
    } return_stmt;
    struct {
      const char *label;
    } break_continue;
    struct {
      LangBlock *body;
      int is_errdefer;
    } defer_stmt;
    struct {
      LangExpr *scrutinee;
      LangMatchArm *arms;
      size_t n_arms;
    } match_stmt;
    struct {
      const char *reason;
      LangExpr *requires; /* optional precondition expression (NULL if none) */
      LangBlock *body;
    } unchecked_stmt;
    struct {
      LangBlock *body;
    } scope_stmt;
  } as;
};

struct LangBlock {
  LangSpan span;
  LangStmt **stmts;
  size_t count;
};

typedef enum LangItemKind {
  LANG_ITEM_FN,
  LANG_ITEM_STRUCT,
  LANG_ITEM_ENUM,
  LANG_ITEM_TRAIT,
  LANG_ITEM_IMPL,
  LANG_ITEM_TYPE,
  LANG_ITEM_CONST,
  LANG_ITEM_GLOBAL,
  LANG_ITEM_EXTERN,
  LANG_ITEM_DROP,
  LANG_ITEM_TEST
} LangItemKind;

typedef struct LangContractClause {
  const char *keyword;
  LangSpan span;
  LangExpr *expr;
} LangContractClause;

struct LangItem {
  LangItemKind kind;
  LangSpan span;
  int is_pub;
  int is_linear; /* `linear struct/enum/type` marker */
  int is_copy;   /* `copy struct/enum/type` marker */
  int attr_skip; /* `@skip`/`@ignore` attribute on a test declaration */
  const char *name;
  LangSpan name_span;
  const char *src_path; /* originating module path after loader merge */
  int is_mono_instance; /* concrete item generated by monomorphization */
  LangGenericParam *generics;
  size_t n_generics;
  LangBound *supertraits; /* trait declarations: `trait B: A + C` */
  size_t n_supertraits;
  union {
    struct {
      LangParam *params;
      size_t n_params;
      LangType *return_type; /* NULL means void */
      LangNamePath *needs;
      size_t n_needs;
      LangNamePath *provides;
      size_t n_provides;
      LangContractClause *contracts;
      size_t n_contracts;
      LangBlock *body; /* NULL for signatures/trait methods */
    } fn;
    struct {
      LangField *fields;
      size_t n_fields;
    } struct_decl;
    struct {
      LangVariant *variants;
      size_t n_variants;
    } enum_decl;
    struct {
      LangType *type;
    } type_decl;
    struct {
      LangType *type;
      LangExpr *init;
    } const_decl;
    struct {
      LangType *type;
      LangBlock *body;
    } drop_decl;
    struct {
      const char *extern_name;
      LangParam *params;
      size_t n_params;
      LangType *return_type;
    } extern_decl;
    struct {
      const char *test_name;
      LangParam *params;
      size_t n_params;
      LangType *return_type; /* NULL/void or bool */
      LangNamePath *needs;
      size_t n_needs;
      LangNamePath *provides;
      size_t n_provides;
      LangBlock *body;
    } test_decl;
    struct {
      LangItem **methods;
      size_t n_methods;
      LangType *for_type;
      LangType **trait_args; /* impl Trait[A, B] for Type */
      size_t n_trait_args;
      LangAssocType *assoc;  /* associated types on traits/impls */
      size_t n_assoc;
    } methods;
  } as;
};

typedef struct LangImport {
  LangNamePath path;      /* module path; trailing ::* removed */
  LangSpan span;
  const char *alias;      /* explicit `as alias`, NULL when absent */
  int is_pub;             /* `pub import` / `pub use` re-export */
  int is_wildcard;        /* `import path::*;` */
  int is_use;             /* `use` spelling (semantically == import) */
} LangImport;

/* A private item exposed by a wildcard import, retained after module merging
 * so the checker can distinguish "private" (E0371) from "not found" (E0100)
 * for unqualified references. */
typedef struct LangPrivateImport {
  const char *name;
  const char *module;
  const char *src_path;
} LangPrivateImport;

struct LangModule {
  LangArena arena;
  LangImport *imports;
  size_t n_imports;
  LangItem **items;
  size_t n_items;
  const char *path;
  LangPrivateImport *private_imports;
  size_t n_private_imports;
  int uses_interpolation; /* a hole needs the formatter helpers in sema */
};

/* Resolve a built-in primitive type name ("i32", "str", ...). Returns 1 and
 * sets *out on success, 0 when the name is not a built-in primitive type. */
int lang_builtin_type_kind(const char *name, LangTypeKind *out);

/* Built-in concurrency wrapper type names (`chan[T]`, `mutex[T]`,
 * `atomic[T]`, `rwlock[T]`, `Task[T]`). They are source-level generic names
 * whose representation is an opaque handle. */
typedef enum LangBuiltinGeneric {
  LANG_BG_NONE = 0,
  LANG_BG_CHAN,
  LANG_BG_MUTEX,
  LANG_BG_ATOMIC,
  LANG_BG_RWLOCK,
  LANG_BG_TASK,
  LANG_BG_BOX
} LangBuiltinGeneric;

LangBuiltinGeneric lang_builtin_generic_kind(const char *name);
int lang_type_is_builtin_generic(const LangType *t, LangBuiltinGeneric *out);
/* True when `t` is the built-in non-null heap indirection Box[T]. */
int lang_type_is_box(const LangType *t, const LangType **elem);
/* True when `t` is the built-in nullable raw pointer ptr[T]. */
int lang_type_is_ptr(const LangType *t, const LangType **elem);

/* Builtin (prelude) function surface shared by the frontend type checker and
 * IR lowering. The declaration order matches LangIrBuiltin in ir.h. */
typedef struct LangBuiltinFnSig {
  const char *name;
  int arity;
  LangTypeKind arg0;
  LangTypeKind arg1;
  LangTypeKind ret; /* LANG_TYPE_VOID when the builtin returns nothing */
} LangBuiltinFnSig;

int lang_builtin_fn_count(void);
const LangBuiltinFnSig *lang_builtin_fn(unsigned index);

/* Result/Option-like enum shape used by `?` and `??`. */
typedef enum LangTryEnumKind {
  LANG_TRY_ENUM_NONE = 0,
  LANG_TRY_ENUM_OPTION,
  LANG_TRY_ENUM_RESULT
} LangTryEnumKind;

typedef struct LangTryShape {
  LangTryEnumKind kind;
  int ok_variant;  /* Some / Ok variant index */
  int err_variant; /* None / Err variant index */
} LangTryShape;

/* Classify a concrete Option/Result-style enum by its two canonical variants
 * (Some/None or Ok/Err). Returns LANG_TRY_ENUM_NONE when the declaration is
 * not one of those shapes; out is always initialized when non-NULL. */
LangTryEnumKind lang_enum_try_shape(const LangItem *item, LangTryShape *out);
/* Find a named enum item in a module by the last component of a type path. */
const LangItem *lang_module_find_enum(const LangModule *mod,
                                      const LangNamePath *path);

/* Format a type for diagnostics into buf; always NUL-terminated. */
void lang_type_format(const LangType *type, char *buf, size_t cap);
/* Whether the type is one of the integer primitives. */
int lang_type_is_integer(const LangType *type);
/* Whether the type is one of the float primitives. */
int lang_type_is_float(const LangType *type);
int lang_type_is_numeric(const LangType *type);

/* Integer-kind helpers used by checked cast lowering across the VM and all
 * native/LLVM backends. */
int lang_type_kind_is_integer(LangTypeKind kind);
int lang_type_kind_is_signed_integer(LangTypeKind kind);
unsigned lang_type_kind_int_bits(LangTypeKind kind);
/* Target range of an integer kind. For signed targets *min_signed is valid
 * and *max_unsigned holds the sign-extended-to-uint64 maximum value; for
 * unsigned targets *min_signed is 0 and *max_unsigned is the maximum. */
void lang_type_kind_int_bounds(LangTypeKind kind, int64_t *min_signed,
                               uint64_t *max_unsigned, int *is_signed);
/* True when every value of `src` is representable in `dst` without a
 * runtime check (same signedness widening or same kind). */
int lang_integer_cast_lossless(LangTypeKind src, LangTypeKind dst);

#endif /* LANG_FRONTEND_AST_H */
