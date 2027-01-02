#ifndef LANG_FRONTEND_LOADER_H
#define LANG_FRONTEND_LOADER_H

#include "ast.h"
#include "diag.h"

#include <stddef.h>
#include <stdint.h>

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

/* Same, with `jobs` parse workers (1 = inline sequential parsing; >1 parses
 * discovered modules in parallel waves while preserving the exact DFS module
 * order, diagnostics, and merged AST of the jobs=1 path). */
int lang_program_load_source_jobs(const char *path, const char *src,
                                  size_t len, unsigned jobs,
                                  LangProgram **out, LangDiag *diag);

/* One in-memory source overlay. `path` names the file to replace (resolved
 * against the same canonical paths as imports); `src`/`len` are the bytes
 * used instead of reading that path from disk. Overlays cover unsaved LSP
 * buffers and synthetic migration inputs and never write to disk. */
typedef struct LangOverlay {
  const char *path;
  const char *src;
  size_t len;
} LangOverlay;

/* Same as lang_program_load_source_jobs, consulting `overlays` (first match
 * wins; deterministic input order) for the root/import source bytes before
 * any filesystem read. Import resolution treats an overlay-only path as an
 * existing module file. */
int lang_program_load_source_overlays(const char *path, const char *src,
                                      size_t len,
                                      const LangOverlay *overlays,
                                      size_t n_overlays, unsigned jobs,
                                      LangProgram **out, LangDiag *diag);

/* Same, reading the root file from disk. */
int lang_program_load_file(const char *path, LangProgram **out,
                           LangDiag *diag);
int lang_program_load_file_jobs(const char *path, unsigned jobs,
                                LangProgram **out, LangDiag *diag);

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

/* Deterministic 64-bit FNV-1a content fingerprint of loaded module `index`
 * (root is 0). Returns 0 when `index` is out of range. */
uint64_t lang_program_module_hash(const LangProgram *prog, size_t index);
/* Deterministic SHA-256 of the module's exact source bytes. Returns 1 on
 * success and 0 when `index` is out of range. */
int lang_program_module_content_sha256(const LangProgram *prog, size_t index,
                                       unsigned char out[32]);
/* Deterministic SHA-256 of the module's public interface (pub declarations
 * and signatures; bodies/private items excluded). Returns 1 on success and 0
 * when `index` is out of range. */
int lang_program_module_interface_hash(const LangProgram *prog, size_t index,
                                       unsigned char out[32]);
/* Deterministic aggregate fingerprint over the ordered module graph
 * (canonical module path + module content hash for each loaded module). */
uint64_t lang_program_content_hash(const LangProgram *prog);

/* Canonical source path of loaded module `index` (0 is the root module).
 * Returns NULL when `index` is out of range. Valid until lang_program_free. */
const char *lang_program_module_path(const LangProgram *prog, size_t index);

/* Resolved import graph between loaded modules as index pairs into
 * lang_program_module_path(). Deterministic load order. */
size_t lang_program_import_edge_count(const LangProgram *prog);
int lang_program_import_edge(const LangProgram *prog, size_t index,
                             size_t *from_index, size_t *to_index);

/* One source reference to a deprecated declaration in the root module's own
 * AST (including references resolved through imports). span is the full
 * reference span; fix_part_from_end identifies which path component (0 = last
 * identifier, 1 = enum component before a variant) a fix would replace.
 * has_fix is non-zero when replacement resolves in the reference's scope. */
typedef struct LangDeprecationRef {
  LangSpan span;
  const char *name;
  const char *kind;
  const char *replacement;
  int has_fix;
  unsigned fix_part_from_end;
} LangDeprecationRef;

/* One import declaration in the root module. is_used records whether the
 * alias or any wildcard-imported item/namespace was referenced in the root
 * AST; display is the normalized import path spelling, alias is the bound
 * alias (NULL for wildcard imports). */
typedef struct LangImportRef {
  LangSpan span;
  const char *display;
  const char *alias;
  int is_wildcard;
  int is_pub;
  int has_explicit_alias;
  int is_used;
} LangImportRef;

size_t lang_program_deprecation_ref_count(const LangProgram *prog);
const LangDeprecationRef *lang_program_deprecation_ref(const LangProgram *prog,
                                                       size_t index);
size_t lang_program_import_ref_count(const LangProgram *prog);
const LangImportRef *lang_program_import_ref(const LangProgram *prog,
                                             size_t index);

void lang_program_free(LangProgram *prog);

/* Optional process-level source read hook consulted by the loader before
 * reading `.lore`/overlay files from disk (used by the persistent source
 * query graph). `fn` must return 0 with *out malloc'd/NUL-terminated and
 * *out_len set, -1 on I/O error, or -2 when the file exceeds the size limit.
 * Passing NULL restores direct filesystem reads. */
typedef int (*LangLoaderReadFn)(void *ud, const char *path, char **out,
                                size_t *out_len);
void lang_loader_set_read_hook(LangLoaderReadFn fn, void *ud);

#endif /* LANG_FRONTEND_LOADER_H */
