# Lang Language Server (LSP)

The LSP implementation lives in `src/lsp/` and is a self-contained C11,
POSIX, stdlib-only library. It links against the frontend (`src/frontend/`),
the formatter (`src/tools/fmt.c`), the lint engine (`src/tools/lint.c`), and
the shared unused-value fixer (`src/tools/fix.c`) and speaks JSON-RPC 2.0 over
stdio using LSP base-protocol framing.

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
  before shutdown, or `exit` without `shutdown`. The framed loop runs a
  reader thread, one session-owning worker thread for foreground messages
  (deterministic FIFO order), and a background diagnostics thread; see
  "Concurrency and cancellation" below. Session state (open document buffers)
  is local to the call; no global state is shared between sessions.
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
  | `referencesProvider` | `true` | Same-file and indexed cross-file references |
  | `renameProvider` | `{"prepareProvider": true}` | `prepareRename` and workspace edits |
  | `documentSymbolProvider` | `true` | Flat list of top-level items |
  | `workspaceSymbolProvider` | `true` | Search open/imported file symbols |
  | `documentFormattingProvider` | `true` | Full-document canonical format edit |
  | `signatureHelpProvider` | `{"triggerCharacters": ["(", ","]}` | Function call signature help |
  | `codeActionProvider` | `{"codeActionKinds": ["quickfix", "source.formatDocument"]}` | structured lint fixes and format actions |
  | `semanticTokensProvider` | legend + `{"full": {"delta": true}, "range": true}` | Full/delta/range semantic tokens |
  | `completionProvider` | `{"resolveProvider": true}` | Context-aware completion and lazy symbol/member docs |

  The semantic token legend advertises token types
  `type, enum, interface, struct, typeParameter, parameter, variable,
  property, enumMember, function, keyword, comment, string, number, operator,
  namespace` and token modifiers `declaration, readonly`.

  plus `serverInfo` (`lang-lsp`, `0.1.0`). `initialize` also reads the optional
  standard `trace` string (`off`, `messages`, `verbose`) for tracing.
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
  `textDocument.version` is updated when present. Each document also has an
  internal monotonic revision generation bumped on open/change; background
  diagnostic snapshots capture it and stale generations are dropped even if a
  result was queued before cancellation.
- After `didOpen`/`didChange`, the server runs the shared frontend module
  loader (`lang_program_load_source_overlays`) with all open buffers passed as
  overlays, checks the merged program when loading succeeds, and runs the
  lint engine (`lang_lint_findings_overlay`) on the in-memory buffer. It emits
  `textDocument/publishDiagnostics` with all errors (severity 1) followed by
  lint warnings (severity 2, for example `W0101` unused value). Imported
  modules use open-buffer overlays over disk, so cross-file errors follow
  unsaved edits immediately:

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

Params: `textDocument.uri` and `position {line, character}` (both required;
missing/malformed values return `-32602`). Returns a `CompletionList`,
for example:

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

- The typed identifier prefix immediately before the cursor (UTF-16 position
  converted to a byte offset) filters items by bytewise label prefix. When
  the prefix is non-empty or a specialized context is active,
  `isIncomplete` is `true`; otherwise it is `false`.
- Context is chosen deterministically from the cursor and tokens:
  - **general** (no specialized context): top-level items in the current
    document's AST (functions/extern/tests, structs, enums, traits, type
    aliases, consts, globals) with item signature as `detail`; completion
    kinds: function 3, struct 22, enum 13, interface 8, type parameter 25,
    constant 21, variable 6; top-level items from other open/imported files in
    the workspace index (same kinds/details); language keywords (lexer
    keywords plus contextual `in`, `extern`, `requires`, `ensures`,
    `invariant`, `decreases` and prelude type names), kind 14, detail
    `"keyword"`; and identifiers lexed in the current buffer, kind 6, detail
    `"local"`. Inside a top-level item only identifiers within that item's
    span are offered; identifier tokens equal to the typed prefix are
    omitted.
  - **type** (after a single `:`, `->`, or the `=` of a `type` alias):
    type-like top-level/workspace items (struct, enum, trait, type alias),
    type keywords and builtin type names (`fn`, `mut`, `view`, `linear`,
    `copy`, `dyn`, `void`, `bool`, `i8`..`u64`, `isize`, `usize`, `f32`,
    `f64`, `str`). Values, locals and unrelated keywords are not offered.
  - **member** (after `.`): resolves the receiver identifier's type using its
    nearest lexical declaration (`name: Type` parameter/field/global or
    `Type name =` local), then offers that struct's fields (kind 5, detail
    `name: type`) and `impl` methods for the type (kind 2, signature detail).
    Field/member resolution works for types in the current document or in
    another open/imported indexed file.
  - **path** (after `::` outside an import): resolves the qualifier to an
    enum/struct declaration in the current document or indexed files and
    offers enum variants (kind 20, detail `Enum::Variant(payload...)`) and
    `impl` methods for the type.
  - **import path** (after `import`/`use` and optional `::`): offers module
    basenames from indexed `.lore` files other than the current document
    (kind 9, detail `"module"`).
- Symbol items (top-level AST/workspace symbols, fields, variants, methods)
  include `data: {"uri": <declaring URI>, "label": <label>}` so
  `completionItem/resolve` can look up their signature. Fields/variants/methods
  additionally carry `data.kind` (`"field"`/`"variant"`/`"method"`) and
  `data.owner` (the declaring struct/enum name). Keyword, local and module
  items have no `data`.
- Items are sorted by `label` (bytewise `strcmp`) and deduplicated by label;
  when the same label comes from several sources, priority is declaration
  item > indexed symbol/local/module > keyword. Repeated requests produce
  identical output.
- A document with a syntax error still yields keyword and identifier-token
  items in general context; parse-dependent contexts degrade to empty lists
  when no type/item can be resolved, never to an error. Member/import contexts
  are likewise empty when nothing resolves. Unknown document URIs return
  `{"isIncomplete": false, "items": []}` (no JSON-RPC error). Missing/malformed
  `textDocument.uri` or `position` returns `-32602`.

### `completionItem/resolve`

Params: a `CompletionItem` object (the item returned by completion) with a
non-empty string `label`; missing/non-object params or a missing/malformed
label returns `-32602`.

- If the item already has a `documentation` field, the item is echoed
  unchanged. Otherwise, for symbol/member items with valid
  `data.uri`/`data.label` matching `label`:
  - top-level symbols resolve their current canonical signature from the open
    document or the open/imported workspace index;
  - `data.kind` `"field"`, `"variant"`, or `"method"` (with `data.owner`)
    resolve the current field (`field name: type`), enum variant
    (`Enum::Variant(payload...)`), or impl method signature from the open
    document or indexed file, supporting fields/variants/methods in imported
    files too.
- If no current signature resolves, a non-empty `detail` other than
  `"keyword"`/`"local"` is used as a fallback.
- On success the returned item preserves all input fields and gains
  `documentation: {"kind": "markdown", "value": "```lang\n<signature>\n```"}`.
- Items with no resolvable signature (keywords, locals, modules, unknown
  symbols) are echoed unchanged with no error. Resolution is read-only,
  deterministic, and independent across requests.

### `textDocument/references`

Params: `textDocument.uri`, `position {line, character}`, and
`context.includeDeclaration` (boolean; defaults to `true` when the context or
field is absent, malformed values return `-32602`).

- The identifier under the cursor must be an actual `IDENT` lexer token on a
  parseable document; comments, strings, keywords, and non-identifier
  positions return `null`.
- A resolved top-level symbol returns every identifier token with the same
  name in all open and transitively imported `.lore` files in the workspace
  index. A resolved non-top-level declaration (local, parameter, generic
  parameter, field, enum variant, trait/impl method or associated type)
  returns matching identifier tokens within its declaration scope (or whole
  file for fields/variants when member-access context matches).
- `includeDeclaration: false` omits top-level item name spans and the local
  declaration span; `true` includes them.
- Results are `Location` objects in stable order: URI bytewise ascending, then
  source byte offset ascending. Unknown documents, unresolved symbols, and
  ambiguous symbols (more than one candidate declaration) return `null`.
- Matching is lexical by identifier name within the resolved file set/scope,
  not full type/scope-resolved name binding (see Limitations).

### `textDocument/prepareRename` and `textDocument/rename`

`prepareRename` takes `textDocument.uri` and `position`. When the cursor is on
a renameable resolved symbol it returns that identifier's `Range`
(`{"start": {...}, "end": {...}}`); otherwise it returns `null` (non-ident,
keyword, comment, string, unknown/ambiguous symbol, unknown document).

`rename` takes the same position plus `newName`, and returns a `WorkspaceEdit`
of the form:

```json
{
  "changes": {
    "file:///example.lore": [
      {
        "range": {
          "start": {"line": 1, "character": 3},
          "end": {"line": 1, "character": 9}
        },
        "newText": "sum"
      }
    ]
  }
}
```

- Edits are grouped by URI in sorted URI order and sorted by source offset
  within each file; they are never applied to disk by the server.
- Top-level symbols rename across all indexed files; local/parameter/field/
  variant/method symbols rename within their resolved scope in the current
  file.
- Rename rejects, with JSON-RPC error `-32602`, non-identifier positions,
  unknown/unresolved/ambiguous symbols, unknown documents, invalid or reserved
  target identifiers (keywords, builtin type names, non-ASCII or malformed
  identifiers), and target names already declared in the workspace or
  overlapping scope. Renaming to the same name is allowed and produces the
  ordinary edits.

### `textDocument/signatureHelp`

Params: `textDocument.uri`, `position {line, character}`.

- Finds the innermost parsed call expression whose span contains the cursor
  after its `(` and resolves its callee (identifier or path last component)
  to a same-file `fn`/`extern` item or, failing that, a same-file-missing
  function from the open/imported workspace index. Other callees return
  `null`.
- Returns:

```json
{
  "signatures": [
    {
      "label": "fn add(a: i32, b: i32) -> i32",
      "parameters": [{"label": "a: i32"}, {"label": "b: i32"}]
    }
  ],
  "activeSignature": 0,
  "activeParameter": 1
}
```

- `label` is the same canonical signature used by hover/completion;
  `parameters[].label` strings are exact substrings of `label` split at
  top-level commas (nested function types and generic brackets are balanced).
- `activeParameter` is the index of the argument at the cursor (arguments
  ending before the cursor are counted), clamped to the declared parameter
  count when the call has extra or trailing arguments; it is `0` for a
  zero-parameter call.
- Unknown-unparsable documents, positions outside a call, and non-function
  callees return `null` without an error. Missing/malformed URI or position
  returns `-32602`. Repeated requests are deterministic and have no side
  effects.

### `textDocument/codeAction`

Params: `textDocument.uri`, `range {start, end}`, optional `context`
(`context.only` filters by code-action kind, including kind prefixes such as
`source`). Missing/malformed URI, range (including reversed ranges), or
`context.only` returns `-32602`. Unknown documents return `[]`.

- `quickfix` actions are generated from lint findings that carry a structured
  fix (`W0101` unused value, fixable `W0102` unused local, `W0104` unreachable
  statement, `W0105` unused alias/wildcard import, and `W0200` deprecated
  reference with a replacement resolved in scope, including across imports)
  whose diagnostic span intersects the requested range (including a zero-width
  cursor range). Each action uses the finding's structured `fix.label` as
  title (`Remove unused value` for `W0101`), sets `isPreferred: true`,
  attaches the matching diagnostic, and carries a `WorkspaceEdit` whose edit
  is the same byte range/replacement data used by `lang fix`. Edits are never
  applied to the server buffer or to disk. Suppressed findings and findings
  without a safe structured fix (`W0103`, impure `W0102`, unresolved `W0200`)
  produce no action.
- When the document parses and the canonical formatter changes it, one
  `source.formatDocument` action is offered with a full-document edit whose
  `newText` equals `textDocument/formatting`'s edit.
- Actions are ordered deterministically: `quickfix` findings in source order,
  then `source.formatDocument`. Unknown kinds and `context.only` filters
  never produce guessed actions.

### `textDocument/semanticTokens/full`

Requires `textDocument.uri`. Returns:

```json
{"resultId": "lang-sem-10-71f2c0d5a3b1e9aa", "data": [0, 0, 2, 10, 0, 0, 3, 1, 9, 1]}
```

- `resultId` is a deterministic identifier derived from the encoded token
  stream (same stream => same id across repeated requests, edits that do not
  change tokens, and separate documents/sessions). The response is cached per
  document as the baseline for `semanticTokens/full/delta`.
- `data` is the standard LSP delta-encoded 5-tuple stream
  (`deltaLine, deltaStartCharacter, length, tokenType, tokenModifiers`), sorted
  by source offset, single-line, non-overlapping, and using UTF-16 columns.
- Tokens come from the frontend lexer (identifiers, keywords, literals,
  operators) plus comment trivia scanned between lexer tokens. Declarations
  from the parsed AST override their exact identifier spans
  (function/struct/enum/interface/type/typeParameter/parameter/variable/
  property/enumMember, with `declaration`, and `readonly` for `const`);
  identifier uses are classified by their matching declaration names, member
  context (`.`/`::`), import paths (`namespace`), and builtin type names.
- Comments, strings, numbers, keywords, types, functions, parameters,
  variables, properties, enum members and operators are all emitted. Punctuation
  is omitted. A syntax-error document still yields lexer-derived tokens;
  unknown documents or lex failures return `null`. Missing `textDocument.uri`
  returns `-32602`.

### `textDocument/semanticTokens/full/delta`

Params: `textDocument.uri` and non-empty string `previousResultId`. Missing/
malformed params return `-32602`; unknown documents or lex failures return
`null`.

- Computes the current full token stream deterministically as for
  `semanticTokens/full`, including `resultId` handling.
- If `previousResultId` matches the document's cached baseline, returns
  `{"resultId": <new>, "edits": [...]}` where each edit is
  `{"start": <int>, "deleteCount": <int>, "data": [<int>...]}` indexing the
  cached token `data` array. Edits strip the common prefix and suffix and
  replace the middle deterministically; identical streams produce `edits: []`.
  Applying the edits to the previous `data` array reproduces the new full
  `data` array exactly.
- If `previousResultId` is stale/unknown (including after a `didOpen` reset),
  returns a full `{"resultId": ..., "data": [...]}` result. Successful full and
  delta responses update the per-document baseline; `range` does not.
- UTF-16 columns and syntax-error lexer behavior match `semanticTokens/full`.

### `textDocument/semanticTokens/range`

Params: `textDocument.uri` and `range {start, end}` (non-negative positions
with `start <= end`; malformed/reversed params return `-32602`). Requires the
same document/lexer behavior as `semanticTokens/full`: unknown documents or
lex failures return `null`, and syntax-error documents still return
lexer-derived tokens.

- Returns `{"data": [...]}` using the same delta-encoded 5-tuple stream,
  sorted and encoded from document origin `(0, 0)` as in `full`.
- Only tokens intersecting the requested range are emitted. Multiline tokens
  (block comments, multiline strings) are clipped to the range, including
  partial line segments at the range boundaries, using UTF-16 columns.
- A range covering the whole document reproduces the `full` `data` byte for
  byte. Range responses do not include a `resultId` and do not alter the delta
  baseline.

### `workspace/symbol`

Params: optional `query` string. Returns an array of `SymbolInformation`
objects (`name`, `kind`, `location {uri, range}`) for all top-level symbols
in the open/imported-file index whose names contain `query`
(case-insensitive; empty/absent query matches all). Results follow index
order: open documents in open order, then imported files in discovery order.
Malformed/missing query fields simply match all symbols.

## Cross-request parse and workspace-summary cache

The server keeps session-owned caches across requests (the stdio worker is
the only owner; background diagnostic snapshots run in their own temporary
session, and no cache state is global or shared between sessions):

- **Module parse cache** keyed by canonical path/URI + full SHA-256 of the
  document bytes. It retains parsed `LangModule` ASTs (with reference
  counts) for hover, definition, document/workspace symbols, completion,
  resolve, signature help, references/rename, semantic tokens, and workspace
  indexing. Cache hits avoid re-lexing/re-parsing the same path+content.
- **Workspace summary cache** keyed by canonical path + SHA-256 content hash.
  A summary stores whether parsing succeeded, item name/signature/spans/kinds,
  and import path segments. Workspace index requests reuse summaries and only
  resolve imports/re-copy symbols into the request index instead of parsing
  every imported file again. Open document text is always read from the
  current overlay; imported files are re-read from disk on each request and
  re-hashed, so disk edits/deletes/renames are observed on the next request.
- **Shared query/index graph**: the session owns a `Qe` engine whose summary
  query nodes use kind `1`, version `1`, a deterministic key derived from the
  canonical path, and an input version hashing path + source content SHA-256 +
  query version. The query body builds and hashes the workspace summary;
  repeated requests validate nodes as hits, and the output hash check ensures
  a summary payload is reused only when it matches the node's validated hash.
  When disk persistence is enabled the node metadata
  `(key, kind, version, hash, deps, inputs)` is stored in the content-addressed
  `Store` under `<cache dir>` (namespace `lsp-summary-v1`) with a checksummed
  `qe-graph-*.idx` index and lock file. A process restart loads and validates
  the graph; a persisted node hit can reuse the disk summary payload without
  running the query body. A missing summary payload forces recomputation even
  if the node metadata is valid; a payload whose summary hash disagrees with
  the node is removed, logged as stale, and recomputed. Corrupt graph indexes
  and corrupt/stale store records are counted, logged
  (`lang-lsp: cache: corrupt query graph ...` / `stale query graph entries`),
  dropped, recomputed, and rewritten by the next save. Saving merges validated
  existing entries with current nodes atomically so independent restarts do
  not lose unrelated entries; corrupted state can never be returned as a
  result. The same cache store also holds the shared `source-v1` source-file
  query graph (`docs/query-engine.md`): canonical path nodes keyed by a stat
  fingerprint and content-addressed source payloads, bound on the foreground
  worker and inherited by background diagnostic snapshots. Loader imports and
  workspace-index disk reads use this graph, so unchanged source bytes are
  served without re-reading disk across requests/processes; missing/evicted/
  corrupt payloads are invalidated, re-read, and repaired. Store budget is
  applied from `LANG_CACHE_MAX_BYTES`/`LANG_CACHE_MAX_GB`; disk `.summary`
  files are LRU-evicted under that budget while never deleting the file being
  written, and malformed budget values are logged deterministically to stderr.
- `textDocument/didOpen`, `didChange`, and `didClose` invalidate cached entries
  for that document path; content-hash lookup means an edited overlay can
  never match the previous revision. Imported-file overlays override disk
  through the loader/index overlay lookup, and closing an overlay reverts to
  the current disk bytes. Rename/delete leaves no stale symbol entries because
  index discovery only records files currently resolved/readable.
- **Disk persistence** is optional per workspace: `LANG_LSP_CACHE=DIR` chooses
  the directory, `LANG_LSP_CACHE=off` disables it, and otherwise a workspace
  root uses `<root>/.lang/lsp-cache`. One checksummed summary file per
  canonical path is written atomically (temp + `fsync` + `rename`) with magic
  `LSPIDX01`, schema version, path, SHA-256 content hash, symbols/imports, and
  a trailing SHA-256 over the payload. A file whose stored content hash does
  not match the current bytes is a normal stale-cache miss and is replaced on
  recomputation. A file with a bad magic/checksum/schema/truncation is treated
  as corrupt: the server logs a deterministic `lang-lsp: cache: corrupt summary
  ...; removing and recomputing` diagnostic to **stderr** (never protocol
  stdout), unlinks the corrupt file, recomputes the summary from source, and
  rewrites it. Disk read/create/write errors are likewise logged once to
  stderr (`lang-lsp: cache: ...`) and do not fail or corrupt protocol results;
  the in-memory cache still serves requests. Source files are never written.
- Cache sizes are bounded by LRU eviction (128 parsed modules, 512 summaries;
  entries referenced by an in-flight request are not evicted). The cache and
  query graph are pure optimizations: any cache miss/corruption yields the
  same deterministic protocol output as a cold server, and no unsolicited
  protocol messages are emitted.

## Concurrency and cancellation

- The framed stdio loop owns three threads: a reader that frames messages and
  classifies cancellations, a session worker that executes foreground messages
  in arrival order, and a background thread that computes diagnostics
  snapshots. All writes to `out_fd` happen on the worker, one framed message at
  a time, so JSON frames never interleave. `lang_lsp_handle_message` remains a
  synchronous single-message API with no worker/background threads.
- Foreground messages are processed in FIFO arrival order, preserving
  deterministic request/response ordering and document-state dependencies
  (`didOpen`/`didChange` before subsequent queries). The reader batches frames
  already available on the input without blocking, so request+cancel or
  `didChange`+interactive-request written together are scheduled atomically.
- `didOpen`/`didChange` mutate the document overlay on the worker and schedule
  a background diagnostics job with a snapshot of URI, text, version, and
  length. Diagnostics therefore never block an interactive request
  (hover/completion/semantic tokens/definition/references/etc.). Completed
  diagnostics are emitted from the worker only when no foreground message is
  pending, in snapshot submission order; foreground requests always take
  priority. A newer `didOpen`/`didChange` supersedes older pending diagnostics
  for the same URI, `didClose` cancels pending diagnostics for that URI before
  publishing the cleared notification, and `shutdown` cancels pending
  diagnostics. Diagnostic content is deterministic for each snapshot.
- `$/cancelRequest` is accepted as a notification with any/missing/malformed
  params and is silent (no response, no buffer/index/session mutation). Valid
  numeric/string `params.id` is matched against queued and in-flight requests:
  - a queued request is marked cancelled before dispatch and produces no
    response (and no trace/notification output);
  - an in-flight request observes an atomic cancellation flag at safe
    checkpoints (message dispatch boundaries, workspace-index file/symbol/
    import loops, semantic-token collection/encoding, reference occurrence
    scans, formatting boundaries, lexer token/UTF-8 loops, parser module/block
    item loops, and lint AST traversal/collection loops) and aborts; its
    response and any buffered output for that request are suppressed, and it
    does not commit semantic delta baseline state;
  - if the response was already committed before the cancellation is
    observed, the response is delivered and the cancellation is ignored;
  - cancellation never affects a later request that reuses the same id
    (completed/cancelled jobs are removed from the id registry).
  A cancellation sent as a request with an `id` receives method-not-found
  `-32601` and has no cancellation side effect.
- On reader EOF the worker drains queued foreground messages and pending
  diagnostic results before returning; on `exit` it stops after emitting the
  exit result and discards remaining background work. When idle, both worker
  and background threads block on condition variables and emit no unsolicited
  output (read-only idle behavior); open-document edits are never written to
  disk.
- Tracing supports the standard `off`/`messages`/`verbose` levels via the
  `initialize` `trace` parameter, `$/setTrace` (`params.value`), and
  `workspace/didChangeConfiguration` (`settings.lang.trace` or
  `settings.trace`). Invalid levels are ignored deterministically.
- While tracing is enabled, each incoming message emits a `$/logTrace`
  notification before its response/other notifications with
  `params.message = "lsp request <method>"` or
  `"lsp notification <method>"`; verbose mode adds `params.verbose` containing
  the compact deterministic serialized request params. Turning tracing off via
  `$/setTrace`/configuration logs that message at the previous level, then
  emits nothing further. Trace output contains no timestamps, paths, or random
  values. Malformed `$/setTrace`/configuration notifications are silent.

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
`tests/lsp/driver.c`, `src/lsp/*.c`, `src/store/sha256.c`, `src/frontend/*.c`,
`src/tools/fmt.c`, `src/tools/lint.c`, and `src/tools/fix.c` with strict flags:

```sh
python3 tests/lsp/test_lsp.py
LSP_SANITIZE=1 python3 tests/lsp/test_lsp.py   # ASan + UBSan
LSP_TSAN=1 TSAN_OPTIONS="halt_on_error=1 exitcode=66" \
  python3 tests/lsp/test_lsp.py                 # ThreadSanitizer
```

The script:

- compiles the harness with `-std=c11 -Isrc -D_POSIX_C_SOURCE=200809L
  -D_DEFAULT_SOURCE=1 -Wall -Wextra -Wpedantic -Wshadow -Wconversion
  -Wcast-qual -Wstrict-prototypes -Wmissing-prototypes -Wvla -Wformat=2
  -fno-common -Werror=implicit-function-declaration -Werror`;
- runs the built-in UTF-16 self tests and `lang_lsp_handle_message` checks
  (`lsp_test --utf16-test`);
- drives a framed session: `initialize`/`initialized` (asserts
  `documentFormattingProvider`, `referencesProvider`, `renameProvider`,
  `semanticTokensProvider` legend/full-delta/range, `completionProvider` resolve,
  `signatureHelpProvider`, and `codeActionProvider`), `didOpen` on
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
- context completion tests: prefix filtering (including UTF-16 after emoji),
  type-context filtering, `.` struct field/impl-method completion with resolve,
  `::` enum variant completion with prefix and resolve, import module-path
  completion from indexed files, cross-file field completion/resolve,
  malformed params (`-32602`), and unknown documents;
- reference and rename tests: declaration/call references honor
  `includeDeclaration`, deterministic order and repeatability, cross-file
  references/rename through an imported file, `prepareRename` ranges and
  null rejections, local parameter rename scope, and error `-32602` for
  invalid/reserved/conflicting/unsupported renames;
- semantic token tests: decode the legend-mapped delta stream, check sorted
  non-overlapping single-line UTF-16 ranges against source slices (including
  emoji comments), assert token categories (keyword, function, type, struct,
  enum, parameter, variable, property, enumMember, string, number, operator,
  comment), `didChange` updates, syntax-error lexing, determinism, resultId
  presence/equality, and unknown/missing-document handling; range tests verify
  full-document equivalence, line-subset equality, multiline-comment clipping,
  determinism, cancellation no-ops, no side effects, and malformed/unknown
  inputs; delta tests verify capability advertisement, resultId determinism,
  empty/known/stale deltas, edit application to full tokens after `didChange`
  (including emoji/UTF-16 and syntax-error documents), cross-document
  determinism, range non-interference, malformed params, and no side effects;
- signature-help tests: same-file call signatures, active-parameter tracking
  (including nested calls and zero-parameter functions), cross-file imported
  signatures, determinism, cancellation, and null/error cases;
- code-action tests: W0101 quickfix removal matches the fixer edit, W0105
  unused-import removal, W0106 redundant-cast suffix removal, and cross-module
  W0200 replacement quickfixes match `lang fix` edits, format
  document action matches `textDocument/formatting`, `context.only` kind
  filtering, range relevance, suppression, unknown/syntax-error documents,
  malformed params, no buffer/disk side effects, and cancellation;
- completion resolve tests: symbol documentation, existing-doc preservation,
  keyword/local unchanged passthrough, field/variant/method documentation,
  cross-file index resolution, determinism, read-only behavior, cancellation,
  and malformed params;
- async/cancellation tests: pipelined concurrent interactive requests produce
  deterministic FIFO responses matching sequential results; same-batch
  request+cancel suppresses output; in-flight cancellation of a long semantic
  tokens request is suppressed while a follow-up marker request succeeds;
  cancelled ids can be reused; cancellation plus shutdown exits cleanly;
  background diagnostics for a large `didChange` yields to an interactive
  hover; idle server emits nothing; workspace index resync picks up disk edits
  and respects open/closed overlays without touching disk; cross-module lint
  diagnostics honor imported overlays and revert to disk when an imported
  document closes;
- cancellation/tracing/config tests: valid/malformed silent cancellations with
  unchanged results, request-form cancellation `-32601`, `$/setTrace`
  messages/verbose/off transitions, `initialize.trace`, deterministic
  `$/logTrace` ordering/content, `workspace/didChangeConfiguration` with
  `settings.lang.trace`/`settings.trace`, invalid values ignored, and no trace
  output while off;
- cache tests: repeated cross-file definition/completion/references/symbol
  requests are deterministic cache hits with no unsolicited output; overlay
  edits and close invalidate local and imported summaries; disk edits,
  rename, and delete are observed on the next request with no stale symbols
  or definitions; cross-file diagnostics follow disk/overlay edits;
  `LANG_LSP_CACHE` disk summaries survive a process restart and corrupt
  summaries are logged loudly to stderr, removed, recomputed, and still return
  correct protocol results; the persisted query graph survives restarts and
  corrupt graph indexes or damaged store records are logged, dropped,
  recomputed, rewritten, and return deterministic results; repeated requests
  match cold output byte-for-byte; W0107 self-assignment quickfix is produced;
  tiny cache budgets evict old summaries while keeping results deterministic;
  the `--utf16-test` self test covers formatting cancellation checkpoints;
- checks `exit` without shutdown exits `1`, oversized `Content-Length` closes
  with nonzero status, and missing `Content-Length` closes with nonzero
  status.

Manual compile command:

```sh
cc -std=c11 -pthread -Isrc -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE=1 \
  -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wcast-qual \
  -Wstrict-prototypes -Wmissing-prototypes -Wvla -Wformat=2 -fno-common \
  -Werror=implicit-function-declaration -Werror -Wno-error=shadow \
  src/lsp/*.c src/store/sha256.c src/store/store.c src/query/qe.c \
  src/query/source_graph.c src/frontend/*.c src/tools/fmt.c src/tools/lint.c src/tools/fix.c \
  tests/lsp/driver.c -o /tmp/lsp_test
```

## Limitations

- Diagnostics come from the frontend loader/checker (merged program with all
  open documents as overlays) plus the semantic-aware lint pass
  (`W0101`-`W0106`, `W0200`); additional sema/ownership diagnostics other than
  the first frontend error are not published yet, and an error originating in
  a different imported file is not re-published with a remapped span under
  the root document. Lint loads imported modules through the shared loader
  with all open documents passed as in-memory overlays, so unsaved edits to
  imported files affect deprecation, import, and type analysis immediately
  (overlays override disk; closing a document reverts to disk). Background
  diagnostics snapshot every open document when scheduled, so stale overlays
  cannot leak into later snapshots.
- The workspace index scans open documents and their transitively imported
  `.lore` files (bounded depth/file count), following `import`/`use`
  declarations including aliases, wildcards, re-exports, and
  `self::`/`super::` relative prefixes. It reuses path+content-hash module
  summaries across requests (and persisted disk summaries when enabled),
  re-reads/hashes disk files each request, observes current overlays and
  disk edits/deletes/renames on the next request, and has cancellation
  checkpoints between files/imports/symbols. It still does not crawl the whole
  workspace or resolve package manifests.
- Hover/definition/document symbols require the document to parse cleanly
  with the current frontend; completion degrades to keyword/token items in
  general context on parse errors. Completion context is syntactic/AST-based:
  prefix matching is bytewise (case-sensitive); receiver type resolution uses
  lexical `name: Type` / `Type name =` declarations and the first matching
  struct/enum owner across the current file/workspace index, without full
  type-checked binding, generic substitution, trait-bound method sets, or
  precise nested lexical scopes. Type context is triggered by `:`, `->`, and
  type-alias `=` only; import completion lists indexed file basenames, not
  unindexed directories or package manifests.
- Formatting ignores editor `options` and only works on one whole document;
  range formatting, on-type formatting, and organizing imports are not
  implemented.
- References and rename match identifier occurrences within the resolved
  file set/scope by name; they do not perform full type-checked name binding,
  so shadowed/overloaded top-level names are reported as ambiguous and
  rejected rather than guessed. Rename does not rewrite disk files, import
  aliases, or files outside the open/imported workspace index.
- Semantic tokens are lexer/AST-declaration based: uses are classified by
  matching declaration names and local syntactic context (`.`/`::`, import
  paths, builtin types), not by the type checker. `semanticTokens/full`,
  `semanticTokens/full/delta`, and `semanticTokens/range` are implemented;
  the server keeps one cached baseline per document, emits at most one
  deterministic prefix/suffix delta edit, falls back to a full result for
  stale/unknown `previousResultId`, and does not send `semanticTokens/refresh`
  (capability includes `full: {"delta": true}`). Punctuation delimiters are
  omitted.
- Signature help covers resolved same-file or workspace-index top-level
  functions/externs only; method calls, generic type-argument resolution,
  overload disambiguation, and builtin function signatures return `null`.
- Code actions are intentionally conservative: structured lint fixes emitted
  by `src/tools/lint.c` (`W0101`/`W0102`/`W0104`/`W0105`/`W0107`/`W0200` as
  above)
  and whole-document formatting only. Unused-parameter removal and
  `unchecked` insertion actions are not offered because they are not
  mechanically safe; no unsafe guessed edits are produced.
- Completion is context-aware but not type-checked (see above);
  `completionItem/resolve` adds documentation for resolved top-level symbols
  and field/variant/method members using `data`, leaving keyword/local/module
  items unchanged.
- No document links or inlay hints yet.
- Cancellation checkpoints cover LSP-owned loops and message boundaries,
  workspace-index file/symbol/import scans, semantic-token loops, reference
  scans, formatting's token/item loops (`lang_fmt_source_cancellable`, polled
  in item construction, import organization, and token emission), the lexer
  (`lang_lex_buffer_cancellable`, UTF-8 validation and token loop), the parser
  (`lang_parse_source_cancellable`, module/block item loops), and lint
  (`lang_lint_findings_overlay_cancellable`, walk/collection loops).
  Type-checking (`lang_check_module`) and `sema` still run as one call, so
  cancelling in the middle of a very large single-file typecheck returns only
  after that call returns. Background diagnostics snapshot on a separate
  thread, inherit the job cancellation flag and shared source graph, and never
  delay interactive foreground requests; process exit joins a running snapshot
  before returning. The summary index uses a per-session persisted `Qe` graph
  plus the shared persisted source graph (foreground/background share the
  source graph and store; summary query bodies still run on the per-session
  single-worker engine), disk summary caches are LRU-evicted under
  `LANG_CACHE_MAX_BYTES`/`LANG_CACHE_MAX_GB`, and document revision
  generations suppress stale background diagnostics; a multi-workspace daemon
  protocol beyond the stdio server remains open.
- Tracing emits deterministic `$/logTrace` notifications only while enabled
  (`initialize.trace`, `$/setTrace`, `workspace/didChangeConfiguration`);
  there is no server-initiated `workspace/configuration` pull, `window/logMessage`
  channel, or timestamped logging. Protocol output is the only stdout traffic.
