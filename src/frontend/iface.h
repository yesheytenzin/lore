#ifndef LANG_FRONTEND_IFACE_H
#define LANG_FRONTEND_IFACE_H

#include "ast.h"

/* Deterministic SHA-256 fingerprint of a module's public interface
 * (all `pub` declarations: function signatures, struct/enum/type/const/
 * global/extern/drop/trait/impl shapes; function bodies and private items
 * are excluded). `parse_error` records a failed parse as a content-bound
 * error interface. Shared by the check driver and build/module caches. */
void lang_module_interface_hash(const LangModule *mod,
                                const unsigned char content_hash[32],
                                int parse_error, unsigned char out[32]);

/* Canonical public-interface text (the exact bytes hashed by
 * lang_module_interface_hash after its leading tag). Returns a malloc'd
 * NUL-terminated buffer in *out and its length in *out_len, or NULL on
 * allocation failure. Exposed for deterministic precompiled-header metadata
 * validation/inspection. */
char *lang_module_interface_text(const LangModule *mod, size_t *out_len);

#endif /* LANG_FRONTEND_IFACE_H */
