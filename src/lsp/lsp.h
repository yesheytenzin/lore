#ifndef LANG_LSP_LSP_H
#define LANG_LSP_LSP_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Maximum accepted Content-Length for one JSON-RPC message (16 MiB). */
#define LANG_LSP_MAX_MESSAGE (16u * 1024u * 1024u)

/* Serve the Language Server Protocol over JSON-RPC 2.0 on the given file
 * descriptors. Reads framed messages from in_fd and writes framed responses
 * and notifications to out_fd until an `exit` notification, EOF, or a
 * protocol/I/O error.
 *
 * Returns 0 on clean termination after `shutdown` (and `exit`), 1 when the
 * stream ended without a prior shutdown, an `exit` arrived without shutdown,
 * or an I/O/protocol error occurred (for example an oversized or missing
 * Content-Length header). */
int lang_lsp_run(int in_fd, int out_fd);

/* Handle one unframed JSON-RPC message using a fresh, ephemeral session.
 *
 * On success returns 0 and sets *json_out to a heap-allocated JSON message
 * (caller frees with free), or NULL when the message produces no output
 * (for example an `initialized` notification). Malformed JSON still returns
 * 0 with a JSON-RPC parse-error message in *json_out. Returns -1 on
 * allocation failure. */
int lang_lsp_handle_message(const char *json_in, char **json_out);

/* Convert a 0-based count of Unicode scalar values at the start of a line
 * (line_len bytes of UTF-8) to a count of UTF-16 code units for LSP
 * `character` fields. Clamps scalar_col to the number of scalars present.
 * Invalid UTF-8 bytes count as one replacement scalar (one UTF-16 unit). */
uint32_t lang_lsp_utf16_col(const char *line, size_t line_len,
                            uint32_t scalar_col);

#ifdef __cplusplus
}
#endif

#endif /* LANG_LSP_LSP_H */
