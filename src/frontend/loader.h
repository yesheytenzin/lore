#ifndef LANG_FRONTEND_LOADER_H
#define LANG_FRONTEND_LOADER_H

#include "ast.h"
#include "diag.h"

#include <stddef.h>

/* A linked program: the root module plus all transitively imported modules,
 * flattened into one merged module with module-qualified item names.
 * `module` is owned by the program and must not be freed directly while the
 * program is alive. */
typedef struct LangProgram LangProgram;

/* Load and link a program from a root source buffer. `path` is used for
 * diagnostics and relative import resolution. Returns 0 on success, 1 on a
 * source/import/cycle error with *diag populated, and 2 on I/O error. */
int lang_program_load_source(const char *path, const char *src, size_t len,
                             LangProgram **out, LangDiag *diag);

/* Same, reading the root file from disk. */
int lang_program_load_file(const char *path, LangProgram **out,
                           LangDiag *diag);

/* Linked merged module (valid until lang_program_free). */
LangModule *lang_program_module(const LangProgram *prog);
/* Root source path (valid until lang_program_free). */
const char *lang_program_path(const LangProgram *prog);
/* Whether the root module declared any imports. */
int lang_program_has_imports(const LangProgram *prog);
/* Number of modules loaded for the program (root included). */
size_t lang_program_module_count(const LangProgram *prog);
/* Number of import declarations across all loaded modules. */
size_t lang_program_import_count(const LangProgram *prog);

/* Canonical source path of loaded module `index` (0 is the root module).
 * Returns NULL when `index` is out of range. Valid until lang_program_free. */
const char *lang_program_module_path(const LangProgram *prog, size_t index);

/* Resolved import graph between loaded modules as index pairs into
 * lang_program_module_path(). Deterministic load order. */
size_t lang_program_import_edge_count(const LangProgram *prog);
int lang_program_import_edge(const LangProgram *prog, size_t index,
                             size_t *from_index, size_t *to_index);

void lang_program_free(LangProgram *prog);

#endif /* LANG_FRONTEND_LOADER_H */
