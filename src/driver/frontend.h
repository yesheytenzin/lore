#ifndef LORE_DRIVER_FRONTEND_H
#define LORE_DRIVER_FRONTEND_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "ast/ast.h"
#include "common/arena.h"
#include "common/diag.h"
#include "common/source.h"
#include "lexer/lexer.h"

typedef struct LoreExtraModule {
    char *path;
    SourceFile src;
    TokenList tokens;
    size_t base;
} LoreExtraModule;

typedef struct LoreLoadedModule {
    char *display_path;
    char *canon;
    SourceFile *src;
    TokenList *tokens;
    size_t base;
    size_t imp_start;
    size_t imp_end;
    int state;
    bool is_entry;
} LoreLoadedModule;

typedef struct LoreCompile {
    SourceFile src;
    Arena arena;
    TokenList tokens;
    Program *prog;
    uint8_t *data;
    LoreExtraModule **extras;
    size_t nextras;
    size_t extras_cap;
    LoreLoadedModule *mods;
    size_t nmods;
    size_t mods_cap;
    SourceMap map;
    SourceFile *vsrc;
    const SourceModule *diag_mod;
    double lex_ms;
    double parse_ms;
    char *entry_path_owned;
    char *stdlib_dir_cache;
    char *entry_dir_cache;
    bool checked;
} LoreCompile;

void lore_compile_init(LoreCompile *c);
void lore_compile_destroy(LoreCompile *c);

/* Register additional dependency search roots (package manager). Roots are
 * borrowed and must outlive compilations. */
void lore_set_dependency_roots(const char *const *roots, size_t n);
void lore_set_stdlib_root(const char *root);

/* Load, lex, parse and import-resolve a file. Returns 0 on success, 1 on a
 * source diagnostic (diag set with global offset and c->diag_mod when needed),
 * 2 on I/O/usage failure (out_errno set; entry too large returns 1 with E0205).
 * with_prelude auto-imports stdlib/prelude.lore when available. */
int lore_compile_load_path(const char *path, LoreCompile *out, Diag *diag,
                            int *out_errno, bool with_prelude);

/* Same but for an in-memory buffer (LSP/unsaved editor buffers). Imports are
 * resolved relative to display_path's directory and the stdlib. */
int lore_compile_load_text(const char *display_path, const uint8_t *data,
                            size_t len, LoreCompile *out, Diag *diag,
                            int *out_errno, bool with_prelude);

/* Run semantic analysis on a loaded compilation. Returns 0 ok, 1 diagnostic.
 * lore_compile_check_library does not require a `main` function. */
int lore_compile_check(LoreCompile *c, Diag *diag);
int lore_compile_check_library(LoreCompile *c, Diag *diag);

/* Render a diagnostic at a global offset through the source map. */
void lore_compile_render_diag(const LoreCompile *c, const char *entry_path,
                               const Diag *diag, bool json);

/* Map a global offset to display path and line/col. Returns false when no
 * module contains the offset. */
bool lore_compile_locate(const LoreCompile *c, size_t offset,
                          const char **out_path, size_t *out_line,
                          size_t *out_col, size_t *out_local_offset);

#endif
