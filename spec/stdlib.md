# 18 — Standard Library Layout and API Sketch

Normative keywords follow RFC 2119. The standard library is written in Lang
itself, documented with validated doc comments and executable doc examples,
and shipped precompiled/interface-hashed with the toolchain
(`plan/03-language.md` §6). This file fixes module layout, ownership/effect
conventions, and API sketches; exact signatures are added in lockstep with
grammar/spec/diagnostic/test features and capped by
`spec/budgets.toml` (`prelude_items = 44`, stdlib public-item caps).
Syntax shown here is intended API shape; until a feature is accepted it does
not add grammar productions.

Implementation status: the implemented in-language modules live in
`stdlib/*.lore` and are documented with exact signatures and limitations in
`docs/stdlib.md` (prelude, core, math, text, collections, format, hash,
encoding, crypto, blake3, compress, unicode, json, csv, toml, regex, io, os,
testing, proptest, verify, sync, tasks, time, net, http). This file remains the normative target
layout/API sketch; where a sketch exceeds the current modules, the gap is
called out at the relevant section and in `docs/stdlib.md`.

## §18.1 Principles and conventions

- No hidden allocation, no ambient global mutable state, no network at
  import/init time; capabilities (fs, clock, net, random) are explicit
  `needs { ... }` effects and replaceable via `provide` in tests
  (`§06.13`, `plan/03-language.md` §1).
- Ownership is explicit in signatures: read borrow by default (`x: T`),
  `mut x: T` for mutation, `move x: T` for transfer. Views (`view T`,
  `view mut T`) are non-owning and origin-tracked (`07-memory.md` §07.3);
  owned buffers are `buf[T]`/`Vec[T]`/`str`.
- Errors are values (`Result[T, E]`, `Option[T]`); APIs document error
  types/sets and never trap for recoverable conditions (`§04.9`). Allocation
  failures/precondition violations use defined policies (`§08.3`).
- Containers support explicit arenas/allocators where performance-sensitive
  (`core::Arena`, `Vec::with_allocator`-style planned) and avoid hidden RC;
  iteration is static/zero-cost (`§05.6`, `§06.8`) with no trait objects.
- Naming: modules snake_case, types PascalCase, functions snake_case,
  constants UPPER_SNAKE; all public items documented and covered by doc
  examples. `unchecked` in stdlib requires a tested invariant and appears in
  the audit report (`§13.6`).
- Avoid encoding concrete widths or fixed arities in new public names when a
  monomorphized generic, tuple, array, slice-view, or `Option[T]` signature
  expresses the contract. Existing width/arity-suffixed APIs are reduced
  additively: canonical generic/slice alternatives land first, old wrappers
  remain accepted and are marked `@deprecated(REPLACEMENT)` when the
  replacement keeps the call shape (with `lang fix --rule migration`), or
  plain `@deprecated` with a documented call-shape migration otherwise.
  Compatibility policy: no silent breaking removal; wrappers stay through the
  deprecation cycle (`spec/stability.toml`). Remaining suffixed APIs are
  enumerated with justifications by `scripts/stdlib-api-inventory.py` and the
  generated table in `docs/stdlib.md`.

## §18.2 `prelude` (≤ 44 items)

- Auto-imported into every module at lowest precedence (`§14.3`); contains:
  `Option[T]` (`Some`, `None`), `Result[T, E]` (`Ok`, `Err`), core marker
  traits (`Copy`, `Eq`, `Ord`, `Send`, `Share`), minimal error/format traits
  needed by `?`/`From`, and small helpers for option/result combinators that
  do not require collections.
- Prelude items are the only names available without an import; no I/O,
  collections, or formatting implementation lives in prelude. Adding items
  needs budget/design review (`plan/03-language.md` §8); task #83 reviewed and
  raised `prelude_items` from 30 to 44 for the generic `Option`/`Result`
  callback combinators. Generic `Option[T]`/`Result[T,E]` work through
  monomorphization and `?`/`??`, with predicate-free extraction helpers and
  non-capturing callback combinators (`option_map`/`option_and_then`/
  `option_or_else`/`option_filter`/`option_flatten`/`option_ok_or_else`,
  `result_map`/`result_map_err`/`result_and_then`/`result_or_else`/
  `result_map_or`/`result_unwrap_or_else`/`result_unwrap_err_or_else`) that
  take `move` receivers/fallbacks and support scalar/`str` and owning
  aggregate callbacks; concrete `OptionI32`/`ResultI32` shims are retained for
  existing callers and remain a tracked cleanup item (`task.md` #30).

## §18.3 `core` (memory, allocation, arenas, regions)

- `core::mem`: size/align queries (const where possible), `swap`, `replace`,
  `take`, zeroed/default initialization bounds, `copy`/`copy_nonoverlapping`
  unchecked primitives (with requires/invariants).
- `core::alloc`: allocator trait/interface (static dispatch), global
  allocator configuration for hosted programs, `AllocError`, explicit
  allocation APIs used by `Vec`/`buf`; no implicit allocator calls in language
  operations (`§07.8`).
- `core::arena` / `core::region`: lexical arena/region allocators with
  `alloc`/`reset`/`drop` and origin-tracked views (`§07.6`); deterministic
  bulk free; used by parsers/builders for low peak memory.
- `core::ptr` (unchecked primitives only): raw pointer type(s), null-checked
  constructors, offset/read/write within `unchecked` (`ffi.md` §11.3);
  safe wrappers expose checked/slice-based APIs.
- `core::ops`: arithmetic/marker traits (no operator overloading in the
  language; traits exist for generic numeric bounds like `Add`, `Ord`).

## §18.4 `io`, `fs`, `os`, `time`

- `io`: `Read`/`Write`-style static traits (`read(mut self, view mut [u8]) ->
  Result[usize, IoError]`), buffered readers/writers, `Cursor` over
  buffers/views, standard streams via capabilities; errors are values
  (`IoError` with kind/path context, no hidden allocation in byte loops).
- `fs`: file/dir handles as linear resources (`Fd`-like, `File`,
  directory iteration, metadata, open/create/read/write/append/rename/remove)
  with explicit `needs { Fs }`; paths as `str`/`Path` with checked UTF-8
  boundary helpers; RAII-style `drop` closes handles deterministically
  (`§07.5`), and `defer` closes on error paths.
- `os`: process args/env (`Args`/`Env` explicit capability), exit status
  helpers, process spawn with explicit ownership/IO handles (no shell
  interpolation in safe APIs), cwd/chdir, file exists/read/write/append/copy/
  size/remove/rename, directory mkdir/rmdir/exists, remove_path, and
  wall-clock epoch builtins are implemented in `stdlib/os.lore` through
  capability-gated runtime builtins. Raw close-on-exec file descriptors
  (`Fd`, `fd_open*`/`fd_read`/`fd_write*`/`fd_seek_*`/`fd_close`),
  `stat`/`lstat`/`fd_stat` metadata, chmod/truncate, symlink/readlink,
  directory listing/recursive `remove_tree`, close-on-exec pipes, and
  process I/O redirection/cwd/environment overrides (`spawn_ex`,
  `spawn_io`, `spawn_in`, `spawn_with_env`, `process_run_ex`,
  `EnvOverrides`) are implemented across VM and freestanding x86-64/AArch64
  runtimes. `spawn(program, args)` returns a child pid or negative errno (exec
  failures reported through a close-on-exec pipe), `wait(pid)` returns exit
  code / 128+signal / negative errno, and `process_run` combines them.
  Numeric IPv4 TCP/UDP sockets live in `stdlib/net.lore` (`socket`, `bind`,
  `listen`, `accept`, `connect`, `send`/`send_all`, `recv`, `send_to`,
  `recv_from`, explicit `close`, bounded timeouts/sizes, `SO_REUSEADDR` +
  close-on-exec); numeric IPv6 and dual-stack AF_INET6 (`IPV6_V6ONLY=0`)
  sockets add `parse_ipv6`/`format_ipv6`, `Ipv6Addr`/`Ipv6`,
  `socket_v6`/`bind_v6`/`connect_v6`/`send_to_v6`/`recv_from_v6` sharing
  listen/accept/send/recv/close/local_port, with IPv4-mapped peers; numeric
  IPv6 zone IDs fail loudly as unsupported. AF_UNIX stream/dgram sockets add
  `socket_unix`/`bind_unix`/`connect_unix`/`unix_unlink` over shared
  listen/accept/send/recv/close with 1..107-byte validated filesystem paths,
  no embedded NUL/abstract namespace, and explicit caller path cleanup.
  Bounded deterministic DNS resolution adds strict `parse_resolv_conf`/
  `load_resolv_conf`, `DnsConfig` builders, optional validated hosts-file mode,
  deterministic `dns_build_query`/`dns_parse_response` with backward-only
  compression pointers/depth/message/record limits, search domains, bounded
  timeouts/attempts, UDP-to-TCP truncation fallback, explicit
  NXDOMAIN/SERVFAIL/REFUSED/truncated/protocol/no-data/limit statuses, and
  `resolve_ipv4`/`resolve_ipv6` (numeric literals still handled directly).
  A bounded HTTP/1.1
  client over numeric IPv4 sockets lives in `stdlib/http.lore` (URL parser,
  GET/HEAD/POST request builder, Content-Length/chunked/close-delimited
  response parser, deterministic timeouts/errors, explicit close, no
  implicit redirects, opt-in bounded redirect policy with same-host/prefix/
  scheme safety, opt-in bounded gzip/deflate decoding, explicit cookie jar
  with domain/path/expiry/secure rules, explicit numeric-IPv4 HTTP proxy, and
  a bounded `multipart/form-data` parser; HTTPS/TLS/DNS fail loudly) and
  bounded HTTP/1.1 server primitives (`parse_request`, `ServerRequest`,
  `ServerResponse`, `build_response`, numeric-IPv4 `listen`,
  `serve_connection`, bounded `serve` with explicit socket ownership/close,
  explicit `needs { net::Net }` capability on socket/HTTP network entry
  points, opt-in persistent keep-alive and bounded `client_pipeline`, Range/
  conditional/206/304 helpers, explicit Basic auth, deterministic Date/Server
  header builder, and bounded worker-pool `serve_concurrent` with explicit
  atomic shutdown/cancellation); fd passing, signals, TLS/HTTPS, WebSockets,
  async event-loop I/O, and platform-conditional modules remain planned.
  Descriptor
  ownership is explicit (`fd_close`; no implicit drop) because close errors
  cannot propagate from Lore drop bodies.
- `time`: `Instant`/`Duration` monotonic clock, wall `DateTime`/calendar
  helpers in `time` with explicit `needs { Clock }`; timers/sleep integrate
  with structured concurrency (`concurrency.md` §10.6) and can be provided
  deterministically in tests (`provide`). Implemented: proleptic Gregorian
  validation/conversions, strict `YYYY-MM-DD` and `YYYY-MM-DDTHH:MM:SSZ`
  parsing, UTC and fixed-offset formatting, wall-clock (`CLOCK_REALTIME`) and
  monotonic clock/sleep wrappers in `stdlib/time.lore`; named timezone/DST
  conversion and calendar-month/duration arithmetic remain planned.

## §18.5 `math`

- Integer checked/saturating/wrapping/overflowing operation families
  (safe checked default is language-level `+`; explicit helpers exist for
  intentional wrapping with documented semantics and tests), min/max/abs
  checked edge cases, gcd/lcm, bit operations (`leading_zeros`, rotates with
  shift-amount rules `§04.3`).
- Float helpers: sqrt/abs/floor/ceil/round/trig/exp/log/pow with documented
  IEEE edge behavior; constants (`PI`, etc.); no implicit fast-math. Numeric
  parsing/formatting lives in `text`/`json` with explicit error types.
- Random: `math::rng` deterministic generator types (`needs { Random }` for
  OS seeding; seeded PRNGs are values for reproducible tests/property tests).
- Fixed-point/decimal/big-int are not initially included; documented as
  future stdlib modules if needed.
- Implemented canonical helpers use monomorphization (`core::min/max/abs/
  clamp/sign/copy_value/swap_pair`, `math::gcd/lcm/pow`); width-suffixed
  wrappers (`min_i32`, `gcd_i64`, `pow_u64`, ...) remain `@deprecated` with
  mechanical migration. Width-specific `isqrt_*`, overflow-safe `*_u64`
  modular kernels, and `f64_*` helpers remain explicitly typed (see the API
  inventory).

## §18.6 `text` (UTF-8, formatting, parsing helpers)

- `text`: UTF-8 validation/decoding over `str`/`view [u8]` with error
  positions, char/codepoint iteration, grapheme/word helpers (Unicode data
  version pinned), case/trim/search/replace/case conversions with explicit
  allocation or view results.
- `text::format`: compile-time-checked format strings/formatting trait
  (static dispatch); formatting writes into caller-provided buffer/writer or
  returns an owned `str`; no hidden allocation in write-to-buffer APIs.
- Parsing: integer/float/bool/path/escaped-string parsers returning
  `Result` with precise offsets; no locale-dependent parsing (locale only in
  explicit localized APIs if added).
- `buf`/string builder (`collections::StringBuilder`) shares APIs with
  `text`; UTF-8 small-string layout is `str` runtime property (`§03.1`).
- Implemented formatting/CSV/JSON/TOML builders use slice-view alternatives
  where arity was encoded in names (`format::concat_slice`,
  `csv::format_row`, `json::array_values`/`object_entries`,
  `toml::inline_table_entries`); fixed-arity wrappers (`concat3`,
  `format_row1`–`3`, `array1`–`3`, `object1`–`2`, `inline_table1`–`2`) remain
  deprecated compatibility wrappers with documented migration.

## §18.7 `collections`

- `Vec[T]` (owned growable array, `buf[T]` alias/underlying buffer), `Map[K,
  V]`, `Set[K]`, `Deque[T]`, `Arena[T]` (typed arena handles/indexes),
  `StringBuilder`. Ownership/moves are explicit; iteration (`iter`,
  `iter_mut`, `into_iter`) is statically dispatched and deterministic;
  capacity/reserve/shrink APIs expose allocation behavior (`§07.8`).
- `Vec` operations include push/pop/insert/remove/get (checked `Option`),
  slice views (`view [T]`, `view mut [T]`), sort (deterministic; requires
  `Ord`/comparator static), binary search, drain/retain/truncate/resize,
  extend from iterables, and `with_capacity`/arena variants.
- `Map`/`Set` use deterministic hashing (documented hash function; default
  map iteration order deterministic or explicitly ordered `BTreeMap` variant)
  to avoid nondeterministic output; `Map[K,V]` requires `Eq + Hash` static
  bounds from stdlib traits. `collections::BTreeMap/BTreeSet` provide ordered
  maps/sets for deterministic sorted iteration.
- No hidden clones when moving elements; `drain`/`take` yield moved values;
  view-returning accessors tie origins to the container (`§07.3`).

Implementation status: `stdlib/collections.lore` provides fixed-capacity
monomorphic `VecI32`/`VecI64`/`VecU32`/`MapI32`/`SetI32`/`MapString` plus
`Box`-backed growable `HeapVecI32`/`HeapListI32`/`HeapMapI32`/`HeapSetI32`/
`ArenaI32` and generic monomorphized `HeapVec[T]`/`HeapMap[K,V]`/`HeapSet[T]`/
`Arena[T]` with explicit `view`/`view mut` borrowing, deterministic
insertion-order maps/sets, fixed-array/slice-view interop helpers, and
`*_free`/clear/reset cleanup. Hashed generic `HashMap[K,V]`/`HashSet[T]`
implement deterministic open addressing (linear probing over a lazy four-level
radix directory, 50% load factor, growth/shrink rehash and tombstone cleanup,
explicit `free`/`clear`, deterministic insertion-order iteration) with static
`HashKey` trait bounds implemented for `i32`/`i64`/`u32`/`u64`/`str` and
fail-loud `E0200` for unsupported key types; maximum slot capacity is
1,048,576. Generic named views (`view HeapVec[T]`) parse and typecheck; the
generic heap/hashed APIs are canonical, while monomorphic fixed/heap wrappers
and linear-equality `HeapMap`/`HeapSet` remain accepted compatibility surfaces
with inventory justification pending caller migration. Remaining gaps: no
`Deque`/`BTreeMap`/`BTreeSet`/`StringBuilder` types exist, unsupported
`HashKey` scalar types and user-supplied hash/equality callbacks are not
implemented, arena-returned borrowed views and owning unsized `Vec[T]`/
`buf[T]` types remain unimplemented, and container
iteration/combinator helpers (`map`/`filter`/`fold`) remain unimplemented
(Option/Result callback combinators exist).

## §18.8 `json`, `compress`, `regex`, `csv`, `toml`

- `json`: bounded `JsonTree` value model (null/bool/number/string/array/
  object) with deterministic `parse` errors (code and byte offset),
  duplicate-key rejection, node/depth/input limits, builders (including
  slice-view `array_values`/`object_entries`, which supersede deprecated
  `array1`–`3`/`object1`–`2`), document-order traversal/lookup and
  compact/pretty AST serialization; numbers preserve their exact validated
  token spelling and string decoding reuses the shared
  escape/surrogate decoder. Chunked streaming parser state machine
  (`JsonStreamParser`/`stream_update`/`stream_finish`) processes arbitrary
  caller slices without a whole-document buffer/input-length cap (i64 offsets)
  while still producing the bounded 256-node/32-level tree; checked typed
  extraction helpers return explicit status codes for objects/arrays/strings/
  i64/u64/bools/null. An event-based chunked writer (`JsonWriter`) emits
  compact/pretty chunks with fixed-depth state, sticky deterministic errors,
  output offsets and optional explicit capture. A bounded-but-growable
  Box-backed `JsonDom` provides explicit allocation/`dom_free` cleanup,
  strict 512-node/64-level/262144-input/131072-string/262144-text limits,
  in-place array/object builders, checked Result accessors and extraction,
  strict decoded UTF-8 (`JSON_ERR_UTF8`) plus size (`JSON_ERR_SIZE`) errors,
  deterministic `dom_equal`/serialization, and a chunked streaming parser
  (`JsonDomStreamParser`) with ownership transfer via `dom_stream_take`.
  `tree_to_writer`/`dom_to_writer` provide canonical tree/DOM-to-writer
  emission (DOM depth beyond the writer's fixed 32 levels fails
  `JSON_ERR_DEPTH`). Legacy fixed-tree builder callbacks, reflection-generated
  typed mappers, f64/arbitrary-precision extraction and truly unbounded ASTs
  (without strict caps) remain future contract work.
- `compress`: `deflate`/`gzip`/`zstd` encode/decode over readers/writers/
  buffers with explicit allocation and error codes (corrupt stream/truncated
  input), checked against reference vectors; performance benchmarks
  (`plan/07-benchmarks.md`).
- `regex`: compiled pattern handle (linear resource/owned value with explicit
  drop) using a bounded engine (documented grammar/flags and bounded
  backtracking resources), captures returned as views/ranges into input or
  owned strings, explicit compile errors with pattern offsets. Implemented
  bounded grammar includes named captures and named backreferences,
  positive/negative lookahead and bounded-window lookbehind (64-byte window)
  with bounded nesting/shared step budget, legacy ASCII `\p{...}` classes, a
  documented deterministic Unicode 16 category/script subset spanning BMP and
  supplementary planes with `\u`/`\U` escapes, simple `(?i)` case folding
  plus multi-code-point folding expansions on literals/backreferences, and
  structural fail-loud program and step/backtrack/undo/depth validation;
  conditionals, expansions inside single-code-point class atoms, full UCD
  property/script coverage, and linear-time/non-backtracking guarantees remain
  future work. Regex syntax/feature set pinned and documented in
  `docs/stdlib.md`.
- `csv`: streaming reader/writer over `Read`/`Write` or buffers, RFC 4180
  compatible with documented quoting/error rules, field views valid until
  next row (documented) or owned copies; error offsets; no hidden full-file
  load for streaming APIs. Implemented: streaming reader cursor and chunked
  streaming writer with configurable delimiter/quote/CRLF and fail-closed
  configuration errors; configured reader (`CsvConfig`) with delimiter, quote,
  escape byte/doubled-quote policy, LF/CRLF/any newline policy, optional header
  skipping/access, strict malformed-quoting detection with deterministic
  codes and exact byte/1-based line-column offsets, configurable field
  extraction, whole-input `csv_validate`, and `Read`-trait loader via
  `read_all()`. Added resumable incremental chunk-feed reader
  (`CsvFeedReader`/`csv_feed_new`/`csv_feed_update`/`csv_feed_next`/
  `csv_feed_finish` with pending quote/escape/CRLF lookahead and
  `CSV_ERR_STATE`) and writer quoting/escape policy
  (`csv_writer_configured_policy` with escape byte, doubled-quote toggle and
  `quote_all`). Remaining: multi-byte delimiters and trait-based streaming
  writers/readers.
- `toml`: parser/serializer for manifests and general config with schema
  helpers, strict/typed errors with line/column spans; fixed 128-node/32-level
  `TomlTree`, bounded growable Box-backed `TomlDom` (configurable limits,
  explicit free, streaming parser, canonical serialization, in-place
  table/array builders), recursive `**` schema paths, offset-aware datetime
  range comparison and normalized local date-time/local-time ranges; used by
  `lang pkg` manifest parsing (same limits/parser discipline, `packages.md`
  §15).

Implementation status: `stdlib/io.lore` provides static `Read`/`Write` traits
with associated next-state types, in-memory `StringReader`/`StringWriter`
cursors/writers, buffered file `BufferedReader`/`BufferedWriter`, standard
stream descriptor wrappers (`stdin_fd`/`stdout_fd`/`stderr_fd`,
`stdin_read`, `stdout_write_all`, `stderr_write_all`), raw descriptor stream
helpers (`stream_read`/`stream_write`/`stream_seek_*`/`stream_close`), and
`std::os`-backed file read/write/append/copy plus process spawn/wait, raw
descriptor open/seek/close, pipes, metadata/permissions/symlink/recursive
removal, and process I/O redirection/cwd/environment overrides; numeric IPv4
and dual-stack IPv6 TCP/UDP sockets, AF_UNIX stream/dgram sockets, and bounded
deterministic DNS resolution live in `std::net` (`stdlib/net.lore`, with
`pub service Net {}` and `needs { Net }` socket operations); the bounded
HTTP/1.1 client/server live in `std::http` (`stdlib/http.lore`), while
TLS/HTTPS, IPv6 zone IDs, fd passing, signals, and unbounded `file_read` beyond
the 64 KiB whole-file cap remain planned. Other status: the current pure-Lang subset in `docs/stdlib.md`
provides a bounded JSON AST (`parse`, builders, traversal/lookup,
`write_compact`/`write_pretty`, deterministic limits/errors/duplicate-key
rejection), a chunked streaming parser state machine (`JsonStreamParser` with
i64 offsets and no whole-document input buffer/length cap while producing the
same bounded tree), and checked typed extraction helpers with explicit status
codes, plus legacy validation/scanning/string-token decoding/compact and
pretty serialization, CSV records with multiline quoted fields
and a configurable streaming reader cursor with strict malformed-quoting
offsets, a TOML validator/lookup/serializer with
multiline basic/literal strings with escapes/line folding, decimal and
`0x`/`0o`/`0b` integers with overflow/digit errors, floats, date-times, inline
tables, multiline arrays, dotted keys, arrays of tables, inline-table/array
descent and indexed nested arrays-of-tables lookup paths, typed field values,
single-field schema kind checks and deterministic duplicate/error offsets, a
bounded generic TOML AST (`parse_tree` with typed node accessors and
deterministic `write_tree`/`write_canonical`, sharing `parse_status`'s
validation core), an incremental chunked TOML parser (`TomlStreamParser` with
bounded 4096-byte pending statements, global offsets, sticky diagnostics and
`PARSE_ERR_LIMIT`), a bounded growable Box-backed `TomlDom` (hard maxima 1024
nodes/64 levels/262144 input/131072 string/262144 text with configurable
`TomlDomLimits`, `dom_parse`/`dom_parse_limited`, explicit `dom_free`,
deterministic `PARSE_ERR_CAPACITY`/`PARSE_ERR_DEPTH`/`PARSE_ERR_SIZE`/
`PARSE_ERR_INPUT_LIMIT`/`PARSE_ERR_LIMITS`, checked accessors,
`dom_write_canonical`, in-place `dom_new_table`/`dom_table_put_*`/
`dom_array_append_*` builders with the same limit/duplicate/kind checks, and
streaming `TomlDomStreamParser` with `dom_stream_take`/`dom_stream_free`), and
declarative multi-rule schema validation
(`validate_schema`/`validate_schema_with_policy` over nested tables, `[]`
array-of-table fan-out, `*` dynamic-key fan-out and recursive `**` paths with
required/kind, integer/float/local-date/normalized local-datetime/local-time/
offset-datetime ranges, date kinds, string enums, map entry/key constraints,
string/array length bounds, bounded regex string constraints, quoted-key
paths, closed-schema/duplicate policies and `schema_merge`), plus validated canonical
serialization (`serialize_validated`), an event-based chunked JSON
writer (`JsonWriter`), a chunked CSV writer (`CsvWriter`) with configurable
delimiter/quote/CRLF and policy escape/doubled-quote/quote-all control, a
configured CSV reader (`CsvConfig`/`csv_validate`) with
escape/doubling/newline/header policy and strict error offsets, a resumable
incremental CSV chunk-feed reader (`CsvFeedReader`), and a bounded byte
regex engine with compiled programs, capturing/non-capturing/named
groups, nested alternation, greedy/lazy and bounded repeats, anchors, ASCII
word boundaries/shorthands, legacy ASCII `\p{...}` plus documented Unicode 16
category/script properties spanning BMP and supplementary practical scripts,
`\u`/`\U` escapes, simple `(?i)` case folding plus folding expansions on
literals/backreferences, numbered/named backreferences, positive/negative
lookahead and bounded-window lookbehind, structural compiled-program
validation, strict fail-loud step/backtrack/undo/depth limits, explicit
compile/runtime error codes with pattern offsets, and multi-group/named match
spans. JSON additionally provides a bounded growable Box-backed DOM (`JsonDom`,
explicit `dom_free`, checked accessors, streaming DOM parser, canonical
serialization, equality and `tree_to_writer`/`dom_to_writer` emission). Full
writers/readers over traits, TOML streaming writers/callback loaders, truly
unbounded JSON/TOML ASTs, DOM callbacks/reflection mapping, full UCD
property/script coverage, folding expansions inside class atoms, conditionals
and linear-time regex guarantees remain planned. Compression
provides pure-Lang RFC 1951 stored/fixed/dynamic-Huffman DEFLATE decode and
encode, deterministic entropy-optimal length-limited package-merge dynamic
Huffman code lengths with canonical codes and code-length RLE, adaptive
stored/fixed/dynamic block selection, RFC 1950 zlib with Adler-32 and preset
dictionaries, RFC 1952 single/concatenated gzip with CRC-32/ISIZE, explicit
status codes, online chunked zlib/gzip output states (non-final block per
update, exposed output prefix, deterministic per chunk sequence), true
per-chunk streaming zlib/gzip decoders (retained bit/Huffman/history/member
state with exposed decoded output prefixes, explicit error statuses, and
per-member gzip checks), and a bounded RFC 8878 zstd codec: decoder for
concatenated zstd frames and skippable frames with per-frame state/checksum
validation, raw/RLE and compressed blocks (Huffman and treeless literals, FSE
sequence tables with predefined/RLE/compressed/repeat modes, repeat offsets,
sequence execution and XXH64 content checksums), bounded raw-content
dictionary history (`zstd_compress_dict`/`zstd_decompress_dict` with size,
dictionary-id and checksum errors), plus a deterministic compressed-block
encoder (bounded-window LZ77 sequences, repeat-offset codes, predefined FSE
tables, Raw/RLE/Huffman literals, block splitting and XXH64 content checksum),
and streaming zstd encoder/decoder states (`ZstdEncoder` with rolling 64 KiB
history/8192-byte blocks and `ZstdDecoder` with incremental frame/block
header, block, checksum and concatenation handling across arbitrary chunks).
Nonzero dictionary ids, oversized raw-content dictionaries, malformed
compressed data and invalid framing fail closed with explicit status codes
(`COMPRESS_ERR_DICTIONARY`, `COMPRESS_ERR_UNSUPPORTED`,
`COMPRESS_ERR_CHECKSUM`, `COMPRESS_ERR_MALFORMED`, `COMPRESS_ERR_TRUNCATED`,
`COMPRESS_ERR_TRAILING`). Formatted/trained zstd dictionary tables/ids,
treeless-literal encoder emission, and performance benchmarks remain planned.

## §18.9 `hash`

- `hash`: BLAKE3 and SHA-256 (initial), incremental `Hasher` state objects
  with update/finalize (explicit value moves, deterministic, no hidden
  allocation in fixed-size state), hex/base64 helpers in `text` or `space`
  module; constant-time comparison helpers for MAC/digest checks where added.
- Hashing for `Map`/`Set` uses stdlib `Hash` trait with documented default
  (e.g. SipHash/FxHash documented; randomized seeding only via explicit
  `needs { Random }` and never silently changing test determinism).
- Crypto primitives added only with audited implementation/tests and
  published known-answer test vectors; no custom crypto in safe code.
- Implementation status: pure-Lang SHA-256/HMAC-SHA256 and BLAKE3 hash,
  keyed and derive-key modes exist with incremental state, bounded 256-chunk
  tree, an unbounded Box-backed BLAKE3 streaming tree stack, XOF/extended
  output at arbitrary offsets/lengths, recursive full-tree one-shot helpers
  for arbitrary input lengths, constant-time compare helpers
  (`hash::constant_time_eq`) and incremental/one-shot verify helpers with
  official test vectors; digest computation is not timing-hardened, and
  generic `Hasher` traits remain planned.

## §18.10 `sync` and `tasks`

- `sync`: `Mutex[T]`/`MutexGuard[T]`, `RwLock[T]`, `atomic[T]` with explicit
  `Ordering`, `chan[T]` bounded channels, `Once`/wait-group primitives for
  one-time init and structured joins (linear/structured per
  `concurrency.md` §10.7–10.9). All generic over `Send`/`Share` bounds.
- Implemented core surface (compiler built-ins plus thin `stdlib/sync.lore`
  and `stdlib/tasks.lore` wrappers): `chan[T]`/`mutex[T]`/`rwlock[T]`/`atomic[T]`/
  `Task[T]`/`Timer` types and the `chan_*`, `mutex_*`, `rwlock_*`, `atomic_*`,
  `spawn` (including `spawn f(...) after delay_ns`), `timer f(...)`, `timer_arm`,
  `timer_cancel`, `timer_destroy`, `timer_join`, `timer_join_timeout`,
  `join`, `join_timeout`, `cancel`, `task_*`,
  `sleep_ns`, `monotonic_ns` built-ins documented in `concurrency.md` §10.0,
  including embedded scalar payload `mutex_get`/`mutex_set`/`rwlock_get`/
  `rwlock_set` with `new(init)`, and linear local guard built-ins
  `mutex_guard_lock`/`mutex_guard_get`/`mutex_guard_set`/`mutex_guard_unlock`,
  `rwlock_read_guard`/`rwlock_write_guard`/`rwlock_guard_get`/
  `rwlock_guard_set`/`rwlock_guard_unlock` with `MutexGuard[T]`/`RwLockGuard[T]`
  (scope drop-unlock, local-only no copy/escape/forget). `stdlib/sync.lore`
  provides ordering constants, channel/mutex/rwlock/atomic wrappers,
  `LockI32`/`LockI64` payload results, and `mutex_*_get`/`set`/`new_init` and
  `rwlock_*_get`/`set`/`new_init` helpers; `stdlib/tasks.lore` provides timer
  millisecond/microsecond arming, cancel-then-destroy, join/wait and
  timed-wait helpers. These monomorphic wrappers stay over the generic
  compiler builtins and are justified in the API inventory. Scope-owned
  timers are joined and reclaimed at scope
  exit (see `concurrency.md` §10.0/§10.6). Remaining `sync`/`tasks` surface
  (`race`/`parallel`, `timeout(d, fut)`, closure callbacks) is follow-up
  work.
- `tasks`: `scope`, `async`/spawn handles `Task[T]`, combinators `race`,
  `parallel`, `timeout`, timers/sleep with `needs { Clock }`, cancellation
  tokens/checks, task-local-free structured APIs. All tasks join/cancel at
  scope exit; no detached tasks in initial stdlib (`concurrency.md` §10.1).
- `sync`/`tasks` APIs are thin, documented wrappers over runtime primitives
  (`runtime.md` §12.4); semantics identical across VM/native; TSan tests
  mandatory (`concurrency.md` §10.13).

## §18.11 `testing` and `verify`

- `testing` / `proptest`: `stdlib/testing.lore` provides assertion helpers
  over the `assert` builtin with deterministic expected/actual/diff lines for
  integer/unsigned/small-int/usize/isize/bool/string/bytes/f64 values and
  `assert_close_f64` tolerance checks; failures abort through `assert` and
  preserve source spans in VM traces and `lang test` JSON receipts.
  `stdlib/proptest.lore` provides deterministic SplitMix64 generators
  (including full-width `i64`/`u64` ranges and unit `f64`), bounded `Strategy`
  descriptors with stable kind/descriptor encoders and typed generators,
  bounded `Exhaustive` enumerators for bool/byte/range/option/`"abc"`-string
  domains, the state-machine `ShrinkRun` automatic shrinker with deterministic
  traces plus bool/byte/string/option shrink helpers, structured
  `FailureReport` values carrying seed/sample-index/path/value/shrink trace,
  seed `PropReceipt` summaries, and a `PropStats` accumulator. Function-value
  predicates/closures are not part of the language yet, so callers drive
  sample/shrink loops explicitly; parameterized closure-taking test harnesses,
  finite-state model checking, and benchmark helpers remain planned. No
  property API uses hidden randomness or time.
- `verify`: `stdlib/verify.lore` implements reusable runtime contract/
  refinement/invariant checks returning structured `VerifyResult` values with
  stable `VerifyError` tags and numeric codes (`0..9`), first offending index,
  left/right operands, and fixed detail strings. Implemented checks cover
  `in_range_*` predicates, `check_contract`, `check_implies`,
  `check_refines_i32/i64`, `check_range_i32/i64`, slice-view bounds/monotonic/
  sorted/unique/linear checks over `view [i32]`/`view [i64]` with explicit
  count, and fixed-capacity `VecI32`/`VecI64`/`VecU32`/`MapI32`/`MapString`
  structural invariants. These are deterministic runtime helpers usable in
  tests/drivers/contract checks; a finite model-checking library (bounded/
  exhaustive state-space exploration with counterexample traces), solver-backed
  integration with `lang verify` obligations (`contracts.md` §13), and formal
  assumptions/proofs remain planned and are not claimed.
- Test-only visibility/provide helpers documented with modules/tests phases;
  no test framework code may require network or nondeterministic scheduling.

## §18.12 Optional and deferred modules

- `net`: numeric IPv4 and dual-stack AF_INET6 TCP/UDP socket primitives,
  AF_UNIX stream/dgram sockets (`socket_unix`/`bind_unix`/`connect_unix`/
  `unix_unlink` with 1..107-byte path validation and explicit cleanup), and
  bounded deterministic DNS resolution (strict `parse_resolv_conf`/
  `load_resolv_conf`, optional hosts-file mode, deterministic query builder/
  parser with compression-pointer/depth/message/record limits, search
  domains, bounded timeouts/attempts, UDP-to-TCP truncation fallback, and
  explicit NXDOMAIN/SERVFAIL/REFUSED/truncated/protocol/no-data/limit
  statuses) are implemented in `stdlib/net.lore` (explicit `socket`/
  `socket_v6`/`bind`/`bind_v6`/`listen`/`accept`/`connect`/`connect_v6`/
  `send`/`recv`/`send_to`/`send_to_v6`/`recv_from`/`recv_from_v6`/`close`,
  bounded timeouts/payloads, explicit close ownership, strict numeric
  IPv4/IPv6 parsing and canonical formatting, IPv4-mapped dual-stack peers,
  zone-ID inputs rejected loudly, no sockets opened or resolv.conf reads at
  import/init time). A bounded HTTP/1.1 client
  with numeric-IPv4 `http://` URLs, GET/HEAD/POST, Content-Length/chunked/
  close-delimited responses, bounds/error codes, explicit close ownership,
  fail-loud HTTPS/TLS/DNS handling, and opt-in explicit redirect/compression/
  cookie/proxy client features is implemented in `stdlib/http.lore`; its
  bounded numeric-IPv4 server scope provides strict request parsing
  (method/target/path/version/headers, duplicate/conflicting framing
  rejection, Content-Length and chunked bodies), bounded multipart/form-data
  parsing, deterministic
  response building/writing (Content-Length/chunked, explicit close/
  keep-alive policy), explicit-ownership `listen`/`serve_connection`/`serve`
  loops, fail-loud HTTPS/TLS/IPv6/DNS rejection, explicit `needs { Net }`
  capability enforcement on network and shared-parser entry points, opt-in
  persistent keep-alive/`client_pipeline` reuse, Range/conditional/206/304
  helpers, explicit Basic authorization helpers, deterministic Date/Server
  auto-header builder, and bounded worker-pool `serve_concurrent` integrated
  with `std::sync`/`std::tasks` (explicit atomic shutdown, cooperative
  cancellation, per-process ERR_BUSY slot). TLS via an audited library,
  EDNS/DNSSEC/DNS-over-TLS/CNAME-chasing/caching, AF_UNIX abstract
  namespace/credential passing, WebSockets, async event-loop/nonblocking I/O,
  and async I/O integrated with `tasks` remain planned; no hidden global
  network state exists.
- `sql` and `ui` are optional/later modules per `plan/03-language.md` §6;
  not part of the initial stdlib surface or feature matrix.
- Module-level lints forbid `unchecked` without tested invariants and
  document every public item (`§13.6`, `§18.1`). New stdlib modules/items
  follow the design-review process with budget accounting, feature rows, doc
  examples, and tests in the same change.
