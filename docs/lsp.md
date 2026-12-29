# Lang Language Server (LSP)

The LSP implementation lives in `src/lsp/` and is a self-contained C11,
POSIX, stdlib-only library. It links against the frontend (`src/frontend/`),
the formatter (`src/tools/fmt.c`), and the lint engine (`src/tools/lint.c`)
and speaks JSON-RPC 2.0 over stdio using LSP base-protocol framing.

## API

`src/lsp/lsp.h`:

```c
int lang_lsp_run(int in_fd, int out_fd);
int lang_lsp_handle_message(const char *json_in, char **json_out);
uint32_t lang_lsp_utf16_col(const char *line, size_t line_len,
                            uint32_t scalar_col);
```

- `lang_lsp_run` reads framed JSON-RPC messages from `in_fd`, writes framed
  responses/notifications to `out_fd`, and returns `0` on clean shutdown
  (including EOF after `shutdown`), or nonzero on protocol/I/O error, EOF
  before shutdown, or `exit` without `shutdown`. Session state (open document
  buffers) is local to the call; no global state is shared between sessions.
- `lang_lsp_handle_message` handles one unframed message with a fresh
  ephemeral session. It returns `0` and sets `*json_out` to a heap JSON string
  (free with `free`) or `NULL` when the message emits no output (for example
  `initialized` or an unknown notification). Malformed JSON still returns `0`
  with a JSON-RPC parse-error message. Returns `-1` on allocation failure.
- `lang_lsp_utf16_col` converts a 0-based Unicode-scalar column within a line
  (UTF-8 bytes, `line_len` long) to 0-based UTF-16 code units, clamping past
  the end of the line. Invalid UTF-8 bytes count as one replacement scalar
  (one UTF-16 unit). It is exposed for unit testing of the protocol mapping.

`src/lsp/json.{h,c}` contains the internal JSON parser, serializer, and
growable string buffer. Objects/strings preserve UTF-8 bytes and support
escapes including surrogate pairs; nesting is bounded at 128 levels.

## Transport / framing

Each message is:

```
Content-Length: <bytes>\r\n
[other headers ignored]\r\n
\r\n
<UTF-8 JSON body of exactly <bytes> bytes>
```

- Header names are matched case-insensitively; whitespace around values is
  ignored.
- Unknown headers (for example `Content-Type`) are ignored.
- Missing or malformed `Content-Length`, oversized headers (over 8 KiB), or a
  truncated body close the connection and make `lang_lsp_run` return nonzero.
- A `Content-Length` larger than 16 MiB (`LANG_LSP_MAX_MESSAGE`) is rejected
  immediately without reading or allocating the body, and the server closes.
- Responses and notifications are written as framed UTF-8 JSON with
  `Content-Length` and `\r\n\r\n`.
- Malformed JSON returns a JSON-RPC parse error (`-32700`, `id: null`);
  malformed requests return `-32600`; unknown requests return `-32601`;
  bad parameters return `-32602`. Unknown notifications are ignored without a
  response. The server does not crash on any of these.

## Lifecycle and capabilities

- `initialize` -> capabilities:

  | Capability | Value | Notes |
  | --- | --- | --- |
  | `textDocumentSync` | `2` | Incremental document sync |
  | `hoverProvider` | `true` | Signature / identifier hover |
  | `definitionProvider` | `true` | Same-file and indexed cross-file definitions |
  | `documentSymbolProvider` | `true` | Flat list of top-level items |
  | `workspaceSymbolProvider` | `true` | Search open/imported file symbols |
  | `documentFormattingProvider` | `true` | Full-document canonical format edit |
  | `completionProvider` | `{"resolveProvider": false}` | Basic keyword/item/local completion |

  plus `serverInfo` (`lang-lsp`, `0.1.0`).
- `initialized`: accepted and ignored.
- `shutdown` -> result `null`; further requests before `exit` receive
  `-32600` ("Server is shutting down").
- `exit`: terminates the server. Exit status is `0` if `shutdown` was seen
  first, otherwise `1`.

## Supported methods

### `textDocument/didOpen`, `textDocument/didChange`, `textDocument/didClose`

- The server keeps an in-memory document overlay keyed by URI. Open documents
  are never modified on disk; imported `.lore` files referenced by open
  documents may be read from disk for workspace indexing.
- `didOpen` stores `textDocument.text` and `version`.
- `didChange` applies `contentChanges` entries in order. Each entry with a
  `range` replaces the UTF-16-addressed byte range (`start` inclusive, `end`
  exclusive) with its `text`; a change without a range (or with malformed
  positions) falls back to replacing the entire buffer. Ranges in later
  entries address the buffer after earlier entries have been applied.
  `textDocument.version` is updated when present.
- After `didOpen`/`didChange`, the server runs the frontend
  `lang_check_source` and the lint engine `lang_lint_findings` on the
  in-memory buffer and emits `textDocument/publishDiagnostics` with all
  errors (severity 1) followed by lint warnings (severity 2, for example
  `W0101` unused value):

```json
{
  "jsonrpc": "2.0",
  "method": "textDocument/publishDiagnostics",
  "params": {
    "uri": "file:///example.lore",
    "version": 1,
    "diagnostics": [
      {
        "range": {
          "start": {"line": 2, "character": 11},
          "end": {"line": 2, "character": 23}
        },
        "severity": 1,
        "code": "E0200",
        "source": "lang",
        "message": "return type mismatch: expected 'i32', found 'str'"
      }
    ]
  }
}
```

  The frontend reports at most one error per run; lint warnings from
  `lang lint` follow it (suppression directives such as `// @allow(W0101)`
  are honored). Diagnostic codes/messages match `lang check --json` and
  `lang lint --json` for the same document state.
- `didClose` drops the buffer and publishes an empty `diagnostics` array to
  clear editor diagnostics (no `version` field).

### `textDocument/hover`

Params: `textDocument.uri`, `position {line, character}`.

- Locates the ASCII identifier at the UTF-16 position (snapping inside a
  multibyte scalar to its start, and accepting a cursor immediately after an
  identifier).
- If the document parses, a matching top-level item (function, struct, enum,
  trait, type alias, const/global, extern, test) — or, failing that, a
  symbol from the open/imported-file index — returns a markdown hover
  whose value is a fenced `lang` code block containing its signature (for
  example `fn add(a: i32, b: i32) -> i32`), with the identifier's range.
- Other identifiers return minimal plaintext token info
  (`identifier \`name\``) with the token range.
- Non-identifier positions, unparsable/unknown documents, or missing
  documents return `result: null`.

### `textDocument/definition`

Params as for hover. A same-file top-level item matching the identifier under
the cursor returns a `Location` (`uri` plus the item name's range). Otherwise
the open/imported-file index is searched and the first matching symbol from
another file is returned; if nothing matches, `null`. The index covers all
open documents plus `.lore` files transitively resolved from their `import`
statements (open overlays take precedence over disk files).

### `textDocument/documentSymbol`

Returns an array of top-level symbols with `name`, `kind`, full-item `range`,
and `selectionRange` (the name span). Kinds: function/extern/test = 12,
struct = 23, enum = 10, trait = 11, type = 26, const = 14, global = 13.
Returns `null` when the document cannot be parsed or is unknown.

### `textDocument/formatting`

Params: `textDocument.uri` (and optional `options`, which are ignored).

- Runs the canonical formatter (`lang_fmt_source` from `src/tools/fmt.c`) on
  the current in-memory buffer (including edits applied via `didChange`).
- If the formatted output differs from the buffer, returns a single
  `TextEdit` whose `range` covers the whole document (start `{0,0}`, end
  computed from the buffer length with UTF-16 columns) and whose `newText` is
  the formatted source. Applying that edit reproduces the formatter output
  byte for byte.
- If the buffer is already formatted, contains a syntax error (formatter
  returns no output), or is unparsable, returns `[]` without crashing.
- For an unknown document URI returns `null`.
- Formatting is fixed canonical style: `options.tabSize` and
  `options.insertSpaces` are intentionally ignored, so results are
  deterministic and identical for any options. The formatter is idempotent,
  so formatting the returned text again produces `[]`.

### `textDocument/completion`

Params: `textDocument.uri` and a `position` (any position; the same set is
returned regardless of cursor/prefix).

- Returns a `CompletionList`:

```json
{
  "isIncomplete": false,
  "items": [
    {"label": "Point", "kind": 22, "detail": "struct Point { x: i32, y: i32 }"},
    {"label": "add", "kind": 3, "detail": "fn add(a: i32, b: i32) -> i32"},
    {"label": "fn", "kind": 14, "detail": "keyword"}
  ]
}
```

- Items are collected deterministically from:
  - top-level items in the current document's AST (functions/extern/tests,
    structs, enums, traits, type aliases, consts, globals) with item
    signature as `detail`; completion kinds: function 3, struct 22, enum 13,
    interface 8, type parameter 25, constant 21, variable 6;
  - top-level items from other open/imported files in the workspace index,
    same kinds and details;
  - language keywords (lexer keywords plus contextual `in`, `extern`,
    `requires`, `ensures`, `invariant`, `decreases`), kind 14, detail
    `"keyword"`;
  - identifiers found by lexing the current buffer, kind 6, detail `"local"`.
- Items are sorted by `label` (bytewise `strcmp`) and deduplicated by label;
  when the same label comes from several sources, priority is top-level item
  > local identifier > keyword. Repeated requests produce identical output.
- If the document has a syntax error, keyword and token-scan items are still
  returned when lexing succeeds; a document that fails to parse never causes
  an error.
- Unknown document URIs return `{"isIncomplete": false, "items": []}` (no
  JSON-RPC error). Missing `textDocument.uri` returns `-32602`.

### `workspace/symbol`

Params: optional `query` string. Returns an array of `SymbolInformation`
objects (`name`, `kind`, `location {uri, range}`) for all top-level symbols
in the open/imported-file index whose names contain `query`
(case-insensitive; empty/absent query matches all). Results follow index
order: open documents in open order, then imported files in discovery order.
Malformed/missing query fields simply match all symbols.

## UTF-16 position mapping

Frontend spans use 1-based lines and 1-based columns counted in Unicode
scalar values, while LSP uses 0-based lines and 0-based UTF-16 code units:

- `line_lsp = line_frontend - 1`
- Text before the span on that line is decoded as UTF-8 scalars; each BMP
  scalar (including 2- and 3-byte UTF-8) counts as one UTF-16 unit, and each
  supplementary scalar (4-byte UTF-8, U+10000..U+10FFFF) counts as two UTF-16
  units (surrogate pair).
- Line splitting honors LF, CRLF, and lone CR consistently with the frontend
  lexer.
- Columns beyond a line clamp to the line end. Invalid UTF-8 bytes count as
  one replacement scalar/unit.
- For hover/definition input, LSP `character` is converted back to a byte
  offset with the inverse mapping; a cursor inside a surrogate pair/multibyte
  scalar snaps to the scalar start.

Example: on the line `    /* 😀 */ return "bad";`, the `"` starts at scalar
(1-based) column 20 and LSP `character` 20 (the emoji is one scalar but two
UTF-16 units).

## Testing

The test suite is `tests/lsp/test_lsp.py` (Python stdlib only). It compiles
`tests/lsp/driver.c`, `src/lsp/*.c`, `src/frontend/*.c`, `src/tools/fmt.c`,
and `src/tools/lint.c` with strict flags:

```sh
python3 tests/lsp/test_lsp.py
LSP_SANITIZE=1 python3 tests/lsp/test_lsp.py   # ASan + UBSan
```

The script:

- compiles the harness with `-std=c11 -Isrc -D_POSIX_C_SOURCE=200809L
  -D_DEFAULT_SOURCE=1 -Wall -Wextra -Wpedantic -Wshadow -Wconversion
  -Wcast-qual -Wstrict-prototypes -Wmissing-prototypes -Wvla -Wformat=2
  -fno-common -Werror=implicit-function-declaration -Werror`;
- runs the built-in UTF-16 self tests and `lang_lsp_handle_message` checks
  (`lsp_test --utf16-test`);
- drives a framed session: `initialize`/`initialized` (asserts
  `documentFormattingProvider: true` and `completionProvider`), `didOpen` on
  valid and invalid `.lore` fixtures, asserts diagnostic
  code/severity/0-based ranges (including an emoji UTF-16 case), `hover`,
  `definition`, `documentSymbol`, `didChange` clearing diagnostics,
  `didClose` clearing diagnostics, malformed JSON -> `-32700`, invalid
  request -> `-32600`, unknown request -> `-32601`, unknown notification
  ignored, `shutdown`/`exit` exit status `0`;
- formatting tests: messy document returns one full-range `TextEdit` whose
  `newText` contains canonical formatting, applying the edit reproduces the
  formatter output, options are ignored deterministically, already-formatted
  text returns `[]`, formatting after `didChange` reflects the updated
  buffer, syntax-error and unknown documents return empty/null without
  crashing;
- completion tests: includes top-level function/struct/enum/const names with
  expected kinds, keywords, deterministic sorted/deduplicated output across
  repeated requests, and unknown documents return an empty `CompletionList`;
- checks `exit` without shutdown exits `1`, oversized `Content-Length` closes
  with nonzero status, and missing `Content-Length` closes with nonzero
  status.

Manual compile command:

```sh
cc -std=c11 -Isrc -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE=1 \
  -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wcast-qual \
  -Wstrict-prototypes -Wmissing-prototypes -Wvla -Wformat=2 -fno-common \
  -Werror=implicit-function-declaration -Werror -Wno-error=shadow \
  src/lsp/*.c src/frontend/*.c src/tools/fmt.c src/tools/lint.c \
  tests/lsp/driver.c \
  -o /tmp/lsp_test
```

## Limitations

- Diagnostics come from the single-error frontend plus the W0101 lint pass;
  additional sema/ownership diagnostics and fixes are not published yet.
- The workspace index is a per-request scan of open documents and their
  transitively imported `.lore` files (bounded depth/file count), following
  `import`/`use` declarations including aliases, wildcards, re-exports, and
  `self::`/`super::` relative prefixes. It does not crawl the whole workspace,
  cache across edits, or resolve package manifests.
- Hover/definition/document symbols require the document to parse cleanly
  with the current frontend; completion degrades to keyword/token items on
  parse errors. Completion is not context-sensitive: it ignores the cursor
  position and typed prefix and returns all items with `isIncomplete: false`.
- Formatting ignores editor `options` and only works on one whole document;
  range formatting, on-type formatting, and organizing imports are not
  implemented.
- No references, rename, code actions, signature help, or document links yet.
- Requests are processed synchronously; there is no cancellation or
  background query prioritization.
- No tracing/log configuration; protocol output is the only stdout traffic.
