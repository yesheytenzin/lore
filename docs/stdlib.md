# Lang Standard Library

This directory documents the in-language standard library under `stdlib/`.
Every module is written in Lang source and passes both `build/lang check <file>`
and `build/lang own <file>` with exit status 0.

The library targets the **currently implemented frontend, VM and native build
subset**, not the full API sketches in `spec/stdlib.md`. Where a feature is
missing, the limitation is called out below instead of hiding unparsable or
untypeable code behind a comment.

## Modules and imports

Modules are imported with `import std::<module>;` and referenced through their
namespace:

```lore
import std::math;
import std::io;

fn main() -> i32 {
  io::write_i32_line(math::gcd(48, 18));
  return 0;
}
```

The VM and native build linker resolve `std::<module>` to `stdlib/<module>.lore`
and local imports (`import util;`, `import pkg::util;`) relative to the
importing file. Imports must form an acyclic graph; missing modules report
`E0341` and cycles report `E0340`. `lang check` on a single file, `lang run`,
and `lang build` load and link the full program.

| Module | File | Public surface |
| --- | --- | --- |
| prelude | `stdlib/prelude.lore` | `Option[T]`, `Result[T, E]`, `Error`, concrete bootstrap `OptionI32`/`ResultI32`, tag/error helpers, generic Option/Result combinators and payload extraction helpers |
| core | `stdlib/core.lore` | min/max/abs/clamp/sign, copy/swap-pair helpers, integer limits |
| math | `stdlib/math.lore` | gcd/lcm, integer powers, overflow-safe modular arithmetic, integer sqrt, f64 helpers |
| text | `stdlib/text.lore` | length/concat, byte access, prefix/suffix/contains/search/count, lexicographic compare, replace/replace_byte, repeat, slice/substr/trim/split fields, ASCII predicates |
| collections | `stdlib/collections.lore` | fixed-capacity `i32[4]`, `i32[8]`, `i64[4]` helpers plus monomorphic `VecI32`/`VecI64`/`VecU32`/`MapI32`/`SetI32`/`MapString` (capacity 16), functional update APIs, sorted/search operations, slot/element iteration helpers, growable heap-backed `HeapVecI32`/`HeapListI32`/`HeapMapI32`/`HeapSetI32`/`ArenaI32` using `Box` chunks, generic `HeapVec[T]`/`HeapMap[K,V]`/`HeapSet[T]`/`Arena[T]` with slice/view interop, borrows, cleanup and reset APIs, and hashed open-addressing `HashMap[K,V]`/`HashSet[T]` with `HashKey` bounds, deterministic insertion-order iteration, resize/rehash/tombstone cleanup, and explicit `free`/`clear` |
| format | `stdlib/format.lore` | integer/unsigned/bool decimal formatting, zero-padded hex, `hex_byte`, left padding, 3-way concat |
| hash | `stdlib/hash.lore` | FNV-1a 32/64, DJB2, CRC-32, Adler-32 (one-shot and streaming init/update/final), `mix_u64`, constant-time compare, explicit wrapping |
| encoding | `stdlib/encoding.lore` | raw `byte_to_str`, hex/Base64/percent encoding and decoding, validation predicates, incremental hex/Base64/URL encoder/decoder state |
| crypto | `stdlib/crypto.lore` | pure-Lang SHA-256 and HMAC-SHA256 (raw, hex, and incremental init/update/final state) |
| blake3 | `stdlib/blake3.lore` | pure-Lang BLAKE3 hash, keyed and derive-key modes with bounded and unbounded Box-backed streaming states, XOF/extended output, full-tree one-shot helpers, incremental and constant-time verify helpers |
| compress | `stdlib/compress.lore` | PackBits-style RLE, bounded-window LZ77/LZSS, RFC 1951 stored/fixed/entropy-optimal dynamic-Huffman DEFLATE with adaptive block choice, RFC 1950 zlib with Adler-32/dictionaries, RFC 1952 gzip with CRC-32, online chunked zlib/gzip encoders and true per-chunk streaming decoders, bounded RFC 8878 zstd raw/RLE/compressed-block decoding (Huffman/treeless literals, FSE sequence tables and repeat offsets) plus compressed-block encoding (bounded-window LZ77 sequences, predefined FSE tables, Raw/RLE/Huffman literals, repeat-offset codes) with XXH64 content checksums, concatenated/skippable frame decoding, bounded raw-content dictionary APIs, and streaming zstd encoder/decoder states |
| unicode | `stdlib/unicode.lore` | UTF-8 validation/error offsets/streaming validator/decode/encode/replacement, chunk-boundary helpers, codepoint counting/slicing, simple Latin-1/Greek/Cyrillic case mapping/capitalization/swapcase, approximate grapheme helpers, `U+` formatting |
| json | `stdlib/json.lore` | JSON tokenizer/scanner, validator, string escaping and token decoding, bounded fixed typed AST and bounded-but-growable Box-backed DOM parse/build/traverse/lookup, chunked streaming parsers for both trees, event-based chunked streaming writer with optional capture, tree/DOM-to-writer canonical emission, checked typed extraction with deterministic status codes, AST/DOM compact/pretty serializers, deterministic DOM equality, legacy builders |
| csv | `stdlib/csv.lore` | CSV record/field counting and access, multiline quoted records, configured streaming reader cursor and resumable incremental chunk-feed reader with delimiter/quote/escape/doubling/newline/header and strict malformed-quoting byte/line/column diagnostics, streaming writer with delimiter/quote/CRLF and escape/quote-all policy, quoting/unquoting, row formatters |
| toml | `stdlib/toml.lore` | TOML validator/diagnostics, values (multiline basic/literal strings, decimal and `0x`/`0o`/`0b` integers, floats/booleans/date-times, inline tables/multiline arrays), dotted keys/arrays of tables, inline/indexed lookup, typed fields/schema checks, fixed generic AST plus bounded-growable Box-backed DOM with explicit free/configurable limits/streaming parser/canonical serializer/in-place builders, deterministic AST/DOM serializers, incremental streaming parser with bounded pending statements, declarative multi-rule schema validation (nested tables, arrays, `*`/recursive `**` wildcard paths, map bounds/key regex, enums, integer/float/local-date/normalized local-date-time/local-time/offset-datetime ranges, date kinds, lengths, regex constraints, quoted-key paths), schema policies/merge, validated canonical serialization |
| regex | `stdlib/regex.lore` | bounded regex engine (groups/captures including named captures/backreferences, nested alternation, greedy/lazy/`{m,n}` quantifiers, anchors, word boundaries, ASCII classes plus documented Unicode 16 BMP+supplementary property/script tables, `\u`/`\U` escapes, `(?i)` case-insensitive Unicode simple folding and multi-code-point expansions, positive/negative lookahead and bounded 64-byte lookbehind), explicit compile/runtime errors, fail-loud program/budget validation, match spans and captures |
| io | `stdlib/io.lore` | stdout/stderr wrappers, `Read`/`Write` traits, in-memory buffered `StringWriter`/`StringReader`, buffered file `BufferedReader`/`BufferedWriter`, close-on-exec raw descriptor/standard-stream wrappers (`stdin_fd`/`stdout_fd`/`stderr_fd`, `stream_*`), and parse helpers |
| os | `stdlib/os.lore` | process args/environment/exit, cwd/chdir, raw close-on-exec descriptors/open/read/write/seek/close/stat/truncate/chmod, metadata/permissions, symlink/readlink, directory listing/recursive removal, basic file/directory operations, close-on-exec pipes, process spawn/wait/run with stdio/cwd/env overrides, wall-clock epoch |
| net | `stdlib/net.lore` | bounded numeric IPv4 and dual-stack AF_INET6 TCP/UDP sockets over explicit OS calls: `parse_ipv4`/`format_ipv4`, `parse_ipv6`/`format_ipv6`, IPv4 `socket`/`bind`/`connect`/`send_to`/`recv_from`, IPv6 `socket_v6`/`bind_v6`/`connect_v6`/`send_to_v6`/`recv_from_v6`, shared listen/accept/send/send_all/recv/close/local_port, explicit close ownership, bounded timeouts and payload sizes, AF_UNIX stream/dgram sockets (`socket_unix`/`bind_unix`/`connect_unix`/`unix_unlink` with path bounds), bounded deterministic DNS resolution (`parse_resolv_conf`/`load_resolv_conf`, strict `dns_build_query`/`dns_parse_response`, optional hosts-file mode, search domains/timeouts/truncation fallback, explicit NXDOMAIN/SERVFAIL/truncated/protocol errors), fail-loud zone-ID/TLS rejection, explicit `pub service Net {}` capability with `needs { Net }` on socket operations |
| http | `stdlib/http.lore` | bounded HTTP/1.1 client and server over `std::net`: numeric-IPv4 `http://` URL parser, GET/HEAD/POST request builder, Content-Length/chunked/close-delimited response parser, header/status/body accessors, opt-in bounded redirect policy (same-host/prefix/scheme/hop limits), gzip/deflate decoding via `std::compress`, bounded cookie jar (domain/path/expiry/secure rules), explicit numeric-IPv4 HTTP proxy, opt-in persistent keep-alive connection reuse and fixed-size bounded `client_pipeline`, bounded `multipart/form-data` parser, Range/HTTP-date/conditional/206/304 helpers, explicit Basic authorization helper/parser, deterministic `Date`/`Server` auto-header builder, numeric-IPv4 listener and bounded `serve`/`serve_connection` plus cooperative/threaded bounded `serve_concurrent` over `std::sync`/`std::tasks`, bounded request parsing (CL/chunked), deterministic response builder (CL/chunked, explicit keep-alive/close), explicit socket close, fail-loud HTTPS/TLS/IPv6/DNS, explicit `needs { net::Net }` network capability |
| testing | `stdlib/testing.lore` | assertion helpers over the `assert` builtin with deterministic expected/actual/diff diagnostics (integer/unsigned/small-int/usize/isize/bool/bytes/string/f64 exact and tolerance comparisons) |
| proptest | `stdlib/proptest.lore` | deterministic SplitMix64 sample generators (integers, full-width ranges, unit f64, bool, bytes, ASCII strings), bounded `Strategy` descriptors with kind encoders, bounded `Exhaustive` enumerators (bool/byte/range/option/strings), automatic shrink-run driver and value shrink helpers, `FailureReport` with seed/path/shrink, `PropStats` and seed `PropReceipt` summaries |
| verify | `stdlib/verify.lore` | structured `VerifyResult`/`VerifyError` checks for ranges, contracts, refinements, bounds/monotonic/sorted/unique/linear slice views, and fixed-capacity vector/map invariants |
| sync | `stdlib/sync.lore` | ordering constants (`ORDERING_*`), `chan`/`mutex`/`rwlock`/`atomic` monomorphic wrappers for i32/i64 including mutex/rwlock `get`/`set` payload helpers and `new_init` constructors; compiler built-ins provide local-only linear `MutexGuard[T]`/`RwLockGuard[T]` lock/read/write/access/unlock/drop operations |
| tasks | `stdlib/tasks.lore` | `yield_now`, cancellation, sleeps, `now_ns`, typed join/cancel wrappers for i32/i64/bool, timer millisecond/microsecond arming, cancel-destroy, join/wait and timed-wait helpers; scope-owned timers join and reclaim argument boxes automatically |
| time | `stdlib/time.lore` | proleptic Gregorian calendar validation/conversions/formatting, strict UTC date/time parsing, fixed-offset formatting, wall-clock/monotonic clock and sleep wrappers |

Public names are short inside each module; callers qualify them with the module
name (`core::min`, `math::gcd`, `text::contains`,
`collections::sum_i32_4`, `io::write_line`, `testing::assert_eq_i32`,
`prelude::is_some`).

## `stdlib/prelude.lore`

```lore
pub enum Option[T] { None, Some(T) }
pub enum Result[T, E] { Ok(T), Err(E) }
pub enum Error { InvalidArgument, OutOfRange, Overflow, Unsupported, NoValue }
```

The generic `Option[T]` and `Result[T, E]` declarations parse, typecheck, and
monomorphize to concrete enum instances across the VM, IR, and native
backends (explicit type arguments or inference from argument/expected types),
including payload construction, payload/string patterns, and `?`/`??`
propagation. For compatibility with existing callers and simple helper
signatures, `prelude.lore` also provides concrete shims `OptionI32 { None,
Some(i32) }` and `ResultI32 { Ok(i32), Err(Error) }` plus:

- `error_code(e: Error) -> i32` (`InvalidArgument=0` ... `NoValue=4`)
- `is_some(o: OptionI32) -> bool`, `is_none(o: OptionI32) -> bool`
- `is_ok(r: ResultI32) -> bool`, `is_err(r: ResultI32) -> bool`

`OptionI32`/`ResultI32` payloads can be extracted with `?`/`??`, with payload
pattern bindings such as `OptionI32::Some(v)` and `ResultI32::Ok(v)` /
`ResultI32::Err(e)` in `match` arms, or propagated across compatible result
enums using a declared
`impl From for Target { fn from(...) -> Target { ... } }`
conversion. Payload bindings are immutable arm-scoped values checked by the
type and ownership passes; string literal patterns with escapes are also
supported in `match`.

Generic combinators and payload extraction helpers:

- `Option[T]`: `option_is_some`, `option_is_none`, `option_unwrap_or`,
  `option_expect` (asserts `Some` and returns payload), `option_or`,
  `option_and`, `option_ok_or`
- Callback combinators over `Option[T]`: `option_map[T, U](o, f: fn(T) -> U)`,
  `option_map_or[T, U](o, fallback, f)`,
  `option_and_then[T, U](o, f: fn(T) -> Option[U])`,
  `option_or_else[T](o, f: fn() -> Option[T])`,
  `option_filter[T](o, pred: fn(T) -> bool)`,
  `option_flatten[T](Option[Option[T]])`, and
  `option_ok_or_else[T, E](o, f: fn() -> E)`
- `Result[T, E]`: `result_is_ok`, `result_is_err`, `result_unwrap_or`,
  `result_unwrap_err_or`, `result_expect_ok`, `result_expect_err`,
  `result_ok`, `result_err`, `result_or`, `result_and`
- Callback combinators over `Result[T, E]`:
  `result_map[T, E, U](r, f: fn(T) -> U)`,
  `result_map_err[T, E, F](r, f: fn(E) -> F)`,
  `result_and_then[T, E, U](r, f: fn(T) -> Result[U, E])`,
  `result_or_else[T, E, F](r, f: fn(E) -> Result[T, F])`,
  `result_map_or[T, E, U](r, fallback, f)`,
  `result_unwrap_or_else[T, E](r, f: fn(E) -> T)`, and
  `result_unwrap_err_or_else[T, E](r, f: fn(T) -> E)`
- Concrete bootstrap helpers: `unwrap_or_i32`, `unwrap_or_result_i32`, `ok_i32`

`*_expect*` helpers abort through the `assert` builtin on the wrong variant;
their fallback argument is only required to satisfy the return type on that
non-returning path. `?`/`??` propagation remains available directly and works
with these enums. Consuming helpers and callback combinators take `move`
receivers/fallbacks so Copy, `str`, owning aggregate, and drop-typed payloads
are moved and dropped exactly once (forwarded payloads use explicit `move`).
Callbacks are non-capturing function values: scalar/`str`/`f64` and owning
aggregate payload/result types (including nested `Option`/`Result` returns)
are supported, generic functions are accepted when a concrete target function
type resolves all parameters/bounds, and monomorphization is cached per
concrete instance. `Box`/linear, view, raw-pointer, trait-object, and nested
function types in callback signatures are rejected with `E0200`; closures and
captures remain unsupported (`E0001`). Direct RISC-V 64 keeps its scalar/`str`
function-value ABI but still fails closed with `E0000` on enum/aggregate
`Option`/`Result` combinators (existing RISC-V enum/match limitation).

## `stdlib/core.lore`

Canonical monomorphized generic helpers (explicit or inferred type
arguments):

- `min[T](a, b)`, `max[T](a, b)`, `abs[T](x)`, `clamp[T](x, lo, hi)`,
  `sign[T](x) -> i32`
- `copy_value[T](x) -> T`
- `swap_pair[T](a, b) -> T[2]`
- integer limit constants: `I8_MIN`, `I8_MAX`, `I16_MIN`, `I16_MAX`,
  `I32_MIN`, `I32_MAX`, `I64_MIN`, `I64_MAX`, `U8_MAX`, `U16_MAX`, `U32_MAX`,
  `U64_MAX`, `ISIZE_MIN`, `ISIZE_MAX`, `USIZE_MAX`

The former width-suffixed helpers (`min_i32`/`min_i64`/`min_u32`/`min_u64`,
`max_*`, `abs_i32`/`abs_i64`, `clamp_i32`/`clamp_i64`/`clamp_u32`/`clamp_u64`,
`sign_i32`, `copy_i32`/`copy_i64`/`copy_str`, `swap_pair_i32`/`swap_pair_i64`)
remain as `@deprecated(REPLACEMENT)` wrappers for source compatibility; `lang
lint` emits `W0200` and `lang fix --rule migration` rewrites them to the
generic names without changing call sites.

Notes:

- `abs[T]` traps on the signed minimum (`i32::MIN`/`i64::MIN`) because the
  negation is not representable (checked arithmetic, `R0002`).
- Limits are top-level `const` values (loaded by VM/IR/native); the former
  limit functions were replaced and in-tree callers updated.
- Parameters are passed by value in the VM; `swap_pair[T]` returns a fresh
  two-element array instead of mutating caller storage.

## `stdlib/math.lore`

- `gcd[T](a, b)`, `lcm[T](a, b)` (monomorphized generic integer helpers)
- `pow[T](base, exp)` (returns 0 for negative exponent; `pow[T]` works for
  signed/unsigned widths, including the full `u64` range)
- `mul_mod_u64(a, b, m)` (overflow-safe doubling/masking arithmetic; returns 0
  for `m == 0`)
- `pow_mod_u64(base, exp, m)` (0 for `m == 0` or `m == 1`)
- `isqrt_u64`, `isqrt_i32` (floor square root; `n <= 0` yields 0 for `i32`)
- `f64_abs`, `f64_min`, `f64_max`, `f64_clamp`, `f64_sign`, `f64_is_nan`

`gcd_i32`/`gcd_i64`, `lcm_i32`/`lcm_i64`, and `pow_i32`/`pow_u64` remain
`@deprecated(REPLACEMENT)` wrappers (`gcd`, `lcm`, `pow`) with mechanical
`lang fix --rule migration` rewrites. Width-specific `mul_mod_u64`,
`pow_mod_u64`, `isqrt_*`, and `f64_*` are justified in the API inventory
below.

`mul_mod_u64` avoids overflowing `a * b` by adding/doubling modulo `m`.
All integer operations use the language's checked arithmetic (`R0002` overflow
trap, `R0003` divide-by-zero trap).

## `stdlib/text.lore`

- `len(s)`, `concat(a, b)`, `is_empty(s)`
- `byte_at(s, idx) -> u8` (bounds trap `R0001`)
- `eq(a, b)`, `compare(a, b) -> i32` (lexicographic bytes, returns -1/0/1)
- `starts_with(s, prefix)`, `ends_with(s, suffix)`
- `matches_at(s, needle, start)`, `contains(s, needle)`
- `find_byte(s, byte) -> usize` (returns `len(s)` when absent)
- `find_str(s, needle) -> usize` (byte offset, `len(s)` when absent)
- `count_byte(s, byte) -> usize`
- `repeat(s, times) -> str` (linear concatenation; caller bounds `times`)
- `slice(s, start, count) -> str`, `substr(s, start, end) -> str` (build a
  fresh string through `encoding::byte_to_str`; out-of-range spans clamp)
- `trim_start`, `trim_end`, `trim` (ASCII whitespace)
- `field_count(s, sep)`, `field_at(s, sep, index)` (single-byte separator)
- `replace(s, needle, replacement)` (all non-overlapping occurrences left to
  right; empty `needle` returns `s`; replacement text is not rescanned),
  `replace_byte(s, from, to)`
- ASCII predicates: `is_ascii_digit`, `is_ascii_upper`, `is_ascii_lower`,
  `is_ascii_alpha`, `is_ascii_alphanumeric`, `is_ascii_space`

Strings are byte strings; indices and lengths are byte counts. `compare`
orders bytes as unsigned values (`0..=255`) and treats a shorter prefix as
smaller. Slicing and replacement build strings by linear concatenation
(quadratic in output length) and never trap. UTF-8 decoding/encoding lives in
`std::unicode`.

## `stdlib/collections.lore`

Operations are monomorphic over fixed capacities because unsized array types
do not yet unify with fixed arrays at call sites:

- `i32[4]`: `sum_i32_4`, `min_i32_4`, `max_i32_4`, `contains_i32_4`,
  `count_i32_4`, `index_of_i32_4` (returns -1 when absent), `reverse_i32_4`
- `i32[8]`: `sum_i32_8`, `min_i32_8`, `max_i32_8`, `contains_i32_8`,
  `count_i32_8`, `index_of_i32_8`, `reverse_i32_8`
- `i64[4]`: `sum_i64_4`, `min_i64_4`, `max_i64_4`

The `reverse_*` helpers (and `core::swap_pair_*`) return fixed-size arrays;
array return types are supported across the VM, IR and all native backends, so
these helpers are native-buildable (`tests/stdlib/test_stdlib.py`).

### Fixed-capacity containers (`VecI32`, `VecI64`, `MapI32`, `SetI32`)

These original containers are monomorphic structs of capacity 16
(`CONTAINER_CAPACITY`) with functional update APIs: every mutating operation
takes the container by value and returns the updated container, which the
caller assigns back (`v = collections::vec_i32_push(v, x)`). Passing a
container to a read-only helper copies it; assigning one local container to
another is a move checked by `lang own`, so use the returned value instead of
aliasing. Growable heap-backed containers are provided separately below.

- `VecI32 { data: i32[16], len: i32 }`: `vec_i32_new`, `vec_i32_len`,
  `vec_i32_is_empty`, `vec_i32_is_full`, `vec_i32_get`, `vec_i32_set`,
  `vec_i32_push` (no-op when full), `vec_i32_pop`, `vec_i32_clear`,
  `vec_i32_index_of` (-1 when absent), `vec_i32_contains`, `vec_i32_sum`,
  `vec_i32_reverse`, `vec_i32_insert` (before live index; full/out-of-range
  no-op), `vec_i32_remove`, `vec_i32_truncate`, `vec_i32_resize` (clamped to
  `0..=16`, fills new entries), `vec_i32_sort` (stable insertion sort),
  `vec_i32_binary_search` (`VecSearchResult { found, index }`; `index` is the
  insertion point when absent), `vec_i32_extend`
- `VecI64 { data: i64[16], len: i32 }`: `vec_i64_new`, `vec_i64_len`,
  `vec_i64_is_empty`, `vec_i64_is_full`, `vec_i64_get`, `vec_i64_set`,
  `vec_i64_push` (no-op when full), `vec_i64_pop`, `vec_i64_clear`,
  `vec_i64_index_of` (-1 when absent), `vec_i64_contains`, `vec_i64_sum`,
  `vec_i64_insert`/`remove`/`truncate`/`resize`/`sort`/`binary_search`
- `VecU32 { data: u32[16], len: i32 }`: `vec_u32_new`, `vec_u32_len`,
  `vec_u32_is_empty`, `vec_u32_is_full`, `vec_u32_get`, `vec_u32_get_or`,
  `vec_u32_set`, `vec_u32_push`, `vec_u32_pop`, `vec_u32_clear`,
  `vec_u32_index_of`, `vec_u32_contains`, `vec_u32_sum` (wrapping),
  `vec_u32_reverse`, `vec_u32_insert`/`remove`/`truncate`/`resize`/`sort`/
  `binary_search`
- Iteration helpers: `vec_i32_first/last`, `vec_i64_first/last`,
  `map_i32_slot_live/slot_key/slot_val`, `set_i32_slot_live/slot_key` (scan
  slots `0..15`; no function-value callbacks yet)
- `MapI32 { keys: i32[16], vals: i32[16], states: i32[16], len: i32 }`
  (open addressing with linear probing; `states` 0 = empty, 1 = occupied,
  2 = tombstone): `map_i32_new`, `map_i32_len`, `map_i32_contains`,
  `map_i32_get` (returns 0 when absent), `map_i32_put` (insert or overwrite;
  no-op when full), `map_i32_remove`
- `SetI32 { keys: i32[16], states: i32[16], len: i32 }`: `set_i32_new`,
  `set_i32_len`, `set_i32_contains`, `set_i32_insert`, `set_i32_remove`
- `MapString { keys: str[16], vals: i32[16], states: i32[16], len: i32 }`:
  FNV-1a keyed string map with the same open-addressing/tombstone API:
  `map_string_new`, `map_string_len`, `map_string_contains`,
  `map_string_get` (0 when absent), `map_string_put`, `map_string_remove`,
  `map_string_slot_live/slot_key/slot_val`

Tombstones are reused by later inserts and are skipped during probing, so
remove-then-insert sequences keep working until the table fills with live
entries. Overflow of the live count beyond capacity is prevented by the
capacity check; `map_i32_get` on a missing key returns `0`, so callers that
need to distinguish absent from stored zero use `map_i32_contains` first.

### Growable heap-backed containers (`Heap*`, `ArenaI32`)

Built on the existing safe `Box[T]` heap cell / `box_free` primitives, these
containers own chains of fixed-size heap chunks linked through recursive enums
(`Cons(Box[Chunk])`). Capacity grows without a compile-time ceiling. The mutable
metadata lives in a state `Box`; mutating operations borrow the container with
`view mut` (`collections::heap_vec_i32_push(&mut v, x)`), read-only operations
borrow with `view` (`collections::heap_vec_i32_len(&v)`), and each `*_free`
consumes the container and frees every chunk (`heap_vec_i32_free(v)`). They are
not `Copy`; do not keep a handle after `*_free`.

- `HeapVecI32` (`HEAP_CHUNK_CAPACITY = 16`): `heap_vec_i32_new`,
  `heap_vec_i32_free`, `heap_vec_i32_len`, `heap_vec_i32_is_empty`,
  `heap_vec_i32_chunk_count`, `heap_vec_i32_push`, `heap_vec_i32_pop`
  (`OptionI32`), `heap_vec_i32_get` (bounds trap `R0001`), `heap_vec_i32_get_or`,
  `heap_vec_i32_try_get` (`OptionI32`), `heap_vec_i32_set` (false out of range),
  `heap_vec_i32_index_of`, `heap_vec_i32_contains`, `heap_vec_i32_sum`,
  `heap_vec_i32_first`, `heap_vec_i32_last`, `heap_vec_i32_truncate`,
  `heap_vec_i32_resize`, `heap_vec_i32_clear`, `heap_vec_i32_remove_at`,
  `heap_vec_i32_iter_valid`, `heap_vec_i32_iter_get`. Growth allocates a new
  chunk only when the head chunk fills; popping the last element of a head
  chunk frees that chunk; `clear` frees all chunks and installs one fresh head.
- `HeapListI32`: `heap_list_i32_new`, `heap_list_i32_free`,
  `heap_list_i32_len`, `heap_list_i32_is_empty`, `heap_list_i32_push_front`,
  `heap_list_i32_pop_front` (`OptionI32`), `heap_list_i32_peek` (`OptionI32`),
  `heap_list_i32_get` (`R0001` out of range), `heap_list_i32_get_or`,
  `heap_list_i32_iter_valid`, `heap_list_i32_iter_get`, `heap_list_i32_clear`.
  Iteration order is head-to-tail.
- `HeapMapI32`: `heap_map_i32_new`, `heap_map_i32_free`,
  `heap_map_i32_len`, `heap_map_i32_is_empty`, `heap_map_i32_contains`,
  `heap_map_i32_lookup` (`OptionI32`), `heap_map_i32_get` (0 when absent),
  `heap_map_i32_get_or`, `heap_map_i32_put` (insert or overwrite),
  `heap_map_i32_remove` (bool), `heap_map_i32_key_at`,
  `heap_map_i32_value_at`, `heap_map_i32_iter_valid`, `heap_map_i32_clear`.
  Keys/values are stored in parallel chunked vectors; iteration is in
  deterministic insertion order and removals preserve relative order. Lookup
  is currently linear in the number of entries (no hashing/resizing).
- `HeapSetI32`: `heap_set_i32_new`, `heap_set_i32_free`, `heap_set_i32_len`,
  `heap_set_i32_is_empty`, `heap_set_i32_contains`, `heap_set_i32_insert`
  (bool: newly inserted), `heap_set_i32_remove` (bool), `heap_set_i32_key_at`,
  `heap_set_i32_iter_valid`, `heap_set_i32_clear`; deterministic insertion-order
  iteration, linear membership scan.
- `ArenaI32` (`ARENA_CHUNK_CAPACITY = 32`): bump-style region allocator:
  `arena_i32_new`, `arena_i32_alloc` (returns stable `0..len` slot handle),
  `arena_i32_get` (`R0001` out of range), `arena_i32_get_or`,
  `arena_i32_set` (bool), `arena_i32_len`, `arena_i32_chunk_count`,
  `arena_i32_reset` (frees all extra chunks and resets to an empty arena),
  `arena_i32_free` (consumes and frees all chunks). Slots are addressed by
  integer handles rather than escaped borrowed views; returned views into
  arena storage are not yet provided.

### Generic growable containers and typed arenas (`HeapVec[T]`, `HeapMap[K,V]`, `HeapSet[T]`, `Arena[T]`)

Generic `Box`-backed chunked containers monomorphize per concrete type and
cover elements beyond `i32` (`i64`, `u64`, `u32`, `str`, or any supported
type). They use the same ownership discipline as the monomorphic containers:
constructors take a fill seed (`heap_vec_new[T](fill)`,
`heap_map_new[K,V](fill_key, fill_val)`, `heap_set_new[T](fill)`,
`arena_new[T](fill)`), mutating APIs borrow `view mut`, read-only APIs borrow
`view`, and `*_free` consumes the container and recursively releases every
`Box` chunk. `view`/`view mut` over generic named types (`view HeapVec[T]`,
`view mut HeapMap[K,V]`) are supported by the parser and ownership checker.

- `HeapVec[T]`: `heap_vec_new`, `free`, `len`, `is_empty`, `chunk_count`,
  `push`, `pop` (`Option[T]`; frees an emptied non-final head chunk), `get`
  (`R0001` out of range), `get_or`, `try_get` (`Option[T]`), `set` (bool),
  `first`/`last` (fallback), `index_of`/`contains` (`==` equality),
  `truncate`, `resize`, `clear` (frees all chunks and installs one fresh
  head), `remove_at` (bool).
- Slice/view interop: `heap_vec_push_slice[T](v, xs: view [T], count)`,
  `heap_vec_from_slice[T](xs, count, fill)`, and
  `heap_vec_copy_to_slice[T](v, dst: view mut [T], count)` move/copy between
  fixed arrays or slice views and growable vectors; `i32` wrappers
  `heap_vec_i32_push_slice`, `heap_vec_i32_from_slice`, and
  `heap_vec_i32_copy_to_slice` provide the same surface for `HeapVecI32`.
  Slice views do not expose a length method, so `count` is explicit; negative
  counts push/copy nothing, and counts beyond the real source/destination
  extent trip the bounds-checked `R0001` trap rather than silently clamping.
- `HeapMap[K,V]`: `heap_map_new`, `free`, `len`, `is_empty`, `contains`,
  `lookup` (`Option[V]`), `get_or`, `put` (insert or overwrite), `remove`
  (bool), `key_at`/`value_at` (`R0001` out of range), `iter_valid`, `clear`.
  Entries keep deterministic insertion order; removals preserve the relative
  order of remaining pairs. Lookup uses deterministic `==` linear scan (no
  hashing/resizing yet), so it supports `i64`, `str`, and other equality
  types without trait bounds.
- `HeapSet[T]`: `heap_set_new`, `free`, `len`, `is_empty`, `contains`,
  `insert` (bool: newly inserted), `remove` (bool), `key_at` (`R0001` out of
  range), `iter_valid`, `clear`; deterministic insertion order and linear
  `==` membership.
- `Arena[T]` (`32` slots per chunk): `arena_new`, `alloc` (stable `0..len`
  handle, crossing chunks transparently), `get` (`R0001` out of range),
  `get_or`, `set` (bool), `len`, `chunk_count`, `reset` (frees all chunks and
  installs one fresh chunk, `len()` becomes 0), `free` (consumes and frees).

### Hashed open-addressing map/set (`HashMap[K,V]`, `HashSet[T]`)

`HashMap[K: HashKey, V]` and `HashSet[T: HashKey]` are the canonical hashed
generic containers alongside the insertion-ordered compatibility containers
`HeapMap[K,V]`/`HeapSet[T]` (which retain deterministic linear `==` lookup
with no trait bound). Keys require the static `HashKey` trait bound, with
deterministic implementations provided for exactly `i32`, `i64`, `u32`, `u64`,
and `str`: signed/unsigned integers use `hash::mix_u64` over their bit pattern
(`mix_u64` after `low32_i64` for `i32`; splitmix combining low/high 32-bit
halves for `i64`; `mix_u64` for `u32`/`u64`) and `str` uses
`hash::fnv1a_64` over UTF-8 bytes. Equality uses the language `==` operator.
Unsupported key types (`bool`, `f64`, user structs/enums, etc.) fail type
checking with registered `E0200` ("does not satisfy trait bound 'HashKey'") on
`check`, `run`, and `build`; there is no runtime fallback.

Storage is open addressing with linear probing over a lazy four-level 16-way
radix directory of 16-slot leaves (leaf `states` are `0` empty, `1` occupied,
`2` tombstone). Slot indexing takes a fixed number of link dereferences
independent of table size, so successful/absent lookups are expected `O(1)`
under the 50% maximum load factor. Capacity starts at
`HASH_MAP_INITIAL_CAPACITY = 16` slots and doubles while `(len + 1) * 2 > cap`,
rehashing all live entries and clearing tombstones; the maximum slot capacity
is `HASH_MAP_MAX_CAPACITY = 1048576` (16^5), supporting at most 524288 live
entries at 50% load. Attempting to grow past the maximum fails loudly via the
`assert` abort path rather than silently truncating. Removals mark a
tombstone; rehash cleans tombstones when `tombstones * 4 > cap` (including
when the load drops, halving capacity down to 16 while shrinking) or when the
last entry is removed (releasing the whole directory tree and resetting to
capacity 16). A deterministic insertion-order vector of slot indices preserves
iteration order across overwrites, deletes, growth/shrink rehashes, and
clear/reuse; removals preserve the relative order of remaining entries, and
reinserting a removed key appends it at the end.

- `HashMap[K,V]`: `hash_map_new(fill_key, fill_val)`, `free` (consumes and
  releases all directory leaves, order vector, and state), `clear` (frees the
  tree, empties order, resets capacity to 16), `len`, `is_empty`, `capacity`,
  `tombstone_count`, `contains`, `lookup` (`Option[V]`), `get_or`,
  `put(key, value)` (bool: true newly inserted, false overwritten),
  `remove(key)` (bool), `key_at`/`value_at` (`R0001` out of range),
  `iter_valid`, and `key_at`/`value_at` deterministic insertion-order
  iteration over `0..len`.
- `HashSet[T]`: wrapper over `HashMap[T, i32]` with `hash_set_new(fill)`,
  `free`, `clear`, `len`, `is_empty`, `capacity`, `tombstone_count`,
  `contains`, `insert` (bool: newly inserted), `remove` (bool), `key_at`
  (`R0001` out of range), and `iter_valid`; insertion-order iteration matches
  map semantics.

Allocation failure is not representable as an error value by the current
runtime allocator: `box(...)` failure aborts through the registered runtime
out-of-memory failure path (`lang_rt_fatal("out of memory")`, fatal exit 1),
not a silent null handle. Internal invariant failures use the `assert`
builtin (loud abort). Tests cover growth/reallocation across multiple chunks,
chunk-boundary pop/set/remove, empty/boundary `None`/false results, `R0001`
bounds traps, clear/reset/reuse, and cleanup via `*_free`
(`tests/stdlib/driver_heap_containers.lore` and
`tests/stdlib/driver_generic_containers.lore`). `HashMap`/`HashSet` have
additional VM/native tests for explicit hash collisions, resize/rehash across
radix branches, tombstone cleanup, deterministic insertion-order iteration,
clear/free cycles, `R0001` iteration traps, and fail-loud `E0200` unsupported
key compilation (`tests/stdlib/driver_hash_containers.lore`,
`test_hash_container_unsupported_keys_fail_e0200`). Limitations: `HeapMap`/
`HeapSet` still use linear equality lookup for trait-free compatibility;
`HashMap`/`HashSet` have a fixed maximum capacity, `remove` shifts the
insertion-order vector (`O(len)` worst case), keys are limited to the five
documented `HashKey` impls (no `u8`/`u16`/`usize`/`f64`/struct hash impls or
user-supplied hash callbacks), `f64`-specific helpers and function-value
iteration callbacks remain unimplemented, and arena-returned borrowed views are
not yet provided.

## `stdlib/format.lore`

Interpolated strings `$"...{expr}..."` (spec §01.5) cover `str`, `bool`,
integer and `f64` output plus `[<|>|^][0][width][.precision][d|x|X|b|o|f]`
format specifiers without an import. There is no `Display` trait, so this
module provides the explicit conversions built from `str_concat` and byte
inspection only (no extra runtime support):

- `u64_to_str`, `u32_to_str`, `i64_to_str`, `i32_to_str` (decimal, sign
  preserved; `i32::MIN` and `i64::MIN` are handled without overflow traps)
- `bool_to_str(b)` -> `"true"`/`"false"`
- `hex_u32(x)` -> fixed 8 lowercase digits, `hex_u64(x)` -> fixed 16 lowercase
  digits (zero padded, no `0x` prefix), `hex_byte(b)` -> 2 digits
- `decimal_digit(d)`, `hex_digit(n)` -> single-character strings
- `pad_zero_left(s, width)`, `pad_space_left(s, width)`
- `concat_slice(parts: view [str], count)` -> concatenate the first `count`
  strings (view must reference an addressable local array; non-positive
  `count` yields `""`, overrun traps `R0001`)
- `concat3(a, b, c)` is a deprecated arity-suffixed wrapper; migrate to
  `concat_slice` with a local `str[3]` and count `3` (no name-only fix because
  the call shape changes)

Float helpers:

- `f64_is_finite(x)` -> false for NaN/infinity
- `f64_to_str(x)` -> `"nan"`, `"inf"`, `"-inf"`, plain decimal with up to 9
  fractional digits (trailing zeros dropped, at least one digit after the
  point: `3.0` -> `"3.0"`), or scientific notation for magnitudes `>= 9e18`
  or `< 1e-9` (e.g. `1e20`, `1.5e-10`). `-0.0` renders as `"0.0"` (no
  sign-bit predicate).
- `f64_fixed(x, digits)` -> exactly `digits` fractional digits (`0..=9`,
  clamped), rounded half away from zero; magnitudes whose scaled integer
  would overflow 64 bits fall back to `f64_to_str`.

String building is linear concatenation (quadratic in output length); widths
are intended for bounded numeric/status output. These float routines are
deterministic and locale-free but are not shortest-roundtrip (Ryu/Grisu)
formatters. Interpolation handles width/alignment/radix/fixed formatting;
arbitrary-precision and `Display` trait integration are still not implemented.

## `stdlib/hash.lore`

Integer arithmetic is checked (`R0002` traps on overflow, including unsigned
types), so wrapping arithmetic is implemented explicitly using 32-bit limb
intermediates that always fit in `u64`:

- `add_wrap_u64(a, b)`, `sub_wrap_u64(a, b)`, `mul_wrap_u64(a, b)` -> result
  modulo `2^64`, no traps
- `add_wrap_u32_wide(a, b)` -> `(a + b) mod 2^32` widened to `u64`
- `low32_i64(x)` -> low 32 bits of a signed value as `u64` (negative-safe)
- `fnv1a_32(s)`, `fnv1a_64(s)`, `djb2_32(s)`, `crc32(s)`, `adler32(s)`
  (standard IEEE/adler parameters; vectors checked in `driver_hash.lore`)
- `mix_u64(x)` -> splitmix64 finalizer mix for hash-table bucketing
- `constant_time_eq(a, b) -> bool`: compares bytes across the common prefix
  without data-dependent early exit (constant-time for equal-length digests
  and MACs), then rejects any length mismatch; used by digest verification
  helpers in `crypto` and `blake3`
- Streaming state triples: `fnv1a_32_init/update/final`,
  `fnv1a_64_init/update/final`, `djb2_32_init/update/final`,
  `crc32_init/update/final`, `adler32_init/update/final` (states are plain
  integers; folding chunks in any split reproduces the one-shot digest)

These are non-cryptographic hashes for tables, checksums and fingerprinting.
Cryptographic digests live in `stdlib/crypto.lore` (SHA-256/HMAC) and
`stdlib/blake3.lore` (hash, keyed and derive-key BLAKE3).

## `stdlib/encoding.lore`

- `byte_to_str(b) -> str`: one-byte string for any raw byte `0..=255`
  (including NUL/non-UTF-8 bytes) via `\xNN` literals
- `hex_encode(s) -> str` (lowercase, two digits per byte), `hex_decode(s) -> str`
  (raw bytes; `""` on invalid input)
- `hex_value(c) -> i32` (0..15 for `0-9`/`a-f`/`A-F`, `-1` otherwise)
- `is_hex_digit(c)`, `hex_pair_value(hi, lo)` (0..255 or `-1`),
  `is_hex_string(s)` (even length, all hex digits)
- `base64_encode(s)`, `base64_decode(s)` (RFC 4648 standard alphabet with `=`
  padding; `""` on invalid input), `base64_is_valid(s)`
- `url_encode(s)`, `url_decode(s)` (percent-encoding over the RFC 3986
  unreserved set; `+` decodes to space), `url_is_valid(s)`

`hex_decode`, `base64_decode` and `url_decode` return raw byte strings now that
`byte_to_str` exists; use the `*_is_valid` predicates when an empty decoded
value is ambiguous with invalid input.

Incremental hex state (lowercase output, arbitrary chunk boundaries):

- `HexEncoder { out }`: `hex_encoder_init`, `hex_encoder_update(enc, data)`,
  `hex_encoder_final(enc)`, `hex_encoder_text(enc)`
- `HexDecoder { hi, out, invalid }`: `hex_decoder_init`,
  `hex_decoder_update(dec, data)` (odd-length chunks carry the high nibble),
  `hex_decoder_is_valid(dec)`, `hex_decoder_final(dec) -> str` (`""` when
  invalid/incomplete)

Incremental URL state (escapes and `+` may split across chunks):

- `UrlEncoder { out }`: `url_encoder_init`, `url_encoder_update(enc, data)`,
  `url_encoder_final(enc)`, `url_encoder_text(enc)` (uppercase `%XX` escapes)
- `UrlDecoder { stage, hi, out, invalid }`: `url_decoder_init`,
  `url_decoder_update(dec, data)`, `url_decoder_is_valid(dec)`,
  `url_decoder_final(dec) -> str` (`""` when invalid/incomplete)

Incremental Base64 state (RFC 4648, standard alphabet, padded):

- `Base64Encoder { b0, b1, have, out }`: `base64_encoder_init`,
  `base64_encoder_update(enc, data)` (emits complete 3-byte groups and buffers
  the remainder), `base64_encoder_final(enc) -> str` (emits final padding),
  `base64_encoder_text(enc)` (committed output without final padding)
- `Base64Decoder { pending, out, invalid, done }`: `base64_decoder_init`,
  `base64_decoder_update(dec, data)` (buffers up to 3 chars, decodes complete
  quartets, rejects data after padding), `base64_decoder_is_valid(dec)`,
  `base64_decoder_final(dec) -> str` (`""` when invalid/incomplete)

One-shot `hex_encode`/`hex_decode`/`is_hex_string`, `base64_encode`/
`base64_decode`/`base64_is_valid`, and `url_encode`/`url_decode`/
`url_is_valid` are implemented in terms of these incremental states. There is
still no general binary-buffer type beyond immutable strings.

## `stdlib/crypto.lore`

Pure-Lang SHA-256 and HMAC-SHA256 over the raw bytes of strings, using the
wrapping helper `hash::add_wrap_u32_wide` so no operation can trap `R0002`:

- `sha256_raw(s) -> str` (32 raw digest bytes)
- `sha256_hex(s) -> str` (64 lowercase hex digits)
- `hmac_sha256_raw(key, msg) -> str` (32 raw bytes; keys longer than the
  64-byte block size are hashed first)
- `hmac_sha256_hex(key, msg) -> str`

Incremental state (splits at arbitrary byte boundaries match one-shot):

- `Sha256State`: `sha256_init()`, `sha256_update(state, s) -> Sha256State`,
  `sha256_final(state) -> str` (32 raw bytes), `sha256_final_hex(state)`
- `HmacSha256State`: `hmac_sha256_init(key)`,
  `hmac_sha256_update(state, s) -> HmacSha256State`,
  `hmac_sha256_final(state) -> str` (32 raw bytes),
  `hmac_sha256_final_hex(state)`

Verification helpers (constant-time byte comparison via
`hash::constant_time_eq`, rejecting wrong lengths or uppercase/non-hex hex):
`sha256_verify_raw/hex`, `sha256_state_verify_raw/hex`,
`hmac_sha256_verify_raw/hex`, and `hmac_sha256_state_verify_raw/hex`
(incremental state verify). Vectors for the empty message, `"abc"`, the
56-byte NIST message, streaming split equivalence, and HMAC (RFC 4231-style
key/message and an 80-byte key) are checked in
`tests/stdlib/driver_crypto.lore` against Python `hashlib`/`hmac`. The code
is pure Lang and works identically on VM and native backends; digest
computation itself is not hardened against timing side channels, while the
verify helpers use the constant-time comparison helper. BLAKE3 (including
keyed/derive-key modes) lives in `stdlib/blake3.lore`.

## `stdlib/blake3.lore`

Pure-Lang BLAKE3 hash mode, keyed mode and derive-key mode. The legacy
`Blake3State` streaming state and bounded one-shot APIs use a fixed 8-level
tree stack (up to 256 chunks, 256 KiB); full-tree one-shot helpers recursively
hash arbitrary in-memory inputs; `Blake3Stream` uses a growable heap-backed
tree stack (`Box[Blake3StackNode]` nodes, explicit `blake3_stream_free`) for
arbitrary-length streaming without the 256 KiB/chunk cap. XOF output is
supported at arbitrary byte offsets and lengths:

- `blake3_raw(s) -> str`, `blake3_hex(s) -> str`: one-shot bounded-tree hash
  mode including multi-chunk Merkle tree hashing up to 256 chunks (256 KiB);
  over-limit inputs fail closed with `""`
- `Blake3State` streaming API: `blake3_init()`, `blake3_keyed_init(key)`,
  `blake3_derive_init(context)`, `blake3_update(state, s)`,
  `blake3_final(state) -> str` (32 raw bytes), `blake3_final_hex(state)`
  (64 lowercase hex characters); state tracks the current block/chunk CV, key
  words, mode flags and an 8-level parent stack, so splits at arbitrary byte
  boundaries match one-shot digests
- `blake3_keyed_raw(key, s)`, `blake3_keyed_hex(key, s)` (32-byte key)
- `blake3_derive_raw(context, s)`, `blake3_derive_hex(context, s)`
  (context string hashed with DERIVE_KEY_CONTEXT, material with
  DERIVE_KEY_MATERIAL)
- `blake3_chunk_raw(s) -> str`: single root-chunk helper for <= 1024 bytes
  (`""` over the limit); `blake3_supported_len(s) -> bool` reports whether
  `s` fits the bounded streaming tree-stack capacity (<= 262144 bytes);
  `blake3_state_is_valid(state) -> bool` reports state validity
- XOF / extended output: `blake3_output_from_state(st) -> Blake3Output`,
  `blake3_output_is_valid(out)`, `blake3_output_read(out, offset, out_len)`,
  `blake3_final_xof(st, out_len)`, `blake3_final_xof_seek(st, offset, out_len)`,
  `blake3_final_xof_hex(st, out_len)`; one-shot bounded
  `blake3_xof_raw/hex(s, out_len)`, `blake3_keyed_xof_raw/hex(key, s, out_len)`,
  `blake3_derive_xof_raw/hex(context, s, out_len)`. ROOT output blocks are
  64 bytes and the first 32 bytes of offset 0 equal `blake3_final`.
- Full-tree helpers (arbitrary input/context length, no 256-chunk state cap):
  `blake3_full_raw/hex(s)`, `blake3_keyed_full_raw/hex(key, s)`,
  `blake3_derive_full_raw/hex(context, s)`,
  `blake3_full_xof_raw/hex(s, out_len)`,
  `blake3_full_xof_seek_raw(s, offset, out_len)`,
  `blake3_keyed_full_xof_raw/hex(key, s, out_len)`,
  `blake3_derive_full_xof_raw/hex(context, s, out_len)`
- Unbounded streaming state (no 256-chunk/256 KiB cap): `Blake3Stream`,
  `blake3_stream_init()`, `blake3_stream_keyed_init(key)`,
  `blake3_stream_derive_init(context)` (arbitrary-length context via the
  full-tree helper), `blake3_stream_update(st, data)` (mutates through
  `view mut`; splits at any byte boundary), `blake3_stream_output(st)`,
  `blake3_stream_final(st)`, `blake3_stream_final_hex(st)`,
  `blake3_stream_final_xof(st, out_len)`,
  `blake3_stream_final_xof_seek(st, offset, out_len)`,
  `blake3_stream_final_xof_hex(st, out_len)`,
  `blake3_stream_is_valid(st)`, and `blake3_stream_free(st)` to release heap
  stack nodes. One-shot unbounded helpers: `blake3_stream_raw/hex(s)`,
  `blake3_stream_xof_raw/hex(s, out_len)`. Tree stack depth is logarithmic in
  the chunk count while nodes are allocated/freed safely with `Box`, so
  streaming handles arbitrary lengths up to available memory.
- verify/check helpers: `blake3_hex_is_valid(s)` (exactly 64 lowercase hex
  chars), `blake3_verify_raw/hex(expected, s)`, bounded incremental
  `blake3_verify_state_raw/hex(state, expected)`, unbounded streaming
  `blake3_stream_verify_raw/hex(st, expected)`, `blake3_keyed_verify_hex`,
  `blake3_derive_verify_hex`, `blake3_full_verify_hex`,
  `blake3_keyed_full_verify_hex`, `blake3_derive_full_verify_hex`. All digest
  comparisons use `hash::constant_time_eq` (constant-time for equal-length
  digests).

Wrong-sized keys (anything other than 32 bytes), over-limit contexts/inputs
and tree-stack overflow in the bounded state fail closed: the state becomes
invalid and finalization/XOF reads return `""`; the unbounded stream rejects
wrong key sizes (`blake3_stream_is_valid` false, final `""`) but does not
impose a 256-chunk cap. The drivers check official BLAKE3 vectors for hash,
keyed, derive-key and 131-byte XOF output, streaming split equivalence, seek
slices, output descriptors, full-tree small equality, invalid-state paths and
constant-time compare helpers; the Python harness verifies full-tree vectors
across 1024/1025/2048/262144/262145-byte inputs and unbounded `Blake3Stream`
streaming over 300000-byte inputs split at 65- and 1025-byte boundaries for
hash/XOF/keyed/derive against libblake3 1.8.7. Unbounded streaming allocates
tree-stack nodes with `Box` and requires explicit `blake3_stream_free`
(failure to free leaks until process exit, like other heap containers); the
bounded `Blake3State` API remains for fixed 256 KiB capacity callers.

## `stdlib/compress.lore`

PackBits/TN1023-style run-length coding over raw byte strings:

- `rle_encode(s) -> str`: literal runs `0..=127` (`ctrl+1` bytes) and repeat
  runs `129..=255` (`257-ctrl` bytes, 2..=128); control byte `128` is never
  emitted
- `rle_decode(s) -> str`: inverse; malformed input returns the prefix decoded
  before the error
- `rle_is_valid(s) -> bool`: strict stream validation (truncated runs and
  control `128` rejected)
- `rle_roundtrips(s) -> bool`, `rle_savings(s) -> i64` (compressed minus raw
  length; negative means smaller)

Also provides a bounded-window LZ77/LZSS token codec (a real LZ77 subset,
but **not** DEFLATE):

- `lz77_encode(s) -> str`: 4-byte little-endian token count header, then
  groups of up to 8 tokens prefixed by a flag byte (bit `i`, LSB first, 1 =
  match); literal = 1 byte, match = 1 byte `length - 3` (3..=258) plus 1 byte
  `distance - 1` (1..=256), overlapping copies allowed
- `lz77_decode(s) -> str`: inverse; malformed input returns the prefix decoded
  before the error
- `lz77_is_valid(s) -> bool`: complete stream with exact length, no trailing
  bytes and in-range back-references
- `lz77_roundtrips(s) -> bool`, `lz77_savings(s) -> i64`

RFC 1951 DEFLATE / RFC 1950 zlib / RFC 1952 gzip (pure Lang; LZ77 matches use
length 3..=258 and distance 1..=256):

- `deflate_fixed_encode(s) -> str`: raw stream with one final fixed-Huffman
  block (BFINAL=1, BTYPE=01)
- `deflate_dynamic_encode(s) -> str`: raw stream with one final dynamic-Huffman
  block (BTYPE=10). Literal/length and distance code lengths are optimal
  length-limited package-merge Huffman lengths under the RFC 1951 15-bit
  limits (unconstrained Huffman tree is used when its depth fits), code-length
  lengths are optimal under the 7-bit limit, codes are canonical and the
  code-length sequence is RLE-compressed with symbols 16/17/18. Output is
  deterministic.
- `deflate_encode(s) -> str`: adaptive raw stream choosing the smallest of
  stored, fixed-Huffman and dynamic-Huffman final blocks in bits (ties prefer
  dynamic, then fixed, then stored; stored blocks split at 65535 bytes)
- `deflate_fixed_decode(s) -> str`: decodes any sequence of stored (BTYPE=00),
  fixed (BTYPE=01) and dynamic (BTYPE=10) blocks; malformed input returns the
  decoded prefix
- `deflate_fixed_is_valid(s) -> bool`: exact stream check (no trailing bytes)
- `deflate_fixed_roundtrips(s) -> bool`
- `zlib_compress(s) -> str`: `0x78 0x01` header + adaptive DEFLATE +
  big-endian Adler-32 (`hash::adler32`) trailer; `zlib_compress_dynamic(s)`
  forces a dynamic block
- `zlib_compress_dict(s, dict) -> str`: `0x78 0x20` header, big-endian Adler-32
  dictionary id, adaptive DEFLATE that may reference the last 256 bytes of
  `dict`, and Adler-32 of `s`
- `zlib_decompress(s) -> str`, `zlib_is_valid(s) -> bool` (header, exact
  DEFLATE stream and matching Adler-32), `zlib_decompress_dict`,
  `zlib_is_valid_dict`, `zlib_roundtrips(s) -> bool`
- `gzip_compress(s) -> str`: 10-byte header (mtime 0, OS 255) + adaptive
  DEFLATE + little-endian CRC-32 + ISIZE trailer; `gzip_compress_dynamic(s)`
  forces a dynamic block
- `gzip_decompress(s) -> str`, `gzip_is_valid(s) -> bool`: single or
  concatenated RFC 1952 members with optional header fields
  FEXTRA/FNAME/FCOMMENT/FHCRC, per-member CRC-32/ISIZE validation, rejects
  reserved flags, malformed/truncated payloads and trailing garbage
- Explicit results: `CompressResult { data, ok, error }`,
  `zlib_decompress_checked`, `zlib_decompress_dict_checked`,
  `gzip_decompress_checked`; status codes `COMPRESS_OK=0`,
  `COMPRESS_ERR_MALFORMED=1`, `COMPRESS_ERR_TRUNCATED=2`,
  `COMPRESS_ERR_CHECKSUM=3`, `COMPRESS_ERR_DICTIONARY=4`,
  `COMPRESS_ERR_TRAILING=5`, `COMPRESS_ERR_UNSUPPORTED=6`

Online/chunked states:

- `ZlibEncoder`: `zlib_encoder_init()`, `zlib_encoder_init_dict(dict)`,
  `zlib_encoder_update(enc, data) -> ZlibEncoder`,
  `zlib_encoder_output(enc) -> str` (complete bytes emitted so far, a prefix
  of the final stream), `zlib_encoder_final(enc) -> str`. Each non-empty
  update immediately emits one non-final stored/fixed/dynamic block (smallest
  for that chunk with retained 256-byte history); finalization appends an
  empty final block and Adler-32 trailer. Bytes are deterministic for a given
  chunk sequence; output may differ from one-shot `zlib_compress` because block
  boundaries follow update calls.
- `GzipEncoder`: same pattern with `gzip_encoder_init`,
  `gzip_encoder_update`, `gzip_encoder_output`, `gzip_encoder_final`; header is
  emitted at init and CRC-32/ISIZE are incremental.
- `ZlibDecoder`/`GzipDecoder` (`init`, `init_dict`, `update`, `final`,
  `is_valid`, `finish`) are true per-chunk streaming decoders: `update`
  retains the partial bit buffer, active Huffman tables, stored-block
  remaining bytes, decoded history/dictionary and gzip member state across
  calls, and emits decoded output as soon as literals/matches complete.
  `zlib_decoder_output(dec)`/`gzip_decoder_output(dec)` return the decoded
  prefix available so far (deterministic, retained across updates);
  `zlib_decoder_error(dec)`/`gzip_decoder_error(dec)` expose the streaming
  error code (`COMPRESS_OK` until failure). `final` returns the complete
  output only when valid (`""` otherwise); `finish` returns
  `CompressResult { data, ok, error }` with the decoded prefix and registered
  `COMPRESS_ERR_*` code (`TRUNCATED`, `CHECKSUM`, `TRAILING`, `MALFORMED`,
  `DICTIONARY`). Gzip supports concatenated members split at arbitrary
  header/trailer boundaries with per-member CRC-32/ISIZE validation.

Bounded RFC 8878 zstd subset (real compressed-block encoding and bounded
decoding):

- `zstd_compress(s) -> str`: deterministic single-segment frame with 8-byte
  Frame_Content_Size and a validated XXH64 content checksum (low 32 bits,
  little-endian). Input is split into 8192-byte blocks; each block is encoded
  as the smallest of Raw (type 0), RLE (type 1, same-byte blocks), or
  Compressed (type 2) with bounded-window LZ77 sequences (65536-byte lookback,
  4-byte minimum match, at most 2048 sequences per block), predefined FSE
  sequence tables, repeat-offset codes when applicable (initial history
  offsets 1/4/8, updated across sequences and blocks), and Raw, RLE, or
  direct-weight Huffman literal sections (single-stream for <=1023 bytes,
  4-stream otherwise; alphabets with maximum literal symbol >128 use Raw/RLE
  literals). No dictionary is used.
- `zstd_compress_dict(s, dict) -> str`: same deterministic frame using `dict`
  as a bounded raw-content dictionary history prefix (no dictionary header or
  id is emitted; `dict` must be <= `ZSTD_DICT_MAX` = 131072 bytes or `""` is
  returned; encoder lookback remains 65536 bytes).
- `zstd_decompress(s) -> str`, `zstd_is_valid(s) -> bool`,
  `zstd_decompress_checked(s) -> CompressResult`, `zstd_roundtrips(s) -> bool`:
  decode one or more concatenated zstd frames and/or skippable frames
  (`0x50..0x5F 0x2A 0x4D 0x18` magic plus bounded 32-bit content size, which
  is skipped exactly; an all-skippable stream is valid with empty output),
  resetting repeat offsets, Huffman and FSE sequence tables per frame. Each
  frame decodes Raw (type 0) and RLE (type 1) blocks and compressed blocks
  (type 2), including Raw/RLE/Huffman/treeless literal sections (direct or
  FSE-compressed Huffman weights, single-stream or 4-stream Huffman content),
  FSE sequence tables (predefined, RLE, FSE-compressed, and repeat from the
  previous compressed block), sequence execution with repeat-offset history
  across blocks, single/non-single segment headers with optional content
  size, window/offset/Frame_Content_Size validation, and per-frame XXH64
  content checksum validation. Compressed blocks are bounded to 131072
  regenerated bytes, 43690 sequences per block, 11-bit Huffman tables, and
  documented FSE accuracy limits (LL/ML 9, OF 8, Huffman weights 6); malformed
  weights/tables/codes/states/bounds/trailing bits and treeless literals
  without a previous Huffman table or Repeat_Mode without previous sequence
  tables fail with `COMPRESS_ERR_MALFORMED`, truncation with
  `COMPRESS_ERR_TRUNCATED`, checksum mismatches with `COMPRESS_ERR_CHECKSUM`,
  trailing non-frame bytes (including non-magic frames after a valid frame)
  with `COMPRESS_ERR_TRAILING`, and nonzero dictionary ids with
  `COMPRESS_ERR_DICTIONARY`.
- `zstd_decompress_dict(s, dict) -> str`, `zstd_is_valid_dict(s, dict) -> bool`,
  `zstd_decompress_dict_checked(s, dict) -> CompressResult`: raw-content
  dictionary decoding using `dict` as bounded history before each frame; no
  formatted dictionary header/id or trained entropy tables are parsed.
  `dict` must be <= `ZSTD_DICT_MAX` = 131072 bytes (larger dictionaries fail
  with `COMPRESS_ERR_UNSUPPORTED`); frames declaring a nonzero dictionary id
  still fail with `COMPRESS_ERR_DICTIONARY` and a declared zero id is
  malformed. Match offsets into the raw dictionary may reach the full
  dictionary while offsets into decoded frame output still obey the frame
  window; checksum validation covers decoded content only.

- Streaming zstd states: `ZstdEncoder` (`zstd_encoder_init`,
  `zstd_encoder_init_dict(dict)`, `zstd_encoder_update`, `zstd_encoder_output`,
  `zstd_encoder_error`, `zstd_encoder_final`) emits one deterministic
  non-single-segment frame with a 65536-byte window descriptor: each update
  emits one non-final 8192-byte block for every complete block available,
  retaining a 65536-byte rolling history and repeat offsets across blocks;
  `output` returns the complete emitted prefix and `final` appends the final
  block (possibly empty). Streaming frames omit Frame_Content_Size and the
  content checksum; raw dictionary prefixes trim to the last 65536 bytes and
  dictionaries over `ZSTD_DICT_MAX` fail closed with
  `COMPRESS_ERR_UNSUPPORTED`. `ZstdDecoder` (`zstd_decoder_init`,
  `zstd_decoder_init_dict`, `zstd_decoder_update`, `zstd_decoder_output`,
  `zstd_decoder_error`, `zstd_decoder_final`, `zstd_decoder_is_valid`,
  `zstd_decoder_finish`) parses frame/skippable headers and complete
  raw/RLE/compressed blocks incrementally, retaining frame Huffman/FSE/repeat
  state, decoded history, checksum tracking and partial input across arbitrary
  chunk boundaries; decoded output is exposed per completed block, and
  malformed/truncated/trailing/dictionary/checksum failures use the same
  `COMPRESS_ERR_*` codes as one-shot decoding.

The harness cross-checks zlib/gzip streams, online encoder prefixes and
per-chunk streaming decoder prefixes/failures with Python `zlib`/`gzip`
(including stored/fixed/dynamic/dictionary frames and concatenated gzip
members split byte-by-byte), verifies stored/fixed/dynamic block selection
and deterministic optimal dynamic output (including a skewed stream where
dynamic beats fixed), verifies zstd encoder output (sequence blocks,
RLE/raw blocks, single/4-stream Huffman literals, repeat-offset codes
verified by decoding emitted offset symbols, checksums, multi-block inputs,
block-boundary sizes, random fallback) with Python `compression.zstd`,
decodes Python `compression.zstd` compressed/checksummed frames (small/edge
data, 4-stream Huffman literals, FSE-compressed tables, multi-block repeat
tables/offsets, crafted treeless handoff frames, concatenated frames and
skippable frames, and raw-content dictionary frames including dictionary
sizes through `ZSTD_DICT_MAX`) and crafted RLE/raw-literal/checksummed
compressed-block frames through both VM and native with parity, and checks
malformed/checksum/concatenation/skippable/dictionary-size/dictionary-id zstd
failures. Remaining gaps: formatted/trained zstd dictionaries with dictionary
ids or entropy tables (rejected with `COMPRESS_ERR_DICTIONARY` or
`COMPRESS_ERR_UNSUPPORTED`), treeless literal emission by the encoder, and zstd
performance benchmarks.

## `stdlib/unicode.lore`

UTF-8 utilities over byte strings (no Unicode tables or libc):

- `utf8_is_valid(s)`, `char_len(lead) -> i32`, `invalid_codepoint()`
- `utf8_decode_at(s, start) -> u32`, `codepoint_at(s, index) -> u32`,
  `codepoint_byte_len`, `byte_offset_of`
- `codepoint_count(s) -> i32` (`-1` for invalid UTF-8)
- `utf8_encode(cp) -> str` (`""` for surrogates/out-of-range),
  `utf8_slice(s, start_cp, count_cp) -> str`
- `utf8_error_offset(s) -> i32` (byte offset of first malformed byte, `-1`
  when valid), `utf8_valid_prefix(s) -> usize` (longest valid byte prefix)
- `ascii_lower(s)`, `ascii_upper(s)` (bytes >= 128 unchanged)
- `to_lower(s)`, `to_upper(s)`: deterministic Unicode 16.0 simple one-to-one
  lower/upper mappings across BMP and supplementary-plane scripts (ASCII,
  Latin-1/Extended, Greek, Cyrillic, Armenian, Georgian, Cherokee, Deseret,
  Osage, Adlam, fullwidth and other cased blocks); multi-code-point
  expansions remain outside simple mapping; invalid UTF-8 input is returned
  unchanged
- `is_combining_mark(cp)`, `is_regional_indicator(cp)`
- Approximate UAX #29 grapheme clusters: `grapheme_byte_len_at`,
  `grapheme_count` (`-1` invalid UTF-8), `grapheme_offset`,
  `grapheme_slice`. Handles CRLF, common combining/variation-selector/emoji-
  modifier ranges, ZWJ joins and paired regional-indicator flags; it does not
  implement the full UAX #29 property tables (Hangul jamo, Indic conjuncts,
  spacing marks, prepend/control classes)
- `utf8_byte_len(cp) -> i32` (1..4 or 0 for invalid scalars),
  `utf8_chunk_prefix_len(s, max_bytes) -> usize` (largest code-point-aligned
  prefix), `utf8_replace_invalid(s, replacement) -> str` (lossy replacement)
- `is_ascii_codepoint(cp)`, `is_whitespace_codepoint(cp)` (common Unicode
  whitespace set), `capitalize(s)`, `swap_ascii_case(s)`
- `grapheme_at(s, index) -> str` (cluster string, `""` when out of range)
- `format_codepoint(cp) -> str` (`U+00E9`, uppercase hex, at least 4 digits)
- Streaming validation: `Utf8Stream { pending, processed, error_offset }`,
  `utf8_stream_init()`, `utf8_stream_update(st, chunk) -> Utf8Stream` (buffers
  at most three trailing bytes of an incomplete sequence across chunks;
  records the absolute first malformed byte), `utf8_stream_finish(st)` (turns
  a pending truncated sequence into an error at its start offset),
  `utf8_stream_is_valid(st)`, `utf8_stream_error_offset(st)`

Validation rejects overlong encodings, UTF-16 surrogates, truncated sequences
and code points above U+10FFFF. Full Unicode case mapping (expansions such as
U+00DF -> `SS`, U+0130, titlecase, other scripts), normalization, and exact
grapheme segmentation/collation are not implemented.

## `stdlib/json.lore`

Subset: `null`, booleans, numbers (leading-zero and exponent checks), strings
with `\" \\ \/ \b \f \n \r \t \uXXXX` escapes, arrays and objects.

- Bounded typed AST: `JsonTree` stores at most `JSON_MAX_NODES` (256) nodes and
  nests containers at most `JSON_MAX_DEPTH` (32) levels; `parse(s) ->
  JsonResult { ok, code, offset, value }` rejects inputs longer than
  `JSON_MAX_INPUT` (65536 bytes), malformed syntax/escapes/numbers, trailing
  content, duplicate object keys (compared after string decoding), excessive
  depth and node overflow with explicit `JSON_ERR_*` codes and byte offsets.
  On failure `ok = false` and `value` is an empty tree. Strings decode through
  `decode_string` (surrogate pairs included); number nodes preserve their
  exact validated token spelling.
- AST node kinds: `JsonKind { Invalid, Null, Bool, Number, String, Array,
  Object }`; `root_kind`, `kind_at`, `kind_name`, `node_count`
- AST builders: `null_value`, `bool_value`, `string_value`, `number_value`
  (validates raw number token), `array_value`, `object_value`, `array_append`
  and `object_put` (bounded copies; duplicate keys/type/capacity failures
  return explicit errors and leave the input tree unchanged)
- AST traversal/lookup: `string_at`, `number_at`, `bool_at`, `key_at`,
  `child_count`, `child_at`, `array_get`, `object_get`, `object_has`
  (document-order sibling links; missing/invalid lookups return `-1`/`""`/
  `false` and `kind_at` returns `JsonKind::Invalid`)
- AST serialization: `write_compact(tree)` and `write_pretty(tree, indent)`
  serialize valid trees (strings are re-escaped via `quote`; numbers keep
  their token spelling; object members stay in insertion/document order;
  `indent` clamps to `0..=8`; empty containers stay `[]`/`{}`); invalid/empty
  trees serialize to `""`; `error_message(code)` names error codes
- Checked typed extraction (status codes `JSON_ERR_TYPE`, `JSON_ERR_MISSING`,
  `JSON_ERR_RANGE`, `JSON_ERR_NUMBER`, `JSON_ERR_OVERFLOW`,
  `JSON_ERR_NOT_INTEGER`): `extract_object`/`extract_array` (`JsonNodeResult
  { ok, code, node }`), `object_field`/`array_element` (`JsonNodeResult`),
  `extract_string` (`JsonStringResult`), `extract_i64`/`extract_u64`
  (`JsonI64Result`/`JsonU64Result`; fraction/exponent tokens report
  `JSON_ERR_NOT_INTEGER`, out-of-range integers report `JSON_ERR_OVERFLOW`),
  `extract_bool` (`JsonBoolResult`) and `extract_null` (`JsonStatus`). These
  return explicit statuses instead of sentinel values; out-of-range nodes are
  `JSON_ERR_RANGE` and wrong kinds are `JSON_ERR_TYPE`.
- Chunked streaming parser: `JsonStreamParser` (owned tree + fixed 32-level
  container stack), `stream_new()`, `stream_update(&mut parser, chunk) ->
  JsonStreamStatus { ok, code, offset, done }`, `stream_status(&parser) ->
  JsonStreamStatus`, and `stream_finish(&mut parser) -> JsonStreamResult { ok,
  code, offset, value }`. Input is processed byte-by-byte across arbitrary
  slices/chunk boundaries with no whole-document buffer and no
  `JSON_MAX_INPUT` cap, so streamed input may exceed 64 KiB. The produced tree
  is still bounded by `JSON_MAX_NODES` (256) and `JSON_MAX_DEPTH` (32);
  scalar string/number spellings are retained in memory (so value size is
  proportional to scalar content), and offsets are `i64`. Errors match
  `parse`'s deterministic codes/offsets (syntax/escapes/numbers, duplicate
  decoded keys, trailing content, depth/capacity); once an error is recorded,
  later updates leave it unchanged, `stream_finish` is idempotent, and
  updates after a successful finish reject non-empty chunks with
  `JSON_ERR_TRAILING`. Empty chunks are accepted.
- Legacy tokenizer/scanner: `scan_string(s, start) -> i32`, `scan_number(s,
  start) -> i32` (end offset or `-1`), `parse_value(s, start) -> i32`
- Legacy validation: `validate(s) -> bool` (exactly one value, optional
  surrounding whitespace, no trailing content; syntax only, so duplicates are
  accepted)
- Legacy serializer: `escape_string`, `quote`/`string`, `number_i64`/
  `number_i32`/`number_u64`, `boolean`, `null`, `array_empty`,
  `array_values(values: view [str], count)`,
  `object_entries(keys: view [str], values: view [str], count)`,
  `object_empty`, `compact(s)` (validates, then removes insignificant
  whitespace while preserving string contents), and `pretty(s, indent)`
  (validates, then formats containers with newlines and `indent` spaces per
  level clamped to `0..=8`; strings/numbers are preserved verbatim and empty
  containers stay `[]`/`{}`). `array1`/`array2`/`array3` and
  `object1`/`object2` are deprecated arity-suffixed wrappers; migrate to
  `array_values`/`object_entries` with local `str[N]` arrays (and matching
  count; views must be addressable locals, overrun traps `R0001`).
- String token decoding: `DecodedString { ok, text }` and
  `decode_string(token)` unescape one complete quoted JSON string into raw
  UTF-8, decoding `\b \f \n \r \t \" \\ \/` and `\uXXXX` including surrogate
  pairs; lone surrogates and malformed tokens return `ok = false`, `text = ""`
- Legacy value builders accept already-encoded JSON strings

`compact`/`pretty` copy string escape sequences verbatim (including escaped
surrogates) rather than normalizing them; decode via `decode_string` or parse
with `parse`/`write_compact` when normalized Unicode scalar values are needed.
The fixed AST (`JsonTree`) is fixed-capacity (no heap/growable arena), and its
legacy parse/scanner paths pass raw non-ASCII bytes through without UTF-8
validation (matching `decode_string`). The fixed-tree streaming parser still
materializes into that bounded tree (so >256 nodes or >32 nesting levels fail
with `JSON_ERR_CAPACITY`/`JSON_ERR_DEPTH` rather than growing), is not
zero-copy.

- Growable bounded DOM: `JsonDom` is an owned Box-backed chunked tree
  (`JSON_DOM_CHUNK_NODES` = 64 nodes per chunk) with explicit allocation and
  cleanup. Strict limits: `JSON_DOM_MAX_NODES` (512), `JSON_DOM_MAX_DEPTH` (64
  nested containers), `JSON_DOM_MAX_INPUT` (262144 bytes for `dom_parse`),
  `JSON_DOM_MAX_STRING_BYTES` (131072 per decoded string/key/number spelling)
  and `JSON_DOM_MAX_TEXT_BYTES` (262144 aggregate text bytes). New error codes:
  `JSON_ERR_SIZE` (15, any string/text/number size cap) and `JSON_ERR_UTF8`
  (16, malformed UTF-8 in a decoded string/key). Callers must consume the
  handle with `dom_free`; `dom_new_null`/`dom_new_bool`/`dom_new_array`/
  `dom_new_object` return a DOM directly, `dom_new_string`/`dom_new_number`/
  `dom_parse` return `JsonDomResult { ok, code, offset, value }`, and
  `value` always owns a DOM (empty with zero nodes on failure and still freed
  with `dom_free`). Roots are node 0; indices remain stable as chunks grow;
  `dom_node_count`, `dom_total_text_bytes`, `dom_chunk_count`, `dom_is_valid`
  inspect structure. `dom_parse` enforces all limits, rejects duplicate object
  keys after string decoding, validates strict UTF-8 in decoded strings/keys,
  validates escapes/surrogate pairs via `decode_string`, preserves exact
  validated number token spelling, and reports deterministic codes/offsets;
  leading-zero tokens such as `01` fail as trailing content after `0` at the
  first extra byte (matching `parse`), while builder number inputs require one
  exact token (`JSON_ERR_NUMBER`).
- DOM builders: `dom_array_append_null`/`_bool`/`_number`/`_string`/`_array`/
  `_object` and `dom_object_put_null`/`_bool`/`_number`/`_string`/`_array`/
  `_object` mutate in place and return `JsonNodeResult { ok, code, node }`;
  failures leave the tree unchanged and report `JSON_ERR_TYPE`,
  `JSON_ERR_RANGE`, `JSON_ERR_DEPTH`, `JSON_ERR_CAPACITY`,
  `JSON_ERR_DUPLICATE_KEY`, `JSON_ERR_SIZE`, `JSON_ERR_UTF8` or
  `JSON_ERR_NUMBER` as applicable.
- DOM accessors and extraction: `dom_kind_at`/`dom_root_kind` (`Invalid` out
  of range), `dom_key_at`, `dom_child_count`, `dom_child_at` (`-1` sentinel),
  checked `dom_get_child`, `dom_extract_object`/`dom_extract_array`,
  `dom_object_field`/`dom_object_has`/`dom_array_element`,
  `dom_extract_string`/`dom_extract_bool`/`dom_extract_null` and
  `dom_extract_i64`/`dom_extract_u64` reuse the fixed-tree typed result structs
  and status semantics (`JSON_ERR_RANGE`/`TYPE`/`MISSING`/`NUMBER`/
  `NOT_INTEGER`/`OVERFLOW`).
- DOM serialization/equality: `dom_write_compact` and `dom_write_pretty`
  canonicalize valid DOMs (decoded strings/keys re-escaped via `quote`, exact
  number tokens, document order, empty containers `[]`/`{}`, `""` for
  invalid/empty); `dom_equal` compares exact kinds, decoded string/key bytes,
  exact number-token spellings and ordered children (deterministic; invalid or
  empty DOMs compare false).
- Growable streaming parse: `JsonDomStreamParser`,
  `dom_stream_new`/`dom_stream_update`/`dom_stream_status`/
  `dom_stream_finish`/`dom_stream_take`/`dom_stream_free` process arbitrary
  byte chunks without a whole-document buffer or input-length cap, with `i64`
  offsets and sticky deterministic errors; the produced DOM remains bounded by
  the DOM node/depth/string/text limits. `dom_stream_finish` returns
  `JsonDomStreamResult { ok, code, offset }`, the parser continues to own the
  DOM until `dom_stream_take` (transfers ownership; caller calls `dom_free`) or
  `dom_stream_free`; `dom_stream_write_compact`/`dom_stream_write_pretty`/
  `dom_stream_node_count` inspect the parser-owned tree. Post-finish non-empty
  chunks report `JSON_ERR_TRAILING`.
- Tree/DOM-to-writer canonical emission: `tree_to_writer(&mut w, tree)` and
  `dom_to_writer(&mut w, &dom)` drive the existing `JsonWriter` events and
  finish the document; compact/pretty output matches the corresponding
  serializers, invalid inputs fail `JSON_ERR_SYNTAX`, and DOMs deeper than the
  writer's fixed 32-level stack fail closed with `JSON_ERR_DEPTH` (use
  `dom_write_*` for deeper DOMs). `writer_new_capture`/
  `writer_new_capture_pretty`/`writer_captured` add an explicit optional
  capture sink; default writers still emit chunks without buffering a full
  document.

- Event-based chunked streaming writer: `JsonWriter` (fixed 32-level container
  stack, no full output buffer), `JsonWriteStatus { ok, code, offset, chunk }`,
  `writer_new()`, `writer_new_pretty(indent)` (indent clamped `0..=8`),
  `writer_begin_array`/`writer_end_array`,
  `writer_begin_object`/`writer_end_object`, `writer_key`, `writer_string`,
  `writer_number` (validates an exact `scan_number` token), `writer_i64`,
  `writer_u64`, `writer_bool`, `writer_null`, and `writer_finish`. Every event
  takes `&mut JsonWriter` and returns the bytes emitted by that event in
  `chunk`; `offset` is the total output offset after success (or the rejection
  offset on failure). Strings/keys are escaped with `quote`. State errors use
  `JSON_ERR_STATE` (14), malformed number tokens use `JSON_ERR_NUMBER`, and
  depth overflow uses `JSON_ERR_DEPTH`; errors are sticky and fail closed.
  `writer_finish` requires exactly one complete root value, is idempotent, and
  rejects later events with `JSON_ERR_STATE`. Accessors:
  `writer_total`, `writer_depth`, `writer_error`, `writer_finished`. Pretty
  writer output matches `write_pretty` for the same tree.
- Remaining JSON limits: no DOM-builder callbacks/reflection mapping, no f64
  or arbitrary-precision integer extraction helper, no truly unbounded AST
  (the growable DOM still enforces strict node/depth/size caps and explicit
  `dom_free` cleanup), fixed `JsonTree`/`JsonStreamParser` remain bounded at
  256 nodes/32 levels, and legacy scanner/AST/writer string paths still
  pass raw non-ASCII bytes through without UTF-8 validation (the growable DOM
  parse/build paths validate UTF-8 and report `JSON_ERR_UTF8`); `JsonWriter`
  keeps its fixed 32-level stack and optional full-output capture is explicit,
  not default.

## `stdlib/csv.lore`

RFC 4180 subset with quoted fields and embedded newlines:

- `row_count(text)`, `row_at(text, row)`, `row_field(text, row, col)` (quoted
  fields may contain CR/LF; LF outside quotes ends a record and a trailing LF
  does not add an empty record); these and `field_count(line)`/
  `field_at(line, col)` preserve the original lenient comma/double-quote
  defaults (`""` escapes, commas and newlines inside quotes)
- Streaming immutable cursor `CsvReader`: `csv_reader_new(text)` (legacy
  lenient defaults), `csv_reader_configured(text, cfg) -> CsvReaderInit { ok,
  code, reader }`, `csv_reader_pos`, `csv_reader_remaining`,
  `csv_reader_eof`, `csv_reader_header`, `csv_reader_error`, and
  `csv_reader_next(r) -> CsvRead { record, next, done, ok, code, offset,
  line, column, header }` (record excludes its trailing LF/CRLF; `done = true`
  at end of input; `offset` is the record start on success or the exact
  failing byte offset on error; error `line`/`column` are 1-based byte
  positions and errors are sticky on `next`)
- `CsvConfig { delimiter, quote, escape, double_quote, newline, strict,
  header }` built by `csv_config_new()` (comma, `"`, no escape byte, doubled
  quotes enabled, `CSV_EOL_ANY`, strict, no header). `escape != 0` enables a
  backslash-style escape byte inside quoted fields (escaping the next byte;
  a dangling escape fails in strict mode); `double_quote` controls `""`
  unescaping. Newline policies `CSV_EOL_ANY` (LF/CRLF), `CSV_EOL_LF`, and
  `CSV_EOL_CRLF` reject bare CR/LF with `CSV_ERR_BARE_CR`/
  `CSV_ERR_BARE_LF`. `header = true` consumes the first record into the
  cursor/result `header` and returns data records afterward. Invalid config
  (CR/LF delimiter/quote/escape, delimiter == quote, escape colliding with
  delimiter/quote, unknown newline policy) fails closed with
  `CSV_ERR_CONFIG`; strict quoting errors are `CSV_ERR_UNTERMINATED_QUOTE`,
  `CSV_ERR_UNQUOTED_QUOTE`, `CSV_ERR_CHAR_AFTER_QUOTE`, and
  `CSV_ERR_DANGLING_ESCAPE` (`CSV_OK` is 0, `CSV_ERR_CONFIG` is 1)
- `field_count_with(line, cfg)` / `field_at_with(line, index, cfg)` apply
  configured delimiter/quote/escape/doubling extraction; `csv_validate(text,
  cfg) -> CsvStatus { ok, code, offset, line, column }` validates the whole
  input under strict configuration; `csv_reader_from_read[R: io::Read](r,
  cfg)` builds a cursor from the remaining bytes of a static `Read` value
  (`StringReader`/`BufferedReader`) without hidden I/O
- `format_field(s)`, `format_row(fields: view [str], count)` (quote each
  field only when it contains `,`, `"`, CR or LF; views must reference an
  addressable local array; non-positive count yields `""`, overrun traps
  `R0001`)
- `format_row1`/`format_row2`/`format_row3` are deprecated arity-suffixed
  wrappers; migrate to `format_row` with a local `str[N]` and matching count

- Streaming CSV writer: `CsvWriter` state and `CsvWriteResult { ok, code,
  chunk, column, row }`; `csv_writer_new()` (comma delimiter, `"` quote, LF),
  `csv_writer_configured(delimiter, quote, crlf) -> CsvWriteInit { ok, code,
  writer }`, accessors `csv_writer_delimiter`, `csv_writer_quote`,
  `csv_writer_uses_crlf`, `csv_writer_column`, `csv_writer_row_count`,
  `csv_writer_error`, and events `csv_writer_field(&mut writer, value)` and
  `csv_writer_end_row(&mut writer)` emitting chunks (delimiter only between
  fields; quote/double-quote only when a field contains delimiter, quote, CR
  or LF; CRLF or LF row endings). Invalid configuration (CR/LF delimiter or
  quote, or delimiter == quote) fails with `CSV_ERR_CONFIG` and leaves the
  writer in a sticky error state; `CSV_OK` is 0. Writer output is readable by
  the configured strict reader with matching delimiter/quote/newline settings
  (default/custom writer round-trip tests).
- Incremental chunk-feed reader: `CsvFeedReader` (`csv_feed_new(cfg) ->
  CsvFeedInit { ok, code, reader }`, `csv_feed_update(&mut reader, chunk) ->
  CsvFeedStatus`, `csv_feed_next(&mut reader) -> CsvFeedRead { record,
  available, done, ok, code, offset, line, column, header }`,
  `csv_feed_finish(&mut reader) -> CsvFeedStatus`, accessors
  `csv_feed_header`, `csv_feed_error`, `csv_feed_pos`, `csv_feed_eof`). The
  resumable state machine parses bytes as chunks arrive, retains only the
  incomplete record/pending tail, waits across chunk boundaries for quote
  doubling, escape pairs and CRLF lookahead, enforces the same strict
  newline/quote/escape/header policies and exact offsets/line/column as
  `CsvReader`, emits complete records with `available = true`, reports
  `available = false, done = false` when more input is needed, drains final
  records/errors after `csv_feed_finish` until `done = true`, and rejects
  non-empty updates after finish with `CSV_ERR_STATE` (8).
- Writer escape/quoting policy: `csv_writer_configured_policy(delimiter,
  quote, escape, double_quote, quote_all, crlf) -> CsvWriteInit` and
  accessors `csv_writer_escape`, `csv_writer_double_quote`,
  `csv_writer_quotes_all`. Default/doubled-quote minimal quoting is preserved;
  `quote_all` quotes every field; `double_quote = false` requires a non-zero
  escape byte and emits `escape + quote` for embedded quotes (with `escape`
  collapsed in quoted fields); invalid CR/LF/equal delimiter/quote/escape or
  missing escape when doubling is disabled fail closed with `CSV_ERR_CONFIG`.
- Remaining CSV limits: delimiters/quotes/escapes are single bytes; the
  original `CsvReader` cursor still operates over immutable in-memory `str`
  input and its `Read` loader uses `read_all`, while `CsvFeedReader` provides
  the incremental state machine; `format_field`/`format_row` legacy helpers
  remain comma/doubled-quote only, and field extractors do not report
  per-field error spans (validation/errors come from the streaming reader,
  feed reader or `csv_validate`).

## `stdlib/toml.lore`

Line-oriented TOML 1.0 subset parser/validator, lookup, typed extraction and serializer helpers:

- `parse_status(s) -> ParseResult { ok, code, line, column, offset }` and
  `validate(s) -> bool`: deterministic status codes (`PARSE_OK`,
  `PARSE_ERR_SYNTAX`, `PARSE_ERR_VALUE`, `PARSE_ERR_STRING`,
  `PARSE_ERR_DUPLICATE_KEY`, `PARSE_ERR_DUPLICATE_TABLE`,
  `PARSE_ERR_CONFLICT`) with byte offset and 1-based byte line/column;
  comments, blank lines, LF/CRLF line endings, `[table]`/`[[array]]` headers,
  dotted keys, duplicate key/table and key/table conflict detection.
- Values: single-line and multi-line basic strings (`"""..."""`) with
  `\b \t \n \f \r \" \\ \uXXXX \UXXXXXXXX` escapes and line-ending
  backslash folding (backslash + optional horizontal whitespace + newline
  trims following whitespace/newlines; leading newline after the opener is
  trimmed; up to two unescaped quotes are allowed before the closer);
  single-line and multi-line literal strings ('''...''') with no
  escape processing; booleans; decimal integers (sign and `_` separators, no
  leading zeros); non-decimal integers `0x...`, `0o...`, `0b...` with `_`
  separators, case-insensitive hex digits, signed-i64 range checking,
  malformed-digit and underscore diagnostics; floats (`inf`, `nan` included);
  date-times/dates/times (`is_datetime`, `datetime_kind`); single-line and
  multi-line arrays (comments and trailing comma allowed); inline tables with
  nested inline tables/dotted keys.
- Lookup: legacy `find_value(s, table, key) -> i32`, `find_value_at(s, table,
  index, key)`, `has_key`, `get_raw`, `get_string` (decodes single/multi-line
  strings; non-strings returned raw), `get_i64` (decimal and `0x`/`0o`/`0b`;
  0 when absent/invalid), `parse_i64(raw)`, `parse_f64(raw)`, `get_f64`,
  `get_bool`, `get_raw_at`, `get_string_at`, `get_i64_at`, `get_f64_at`,
  `get_bool_at`, `array_table_count`, `section_count`, `section_at`.
  Legacy lookups now descend into inline tables. Indexed dotted query
  paths (`find_path`, `has_path`, `get_path_raw`, `get_path_string`,
  `get_path_i64`, `get_path_f64`, `get_path_bool`) address inline tables,
  inline arrays, and nested arrays-of-tables with `[index]` suffixes, e.g.
  `products[1].reviews[0].stars` or `t.tab.arr[2].w`; malformed/out-of-range
  paths yield `-1`/absent/0.
- Typed extraction/schema: `value_kind(raw) -> i32` with `VALUE_INVALID`,
  `VALUE_STRING`, `VALUE_INTEGER`, `VALUE_FLOAT`, `VALUE_BOOL`,
  `VALUE_DATETIME`, `VALUE_ARRAY`, `VALUE_INLINE_TABLE` (plus `VALUE_TABLE`
  for generic AST table nodes; schema rules accept either table constant for
  a `Table` node);
  `FieldValue { found, kind, raw, string_value, i64_value, f64_value,
  bool_value }` via `get_field`, `get_field_at`, `get_field_path`; single-field
  schema helpers `check_field_kind(s, path, expected)`,
  `check_table_field_kind`, `check_table_field_kind_at` returning `SCHEMA_OK`,
  `SCHEMA_MISSING` or `SCHEMA_WRONG_KIND`.
- Generic bounded AST: `TomlKind { Invalid, String, Integer, Float, Bool,
  Datetime, Array, Table }`, `TomlTree` (root table node 0, at most
  `TOML_MAX_NODES` = 128 nodes and `TOML_MAX_DEPTH` = 32 nesting levels), and
  `parse_tree(s) -> TomlTreeResult { ok, code, line, column, offset, value }`.
  `parse_tree` runs the same validation core as `parse_status`, so duplicate
  keys/tables, key/table conflicts and dotted-key conflicts report identical
  codes/offsets; tree-only overflow fails with `PARSE_ERR_CAPACITY` (7) /
  `PARSE_ERR_DEPTH` (8) and failed parses return an empty root-only tree.
  Nodes keep decoded strings, exact scalar literals, member keys, source byte
  offsets (`tree_offset_at`), and document-order children: `tree_node_count`,
  `tree_root_kind`, `tree_kind_at`/`tree_kind_name`, `tree_text_at`,
  `tree_key_at`, `tree_child_count`/`tree_child_at`, `tree_table_get`,
  `tree_array_get`. Arrays of tables are `Array` nodes containing `Table`
  elements; nested tables are `Table` children. `write_tree(tree)` emits
  deterministic TOML (root entries first, then `[table]`/`[[array]]` sections;
  scalar literals reused; strings re-quoted; invalid trees produce `""`) and
  round-trips through `parse_tree` with stable text.
- Growable bounded DOM: `TomlDom` is a Box-backed chunked TOML tree
  (`TomlDomChunkSlot`/`TomlDomChunk`/`TomlDomState`) with explicit `dom_free`
  and configurable `TomlDomLimits` (`max_nodes`, `max_depth`,
  `max_string_bytes`, `max_text_bytes`, `max_input`; `dom_limits_default()`
  uses the global hard maxima `TOML_DOM_MAX_NODES` = 1024,
  `TOML_DOM_MAX_DEPTH` = 64, `TOML_DOM_MAX_INPUT` = 262144,
  `TOML_DOM_MAX_STRING_BYTES` = 131072, `TOML_DOM_MAX_TEXT_BYTES` = 262144,
  with `TOML_DOM_CHUNK_NODES` = 64 nodes per chunk). `dom_parse(s)` /
  `dom_parse_limited(s, limits) -> TomlDomResult { ok, code, line, column,
  offset (i64), value }` share the parser/registry with `parse_tree`;
  invalid limits fail `PARSE_ERR_LIMITS` (12), input over `max_input` fails
  `PARSE_ERR_INPUT_LIMIT` (10) at offset `max_input`, node overflow fails
  `PARSE_ERR_CAPACITY` (7), depth overflow `PARSE_ERR_DEPTH` (8), and
  per-string/per-text overflow `PARSE_ERR_SIZE` (11). Failed parses clear the
  DOM to zero nodes (`dom_is_valid` false, safe accessors), while valid DOMs
  expose `dom_is_valid`, `dom_node_count`, `dom_total_text_bytes`,
  `dom_chunk_count`, `dom_kind_at`, `dom_root_kind`, `dom_text_at`,
  `dom_key_at`, `dom_offset_at` (i64 source offset), `dom_child_count`,
  `dom_child_at`, `dom_table_get`, `dom_array_get`, and
  `dom_write_canonical(view TomlDom)` (same deterministic key-sorted canonical
  TOML as `write_canonical`, stable round-trip through `dom_parse` or
  `parse_tree`). In-place builders create or mutate any DOM:
  `dom_new_table()`/`dom_new_table_limits(limits) -> TomlDomResult` create an
  empty root table, `dom_table_put_{string,integer,float,bool,datetime,
  table,array}` and `dom_array_append_{string,integer,float,bool,datetime,
  table,array}` return `TomlDomNodeResult { ok, code, node }`, perform the
  same node/depth/string/text limit checks as parsing, validate float/date
  literals, reject duplicate table keys (`PARSE_ERR_DUPLICATE_KEY`) and wrong
  parent kinds/out-of-range parents (`PARSE_ERR_CONFLICT`), and assign node
  source offset `-1`. The growable streaming parser `TomlDomStreamParser`
  (`dom_stream_new`, `dom_stream_new_limits`, `dom_stream_status`,
  `dom_stream_update`, `dom_stream_finish -> TomlDomStreamResult`,
  `dom_stream_write_canonical`, `dom_stream_node_count`, `dom_stream_take`,
  `dom_stream_free`) has the same bounded 4096-byte pending statement
  (`PARSE_ERR_LIMIT` at global offset/line/column), unbounded total length
  with i64 global offsets, sticky errors, and enforces the DOM node/depth/
  size limits; failures leave the partial DOM owned by the parser until free
  and successful DOMs are transferred with `dom_stream_take`. The DOM is
  parse/stream/access/serialize only (no in-place builder API); the legacy
  fixed `TomlTree` API remains unchanged.
- Incremental/streaming parser: `TomlStreamParser` via `stream_new`,
  `stream_update(p, chunk) -> TomlStreamStatus { ok, code, offset, line,
  column, done }`, `stream_status(p)`, and `stream_finish(p) ->
  TomlStreamResult { ok, code, offset, line, column, value }`. Complete
  top-level statements are validated and inserted into a bounded `TomlTree`
  immediately as chunks arrive, preserving global byte offsets, document
  registry order, duplicate/conflict diagnostics and positions identical to
  `parse_tree` (including CRLF split across chunks, multiline strings/arrays,
  comments, and a final statement without newline). Only the current
  incomplete statement is buffered, bounded by `TOML_STREAM_MAX_PENDING` = 4096
  bytes (exceeding it fails with `PARSE_ERR_LIMIT` = 9 at the first byte past
  the limit); total input length is unbounded (`i64` offsets), while the
  output tree remains bounded by `TOML_MAX_NODES`/`TOML_MAX_DEPTH`. Errors are
  sticky with the first code/offset/line/column; `stream_finish` is idempotent
  and later non-empty updates fail with `PARSE_ERR_SYNTAX` at the total offset.
- Declarative schema validation: `SchemaRule { path, kind, required, min_i64,
  max_i64, min_len, max_len, min_f64, max_f64, has_float_range, pattern,
  has_pattern }`, fixed-capacity `Schema` (up to `SCHEMA_MAX_RULES` = 32 rules)
  via `schema_new`, `schema_count`, `schema_add` (`SchemaAdd { ok, schema }`;
  `ok = false` when full), rule constructors `schema_field`,
  `schema_int_range`, `schema_float_range`, `schema_string_len`,
  `schema_string_regex`, `schema_string_regex_len`, `schema_array_len`,
  `schema_table`, `schema_any`, and `validate_schema(s, schema) ->
  SchemaResult { ok, code, parse_code, rule, path, offset, line, column }`.
  Rule paths are dot-separated keys with `[]` fan-out over every array element
  (including nested arrays of tables, e.g. `products[].reviews[].stars`);
  segments may be bare keys or TOML-quoted keys (`"a.b"`, `'a b'`, escapes and
  all) so keys containing `.`/`[`/`]`/spaces are addressable (e.g.
  `items[].\"k[0]\"` or `"a.b".c`); empty arrays satisfy wildcard rules
  vacuously. A bare `*` segment matches exactly one table key; a bare `**`
  segment recursively matches zero or more path segments across tables and
  arrays of tables (e.g. `**.name`, `events[].**.when`, `env.**` matches the
  table itself and all descendants), with required recursive rules failing
  `SCHEMA_MISSING` when no complete match exists. Integer rules enforce inclusive `min_i64..=max_i64`; float rules
  enforce inclusive `min_f64..=max_f64` (NaN is never in range; NaN/non-finite
  bounds or min > max are bad rules); string and array rules enforce inclusive
  `min_len..=max_len` bounds (`< 0` disables a bound); regex rules require the
  bounded regex pattern to match the entire decoded string (`full_match`
  semantics) and report pattern compile errors before traversal. Status codes
  are `SCHEMA_OK`, `SCHEMA_MISSING`, `SCHEMA_WRONG_KIND`,
  `SCHEMA_OUT_OF_RANGE` (3), `SCHEMA_TOO_SHORT` (4), `SCHEMA_TOO_LONG` (5),
  `SCHEMA_PARSE_ERROR` (6, with the TOML parse code in `parse_code`),
  `SCHEMA_BAD_RULE` (7), `SCHEMA_BAD_PATTERN` (8, with `offset` = regex
  pattern byte offset and line/column 0), `SCHEMA_PATTERN_ERROR` (9, regex
  step/resource budget exhausted during validation) and
  `SCHEMA_PATTERN_MISMATCH` (10). Rules are checked in declaration order and
  array elements in document order; failures report the concrete path (with
  indices; non-bare keys are rendered quoted), node offset and 1-based
  line/column (`offset = -1` for missing optional/required fields and bad
  rule paths).
- Extended schema constraints and policies: `schema_string_enum(path,
  required, values, count)` restricts a decoded string to up to
  `SCHEMA_MAX_ENUM_VALUES` = 16 allowed values (`SCHEMA_ENUM_MISMATCH` = 11;
  invalid/excess count is `SCHEMA_BAD_RULE`); a bare `*` path segment is a
  one-segment dynamic-key wildcard (`env.*` checks every value in table
  `env`, quoted `"*"` remains a literal key); `schema_map_len(path, required,
  min_len, max_len)` bounds table entry counts (`SCHEMA_TOO_SHORT`/
  `SCHEMA_TOO_LONG`); `schema_map_key_regex(path, required, pattern, min_len,
  max_len)` validates every table key's byte length and full-string regex
  (`SCHEMA_PATTERN_*`); `schema_datetime_kind(path, required, expected_kind)`
  requires a specific `datetime_kind` (1..4, wrong kind is `SCHEMA_WRONG_KIND`,
  invalid expected kind is `SCHEMA_BAD_RULE`); `schema_date_range(path,
  required, min_date, max_date)` requires a local date (`YYYY-MM-DD`) in the
  inclusive lexicographic range (bounds must be valid local dates with
  `min <= max`); `schema_datetime_range(path, required, min_datetime,
  max_datetime)` requires an offset date-time (kind 1) in the inclusive
  chronological range after normalizing offsets to UTC instants with exact
  fractional-second comparison (bounds must be valid offset date-times with
  `min <= max`; local dates/times/date-times and strings are
  `SCHEMA_WRONG_KIND`, out-of-range is `SCHEMA_OUT_OF_RANGE`, bad bounds are
  `SCHEMA_BAD_RULE`). Local wall-clock ranges normalize fields with the same
  exact fractional comparison: `schema_local_datetime_range` requires local
  date-time kind 2 and `schema_local_time_range` requires local time kind 4
  (bounds must match the kind with `min <= max`, other temporal kinds/strings
  are `SCHEMA_WRONG_KIND`, out-of-range `SCHEMA_OUT_OF_RANGE`, bad bounds
  `SCHEMA_BAD_RULE`, and merge-combine detects non-overlapping/different-kind
  local ranges as `SCHEMA_CONFLICT`). `SchemaPolicy { unknown_keys, duplicate_rules }` with
  `schema_policy_new` (allow both), `schema_policy_closed` (reject unknown
  keys), constants `SCHEMA_UNKNOWN_ALLOW`/`REJECT` and
  `SCHEMA_DUP_ALLOW`/`REJECT`, and `validate_schema_with_policy(s, schema,
  policy)` adds closed-schema unknown-key rejection (`SCHEMA_UNKNOWN_KEY` =
  12, first unknown key in document order, wildcard/array paths cover keys)
  and duplicate-path rejection (`SCHEMA_DUPLICATE_RULE` = 13);
  `validate_schema` keeps its allow/allow behavior. `schema_merge(a, b,
  policy) -> SchemaMergeResult { ok, code, index, schema }` merges rule sets
  under `SCHEMA_MERGE_REJECT` (duplicate path -> `SCHEMA_CONFLICT` = 14),
  `SCHEMA_MERGE_FIRST`, `SCHEMA_MERGE_LAST` (replace earlier rule), or
  `SCHEMA_MERGE_COMBINE` (keep both constraints; obvious kind/int/float/enum/
  date-range/length conflicts -> `SCHEMA_CONFLICT`; rule-count overflow ->
  `SCHEMA_CAPACITY` = 15; failed merges return an empty schema).
- Serialization: `quote_string`, `quote_key`, `quote_multiline_string`
  (escapes quotes/backslashes/control bytes and emits a leading newline so any
  byte string round-trips), `entry_str`, `entry_multiline_str`, `entry_i64`,
  `entry_f64`, `entry_bool`, `entry_raw`, `entry_dotted_raw`, `header`,
  `header_array`, `array_strings`, `array_strings_multiline`,
  `inline_table_empty`, `inline_table1`, `inline_table2`,
  `format_hex_i64`/`format_oct_i64`/`format_bin_i64`,
  `entry_hex_i64`/`entry_oct_i64`/`entry_bin_i64` (non-negative values emit
  non-decimal literals; negative values fall back to decimal because TOML
  non-decimal literals cannot carry a sign), and
  `inline_table_entries(keys: view [str], values: view [str], count)`.
  `inline_table1`/`inline_table2` are deprecated arity-suffixed wrappers;
  migrate to `inline_table_entries` with local `str[N]` key/value arrays and
  matching count (overrun traps `R0001`). `write_canonical(tree)` emits
  deterministic canonical TOML with table members (including inline-table keys
  and nested sections) sorted byte-lexicographically, preserving array/array-
  of-tables element order, scalar literals and round-trip stability;
  `serialize_validated(s, schema, policy) -> SchemaWriteResult` validates under
  the schema/policy and returns the canonical text on success (`text = ""`
  and `SchemaResult`-style diagnostic fields on failure).

`table ""` denotes the root table; legacy dotted table arguments are matched
as key paths. Multi-line string content preserves LF/CRLF bytes other than the
trimmed leading newline and folded continuations. Remaining limits: the legacy
`TomlTree` remains fixed-capacity (128 nodes/32 levels) and the growable
`TomlDom` is bounded (hard maxima 1024 nodes/64 levels/262144 input/
131072 per string/262144 total text; builders have no remove/replace
operation beyond constructing fresh nodes; streaming DOM still buffers at most
4096 bytes for one incomplete statement and has no trait/callback loader); `write_tree`, `write_canonical`, and
`dom_write_canonical` normalize inline tables/arrays of inline tables into
standard sections when serializing (semantics/tree preserved, lexical form
normalized); schema is capped at 32 rules and 16 enum values, `**` matching
is recursive across tables/arrays with required recursive rules checked for
at least one complete match, offset datetime ranges require offset date-time
literals while local date-time/local time ranges compare normalized local
fields, schema merge
detects only obvious scalar conflicts and compares rule paths by exact path
string, closed-schema key coverage does not recurse through tables/arrays
unless explicit wildcard/fan-out segments are present, and regex constraints
inherit the regex engine's bounded backtracking limits;
legacy `array_table_count(s, table)` counts all matching headers across parent
array indices (use indexed `get_path_*`/`find_path` for per-element nested
lookup); serializer support for multi-line strings uses escaped basic strings
only, not literal strings.

## `stdlib/regex.lore`

Bounded regex engine with a compiled program and iterative backtracking VM.
The historical byte-oriented API and ASCII classes are preserved; Unicode
code-point matching is opt-in through the documented Unicode property,
`\u`/`\U`, and `(?i)` constructs:

- Existing span/bool API:
  - `matches(pattern, text) -> bool` (search anywhere)
  - `full_match(pattern, text) -> bool` (whole string)
  - `MatchSpan { found, start, end }` and `find(pattern, text) -> MatchSpan`
- Checked APIs with explicit errors and captures:
  - `RegexError { code, offset }` and `validate(pattern) -> RegexError`
  - `compile(pattern) -> RegexProgram` (compiled handle with `error`,
    `offset`, `groups`, `names[16]`, and bounded instruction arrays)
  - `MatchResult { ok, error, offset, found, start, end, group_count,
    starts[16], ends[16] }`
  - `search(pattern, text) -> MatchResult` and
    `search_limited(pattern, text, max_steps) -> MatchResult`
  - `full_search(pattern, text) -> MatchResult` and
    `full_search_limited(pattern, text, max_steps) -> MatchResult`
  - `search_program(prog, text)` and `full_search_program(prog, text)` reuse a
    compiled program (returning the same `MatchResult`/error codes)
  - `find_group(pattern, text, group) -> MatchSpan` (`0` = whole match)
  - Named captures: `group_name(prog, group) -> str`,
    `group_index(prog, name) -> i32` (`-1` absent), and
    `find_named_group(pattern, text, name) -> MatchSpan`
  - `error_message(code) -> str` and error/limit constants (`ERROR_OK`,
    `ERROR_MALFORMED`, `ERROR_UNSUPPORTED`, `ERROR_TOO_LARGE`,
    `ERROR_TOO_MANY_GROUPS`, `ERROR_BAD_BACKREFERENCE`, `ERROR_STEP_LIMIT`,
    `ERROR_RESOURCE_LIMIT`, `ERROR_DUPLICATE_NAME`)

Syntax: literal bytes; `.` (any byte, including newline); `^`/`$` and
`\A`/`\z` text anchors; `\b`/`\B` ASCII word boundaries; character classes
`[abc]`, ranges `[a-z]`, negated classes `[^...]`, escaped items and ASCII
shorthands `\d \D \w \W \s \S` (also allowed inside classes);
escapes `\n`, `\t`, `\r`, `\xHH`, `\uHHHH`, `\UHHHHHHHH`, literal
punctuation; capturing `(...)`, named capturing `(?<name>...)` /
`(?P<name>...)`, and non-capturing `(?:...)` groups (nested, up to 15
capturing groups, numbered left to right by opening parenthesis; names are
ASCII identifiers up to `MAX_GROUP_NAME_BYTES` = 32 bytes and duplicates report
`ERROR_DUPLICATE_NAME`); alternation `a|b` at top level and inside groups;
greedy and lazy quantifiers `*`, `+`, `?`, `{m}`, `{m,}`, `{m,n}` with
optional `?`; numbered backreferences `\1`..`\9` and named backreferences
`\k<name>` / `(?P=name)` to an earlier capture group (unknown/missing groups
report `ERROR_BAD_BACKREFERENCE`). Empty matches and empty alternatives are
supported (for example `a*` matches the empty span at offset 0).

Unicode escapes: `\uHHHH` consumes exactly four hex digits and
`\UHHHHHHHH` exactly eight; values above U+10FFFF, UTF-16 surrogates, short
escapes and non-hex digits report `ERROR_MALFORMED` with the escape's pattern
offset. Escapes encode one code point and match one UTF-8 scalar in the text
(four-byte sequences included); malformed text UTF-8 never matches them.
`\xHH` remains a byte/ASCII escape (and is treated as code point U+00HH when
case-insensitive).

ASCII property classes (byte-oriented, exact legacy ASCII semantics, usable at
top level and inside classes; `\P{...}` is the negation): `ASCII` (< 128),
`alpha`, `digit`, `alnum`, `space` (space, tab, LF, CR, FF, VT), `word`
(alnum or `_`), `upper`, `lower`, `punct` (printable non-alnum/non-space),
`xdigit`, `print` (32..126), `cntrl` (0..31 or 127), `blank` (space/tab), and
`graph` (33..126). Non-ASCII bytes never match these legacy ASCII classes
(negated forms keep legacy byte semantics).

Unicode property classes use deterministic Unicode 16.0 range tables
(categories across BMP and supplementary planes, name/script-range tables for
practical scripts) plus `std::unicode` helpers; they match one UTF-8 code
point and never match malformed UTF-8, even under negation:

- General categories/aliases: `L`/`Letter`, `N`/`Number`, `P`/`Punctuation`,
  `S`/`Symbol`, `Z`/`Separator`, `M`/`Mark`, `Nd`/`Decimal_Number`,
  `Zs`/`Space_Separator`, `Cc`/`Control`, `Cf`/`Format`, and `White_Space`
  (via `unicode::is_whitespace_codepoint`), including supplementary-plane
  ranges (CJK extensions, emoji/symbol blocks, supplementary letters/marks/
  numbers/punctuation).
- Case categories: `Lu`/`Uppercase_Letter` and `Ll`/`Lowercase_Letter` for
  letters that change under `std::unicode`'s Unicode 16 simple lower/upper
  mappings (BMP and supplementary scripts including Latin, Greek, Cyrillic,
  Armenian, Georgian, Cherokee, Deseret, Osage, Adlam); uncased letters are
  neither, and multi-code-point expansions are not classified.
- Scripts: BMP/supplementary practical scripts `Latin`, `Greek`, `Cyrillic`,
  `Arabic`, `Hebrew`, `Devanagari`, `Thai`, `Hiragana`, `Katakana`, `Hangul`,
  `Han` (including CJK supplementary ranges), `Armenian`, `Georgian`,
  `Ethiopic`, `Runic`, `Tamil`, `Telugu`, `Kannada`, `Malayalam`, `Bengali`,
  `Gurmukhi`, `Gujarati`, `Oriya`, `Sinhala`, `Myanmar`, `Khmer`, `Lao`,
  `Tibetan`, `Deseret`, `Osage`, `Adlam`, `Warang_Citi`, `Old_Italic`,
  `Gothic`, `Old_Hungarian`, `Old_Turkic`, `Linear_B`, `Cypriot`, `Cherokee`.
- Properties are case-sensitive names. Unknown names (including other UCD
  properties such as `Sm`, `Lt`, `Emoji`, or unknown scripts),
  `\p{}`/unterminated names, and non-identifier characters report
  `ERROR_UNSUPPORTED` or `ERROR_MALFORMED` as documented; conditionals remain
  unsupported.
- A character class containing a Unicode property, a `\u`/`\U` escape
  above U+00FF, or a raw non-ASCII UTF-8 literal becomes a code-point class:
  it decodes one UTF-8 scalar and tests literals/ranges/shorthands/properties
  against that scalar (ASCII shorthands match ASCII scalars; negated shorthand
  matches non-ASCII scalars), failing closed on malformed UTF-8. Classes without
  such items retain exact legacy byte semantics, including negation. `[^\p{L}]`
  therefore matches one non-letter code point; `[\P{L}]` is a class containing
  a negated property item.

Case-insensitive mode: inline `(?i)` enables and `(?-i)` disables case folding
for the remainder of the current sequence/branch (nested groups inherit it);
`(?i:...)` and `(?-i:...)` scope the setting to one non-capturing group.
Folding uses `std::unicode`'s Unicode 16 simple lower mappings plus simple
folds for final sigma (`ς`/`σ`), long s (`ſ`/`s`), Kelvin sign (`K`/`k`), and
dotted capital I (`İ`/`i`), applied to literals, Unicode/class literals and
ranges, and backreferences. Literal atoms and backreferences also support
multi-code-point case-folding expansions matching `ß`/`ẞ` to `ss`, dotted
`İ` to `i` + combining dot, ligatures `ﬀ ﬁ ﬂ ﬃ ﬄ ﬅ ﬆ` to their letter
sequences, and Armenian ligatures (e.g. `(?i)Straße` matches `STRASSE`,
`(?i)(?<w>ß)-\k<w>` matches `ß-SS`); folded backreferences compare expanded
folded streams on both sides. Properties remain case-sensitive in the sense
that `(?i)\p{Lu}` still tests uppercase membership rather than relaxing
categories, and classes remain single-code-point matches (no expansion inside
a class atom).

Lookaround: positive/negative lookahead `(?=...)`/`(?!...)` and positive/
negative lookbehind `(?<=...)`/`(?<!...)` are zero-width, run nested in a
bounded sub-VM, and share the caller's instruction step budget (so a nested
budget failure returns `ERROR_STEP_LIMIT` with `offset = -1`). Lookahead
matches forward to the real end of text; positive lookahead commits captures
inside its body and negative does not. Lookbehind examines the current byte
position against candidate start offsets within the bounded window
`MAX_LOOKBEHIND_BYTES` = 64 (longest candidate first), requires the body match
to end exactly at the current position, supports variable-length and nested
bodies within that window, and commits captures from the successful positive
match; an assertion requiring more than 64 bytes of lookbehind fails to match
(never silently widens). Nesting is capped at `MAX_LOOKAROUND_DEPTH` = 8
(`ERROR_RESOURCE_LIMIT` beyond that); quantifiers on assertions are rejected as
`ERROR_MALFORMED`. Inline flags other than case-insensitive `i`, conditionals,
and other unrecognized constructs report `ERROR_UNSUPPORTED`.

Semantics are deterministic leftmost-first: search tries start byte offsets
left to right, alternatives in written order, greedy quantifiers prefer more
repetitions, lazy quantifiers prefer fewer, and the first successful path
wins. Multi-group captures report `-1` spans for unmatched groups (`group 0`
is the whole match). `full_match`/`full_search` require the whole text while
still honoring anchors.

Resource behavior is bounded and explicit: default pattern capacity is 256
bytes, compiled code 256 instructions, repeat bounds 64, 15 capturing groups,
compile nesting `MAX_NESTING` = 128, 32 loop-guard slots, and a
100000-instruction VM step budget (`*_limited` overrides the budget and shares
it across search start offsets and nested lookahead). Backtrack stack capacity
is 512 entries, undo log capacity 1024 entries, and lookaround depth 8. Every
compiled or caller-constructed program is structurally validated before
execution (program length/group/loop bounds, opcode range, operand/class/jump
targets); invalid or malformed programs and exhausted step/backtrack/undo/
lookaround-depth limits fail loudly with `ERROR_STEP_LIMIT` or
`ERROR_RESOURCE_LIMIT` and `offset = -1`, never trapping or silently matching.
Malformed patterns report `ERROR_MALFORMED` with a pattern byte offset;
recognized unsupported features report `ERROR_UNSUPPORTED`; capacity errors
report `ERROR_TOO_LARGE`/`ERROR_TOO_MANY_GROUPS`; invalid backreferences report
`ERROR_BAD_BACKREFERENCE`; duplicate group names report `ERROR_DUPLICATE_NAME`.
The legacy `matches`/`full_match`/`find` APIs fail closed (no match / absent
span) on any error.

Remaining limits: raw pattern literals remain byte-oriented unless
case-insensitive; Unicode property tables cover the documented Unicode 16
category/script subset (not every UCD property or every minor script); `Lu`/
`Ll` follow simple case-mapping coverage; case-folding expansions apply to
literal atoms and backreferences, not inside single-code-point class atoms,
and case-fold classes such as `\p{Ll}` under `(?i)` are not relaxed;
`\d`/`\w`/`\s`, `\b`, and the legacy lowercase `\p{...}` subset remain
ASCII-only; lookbehind is bounded to 64 bytes and conditionals are not
implemented; no polynomial/linear-time ReDoS-free automaton guarantee is
claimed. Backtracking is bounded by explicit step/backtrack/undo/depth limits
(explicit bounded complexity), not a non-backtracking guarantee.

## `stdlib/io.lore`

Thin wrappers over the builtin print functions:

- `write_str`, `write_line`
- `write_i32`, `write_i32_line`
- `write_i64`, `write_i64_line`
- `write_u32`, `write_u32_line`
- `write_u64`, `write_u64_line`
- `write_bool`, `write_bool_line`
- `write_nl`
- `write_err_str`, `write_err_line`

In-memory buffered output and byte-string reading are also provided without
any runtime extension:

- `StringWriter { data: str, writes: i32 }`: `sw_new`, `sw_write`,
  `sw_write_line`, `sw_write_i32`, `sw_write_i32_line`, `sw_write_i64`,
  `sw_write_i64_line`, `sw_write_bool`, `sw_write_bool_line`,
  `sw_write_hex_byte`, `sw_len`, `sw_writes`, `sw_is_empty`, `sw_contents`,
  `sw_clear`, `sw_flush` (writes the accumulated buffer to stdout in one
  call and returns its byte count). Functional copy-and-return update style:
  `w = io::sw_write(w, s)`.
- `StringReader { data: str, pos: usize }`: immutable cursor `sr_new`,
  `sr_pos`, `sr_remaining`, `sr_eof`, `sr_advance`, `sr_peek_i32` (`-1` at
  EOF), `sr_starts_with`, `sr_read_until(r, sep) -> ReadSpan`,
  `sr_read_line(r) -> ReadSpan` (CRLF-aware, `ReadSpan { text, consumed,
  found, eof }`), and `sr_parse_i32(r) -> ParseI32` (`{ ok, value, consumed }`,
  skips leading spaces/tabs, rejects overflow).

Additional cursor helpers: `sr_read_all(r)`, `sr_read_upto(r, count)`
(length-bounded read; `found` is true when exactly `count` bytes are present
and `eof` on a short tail), and `BufferedReader` over loaded content:
`br_new(s)`, `br_open(path)` (loads a file through `std::os::file_read`, capped
at the 64 KiB runtime limit; missing paths yield an empty cursor),
`br_pos`, `br_remaining`, `br_eof`, `br_advance`, `br_read_until`,
`br_read_line`, `br_read_upto`, `br_read_all`.

`BufferedWriter` buffers chunks in memory and commits them on flush:
`bw_new(path)` (create/truncate on flush), `bw_new_append(path)` (append on
flush), `bw_write`, `bw_write_line`, `bw_write_i32`, `bw_write_i32_line`,
`bw_write_i64`, `bw_write_bool`, `bw_len`, `bw_writes`, `bw_is_empty`,
`bw_contents`, `bw_clear`, `bw_flush` (returns bytes written or a negative
errno). `StringWriter`, `StringReader`, `BufferedReader`, and `BufferedWriter`
also implement the static `Read`/`Write` traits:

- `Write` has associated type `Next` and methods `write(s)`,
  `write_line(s)`, `write_i32(x)`, `bytes_written()`, `is_empty()`, and
  `flush()`. Every write returns the next writer state (`StringWriter` or
  `BufferedWriter`); `StringWriter::flush` emits to stdout and returns the
  byte count, while `BufferedWriter::flush` commits to its file.
- `Read` has associated type `Next` and methods `read_line()`,
  `read_until(sep)`, `read_upto(count)`, `read_all()`, `remaining()`,
  `is_eof()`, and `advance(count)`. Readers are immutable values; `advance`
  returns the next cursor state.
- Bound helpers `write_chunk[W: Write](w, s) -> W::Next` and
  `read_rest[R: Read](r) -> str` exercise static generic dispatch.

Raw descriptor and standard-stream helpers (backed by `std::os` close-on-exec
`Fd` handles):

- `stdin_fd()`, `stdout_fd()`, `stderr_fd()` return non-owning wrappers for
  descriptors `0`/`1`/`2`; callers must not close borrowed standard descriptors
  unless intentionally transferring ownership.
- `stdin_read(max) -> os::FdRead`, `stdout_write_all(s) -> i64`,
  `stderr_write_all(s) -> i64`; `stream_read(f, max)`, `stream_write(f, s)`,
  `stream_write_all(f, s)`, `stream_seek_set/cur/end(f, offset)`, and
  `stream_close(f)` delegate to `std::os` descriptor operations.
- `std::os::fd_open*` opens with `O_CLOEXEC`; `stream_read` returns one raw
  read (up to `FD_READ_MAX` = 16 MiB) with explicit status/data, and
  `stream_write_all` loops over short writes. `std::io` still keeps its
  64 KiB whole-file `br_open`/`file_read` convenience cap; use raw descriptor
  loops for larger/unbounded streams.

`std::io` still lacks fd passing/ancillary data, async or nonblocking event
APIs, and an automatic destructor for owned descriptors (close is explicit and
fallible via `std::os::fd_close`); network sockets live in `std::net`.

## `stdlib/os.lore`

Capability-gated OS/process and basic filesystem surface over runtime `os_*`
builtins. Native builds use freestanding Linux syscalls in the shared runtime
(`src/runtime/librt_x64.S`, `src/runtime/librt_arm64.S`); the VM maps the same
builtins onto host POSIX calls so VM and native builds behave equivalently.
All `i32` status results return `0` (or a non-negative byte count) on success
and a negative Linux errno value on failure; `bool` predicates return false
for missing/inaccessible paths or variables.

- Process arguments: `args_count() -> i32` (includes `argv[0]`),
  `arg(index) -> str` (`""` when negative or out of range). `lang run file
  [args...]` exposes trailing arguments to VM programs; built executables use
  their real process argv. Native argument/environment lookup reads
  `/proc/self/cmdline` and `/proc/self/environ`.
- Environment: `env(name) -> str` (`""` when unset or empty),
  `env_exists(name) -> bool` (distinguishes an unset variable from one set to
  an empty value).
- Process termination: `exit(code)` terminates immediately with the low 8
  bits of `code` as the process exit status; it is distinct from returning a
  value from `main` and runs no further Lang code (no defers/destructors).
- Working directory: `cwd() -> str` (`""` on failure), `chdir(path) -> i32`.
- Basic files: `file_exists(path) -> bool`, `file_read(path) -> str` (raw
  bytes up to a 65536-byte cap; `""` on missing/error or empty file),
  `file_write(path, data) -> i32` (create/truncate; bytes written or negative
  errno), `file_append(path, data) -> i32` (create/append; bytes appended or
  negative errno), `file_size(path) -> i64` (regular-file size via lseek/stat,
  or negative errno), `file_copy(src, dst) -> i32` (streaming bounded-buffer
  copy, creates/truncates `dst`; bytes copied or negative errno),
  `file_remove(path) -> i32`.
- Directories/rename: `dir_exists(path) -> bool`, `mkdir(path) -> i32` (mode
  0755), `rmdir(path) -> i32` (empty directory only), `rename(old, new) -> i32`,
  `remove_path(path) -> i32` (file or empty directory; `-2`/ENOENT when absent).
- Processes: `spawn(program, args) -> i32` runs `program` directly with
  `argv[0] = program` and inherited environment/cwd; `args` is a sequence of
  NUL-terminated argument strings (e.g. `"-c\0exit 7\0"`; `""` passes no
  arguments), with no shell interpolation. Returns the child pid or a negative
  errno (including `-2`/ENOENT when exec fails, reported through a close-on-exec
  pipe before returning). `wait(pid) -> i32` waits for a child and returns its
  exit code (0..255), `128 + signal` when killed by a signal, or a negative
  errno (e.g. `-22` for pid <= 0); `process_run(program, args) -> i32` spawns
  and waits.
- Wall clock: `wall_time_secs() -> i64`, `wall_time_ns() -> i64` (Unix epoch
  from `CLOCK_REALTIME`; negative errno on clock failure).

The VM maps these calls to equivalent POSIX operations (fork/execve with
close-on-exec error reporting, waitpid status decoding matching native wait4);
native x86-64 and AArch64 implementations are freestanding Linux syscalls.

Raw descriptor, metadata, link, directory, and process-control surface (all
added across VM and freestanding x86-64/AArch64 runtimes):

- Descriptors: `Fd { fd }` with `fd_wrap`/`fd_raw`/`fd_is_open`;
  `fd_open(path, flags)` plus `fd_open_read`/`fd_open_write`/
  `fd_open_append`/`fd_open_rw` where flags combine `OPEN_RDONLY`/`OPEN_WRONLY`/
  `OPEN_RDWR` with `OPEN_CREATE`/`OPEN_TRUNC`/`OPEN_APPEND`/`OPEN_EXCL`
  (mode 0644, always close-on-exec). `fd_read(f, max) -> FdRead { status, data }`
  performs one read (status `0` at EOF, negative errno on error, max 16 MiB per
  call); `fd_write(f, data) -> i64` is one write; `fd_write_all` loops short
  writes/EINTR; `fd_seek_set`/`fd_seek_cur`/`fd_seek_end(f, offset) -> i64`;
  `fd_truncate(f, size) -> i32`; `fd_chmod(f, mode) -> i32`;
  `fd_close(f) -> i32`. Descriptors are explicit owned resources: `Fd` is not
  an implicit-drop/linear type because close errors cannot propagate from a
  drop body, so callers must close every successful owned open exactly once
  (failures return negative errno, e.g. `-EBADF`/`-9`).
- Metadata/permissions: `FileStat { status, kind, mode, uid, gid, nlink, size,
  mtime_sec }` with `KIND_*` constants via `stat(path)` (follows symlinks),
  `lstat(path)` (does not follow), and `fd_stat(fd)`. `chmod(path, mode)` and
  `fchmod`/`fd_chmod` apply `mode & 07777`; `truncate(path, size)` resizes by
  path. Failures are returned as negative Linux errno in `FileStat.status` or
  the `i32` status.
- Symlinks: `symlink(target, link_path) -> i32` and `readlink(path) ->
  LinkRead { status, target }` (including `-EINVAL` for non-symlinks).
- Directories/removal: `list_dir(path) -> DirListing { status, data }` lists
  NUL-separated names excluding `.`/`..` (filesystem order; total names capped
  at `DIR_LIST_MAX` = 256 KiB, `-E2BIG`/`-7` on overflow); helpers
  `dir_count(listing)` and `dir_name(listing, index)`. `remove_tree(path)`
  recursively deletes files/symlinks/directories, refuses `""` and `"/"`
  (`-EINVAL`), and fails loudly on the first error.
- Environment/process overrides: `env_raw() -> str` returns the raw
  NUL-separated environment (bounded 256 KiB on native); `EnvOverrides` with
  `env_overrides_new`, `env_overrides_set`, `env_overrides_unset`, and
  `env_apply(base, ov)` (last override wins, unset removes, invalid names or
  embedded NUL mark the set invalid and `spawn_ex` fails with `-EINVAL`).
  `spawn_ex(program, args, stdin_fd, stdout_fd, stderr_fd, cwd, env)` parents
  with `-1` inherit or a descriptor to `dup2` in the child, `cwd` `""` inherits
  or changes directory in the child, and `env` overrides are applied to a
  snapshot of the inherited environment; it uses a strict 28-byte packed spec
  with exact length validation, `O_CLOEXEC` descriptors, no shell, and exec
  errors reported through a close-on-exec pipe. Convenience wrappers
  `spawn_io`, `spawn_in`, `spawn_with_env`, and `process_run_ex` cover common
  combinations.
- Pipes: `pipe() -> Pipe { status, read_fd, write_fd }` creates close-on-exec
  descriptors (fds are packed in `os_pipe` as `(read << 32) | write` or
  negative errno).

Limitations: `Fd` has explicit close ownership (no implicit `drop`/cancel
cleanup; double-close/reuse is the caller's responsibility and invalid
descriptors fail with `-EBADF`); directory listing order is filesystem
provided; metadata exposes no atime/ctime/dev/ino/blocks; there are no
fd passing, dup/pipe resize, signals, job control, or Windows/macOS native
syscall backends (`std::net` owns IPv4 and dual-stack AF_INET6 TCP/UDP sockets). Native `file_read`/arg/environment raw
buffers are bounded (64 KiB for `file_read`/args, 256 KiB for `env_raw`);
paths are byte strings passed as NUL-terminated copies, so embedded NUL bytes
truncate the path (the `spawn_ex` cwd field rejects embedded NUL with
`-EINVAL`). Process arguments cannot contain NUL bytes and `spawn`/
`spawn_ex` errors after fork are reported synchronously before returning.

## `stdlib/net.lore`

Bounded numeric IPv4 and dual-stack AF_INET6 TCP/UDP socket surface, AF_UNIX
stream/dgram sockets, and bounded deterministic DNS resolution over explicit
OS calls. Native builds use freestanding Linux syscalls
(`src/runtime/librt_x64.S`, `src/runtime/librt_arm64.S`); the VM maps the same
builtins onto host POSIX sockets with matching semantics. Importing or building
a module never opens a socket or reads configuration: only explicit user calls
do. IPv4 sockets use AF_INET; `socket_v6` creates AF_INET6 sockets with
`IPV6_V6ONLY=0` (dual-stack), all nonblocking internally with `SOCK_CLOEXEC`
and `SO_REUSEADDR`. All waits use bounded timeouts in milliseconds and all
payloads are bounded.

- Constants: `KIND_TCP` (1), `KIND_UDP` (2), `IPV4_LOOPBACK` (`127.0.0.1`),
  `IPV4_ANY` (`0.0.0.0`), `ERR_INVALID` (-22), `ERR_TIMEOUT` (-110),
  `ERR_UNSUPPORTED` (-97), `ERR_TOO_LARGE` (-7), `ERR_IO` (-5),
  `ERR_NAME_TOO_LONG` (-36), `UNIX_PATH_MAX` (107), `TIMEOUT_MAX` (65535),
  `IO_MAX` (1048576 bytes), `BACKLOG_MAX` (128). DNS constants include
  `DNS_PORT`, `DNS_MAX_SERVERS` (4), `DNS_MAX_SEARCH` (8),
  `DNS_MAX_MESSAGE` (4096), `DNS_MAX_NAME` (253), `DNS_MAX_LABEL` (63),
  `DNS_MAX_POINTER_DEPTH` (16), `DNS_MAX_ANSWERS` (32), `DNS_MAX_RECORDS`
  (128), `DNS_MAX_HOSTS_BYTES` (65536), `DNS_MAX_HOSTS_ENTRIES` (512),
  `DNS_QTYPE_A`/`DNS_QTYPE_AAAA`, `DNS_CLASS_IN`, and explicit negative DNS
  statuses `ERR_DNS_CONFIG` (-1001), `ERR_DNS_NXDOMAIN` (-1002),
  `ERR_DNS_SERVFAIL` (-1003), `ERR_DNS_TRUNCATED` (-1004),
  `ERR_DNS_PROTOCOL` (-1005), `ERR_DNS_NO_DATA` (-1006),
  `ERR_DNS_REFUSED` (-1007), `ERR_DNS_RCODE` (-1008),
  `ERR_DNS_LIMIT` (-1009).
- Ownership/descriptors: `Socket { fd }`, `raw(s)`, `is_open(s)`,
  `close(s) -> i32`. Callers must invoke `close` exactly once for every
  successful `socket`, `socket_v6`, `socket_unix`, and `accept` on every
  success/error path; `Socket` has no implicit destructor.
  `bind`/`bind_v6`/`bind_unix`/`listen`/`connect`/`connect_v6`/`connect_unix`/
  `send*`/`recv*` failures leave the caller's socket open for the caller to
  close; creation helpers close the raw descriptor internally if option setup
  fails, so a negative return never leaks an fd. Traps abort the process
  without running implicit cleanup: the OS reclaims open descriptors on process
  exit, but there is no panic/unwind close hook.
- IPv4 addresses: `Ipv4 { status, addr }`; `parse_ipv4(s)` accepts strict
  dotted-decimal `a.b.c.d` octets 0..255 only and returns canonical host-order
  `u32`; IPv6 literals and DNS names (letters, `:`, `-`) still fail loudly with
  `ERR_UNSUPPORTED` and are never resolved; `format_ipv4(addr)` renders dotted
  decimal.
- IPv6 addresses: `Ipv6Addr { hi, lo }` holds bits 127..64 and 63..0 in
  host-order `u64` words; `Ipv6 { status, addr }` is the parse result.
  `parse_ipv6(s)` accepts strict numeric RFC 4291 text (`::` compression at
  most once, 1..4 hex digits per group, optional dotted-decimal IPv4 tail;
  maximum 45 bytes), returning `ERR_INVALID` for malformed numeric text and
  `ERR_UNSUPPORTED` for DNS names, brackets, hyphens, or zone IDs (`%...`).
  `format_ipv6(a)` emits canonical RFC 5952 lowercase text with the earliest
  longest zero-run compressed and dotted-quad notation for IPv4-mapped
  addresses (`::ffff:a.b.c.d`). Helpers: `ipv6_loopback()` (`::1`),
  `ipv6_any()` (`::`), `ipv4_to_ipv6_mapped(addr)`,
  `ipv6_to_ipv4_mapped(a) -> Ipv4` (non-mapped input yields
  `Ipv4(ERR_INVALID, 0)`). No name resolution or scope/zone IDs are performed.
- Family-agnostic TCP/UDP: `listen(s, backlog)` (0..128), `local_port(s)`
  (getsockname over sockaddr_in6, works for both families), `accept(s,
  timeout_ms) -> Socket`, `send(s, data, timeout_ms) -> i64` (one chunk up to
  `IO_MAX`), `send_all(s, data, timeout_ms)` (streams into `IO_MAX` pieces and
  retries short writes), `recv(s, max_bytes, timeout_ms) -> RecvResult {
  status, data }` (`status` 0 at EOF or negative errno including
  `ERR_TIMEOUT`), and `close(s)`.
- IPv4 TCP/UDP: `socket(KIND_TCP)`, `bind(s, addr, port)` (port 0 chooses an
  ephemeral port), `connect(s, addr, port, timeout_ms)`, UDP
  `send_to(s, addr, port, data, timeout_ms) -> i64` and
  `recv_from(s, max_bytes, timeout_ms) -> RecvFromResult { status, port, addr,
  data }`.
- IPv6/dual-stack TCP/UDP: `socket_v6(kind)`, `bind_v6(s, addr, port)`,
  `connect_v6(s, addr, port, timeout_ms)`, UDP
  `send_to_v6(s, addr, port, data, timeout_ms) -> i64`, and
  `recv_from_v6(s, max_bytes, timeout_ms) -> RecvFrom6Result { status, port,
  addr, data }`. IPv4 peers on a dual-stack listener/socket are reported as
  IPv4-mapped `Ipv6Addr` values (for example `::ffff:127.0.0.1`); sending to a
  mapped address reaches the IPv4 peer.
- AF_UNIX sockets: `socket_unix(kind)` creates an AF_UNIX descriptor
  (`KIND_TCP` = `SOCK_STREAM`, `KIND_UDP` = `SOCK_DGRAM`) that is nonblocking
  internally and close-on-exec. `bind_unix(s, path)` and
  `connect_unix(s, path, timeout_ms)` operate on filesystem paths of
  1..`UNIX_PATH_MAX` (107) bytes with no embedded NUL (empty/embedded NUL
  gives `ERR_INVALID`, overlong gives `ERR_NAME_TOO_LONG`; abstract namespace
  is unsupported). Paths are never auto-unlinked and parent directories are
  never created: callers must remove a stale path before `bind_unix` (an
  existing path returns `-EADDRINUSE`) and call `unix_unlink(path)` after
  close; `unix_path_valid(path)` exposes the same bounds check. Shared
  `listen`/`accept`/`send`/`send_all`/`recv`/`close` operate on AF_UNIX
  stream descriptors and connected datagram descriptors; `connect_unix` uses
  bounded monotonic connect polling. `local_port` and IPv4/IPv6 endpoint
  fields do not apply to AF_UNIX.
- DNS configuration: `DnsConfig` holds bounded encoded nameservers/search
  domains/hosts plus `timeout_ms`, `attempts` (1..5), and `ndots` (0..15).
  `dns_config_default()` starts empty (1000 ms per attempt, 2 attempts,
  ndots 1); `dns_config_add_server`/`dns_config_add_server_v6` append at most
  `DNS_MAX_SERVERS` numeric endpoints (port 1..65535, including non-53 local
  test ports); `dns_config_add_search` appends validated lowercase domains;
  `dns_config_set_limits` sets the timeout/attempts/ndots bounds;
  `dns_config_set_hosts` validates and installs an optional hosts-file text
  (strict numeric IPv4/IPv6 first token, one or more validated names per
  line, `#` comments, alias records bounded by `DNS_MAX_HOSTS_ENTRIES`, no
  partial update on error). `parse_resolv_conf(text)` strictly parses
  comments, exactly one numeric `nameserver` token per line (port 53,
  IPv4/IPv6 literals only), at most one `search`/`domain` directive, and
  `options timeout:1..30` (seconds), `attempts:1..5`, `ndots:0..15`, failing
  closed with `ERR_DNS_CONFIG` (or `ERR_TOO_LARGE` over 64 KiB) on unknown
  directives/options or malformed values. `load_resolv_conf()` reads
  `/etc/resolv.conf` through the bounded file API and returns an explicit
  config error when missing/invalid.
- DNS wire protocol: `dns_build_query(name, qtype, id)` builds a deterministic
  header-RD=1, one-question IN query for A/AAAA with an explicit 16-bit ID;
  `dns_parse_response(packet, id, name, qtype)` validates ID, QR/opcode,
  counts (`DNS_MAX_ANSWERS`/`DNS_MAX_RECORDS`), exact end-of-message framing,
  case-insensitive question name/type/class, compression pointers with
  backward-only targets, `DNS_MAX_POINTER_DEPTH` hops, 255-byte wire-name
  and message limits, 63-byte labels, and A/AAAA RDATA lengths. It returns
  explicit `ERR_DNS_NXDOMAIN`, `ERR_DNS_SERVFAIL`, `ERR_DNS_TRUNCATED`,
  `ERR_DNS_REFUSED`, `ERR_DNS_RCODE`, `ERR_DNS_NO_DATA`,
  `ERR_DNS_PROTOCOL`, or `ERR_DNS_LIMIT`, and exposes `rcode`/`truncated`/
  `answers` plus the first matching A/AAAA address.
- Resolution: `resolve_ipv4(cfg, host)`/`resolve_ipv6(cfg, host)` short-
  circuit strict matching numeric literals (mismatched numeric family yields
  `ERR_UNSUPPORTED`), consult validated hosts entries first when enabled,
  then apply deterministic search ordering: absolute trailing-dot names are
  queried bare; relative names with dots < `ndots` try search domains first
  then the bare name, otherwise bare then search domains (each bounded by
  `DNS_MAX_SEARCH`). Queries iterate configured nameservers and attempts with
  per-attempt monotonic timeouts, UDP first, and fall back to TCP framing on a
  truncated UDP response; stale/foreign UDP source endpoints and malformed
  replies fail closed. Deterministic transaction IDs derive from the lowercased
  candidate name and qtype; no cache, EDNS, CNAME chasing, or implicit
  nameserver fallback exists.
- Error/timeout model: negative Linux errno statuses (`ERR_INVALID` for bad
  arguments/oversized or malformed ABI specs, `ERR_TOO_LARGE` for >`IO_MAX`,
  `ERR_UNSUPPORTED` for unsupported families/inputs, `ERR_TIMEOUT` when the
  monotonic deadline expires, kernel errno such as `-111` connection refused
  or `-9` bad descriptor). Timeout 0 polls once; negative or >`TIMEOUT_MAX`
  fails closed. Connect uses nonblocking connect + bounded poll + `SO_ERROR`.
  The runtime IPv6 ABI uses raw network-order 16-byte addresses with
  little-endian i32 fields: bind6 `[port][addr]` (20 bytes), connect6
  `[timeout][port][addr]` (24 bytes), sendto6 `[timeout][port][addr][data]`,
  and recvfrom6 `[timeout][max]` (8 bytes) returning
  `[status][port][addr][data]` (24-byte header). AF_UNIX uses
  `os_net_unix_socket(type)` -> handle, `os_net_unix_bind(fd,path)`,
  `os_net_unix_connect(fd,path,timeout_ms)` with 1..107-byte paths.
  DNS helpers are pure/network-wrapper APIs with strict resolv.conf/hosts
  parsing, bounded UDP/TCP exchange, and explicit error statuses.

- Effects / capability: `pub service Net {}` is exported by `std::net`.
  Socket creation, bind/listen/accept/connect/local_port/send*/recv*/close
  declare `needs { Net }`; callers import `std::net` and either propagate
  `needs { net::Net }` or satisfy it with `provide { net::Net }` (for `main`
  and explicit-capability entry points). Pure numeric parsing/formatting,
  DNS wire/parser helpers, and `raw`/`is_open` remain effect-free. Missing
  capability is compile-time `E0370`; no socket is opened at import/init time.

Limitations: IPv6 zone/scope IDs, TCP_NODELAY, half-close, fd passing,
async/event loops, and TLS remain unsupported; HTTP/1.1 client/server framing
in `std::http` remains numeric IPv4; DNS covers A/AAAA over UDP with TCP
truncation fallback and optional hosts mode, not DNSSEC/EDNS/DoT; stream
framing is the caller's responsibility; `send_all` applies the timeout

## `stdlib/http.lore`

Bounded HTTP/1.1 client and server over the numeric-IPv4 `std::net` sockets.
Importing or building the module never opens a socket, resolves names, or
reads clocks; `fetch` performs exactly one numeric-IPv4 TCP connection and
closes that socket exactly once on every success/error/timeout path. Every
request uses an explicit monotonic deadline across connect/send/receive in
`0..65535` ms. Server functions likewise open sockets only on explicit calls
and close every owned listener/accepted socket on all paths. Network and
shared-parser entry points declare `needs { net::Net }` (callers propagate or
`provide { net::Net }` after importing `std::net`); pure URL/request/response
builders, header/date/range/Basic-auth helpers, cookie/multipart parsers, and
content decoding remain effect-free. `parse_request`/`parse_response` also
carry `needs { net::Net }` because they share the bounded streaming connection
parser with socket reads; they still perform no I/O.

- Constants: `OK` (0), `ERR_INVALID` (-22), `ERR_UNSUPPORTED` (-97),
  `ERR_TOO_LARGE` (-7), `ERR_TIMEOUT` (-110), `ERR_PROTOCOL` (-71),
  `ERR_IO` (-5), `ERR_NOT_FOUND` (-2), `ERR_REDIRECT` (-40),
  `MAX_HEADER_BYTES`/`MAX_BODY_BYTES`/`MAX_DECODED_BYTES` (1048576),
  `MAX_HEADER_LINE` (16384), `MAX_HEADERS` (256), `MAX_CHUNKS` (16384),
  `MAX_URL_BYTES` (8192), `DEFAULT_TIMEOUT_MS` (5000), `MAX_CONNECTIONS`
  (1024), `MAX_REQUESTS` (1024), `MAX_REDIRECTS` (8), `MAX_COOKIES` (128),
  `MAX_COOKIE_BYTES` (32768), `MAX_MULTIPART_PARTS` (64), and
  `MAX_MULTIPART_HEADER_BYTES` (1048576).
- URLs: `Url { status, addr, port, host, host_header, target }` and
  `parse_url(url) -> Url` accept `http://a.b.c.d[:port][/path][?query]` only
  (default port 80, empty path `/`, canonical dotted-decimal host/Host header,
  target includes the query). `https://`/other schemes, TLS, DNS names,
  IPv6, userinfo, and fragments fail loudly with `ERR_UNSUPPORTED`; malformed
  numeric hosts/ports/control bytes fail with `ERR_INVALID`; URLs above
  `MAX_URL_BYTES` fail with `ERR_TOO_LARGE`.
- Requests: `Request { method, url, headers, body, timeout_ms }`,
  `request_new(method, url, timeout_ms)`, `request_get`, `request_head`,
  `request_post`, `request_add_header(req, name, value)` (RFC token names,
  CR/LF-free values, trims outer spaces/tabs, rejects reserved `Host`/
  `Content-Length`/`Transfer-Encoding`/`Connection`/`Expect`/`Upgrade`
  headers), and `request_set_body`. `build_request(req) -> BuildResult { status,
  bytes }` supports exactly `GET`/`HEAD`/`POST`, emits HTTP/1.1 with derived
  `Host` and `Connection: close`, adds `Content-Length` for POST, and bounds
  request headers by `MAX_HEADER_BYTES`.
- Responses: `Response { status, code, minor, headers, body }`;
  `parse_response(raw, method) -> Response` parses a complete bounded response
  fixture, while `fetch(req)`/`get`/`head`/`post` stream over the socket.
  Status line accepts HTTP/1.0/1.1 and codes 200..599 (1xx fail as
  unsupported); headers are normalized as `Name: value\n` lines with token
  validation, obs-fold rejection, duplicate/conflicting `Content-Length`
  rejection, `Transfer-Encoding` limited to `chunked`, and TE+CL rejection.
  Framing supports `Content-Length`, chunked (hex sizes, extensions,
  trailers, bounded chunk count/metadata), and close-delimited bodies; HEAD/
  204/304 have no body; redirects are never followed automatically (3xx is
  returned with headers/body for the caller's explicit policy). Bodies and
  headers exceeding bounds fail with `ERR_TOO_LARGE`; malformed framing fails
  with `ERR_PROTOCOL`.
- Accessors: `response_ok`, `response_code`, `response_body`,
  `response_header_count`, `response_header_at(r, index)`, and
  `response_header_get(r, name)` (ASCII case-insensitive first match)
  return `Header { status, name, value }` with deterministic
  `ERR_NOT_FOUND`/`ERR_INVALID` statuses.
- Content decoding: `decode_response_content(r, max_decoded_bytes) -> Response`
  inspects all `Content-Encoding` header values and decodes a single
  `gzip`/`x-gzip` (streaming RFC 1952 bounds-checked through `std::compress`
  gzip decoder) or `deflate` (RFC 1950 zlib wrapper) coding; `identity`/absent
  leaves the body unchanged. Decoded output is capped at `max_decoded_bytes`
  (`0..MAX_DECODED_BYTES`; incremental decode stops above the bound) and fails
  with `ERR_TOO_LARGE`; malformed, truncated, checksum-mismatched, or trailing
  data fails with `ERR_PROTOCOL`; stacked/unknown codings fail with
  `ERR_UNSUPPORTED`; 204/304 keep empty bodies. Existing `fetch`/`parse_response`
  never decode implicitly and preserve raw bodies/headers.
- Explicit client options: `ClientOptions { redirects, decode_content,
  max_decoded_bytes, cookies, proxy }`, `Client { options, jar }`,
  `client_options_default`, `client_new(options)`, `client_default`,
  `client_options_set_redirects`, `client_options_set_decode`,
  `client_options_set_cookies`, `client_options_set_proxy`, and
  `client_fetch(client, req) -> Response` plus one-shot
  `fetch_with_options(req, options)`. All optional behavior is off by default;
  the monotonic request timeout spans the whole redirect chain and every hop
  owns/closes its socket exactly once.
- Redirects: `RedirectPolicy { enabled, max_redirects, same_host,
  path_prefix }` with `redirect_policy_none`, `redirect_policy_same_host(hops)`,
  and `redirect_policy_new(hops, same_host, prefix)`; enabled `Client` follows
  301/302/303/307/308 up to `max_redirects` (1..`MAX_REDIRECTS`) with strict
  `Location` handling (origin-form `/...` or absolute `http://...` only;
  protocol-relative/relative/duplicate/missing-location safety failures return
  `ERR_REDIRECT`, `https://` returns `ERR_UNSUPPORTED`). Same-host pinning
  requires the original address+port; non-empty `path_prefix` must start with
  `/` and match target paths on a segment boundary; exceeded hops return
  `ERR_REDIRECT`; 303 and 301/302-POST rewrite to `GET` with an empty body
  while 307/308 preserve method/body.
- Cookies: `CookieJar`, `cookie_jar_new`, `cookie_jar_clear`,
  `cookie_jar_store(jar, url, set_cookie, now_secs)`,
  `cookie_jar_store_response(jar, url, resp, now_secs)`, `cookie_jar_count`,
  and `cookie_jar_header(jar, url, now_secs)`. Set-Cookie parsing enforces
  strict token/value/attribute syntax, numeric-host `Domain` exact matching
  (host-only when absent), `Path` validation with default-path rules and
  segment-boundary matching, `Max-Age` precedence over strict IMF-fixdate
  `Expires` GMT dates, expiry/deletion on `Max-Age <= 0`, `MAX_COOKIES`/
  `MAX_COOKIE_BYTES` bounds, insertion-order `Cookie` header emission, and
  refuses `Secure` cookies with `ERR_UNSUPPORTED` because only plain `http://`
  exists (they are never stored or sent). With `cookies` enabled the client
  sends matching jar cookies unless the request already has a `Cookie` header
  and ingests `Set-Cookie` headers on every response hop.
- Proxy: `client_options_set_proxy(opts, proxy)` accepts only an explicit
  numeric-IPv4 `http://host[:port]` URL with no path/query (empty clears);
  validated eagerly and fail-closed. Enabled clients connect to the proxy and
  send absolute-form request targets while preserving the origin `Host` header.
- Multipart server helper: `parse_multipart(content_type, body) ->
  MultipartForm { status, boundary, count, parts }`, `multipart_part_count`,
  and `multipart_part_at(form, index) -> MultipartPart { status, name,
  filename, content_type, headers, body }` parse bounded CRLF
  `multipart/form-data` bodies with strict quoted/bare parameter parsing,
  single 1..70-byte boundary, `Content-Disposition: form-data` with one
  non-empty `name` and optional `filename`, normalized per-part headers,
  binary-safe bodies, ignored bounded epilogue, and deterministic
  `ERR_UNSUPPORTED`/`ERR_PROTOCOL`/`ERR_TOO_LARGE` failures.
- Server requests: `ServerRequest { status, method, target, path, minor,
  headers, body, keep_alive }` and `parse_request(raw) -> ServerRequest`
  (offline) plus socket parsing in the serve loops. Requests accept HTTP/1.0
  and HTTP/1.1, token methods, origin-form `/...` targets (path before `?`),
  normalized headers, `Content-Length`, and chunked bodies with bounded
  extensions/trailers/chunks. Non-origin-form targets, HTTP/2-style versions,
  `Expect`, `Upgrade`, IPv6 Host literals (brackets), non-chunked
  `Transfer-Encoding`, and HTTPS/TLS forms fail with `ERR_UNSUPPORTED`;
  malformed request lines/headers, bare LF, obs-fold, duplicate `Host`/
  `Content-Length`/`Transfer-Encoding`/`Connection`, TE+CL, missing HTTP/1.1
  `Host`, bad decimal lengths, truncated bodies, and contradictory
  connection tokens fail with `ERR_PROTOCOL`; line/header-count/header-byte/
  target/body/chunk bounds fail with `ERR_TOO_LARGE`. `header_get(headers,
  name)` and `request_header_get(req, name)` look up the first normalized
  header case-insensitively with `OK`/`ERR_NOT_FOUND`/`ERR_INVALID`.
- Server responses: `ServerResponse { code, headers, body, chunked }`,
  `server_response_new(code)`, `server_response_add_header(resp, name,
  value)` (rejects reserved `Content-Length`/`Transfer-Encoding`/`Connection`,
  invalid tokens/values, and header bytes above `MAX_HEADER_BYTES`),
  `server_response_set_body(resp, body)` (bounded by `MAX_BODY_BYTES`), and
  `server_response_set_chunked(resp, chunked)`.
  `build_response(resp, request_method, keep_alive) -> BuildResult` emits
  deterministic HTTP/1.1 with an explicit `Connection: close` or
  `Connection: keep-alive`, `Content-Length` or a bounded single-chunk
  `Transfer-Encoding: chunked` encoding, status reasons for standard codes
  (200..599 only), HEAD body suppression with retained `Content-Length`, and
  204/304 empty/bodyless validation. Malformed/reserved headers and invalid
  framing fail with `ERR_INVALID`; header/body bounds fail with
  `ERR_TOO_LARGE`.
- Server loop API: `listen(host, port, backlog) -> net::Socket` accepts only
  dotted-decimal numeric IPv4 `host` and returns an owned listener (`fd < 0`
  with errno on failure, no leaked descriptor); HTTPS/TLS URL forms, IPv6
  brackets/literals, and DNS names fail with `ERR_UNSUPPORTED`, invalid
  ports/backlog/malformed hosts with `ERR_INVALID`/errno.
  `serve_connection(sock, timeout_ms, max_requests, handler)` owns and closes
  `sock` exactly once on every path and serves up to `max_requests` sequential
  keep-alive/http pipelined-buffer requests with per-request monotonic
  deadlines; `handler(method, target, path, headers, body, keep_alive) -> str`
  must return a complete valid response built by `build_response` whose
  `Connection` header matches `keep_alive` (invalid handler outputs fail with
  a deterministic 500 and `ERR_PROTOCOL`). Malformed requests receive
  deterministic 400/413/501 error responses and close; timeouts close without
  a response. `serve(listener, timeout_ms, max_connections, max_requests,
  handler) -> ServeResult { status, accepted, requests }` owns/closes the
  listener and every accepted socket, serves up to `max_connections`
  sequentially, and continues after per-connection errors. `timeout_ms` is
  bounded to `0..TIMEOUT_MAX`, counts to `1..MAX_CONNECTIONS`/`MAX_REQUESTS`;
  invalid arguments close any owned open socket and return `ERR_INVALID`.

- Persistent client connections and bounded pipelining:
  `client_options_set_keep_alive(opts, enabled, max_pipeline)` sets explicit
  keep-alive reuse (`max_pipeline` in `1..MAX_PIPELINE`, default disabled with
  width 1; `MAX_PIPELINE` is 8). Disabled keep-alive preserves the original
  one-socket-per-hop `Connection: close` behavior. Enabled `client_fetch`
  reuses one connection per canonical origin/connect target with
  `Connection: keep-alive`, and closes/forgets it on response
  `Connection: close`, HTTP/1.0 without keep-alive, close-delimited bodies,
  errors, or unexpected trailing bytes. `client_connection_open(client)` and
  `client_close(client)` expose/close the owned persistent connection
  explicitly. `client_pipeline(client, requests, count) -> PipelineBatch {
  status, responses }` sends 1..`min(MAX_PIPELINE, max_pipeline)` same-origin
  requests over one persistent connection in request order and reads
  responses in order on the smallest request timeout; enabled redirects,
  cookies, or content decoding fail closed with `ERR_UNSUPPORTED`, connection
  close before all responses fail with `ERR_PROTOCOL`, and parsed responses
  preserve positions with unparsed entries carrying errors.
- Ranges and conditional requests: `parse_range(value, total_size) ->
  ByteRange { status, start, end }` (inclusive zero-based bounds) parses one
  strict `bytes=` range (open-ended, suffix, clamped end; multiple ranges and
  non-byte units fail with `ERR_UNSUPPORTED`; malformed `ERR_INVALID`;
  unsatisfiable/out-of-range `ERR_RANGE`/`total_size` bound by
  `MAX_BODY_BYTES`); `format_content_range`/`parse_content_range` and
  `response_content_range(response) -> ContentRange` validate concrete
  `Content-Range: bytes start-end/total` headers and 206 response bodies
  (wildcards fail closed, 206 body length must match the range). `HttpDate`
  parsing is public (`parse_http_date`, strict IMF-fixdate) and paired with
  deterministic `format_http_date(epoch_secs)`; `response_is_partial`/
  `response_is_not_modified` identify 206/304. Request helpers
  `request_add_range(req, start, end)`,
  `request_add_if_modified_since(req, epoch_secs)`,
  `server_request_range(req, total_size)`,
  `server_request_if_modified_since(req)`, and
  `server_request_not_modified(req, last_modified_secs)` reject duplicate/
  invalid headers and out-of-range dates.
- Explicit Basic authorization: `basic_auth_header(username, password) ->
  BuildResult { status, bytes }` and `parse_basic_auth(value) -> BasicAuth {
  status, username, password }` implement RFC 7617 Basic base64 encoding/
  decoding from caller-supplied credentials only (no environment/file/network
  secret source). Empty usernames, colons in usernames, control bytes,
  malformed base64, missing `:`, and credentials over `MAX_CREDENTIAL_BYTES`
  (2048) fail closed; non-Basic schemes return `ERR_UNSUPPORTED`.
  `request_add_basic_auth` rejects a duplicate Authorization header and
  `request_authorization(req)` parses a server request header with
  `ERR_NOT_FOUND` when absent.
- Automatic Date/Server headers: `build_response_auto(resp, request_method,
  keep_alive, epoch_secs, server_name) -> BuildResult` and
  `server_response_set_default_headers(resp, epoch_secs, server_name)` add
  deterministic `Date` and `Server` headers when absent (existing values are
  preserved without duplication; empty server name uses
  `DEFAULT_SERVER_NAME == "lore-http/1.0"`). The caller supplies epoch seconds
  explicitly so no hidden clock read or nondeterminism is introduced.
- Concurrent bounded server: `serve_concurrent(listener, timeout_ms,
  max_connections, max_requests, max_workers, shutdown, handler) ->
  ServeResult` owns/closes the listener and accepted sockets, dispatches each
  accepted connection to at most `max_workers` (1..`MAX_WORKERS` = 8) spawned
  worker tasks (`std::tasks`) with bounded `std::sync` result channel, and
  aggregates answered requests. `shutdown` is an explicit `atomic[i32]`:
  non-zero stops accepting, closes queued connections, and closes keep-alive
  connections after their current request; cooperative `task_cancelled()`
  stops accepting with `ERR_CANCELLED`. Only one concurrent server per process
  is active at a time; a second call closes its listener and returns
  `ERR_BUSY`. Handlers run concurrently and must synchronize shared state;
  VM worker tasks run cooperatively through yields while native/AArch64 use
  threads.

Limitations: no HTTPS/TLS, DNS resolution, IPv6, HTTP/2, or WebSockets
(WebSocket opening handshake/frame parsing remains documented future work;
malformed/upgrade requests fail closed); no streaming body API or automatic
cookie/redirect/keep-alive behavior on the original `fetch`/`get`/`head`/
`post` APIs, and `fetch` still opens/closes one socket per hop. Response
headers/body are buffered in memory up to the documented bounds and request/
response bytes are byte strings, not validated text. Sending
`Expect`/`Upgrade` or receiving 1xx interim responses fails closed. Cookies
are plain-HTTP only (Secure rejected), proxies are explicit numeric-IPv4 HTTP
only (no CONNECT/TLS), multipart parsing is an offline bounded helper, and
`client_pipeline` requires redirects/cookies/decoding disabled. The sequential
`serve`/`serve_connection` API remains a deterministic single-connection loop;
`serve_concurrent` adds bounded worker concurrency with explicit shutdown but
has no async event-loop/nonblocking I/O integration, and VM task scheduling is
cooperative. `parse_request`/`parse_response` share the connection parser and
therefore carry `needs { net::Net }` despite being offline.

## `stdlib/time.lore`

Pure calendar arithmetic plus thin wrappers over the existing timer builtins;
no libc `time`/timezone database is used:

- `is_leap_year(year) -> bool`, `days_in_month(year, month) -> i32`,
  `days_in_year(year) -> i32`, `day_of_year(year, month, day) -> i32`
- Proleptic Gregorian conversions (Howard Hinnant algorithms):
  `days_from_civil(year, month, day) -> i64`, `civil_from_days(days) -> Date`
  (`Date { year: i64, month: i32, day: i32 }`), `weekday_from_days(days) -> i32`
  (0 = Sunday; day 0 = 1970-01-01 was Thursday), `iso_weekday_from_days`
  (1 = Monday .. 7 = Sunday)
- Validation: `is_valid_date(year, month, day)`, `is_valid_time(hour, minute,
  second)`, `is_valid_datetime(...)` (proleptic Gregorian, second 0..59).
- Formatting: `format_date(year, month, day)`, `format_date_from_days(days)`
  (`YYYY-MM-DD`), `format_time(hour, minute, second)` (`HH:MM:SS`),
  `format_offset(offset_seconds)` (`+HH:MM`/`-HH:MM`),
  `datetime_from_epoch_seconds(secs) -> DateTime`, `format_datetime(secs)`
  (`YYYY-MM-DDTHH:MM:SSZ`, UTC only, floor semantics for negative seconds so
  `-1` is `1969-12-31T23:59:59Z`), `format_datetime_with_offset(secs, offset)`
  (`YYYY-MM-DDTHH:MM:SS+HH:MM`), `weekday_from_civil(year, month, day)`,
  `weekday_name_short(weekday)` (`Sun`..`Sat`).
- Parsing: `parse_date(s) -> ParsedDate { ok, year, month, day }` strictly
  accepts `YYYY-MM-DD` (10 ASCII bytes, valid Gregorian date);
  `parse_datetime(s) -> ParsedDateTime { ok, year, month, day, hour, minute,
  second }` strictly accepts `YYYY-MM-DDTHH:MM:SSZ` (20 ASCII bytes, valid
  date/time). Invalid input returns `ok = false` with zero fields.
- Epoch conversion/arithmetic: `epoch_seconds_from_datetime(year, month, day,
  hour, minute, second) -> i64`, `epoch_seconds_from_date(year, month, day)`,
  `date_from_epoch_seconds(secs) -> Date`, `days_between(y1,m1,d1,y2,m2,d2)`,
  `add_seconds(secs, delta)`, `add_days(days, delta)`.
- Clock wrappers: `clock_ns()` (monotonic nanoseconds via `monotonic_ns`),
  `sleep_nanoseconds(ns)`, `sleep_microseconds(us)`, `sleep_milliseconds(ms)`,
  `sleep_seconds(s)` (return false if interrupted/cancelled),
  `elapsed_since_ns(start_ns)`, `elapsed_since_ms(start_ns)`,
  `elapsed_since_us(start_ns)` (clamped at 0), `wall_time_secs()`,
  `wall_time_ns()` (from `std::os`/`CLOCK_REALTIME`), `format_utc_now()`.

Limitations: no timezone database/DST or named-zone conversion (only fixed
numeric offsets), no parsing of numeric offsets or leap seconds, no
duration/calendar-month arithmetic, and no ZonedDateTime type; `clock_ns` is
monotonic and unrelated to Unix epoch time.

## `stdlib/testing.lore`

Uses the prelude `assert` builtin and `eprint_str`/`eprint_nl` (no
`extern "lang"` declaration is required) and provides:

- `check`, `check_not`, `check_msg(cond, detail)`
- `assert_eq_i32`, `assert_ne_i32`, `assert_lt_i32`, `assert_le_i32`,
  `assert_gt_i32`, `assert_ge_i32`
- `assert_eq_i64`, `assert_ne_i64`, `assert_eq_u32`, `assert_ne_u32`,
  `assert_eq_u64`, `assert_ne_u64`, `assert_eq_bool`, `assert_ne_bool`
- `assert_eq_i8`, `assert_ne_i8`, `assert_eq_i16`, `assert_ne_i16`,
  `assert_eq_u8`, `assert_ne_u8`, `assert_eq_u16`, `assert_ne_u16`,
  `assert_eq_isize`, `assert_ne_isize`, `assert_eq_usize`,
  `assert_ne_usize`
- `assert_eq_str`, `assert_ne_str`, `assert_eq_bytes`, `assert_ne_bytes`
- `assert_eq_f64` (exact, NaN never equal), `assert_close_f64` (absolute
  tolerance; rejects NaN, NaN tolerance, and negative tolerance)

On failure each helper prints one deterministic line to stderr before the
`assert` abort. Equality failures include escaped expected/actual values and
a diff: integers report `diff=+N`/`-N`, `f64` reports `diff=<actual-expected>`
plus `abs_diff`, booleans report `diff=values differ`, and strings/bytes
report `lengths=EN,AN` plus `first_diff=byte N`, the expected/actual byte
decimal values, escaped bytes, or `end-of-string`. The VM error trace and the
CLI `lang test` JSON receipt also carry source `line`/`column` spans for the
failing call (the VM records user call-site spans through helper frames; the
native CLI receipt records the test declaration span and the native stderr
backtrace prints function frames). The process exits non-zero (VM `E0001`,
native assertion exit `1`). A single trait-generic equality helper remains
planned because the language has no trait-based formatting surface yet;
primitive and string/bytes helpers cover the safe built-in types.

`std::sync` exposes `ORDERING_RELAXED`/`ORDERING_ACQUIRE`/`ORDERING_RELEASE`/
`ORDERING_ACQREL`/`ORDERING_SEQCST` as constants and i32/i64 wrappers for
channels, mutexes, rwlocks and atomics (`RecvI32`/`RecvI64`,
`LockI32`/`LockI64`). `std::tasks` wraps task yield/cancel/sleep/clock,
i32/i64/bool joins (`OptionI32`/`OptionI64`/`OptionBool`), timer arming and
join/timed-wait. `driver_sync.lore` and `driver_tasks.lore` exercise the
deterministic single-threaded subsets on VM and native builds; predicate-driven
property runners remain open because function values are absent, while
`std::verify` provides reusable runtime invariant/refinement checks.

## `stdlib/proptest.lore`

Deterministic property-testing building blocks (no external RNG or clock):

- `splitmix64(state)`, `sample_u64(seed, index)`, `sample_u32(seed, index)`,
  `sample_i32(seed, index)`, `sample_i64(seed, index)`,
  `sample_range_i32(seed, index, lo, hi)`,
  `sample_range_u32(seed, index, lo, hi)`,
  `sample_range_i64(seed, index, lo, hi)` and
  `sample_range_u64(seed, index, lo, hi)` (full-width ranges avoid checked
  arithmetic/cast traps by explicit wrap/bit reconstruction),
  `sample_f64_unit(seed, index)` (`[0.0, 1.0)` from 53 bits),
  `sample_bool(seed, index)`, `sample_byte(seed, index)`,
  `sample_bytes(seed, index, len)` (raw byte string),
  `sample_ascii_str(seed, index, len)`
- Samples are addressed by `(seed, index)` so tests never depend on call order
  and are identical across VM and native builds. Invalid `hi < lo` ranges
  deterministically return `lo`; negative byte/string lengths return empty.
  There is no hidden RNG state or time input.
- `shrink_i32(x)`, `shrink_i32_at(x, attempt)`, `shrink_i64(x)`,
  `shrink_i64_at(x, attempt)` (single-step halving chains toward zero)
- Automatic shrinking state machine `ShrinkRun`: `shrink_begin_i32`,
  `shrink_begin_i64`, `shrink_done`, `shrink_candidate_i32`,
  `shrink_candidate_i64`, `shrink_step(run, still_fails)`,
  `shrink_current_i32`, `shrink_current_i64`, `shrink_steps`,
  `shrink_accepted`, `shrink_trace`. Callers loop
  `while !shrink_done(r) { c = shrink_candidate_i64(r); r = shrink_step(r, predicate_fails(c)); }`;
  accepted candidates halve magnitude toward zero, rejected candidates halve
  the step, and the deterministic trace records
  `start=...; try=<value>:accept|reject; ...; final=<value>; steps=<n>`.
  Shrinking preserves sign and handles `i64::MIN` without overflow.
- `PropStats { checks, failures }`: `stats_new`, `stats_record`,
  `stats_record_n`, `stats_merge`, `stats_checks`, `stats_failures`,
  `stats_all_ok`, `assert_all_ok`, `assert_in_range_i32`, `assert_same_u64`,
  `stats_summary`, `stats_receipt(seed, stats)`.
- Seed receipt `PropReceipt`: `receipt_new(seed, samples)`,
  `receipt_record`, `receipt_record_i64`, `receipt_set_shrink`,
  `receipt_seed`, `receipt_checks`, `receipt_failures`, `receipt_ok`,
  `receipt_summary`, `assert_receipt_ok`. The one-line summary records
  `seed`, planned `samples`, `checks`, `failures`, `first_failure_index`,
  `first_failure_value`, `shrunk_value`, `shrink_steps`, and the shrink
  `trace`, so a failing property run is reproducible from the receipt alone.

- Bounded strategy descriptors: `StrategyKind` (`Invalid`, `Bool`, `Byte`,
  `RangeI32`, `AsciiStr`, `Bytes`, `OptionI32`), `Strategy { kind, lo, hi,
  min_len, max_len }`, constructors `strategy_bool`, `strategy_byte`,
  `strategy_range_i32`, `strategy_small_int` (`[-16, 16]`), `strategy_ascii_str`,
  `strategy_bytes`, `strategy_option_i32`, kind encoders `strategy_kind`,
  `strategy_kind_code`/`strategy_kind_from_code` (unknown code -> `Invalid`),
  `strategy_kind_name`, canonical `strategy_encode` descriptor, and typed
  deterministic generators `strategy_generate_bool`, `strategy_generate_i32`,
  `strategy_generate_byte`, `strategy_generate_str`,
  `strategy_generate_option_i32`. Negative lengths clamp to 0 and inverted
  ranges collapse to the singleton `[lo, lo]`; mismatched kinds return the
  documented zero/false/empty/`None` fallback.
- Bounded exhaustive enumerators `Exhaustive`: `exhaust_bool`,
  `exhaust_byte(limit)` (`0..=min(limit,256)`), `exhaust_range_i32(lo, hi,
  limit)`, `exhaust_option_i32(lo, hi, limit)` (`None` then `Some(lo..=hi)`),
  `exhaust_ascii_str(max_len, limit)` (all strings over `"abc"`, lengths
  `0..=clamp(max_len,0,8)` in length-then-lexicographic order; bounded by
  `limit`), plus `exhaust_kind`, `exhaust_index`, `exhaust_count`,
  `exhaust_done`, `exhaust_next`, `exhaust_reset`, and typed
  `exhaust_value_bool`/`exhaust_value_i32`/`exhaust_value_byte`/
  `exhaust_value_option_i32`/`exhaust_value_str`. Empty/inverted domains and
  non-positive limits produce `count == 0` with `exhaust_done == true`.
- Value shrink helpers `shrink_bool` (toward `false`), `shrink_byte` (halving),
  `shrink_str` (halving byte length, `""` for length 0/1), and
  `shrink_option_i32` (toward `None`).
- Structured failure reports `FailureReport { failed, code, seed,
  sample_index, path, value, shrunk, shrink_steps, shrink_trace_text, detail }`:
  `failure_ok`, `failure_report`, `failure_attach_shrink` (attaches a
  `ShrinkRun` result/trace), getters `failure_failed`/`failure_code`/
  `failure_seed`/`failure_sample_index`/`failure_path`/`failure_value`/
  `failure_shrunk`/`failure_shrink_steps`/`failure_detail`, canonical
  `failure_summary`, and `assert_failure_ok`. Invariant checkers
  `check_range_i32`, `check_bounds_i32_slice(xs, count, lo, hi, seed, ...)`,
  and `check_monotonic_i32_slice(xs, count, seed, ...)` return passing or
  failing reports carrying seed, sample index, logical path, value, and
  deterministic error code/detail without closures.

Because closures/captures and predicate-runner APIs remain unimplemented
(non-capturing function values with scalar/`str`/aggregate payloads exist,
see `docs/fn-values.md`), the caller still writes its predicate and drives the
sample/shrink loop itself; automatic closure-taking property runners and
generic `fn(T) -> R` generator callbacks remain unimplemented.

## `stdlib/verify.lore`

Reusable runtime-checkable contract/refinement/invariant helpers returning a
structured `VerifyResult` rather than trapping on a failed invariant:

- Error codes/constants: `VerifyError` (`None`, `Bounds`, `Monotonic`,
  `Linear`, `Sorted`, `Unique`, `MapInvariant`, `VectorInvariant`,
  `InvalidArgument`, `Contract`), numeric constants `VERIFY_OK=0`,
  `VERIFY_ERR_BOUNDS=1`, `VERIFY_ERR_MONOTONIC=2`, `VERIFY_ERR_LINEAR=3`,
  `VERIFY_ERR_SORTED=4`, `VERIFY_ERR_UNIQUE=5`, `VERIFY_ERR_MAP=6`,
  `VERIFY_ERR_VECTOR=7`, `VERIFY_ERR_ARGUMENT=8`, `VERIFY_ERR_CONTRACT=9`,
  and `verify_error_code`/`verify_error_name`.
- Result type `VerifyResult { ok, error, error_code, index, left, right,
  detail }` with `result_ok`, `result_error`, `result_code`, `result_index`,
  `result_left`, `result_right`, `result_detail`, canonical `result_summary`
  (`ok=<bool> error=<name> code=<n> index=<n> left=<i64> right=<i64>
  detail=<text>`), and `assert_ok` (reports the summary via `testing`).
- Contract/refinement checks: `in_range_i32`/`in_range_i64` predicates,
  `check_contract(condition, detail)`, `check_implies(antecedent, consequent)`,
  `check_refines_i32`/`check_refines_i64`, `check_range_i32`/
  `check_range_i64` (empty `lo > hi` reports `InvalidArgument`).
- Slice-view invariant checks (explicit `count` because slice views have no
  length query; the caller must keep `count` within the real view extent,
  otherwise indexing traps `R0001`): `check_bounds_i32`/`check_bounds_i64`
  (`[lo, hi]` with first offending index), `check_monotonic_i32`/
  `check_monotonic_i64` (either non-decreasing or non-increasing, first
  direction reversal), `check_sorted_i32`/`check_sorted_i64` (ascending with
  first inversion), `check_unique_i32`/`check_unique_i64` (first duplicate
  pair as index/second value with earlier value in `left`), and
  `check_linear_i32` (constant-difference arithmetic progression using
  overflow-safe `i64` expected values). Negative `count` reports
  `InvalidArgument`; counts `0..2` are vacuously monotonic/sorted/unique/linear.
- Fixed-capacity container invariants over `std::collections`:
  `check_vec_i32`/`check_vec_i64`/`check_vec_u32` (`0 <= len <= 16`),
  `check_map_i32` (slot states `0..2`, live-slot count equals `len`, no
  duplicate live keys; reports `index=slot` and key values), and
  `check_map_string` (live-slot count equals `len`, no duplicate live keys).
- These checks are deterministic, mutation-free, and usable as explicit
  runtime contract/refinement checks in tests and drivers; they do not replace
  the `lang verify` obligation solver or formal SMT/Lemma proofs.

## Migration notes: width/arity-suffixed APIs

Width-suffixed (`_i32`, `_i64`, `_u32`, `_u64`, ...) and arity-suffixed
(`concat3`, `format_row1`/`2`/`3`, `array1`/`2`/`3`, ...) public APIs are
being reduced rather than removed in place. The compatibility policy is:

1. Add a canonical generic or slice/slice-view alternative where the
   frontend/ownership rules permit it (`core::min[T]`, `math::gcd[T]`,
   `math::pow[T]`, `format::concat_slice`, `csv::format_row`,
   `json::array_values`/`object_entries`, `toml::inline_table_entries`).
2. Keep the old wrapper accepted and mark it `@deprecated(REPLACEMENT)` when
   the replacement has the same call shape (mechanically rewritten by `lang
   fix --rule migration`), or plain `@deprecated` with a documented call-shape
   migration when it does not (no silent breaking change; wrappers remain
   until the deprecation cycle completes).
3. In-tree drivers, tests, examples, and stdlib callers use the canonical
   APIs; the compatibility corpus pins a mechanical migration fixture.
4. Remaining suffixed APIs are inventoried with per-family justifications in
   the generated block below (also emitted as deterministic JSON by
   `scripts/stdlib-api-inventory.py --json build/stdlib-api-inventory.json`).

Examples:

```lore
// Generic same-shape migration (mechanical W0200 fix):
i32 lo = core::min_i32(7, 3);      // before
i32 lo = core::min(7, 3);          // after
i64 g = math::gcd_i64(48i64, 18i64); // before
i64 g = math::gcd(48i64, 18i64);     // after

// Slice/arity migration (view requires an addressable local array):
str[3] row = ["a", "b,c", "d\"e"];
print_str(csv::format_row(&row, 3));
```

<!-- BEGIN stdlib-api-inventory -->
### Width/arity-suffixed stdlib API inventory

Generated deterministically by `scripts/stdlib-api-inventory.py` from `stdlib/*.lore`; do not edit this block by hand.

Scanned 26 stdlib modules and 1567 public functions: 492 width/arity-suffixed public APIs remain in source (37 deprecated compatibility wrappers and 455 active justified APIs).

#### Deprecated compatibility wrappers

| Module | API | Migration |
| --- | --- | --- |
| `core` | `abs_i32` | rename to `abs` (`lang fix --rule migration`) |
| `core` | `abs_i64` | rename to `abs` (`lang fix --rule migration`) |
| `core` | `clamp_i32` | rename to `clamp` (`lang fix --rule migration`) |
| `core` | `clamp_i64` | rename to `clamp` (`lang fix --rule migration`) |
| `core` | `clamp_u32` | rename to `clamp` (`lang fix --rule migration`) |
| `core` | `clamp_u64` | rename to `clamp` (`lang fix --rule migration`) |
| `core` | `copy_i32` | rename to `copy_value` (`lang fix --rule migration`) |
| `core` | `copy_i64` | rename to `copy_value` (`lang fix --rule migration`) |
| `core` | `copy_str` | rename to `copy_value` (`lang fix --rule migration`) |
| `core` | `max_i32` | rename to `max` (`lang fix --rule migration`) |
| `core` | `max_i64` | rename to `max` (`lang fix --rule migration`) |
| `core` | `max_u32` | rename to `max` (`lang fix --rule migration`) |
| `core` | `max_u64` | rename to `max` (`lang fix --rule migration`) |
| `core` | `min_i32` | rename to `min` (`lang fix --rule migration`) |
| `core` | `min_i64` | rename to `min` (`lang fix --rule migration`) |
| `core` | `min_u32` | rename to `min` (`lang fix --rule migration`) |
| `core` | `min_u64` | rename to `min` (`lang fix --rule migration`) |
| `core` | `sign_i32` | rename to `sign` (`lang fix --rule migration`) |
| `core` | `swap_pair_i32` | rename to `swap_pair` (`lang fix --rule migration`) |
| `core` | `swap_pair_i64` | rename to `swap_pair` (`lang fix --rule migration`) |
| `csv` | `format_row1` | `csv::format_row` with a local `str[1]` and count `1` |
| `csv` | `format_row2` | `csv::format_row` with a local `str[2]` and count `2` |
| `csv` | `format_row3` | `csv::format_row` with a local `str[3]` and count `3` |
| `format` | `concat3` | `format::concat_slice` with a local `str[3]` and count `3` |
| `json` | `array1` | `json::array_values` with a local `str[1]` and count `1` |
| `json` | `array2` | `json::array_values` with a local `str[2]` and count `2` |
| `json` | `array3` | `json::array_values` with a local `str[3]` and count `3` |
| `json` | `object1` | `json::object_entries` with local `str[1]` key/value arrays and count `1` |
| `json` | `object2` | `json::object_entries` with local `str[2]` key/value arrays and count `2` |
| `math` | `gcd_i32` | rename to `gcd` (`lang fix --rule migration`) |
| `math` | `gcd_i64` | rename to `gcd` (`lang fix --rule migration`) |
| `math` | `lcm_i32` | rename to `lcm` (`lang fix --rule migration`) |
| `math` | `lcm_i64` | rename to `lcm` (`lang fix --rule migration`) |
| `math` | `pow_i32` | rename to `pow` (`lang fix --rule migration`) |
| `math` | `pow_u64` | rename to `pow` (`lang fix --rule migration`) |
| `toml` | `inline_table1` | `toml::inline_table_entries` with local `str[1]` key/value arrays and count `1` |
| `toml` | `inline_table2` | `toml::inline_table_entries` with local `str[2]` key/value arrays and count `2` |

#### Remaining active justified APIs

| Module | Category | APIs | Justification |
| --- | --- | --- | --- |
| `collections` | `fixed-array-kernel` | `contains_i32_4`, `contains_i32_8`, `count_i32_4`, `count_i32_8`, `index_of_i32_4`, `index_of_i32_8`, `max_i32_4`, `max_i32_8`, `max_i64_4`, `min_i32_4`, `min_i32_8`, `min_i64_4`, `reverse_i32_4`, `reverse_i32_8`, `sum_i32_4`, `sum_i32_8`, `sum_i64_4` | Fixed-array kernel over a concrete element type and length; array lengths are distinct types and slice views carry no length query, so element width and arity stay explicit. |
| `collections` | `legacy-fixed-container` | `map_i32_contains`, `map_i32_get`, `map_i32_len`, `map_i32_new`, `map_i32_put`, `map_i32_remove`, `map_i32_slot_key`, `map_i32_slot_live`, `map_i32_slot_val`, `set_i32_contains`, `set_i32_insert`, `set_i32_len`, `set_i32_new`, `set_i32_remove`, `set_i32_slot_key`, `set_i32_slot_live`, `vec_i32_binary_search`, `vec_i32_clear`, `vec_i32_contains`, `vec_i32_extend`, `vec_i32_first`, `vec_i32_get`, `vec_i32_index_of`, `vec_i32_insert`, `vec_i32_is_empty`, `vec_i32_is_full`, `vec_i32_last`, `vec_i32_len`, `vec_i32_new`, `vec_i32_pop`, `vec_i32_push`, `vec_i32_remove`, `vec_i32_resize`, `vec_i32_reverse`, `vec_i32_set`, `vec_i32_sort`, `vec_i32_sum`, `vec_i32_truncate`, `vec_i64_binary_search`, `vec_i64_clear`, `vec_i64_contains`, `vec_i64_first`, `vec_i64_get`, `vec_i64_index_of`, `vec_i64_insert`, `vec_i64_is_empty`, `vec_i64_is_full`, `vec_i64_last`, `vec_i64_len`, `vec_i64_new`, `vec_i64_pop`, `vec_i64_push`, `vec_i64_remove`, `vec_i64_resize`, `vec_i64_set`, `vec_i64_sort`, `vec_i64_sum`, `vec_i64_truncate`, `vec_u32_binary_search`, `vec_u32_clear`, `vec_u32_contains`, `vec_u32_get`, `vec_u32_get_or`, `vec_u32_index_of`, `vec_u32_insert`, `vec_u32_is_empty`, `vec_u32_is_full`, `vec_u32_len`, `vec_u32_new`, `vec_u32_pop`, `vec_u32_push`, `vec_u32_remove`, `vec_u32_resize`, `vec_u32_reverse`, `vec_u32_set`, `vec_u32_sort`, `vec_u32_sum`, `vec_u32_truncate` | Monomorphic fixed-capacity compatibility container API; generic `HeapVec[T]`/`HeapMap[K,V]`/`HeapSet[T]`/`Arena[T]` are canonical. Wrappers stay accepted until callers migrate. |
| `collections` | `legacy-heap-container` | `arena_i32_alloc`, `arena_i32_chunk_count`, `arena_i32_free`, `arena_i32_get`, `arena_i32_get_or`, `arena_i32_len`, `arena_i32_new`, `arena_i32_reset`, `arena_i32_set`, `heap_list_i32_clear`, `heap_list_i32_free`, `heap_list_i32_get`, `heap_list_i32_get_or`, `heap_list_i32_is_empty`, `heap_list_i32_iter_get`, `heap_list_i32_iter_valid`, `heap_list_i32_len`, `heap_list_i32_new`, `heap_list_i32_peek`, `heap_list_i32_pop_front`, `heap_list_i32_push_front`, `heap_map_i32_clear`, `heap_map_i32_contains`, `heap_map_i32_free`, `heap_map_i32_get`, `heap_map_i32_get_or`, `heap_map_i32_is_empty`, `heap_map_i32_iter_valid`, `heap_map_i32_key_at`, `heap_map_i32_len`, `heap_map_i32_lookup`, `heap_map_i32_new`, `heap_map_i32_put`, `heap_map_i32_remove`, `heap_map_i32_value_at`, `heap_set_i32_clear`, `heap_set_i32_contains`, `heap_set_i32_free`, `heap_set_i32_insert`, `heap_set_i32_is_empty`, `heap_set_i32_iter_valid`, `heap_set_i32_key_at`, `heap_set_i32_len`, `heap_set_i32_new`, `heap_set_i32_remove`, `heap_vec_i32_chunk_count`, `heap_vec_i32_clear`, `heap_vec_i32_contains`, `heap_vec_i32_copy_to_slice`, `heap_vec_i32_first`, `heap_vec_i32_free`, `heap_vec_i32_from_slice`, `heap_vec_i32_get`, `heap_vec_i32_get_or`, `heap_vec_i32_index_of`, `heap_vec_i32_is_empty`, `heap_vec_i32_iter_get`, `heap_vec_i32_iter_valid`, `heap_vec_i32_last`, `heap_vec_i32_len`, `heap_vec_i32_new`, `heap_vec_i32_pop`, `heap_vec_i32_push`, `heap_vec_i32_push_slice`, `heap_vec_i32_remove_at`, `heap_vec_i32_resize`, `heap_vec_i32_set`, `heap_vec_i32_sum`, `heap_vec_i32_truncate`, `heap_vec_i32_try_get` | Monomorphic heap/arena compatibility wrapper; the canonical generic heap container APIs (`HeapVec[T]`/`HeapMap[K,V]`/`HeapSet[T]`/`Arena[T]`) exist. Retained for existing callers and typed chunk aliases. |
| `encoding` | `single-byte-conversion` | `byte_to_str` | Converts one `u8` byte to a one-byte string; the source type is the semantic input contract, not an API width family. |
| `format` | `fixed-width-hex` | `hex_u32`, `hex_u64` | Fixed-width lowercase hex output (8/16 digits, zero padded); the digit count is the API contract, not an implementation detail. |
| `format` | `ieee-float-formatting` | `f64_fixed`, `f64_is_finite`, `f64_to_str` | IEEE-754 `f64` finite/fixed-decimal formatting; only `f64` exists and rounding/edge behavior is representation-specific. |
| `format` | `typed-formatting` | `bool_to_str`, `i32_to_str`, `i64_to_str`, `u32_to_str`, `u64_to_str` | Type-specialized value-to-string conversion; the frontend has no generic `Display`/formatting trait, so signed/unsigned/bool handling and decimal range are explicit per type. |
| `hash` | `hash-width-kernel` | `add_wrap_u32_wide`, `add_wrap_u64`, `low32_i64`, `mix_u64`, `mul_wrap_u64`, `sub_wrap_u64` | Fixed-width wrapping/hash arithmetic whose width (32/64-bit modular semantics) is part of the algorithm contract. |
| `io` | `typed-io-wrapper` | `bw_write_bool`, `bw_write_i32`, `bw_write_i32_line`, `bw_write_i64`, `sr_parse_i32`, `sr_peek_i32`, `sw_write_bool`, `sw_write_bool_line`, `sw_write_i32`, `sw_write_i32_line`, `sw_write_i64`, `sw_write_i64_line`, `write_bool`, `write_bool_line`, `write_err_str`, `write_i32`, `write_i32_line`, `write_i64`, `write_i64_line`, `write_str`, `write_u32`, `write_u32_line`, `write_u64`, `write_u64_line` | Typed I/O formatting wrapper over print/buffer primitives; generic `Read`/`Write` traits cover framework dispatch while concrete scalar writers avoid a generic formatting trait. |
| `json` | `typed-json-value` | `bool_at`, `bool_value`, `dom_array_append_bool`, `dom_extract_bool`, `dom_extract_i64`, `dom_extract_u64`, `dom_new_bool`, `dom_object_put_bool`, `dom_total_text_bytes`, `extract_bool`, `extract_i64`, `extract_u64`, `number_i32`, `number_i64`, `number_u64`, `writer_bool`, `writer_i64`, `writer_u64` | Typed JSON scalar builder/extraction/writer helper (including the growable DOM equivalents and its explicit usize byte counter); JSON syntax is untyped text, so the concrete scalar domain is explicit. Generic AST/DOM parse/lookup/write APIs remain canonical for dynamic trees. |
| `math` | `ieee-float-kernel` | `f64_abs`, `f64_clamp`, `f64_is_nan`, `f64_max`, `f64_min`, `f64_sign` | `f64` is the only floating-point type; these helpers define IEEE edge behavior (NaN ordering, signed zero, `f64::MIN`-style traps) for that exact representation. |
| `math` | `integer-sqrt-kernel` | `isqrt_i32`, `isqrt_u64` | Width-specific loop arithmetic avoids generic ownership reuse of shifted operands; both `u64` and signed `i32` domains keep explicit input/return ranges and negative-input behavior. |
| `math` | `overflow-safe-u64-kernel` | `mul_mod_u64`, `pow_mod_u64` | Overflow-safe modular arithmetic is defined on the full `u64` range with wrap-safe doubling; narrower or generic widths do not share the same overflow contract. |
| `net` | `ip-address-parser` | `format_ipv4`, `format_ipv6`, `parse_ipv4`, `parse_ipv6`, `resolve_ipv4`, `resolve_ipv6` | IPv4 dotted-quad and IPv6 colon-hex parser/formatters/resolvers; the `4`/`6` is the address-family width, not fixed arity, and DNS names are explicitly unsupported by the strict numeric parsers. |
| `net` | `ipv6-socket-family` | `bind_v6`, `connect_v6`, `dns_config_add_server_v6`, `recv_from_v6`, `send_to_v6`, `socket_v6` | Explicit AF_INET6/dual-stack socket or nameserver family variant; the `v6` suffix names the address family rather than an arity, and the existing IPv4 APIs remain unchanged. |
| `prelude` | `bootstrap-enum-shim` | `ok_i32`, `unwrap_or_i32`, `unwrap_or_result_i32` | Concrete `OptionI32`/`ResultI32` bootstrap compatibility shim; canonical generic `option_unwrap_or`/`result_unwrap_or`/`result_ok` operate on `Option[T]`/`Result[T,E]`, so migration changes the enum type and is documented in `docs/stdlib.md` (tracked under task #30). |
| `proptest` | `typed-generator-domain` | `assert_in_range_i32`, `assert_same_u64`, `check_bounds_i32_slice`, `check_monotonic_i32_slice`, `check_range_i32`, `exhaust_ascii_str`, `exhaust_bool`, `exhaust_option_i32`, `exhaust_range_i32`, `exhaust_value_bool`, `exhaust_value_i32`, `exhaust_value_option_i32`, `exhaust_value_str`, `receipt_record_i64`, `sample_ascii_str`, `sample_bool`, `sample_bytes`, `sample_f64_unit`, `sample_i32`, `sample_i64`, `sample_range_i32`, `sample_range_i64`, `sample_range_u32`, `sample_range_u64`, `sample_u32`, `sample_u64`, `shrink_begin_i32`, `shrink_begin_i64`, `shrink_bool`, `shrink_candidate_i32`, `shrink_candidate_i64`, `shrink_current_i32`, `shrink_current_i64`, `shrink_i32`, `shrink_i32_at`, `shrink_i64`, `shrink_i64_at`, `shrink_option_i32`, `shrink_str`, `strategy_ascii_str`, `strategy_bool`, `strategy_bytes`, `strategy_generate_bool`, `strategy_generate_i32`, `strategy_generate_option_i32`, `strategy_generate_str`, `strategy_option_i32`, `strategy_range_i32` | Deterministic typed generator/strategy/shrinker/exhaustive domain helper keyed by concrete scalar/byte/string/option type; generic callback/property combinators remain blocked on function values, so typed domains stay explicit. |
| `sync` | `concurrency-builtin-wrapper` | `atomic_i32`, `atomic_i32_cas`, `atomic_i32_fetch_add`, `atomic_i32_fetch_sub`, `atomic_i32_load`, `atomic_i32_store`, `atomic_i32_swap`, `atomic_i64`, `atomic_i64_cas`, `atomic_i64_fetch_add`, `atomic_i64_fetch_sub`, `atomic_i64_load`, `atomic_i64_store`, `atomic_i64_swap`, `chan_i32`, `chan_i64`, `close_i32`, `close_i64`, `destroy_chan_i32`, `destroy_chan_i64`, `mutex_i32_destroy`, `mutex_i32_get`, `mutex_i32_lock`, `mutex_i32_lock_timeout`, `mutex_i32_new`, `mutex_i32_new_init`, `mutex_i32_set`, `mutex_i32_trylock`, `mutex_i32_unlock`, `mutex_i64_destroy`, `mutex_i64_get`, `mutex_i64_lock`, `mutex_i64_lock_timeout`, `mutex_i64_new`, `mutex_i64_new_init`, `mutex_i64_set`, `mutex_i64_trylock`, `mutex_i64_unlock`, `recv_i32`, `recv_i64`, `recv_timeout_i32`, `recv_timeout_i64`, `rwlock_i32_destroy`, `rwlock_i32_get`, `rwlock_i32_new`, `rwlock_i32_new_init`, `rwlock_i32_read_lock`, `rwlock_i32_read_lock_timeout`, `rwlock_i32_read_trylock`, `rwlock_i32_read_unlock`, `rwlock_i32_set`, `rwlock_i32_write_lock`, `rwlock_i32_write_lock_timeout`, `rwlock_i32_write_trylock`, `rwlock_i32_write_unlock`, `rwlock_i64_destroy`, `rwlock_i64_get`, `rwlock_i64_new`, `rwlock_i64_new_init`, `rwlock_i64_read_lock`, `rwlock_i64_read_unlock`, `rwlock_i64_set`, `rwlock_i64_write_lock`, `rwlock_i64_write_unlock`, `send_i32`, `send_i64`, `send_timeout_i32`, `send_timeout_i64`, `try_recv_i32`, `try_recv_i64`, `try_send_i32`, `try_send_i64` | Thin monomorphic wrapper over generic compiler concurrency builtins (`chan[T]`, `mutex[T]`, `rwlock[T]`, `atomic[T]`) with stable result structs and named orderings; generic builtins are canonical and these wrappers stay compatible for existing callers. |
| `tasks` | `task-join-wrapper` | `cancel_i32`, `join_bool`, `join_complete_i32`, `join_complete_timeout_i32`, `join_i32`, `join_i64`, `join_timeout_bool`, `join_timeout_i32`, `join_timeout_i64` | `join_value` writes a typed out-parameter, so joins are instantiated per concrete `Task[T]`; concrete result/Option wrappers stay explicit while `Task[T]`/scope builtins remain canonical. |
| `testing` | `typed-assertion-diagnostic` | `assert_close_f64`, `assert_eq_bool`, `assert_eq_bytes`, `assert_eq_f64`, `assert_eq_i16`, `assert_eq_i32`, `assert_eq_i64`, `assert_eq_i8`, `assert_eq_isize`, `assert_eq_str`, `assert_eq_u16`, `assert_eq_u32`, `assert_eq_u64`, `assert_eq_u8`, `assert_eq_usize`, `assert_ge_i32`, `assert_gt_i32`, `assert_le_i32`, `assert_lt_i32`, `assert_ne_bool`, `assert_ne_bytes`, `assert_ne_i16`, `assert_ne_i32`, `assert_ne_i64`, `assert_ne_i8`, `assert_ne_isize`, `assert_ne_str`, `assert_ne_u16`, `assert_ne_u32`, `assert_ne_u64`, `assert_ne_u8`, `assert_ne_usize` | Deterministic per-type expected/actual/diff diagnostics (signed/unsigned/f64/bytes/string) require concrete value formatting and arithmetic; no generic `Display`/`Debug` formatting trait exists yet, so typed assertion helpers stay explicit. |
| `text` | `substring-search` | `find_str` | Substring search over `str`; the `str` token names the needle type rather than a width/arity-suffixed variant of another API. |
| `toml` | `typed-toml-value` | `dom_array_append_bool`, `dom_table_put_bool`, `dom_total_text_bytes`, `entry_bin_i64`, `entry_bool`, `entry_f64`, `entry_hex_i64`, `entry_i64`, `entry_multiline_str`, `entry_oct_i64`, `entry_str`, `format_bin_i64`, `format_hex_i64`, `format_oct_i64`, `get_bool`, `get_bool_at`, `get_f64`, `get_f64_at`, `get_i64`, `get_i64_at`, `get_path_bool`, `get_path_f64`, `get_path_i64`, `parse_f64`, `parse_i64` | Typed TOML parse/accessor/serializer helper; TOML scalar kinds are concrete (i64/f64/bool/string/integer radix) and the generic AST (`TomlTree`) is the canonical dynamic representation. |
| `verify` | `runtime-verification-kernel` | `check_bounds_i32`, `check_bounds_i64`, `check_linear_i32`, `check_map_i32`, `check_monotonic_i32`, `check_monotonic_i64`, `check_range_i32`, `check_range_i64`, `check_refines_i32`, `check_refines_i64`, `check_sorted_i32`, `check_sorted_i64`, `check_unique_i32`, `check_unique_i64`, `check_vec_i32`, `check_vec_i64`, `check_vec_u32`, `in_range_i32`, `in_range_i64` | Concrete scalar/slice/container runtime verification helper; `VerifyResult` stores `i64` operands and slice-view checks take an explicit count because views expose no length query. |
<!-- END stdlib-api-inventory -->

## Tests

Run the stdlib test harness with the built CLI:

```sh
python3 tests/stdlib/test_stdlib.py
```

The harness (`tests/stdlib/test_stdlib.py`, Python stdlib `unittest`) checks:

1. Every `stdlib/*.lore` file passes `build/lang check` and `build/lang own`
   with exit 0 (and the expected twenty-five modules exist).
2. Each driver (`tests/stdlib/driver_*.lore`) is a standalone program that
   imports its stdlib module (`import std::math;`, `math::gcd(...)`) and is
   executed with `build/lang run`; stdout is compared exactly. Python `zlib`
   and `gzip` cross-checks verify `compress::zlib_compress`/
   `compress::gzip_compress`/`compress::zlib_compress_dict` decode in Python,
   Python stored/dynamic zlib/gzip output decodes in Lang, online chunked
   zlib/gzip output prefixes/deltas decode incrementally, optimal stored/fixed/
   dynamic deflate block selection round-trips, and the bounded zstd
   encoder/decoder interoperates with Python `compression.zstd` compressed/
   raw/RLE/treeless/checksummed, concatenated/skippable, and raw-content
   dictionary frames through VM and native parity tests with explicit failure
   codes.
   Python `json`/`csv`/`re` cross-checks verify `JsonWriter` compact/pretty
   output, `CsvWriter` default/custom-delimiter output (and Python
   `csv.writer` input read by `CsvReader`), and regex search spans/groups/ASCII
   properties/lookahead against Python semantics; the
   `test_regex_python_interop`, `test_csv_writer_python_interop`,
   `test_csv_config_python_interop`, `test_json_writer_python_interop`,
   `test_proptest_strategy_python_interop`
   (SplitMix64 samples, strategies, option generation, exhaustive string
   enumeration) and `test_verify_invariants_python_interop` (bounds/monotonic/
   sorted/unique/linear/range/contract result fields) tests are included in
   the suite and compare VM and native outputs against independent Python
   models.
3. Every driver (including `format`, `float`, `hash`, `encoding`,
   `containers`, `heap_containers`, `hash_containers`, `crypto`, `blake3`,
   `compress`, `unicode`,
   `toml`, `toml_more`, `toml_ast`, `toml_schema`, `toml_schema_more`,
   `proptest`, `proptest_more`, `verify`, `json`, `json_stream`,
   `json_stream_large`, `json_writer`,
   `compress_more`, `blake3_more`, `csv`, `csv_writer`, `csv_config`,
   `regex`, `regex_more`, `regex_unicode`, `time`, `os`, `os_exit`, `os_fs`, `os_fd`, `sync`
   and `tasks`) is also built with `build/lang build` and the resulting native
   binaries are checked
   for byte-identical stdout and exit status. `json_stream` exercises streaming
   JSON chunk boundaries, malformed/truncated/duplicate/invalid-escape paths
   and typed extraction success/failure codes; `json_stream_large` streams
   >64 KiB input (`parse` still rejects it with `JSON_ERR_INPUT_LIMIT`);
   `json_writer` covers compact/pretty chunked writer events and state/number/
   depth/sticky error paths; `toml_ast`/`toml_schema` cover generic AST
   traversal/serialization round-trips, unchanged validation/conflict
   diagnostics, nested/array-of-table schema constraints and schema
   failure/capacity paths; `toml_schema_more` covers float ranges, regex
   constraints plus compile/runtime/mismatch codes, quoted-key path rules and
   malformed path diagnostics; `csv_writer` covers default/configured writers,
   CRLF, round-trip and invalid-configuration failures; `csv_config` covers
   strict configured delimiters/quotes/escape/doubling/newline/header, sticky
   malformed-quoting byte/line/column diagnostics, trait/buffer loading, writer
   round-trip parity, and a large streaming scan; `regex_more` covers
   named captures, the documented ASCII property subset, positive/negative
   lookahead, bounded lookaround depth/steps and compiled-program reuse;
   `regex_unicode` covers Unicode categories/scripts/aliases and BMP tables,
   negated/class Unicode properties, malformed-UTF-8 fail-closed matching,
   `(?i)`/`(?i:...)` simple Unicode folding/escapes named backrefs, malformed
   Unicode-escape/backref diagnostics, step/backtrack resource errors,
   structural program validation, invalid-pattern fail-closed bool APIs and
   deterministic repeatability; `compress_more`/`blake3_more` cover adaptive dynamic-Huffman blocks, online
   zlib/gzip output, zstd raw/RLE compressed-block fail-loud paths, and BLAKE3
   XOF/full-tree vectors. The
   `containers` driver exercises fixed-capacity `VecI32`/`VecI64`/`MapI32`/
   `SetI32`; `heap_containers` exercises growth/chunk reallocation and cleanup
   for `HeapVecI32`/`HeapListI32`/`HeapMapI32`/`HeapSetI32`/`ArenaI32` plus an
   `R0001` bounds-trap check; `hash_containers` exercises `HashMap[K,V]`/
   `HashSet[T]` explicit collisions, growth/rehash/shrink, tombstone cleanup,
   insertion-order iteration, clear/reuse, all five `HashKey` types, and
   cleanup cycles (with `R0001` iteration traps and `E0200` unsupported-key
   failures covered by the Python harness); `sync` and `tasks` cover deterministic i32/i64
   lock/atomic/channel and typed join wrappers; `time` exercises the
   deterministic calendar/formatting helpers plus `clock_ns`/`sleep_ns(0)`
   completion; `os` exercises args/env/cwd/basic file round-trip/wall-clock,
   `os_fd` covers raw descriptors/seek/truncate/stat/chmod/symlinks/dir
   listing/remove_tree/pipes/process I/O/cwd/env override failure paths across
   VM, native x86-64, and AArch64 QEMU, `test_os_fd_process_temp_parity` checks
   Python-visible tempdir outcomes and cross-engine parity, `os_exit` verifies
   process exit status 7; `proptest_more` covers strategies, exhaustive
   enumerators, shrink helpers, and failure reports while `verify` covers result
   codes, slice checks, container invariants, and contracts.
4. Module-linking tests cover local relative imports (`import util;`), nested
   imports, aliases/wildcards/`pub` re-exports, `self::`/`super::` prefixes,
   missing-import `E0341`, cycle `E0340`, privacy `E0371`, and alias collision
   `E0100` diagnostics.
5. Failing assertions in the testing module exit non-zero and report
   `assertion failed` plus expected/actual/diff diagnostics and call-site
   source spans; the proptest driver checks exact seed receipts, automatic
   shrink traces, and full-width range determinism on both VM and native;
   `proptest_more`/`verify` drivers are checked on both engines as well.
6. Standalone idiom programs (`tests/stdlib/idioms_*.lore`) exercise arrays,
   strings, enums/match/guards, loops, recursion, and structs directly on the
   default native execution. All are `lang run`-clean and `lang check`-clean, including struct
   constructor calls such as `Point(3, 4)`.

Manual verification commands:

```sh
for f in stdlib/*.lore; do build/lang check "$f" && build/lang own "$f"; done
build/lang run tests/stdlib/driver_math.lore
build/lang build tests/stdlib/driver_math.lore -o /tmp/math_demo && /tmp/math_demo
```

## Limitations and current frontend/VM gaps

These are recorded so stdlib work does not appear to require language features
the project does not have yet:

- **Imports / linking**: `lang check` on a single file, `lang run`, and
  native build resolve imports (`import std::math;`, relative `import util;`,
  `self::`/`super::` relative prefixes), import aliases (`import path as a;`),
  wildcard imports (`import path::*;`), and re-exports (`pub import`/`pub use`),
  detect missing imports (`E0341`), cycles (`E0340`), alias/wildcard collisions
  (`E0100`), and privacy violations (`E0371`), and flatten modules with
  module-qualified internal names.
- **Builtins vs checker**: the type checker pre-registers the builtin prelude
  surface (`print_*`, `eprint_*`, `assert`, `str_len`, `str_concat`, and the
  `os_*` process/filesystem/time builtins), so single-file `lang check`
  accepts calls to them without an `extern "lang" fn ...;` declaration. A
  module-level declaration of the same name takes precedence; stdlib modules
  no longer declare `extern "lang"` boilerplate. The IR build injects
  declarations for undeclared builtins before lowering, and the VM resolves
  them at run time.
- **Generic enums**: generic enum declarations and payload construction/
  matching monomorphize to concrete instances across VM, IR, and native
  backends (`Option[T]`/`Result[T,E]` and user enums), including payload and
  nested patterns and generic `From` impls. Concrete `OptionI32`/`ResultI32`
  shims remain for existing helper signatures.
- **Structs**: struct declarations, field access, and positional constructor
  calls `Point(3, 4)` check and execute; the constructor must supply every
  field in declaration order with matching types, and generic struct
  constructors such as `Box[i32](v)` are supported.
- **Arrays and views**: `T[]` is accepted as the read-only slice spelling of
  `view [T]` with sized-view widening and bounds-checked indexing; generic
  functions can take `view [T]`/`view mut [T]` and generic named views such as
  `view HeapVec[T]`, while fixed-arity stdlib array helpers remain monomorphic
  over capacities 4 and 8 and growable heap containers use chunked `Box`
  storage with explicit slice-copy interop helpers.
- **Constants**: `const`/`global` declarations check and load across VM/IR/
  native; integer limits and sync ordering values are stdlib constants.
- **String operators**: `str + str` and relational `str` comparisons are
  rejected by the single-file checker even though the VM/native build rewrite
  and support them; use `text::concat`.
- **Mutation**: VM parameters are passed by value, so `mut` parameter helpers
  such as in-place swap are deferred until reference/place semantics reach the
  VM.
- **Containers**: `VecI32`/`VecI64`/`VecU32`/`MapI32`/`SetI32`/`MapString`
  are fixed-capacity (16) monomorphic structs with functional copy-and-return
  updates (including insert/remove/truncate/resize/sort/binary-search for the
  vectors) and slot-wise iteration helpers (`*_slot_live`/`*_slot_key`/
  `*_slot_val`, `vec_i32_first/last`). `HeapVecI32`/`HeapListI32`/`HeapMapI32`/
  `HeapSetI32`/`ArenaI32` add growable chunked `Box`-backed storage with
  explicit `view`/`view mut` borrowing and `*_free` cleanup. Generic
  `HeapVec[T]`/`HeapMap[K,V]`/`HeapSet[T]`/`Arena[T]` cover `i64`/`u64`/
  `u32`/`str` and other monomorphized element types with deterministic
  insertion-order maps/sets and fixed-array/slice-view interop helpers; legacy
  `HeapMap`/`HeapSet` lookup remains deterministic linear equality, while
  hashed `HashMap[K,V]`/`HashSet[T]` provide open-addressing expected `O(1)`
  lookup over `HashKey` (`i32`/`i64`/`u32`/`u64`/`str`, unsupported keys
  `E0200`), insertion-order recording, resize/rehash/tombstone cleanup,
  `free`/`clear`, and a documented 1,048,576-slot maximum. `f64`-specific
  helpers or generic container callback helpers (`map`/`filter`/`fold`) remain
  unimplemented (non-capturing function values exist, see `docs/fn-values.md`).
- **Formatting**: integer/bool/hex formatting and deterministic `f64_to_str`
  / `f64_fixed` exist (`stdlib/format.lore`); shortest-roundtrip float
  formatting, width/alignment specifiers other than left zero/space padding,
  and `Display` trait integration are not implemented.
- **Hashes / crypto**: non-cryptographic FNV-1a/DJB2/CRC-32/Adler-32 and
  wrapping arithmetic exist (`stdlib/hash.lore`); pure-Lang SHA-256 and
  HMAC-SHA256 exist with incremental init/update/final state
  (`stdlib/crypto.lore`); pure-Lang BLAKE3 hash, keyed and derive-key modes
  exist with streaming block/chunk state, XOF/extended output, seekable output
  descriptors, bounded tree hashing up to 256 chunks/256 KiB, recursive
  full-tree one-shot helpers, and an unbounded Box-backed `Blake3Stream`
  state; verify/check helpers use constant-time comparison and exist for
  bounded state, streaming state, SHA-256 and HMAC-SHA256
  (`stdlib/blake3.lore`, `stdlib/crypto.lore`, `stdlib/hash.lore`). Digest
  computation itself is not timing-hardened.
- **Encodings**: hex, Base64 and percent encodings plus raw `byte_to_str`
  exist (`stdlib/encoding.lore`), including incremental hex, Base64 and URL
  encoder/decoder state; other radix encodings and a general binary-buffer
  type are not implemented.
- **Data formats**: JSON validation/scanning/escaping/token decoding,
  bounded typed AST parsing/building/traversal/lookup, bounded-but-growable
  Box-backed JSON DOM parse/build/traversal/extraction with explicit
  `dom_free` cleanup and strict node/depth/size/UTF-8 limits, chunked streaming
  parsing for both fixed tree and growable DOM, event-based chunked streaming
  writing with optional capture plus canonical tree/DOM-to-writer emission, and
  AST/DOM compact/pretty serialization and deterministic DOM equality; CSV
  multiline quoted records with a streaming reader cursor and streaming writer
  state with configurable delimiter/quote/CRLF; and a TOML subset validator/
  lookup/typed-field/schema/serializer plus bounded generic AST, deterministic
  AST writers, an incremental chunked TOML parser, and declarative multi-rule
  schema validation (integer/float/date ranges, date kinds, enums, wildcard
  dynamic keys/map key+length constraints, bounded regex constraints,
  quoted-key paths, recursive `**` paths, offset-aware datetime ranges,
  closed/duplicate policies and schema merge) exist
  (`stdlib/json.lore`, `stdlib/csv.lore`, `stdlib/toml.lore`). JSON has a
  bounded growable Box-backed DOM (`JsonDom`, 512 nodes/64 levels/256 KiB
  input) with explicit `dom_free`, checked accessors, streaming DOM parsing,
  canonical serialization, `dom_equal` and `tree_to_writer`/`dom_to_writer`,
  while truly unbounded JSON/TOML ASTs and DOM callbacks/reflection mapping
  remain planned; `JsonWriter` is event-driven and does not validate UTF-8
  except through tree helpers. TOML has both the fixed 128-node/32-level
  `TomlTree` and a bounded growable Box-backed `TomlDom` (1024 nodes/64 levels
  hard maxima, configurable `TomlDomLimits`, explicit `dom_free`, streaming
  `TomlDomStreamParser` with 4096-byte pending statements, canonical
  serialization and in-place `dom_table_put_*`/`dom_array_append_*` builders)
  with no callback/trait loader. TOML schema validation adds recursive `**`
  paths, offset-aware datetime range comparison and normalized local
  date-time/local-time ranges; canonical serialization normalizes inline
  tables to sections. The CSV reader preserves lenient comma/double-quote
  defaults while configured readers add delimiter/quote/escape/doubling,
  newline-policy, header, strict malformed-quoting codes with byte/line/column
  offsets, `Read`-trait buffer loading, and a resumable incremental
  `CsvFeedReader`; the writer adds policy escape/doubled-quote/quote-all
  control.
- **Compression**: PackBits-style RLE, a bounded-window LZ77/LZSS token codec,
  RFC 1950/1951 zlib/DEFLATE with stored/fixed/entropy-optimal dynamic-Huffman
  decoding and encoding, adaptive stored/fixed/dynamic block choice,
  Adler-32 checksums and preset dictionaries, RFC 1952 single/concatenated
  gzip with CRC-32/ISIZE and optional header fields, online chunked
  zlib/gzip output states, true per-chunk streaming zlib/gzip decoders with
  exposed output prefixes and retained history, and a bounded RFC 8878 zstd
  decoder covering concatenated and skippable frames, raw/RLE blocks and
  compressed blocks with Huffman/treeless literals, FSE sequence tables,
  repeat offsets, sequence execution, per-frame XXH64 content checksums and
  bounded raw-content dictionaries, plus a compressed-block encoder
  (bounded-window LZ77 sequences, repeat-offset codes, predefined FSE tables,
  Raw/RLE/Huffman literals, 8192-byte block splitting and content checksums),
  plus streaming `ZstdEncoder`/`ZstdDecoder` states, exist
  (`stdlib/compress.lore`). Formatted/trained zstd dictionary headers
  and ids, treeless literal emission, and zstd performance benchmarks remain
  unimplemented (nonzero dictionary ids fail
  with `COMPRESS_ERR_DICTIONARY`, oversized raw dictionaries fail with
  `COMPRESS_ERR_UNSUPPORTED`, and checksum/framing errors use explicit
  `COMPRESS_ERR_*` codes).
- **Unicode**: UTF-8 validation/error offsets/incremental streaming validator/
  decoding/encoding, codepoint slicing, Unicode 16 simple BMP/supplementary
  lower/upper case mapping and approximate UAX #29 grapheme clusters exist
  (`stdlib/unicode.lore`); full Unicode case mapping (multi-code-point
  expansions, titlecase), the complete grapheme property table, normalization/
  collation (which need Unicode decomposition tables unavailable in the
  pure-Lang stdlib) and locale-aware text ordering are not implemented.
- **Regex**: bounded engine with capturing/non-capturing/named groups,
  nested alternation, greedy/lazy and `{m,n}` quantifiers, anchors, ASCII word
  boundaries/shorthands, legacy ASCII `\p{...}` classes plus documented
  Unicode 16 BMP+supplementary category/script tables, `\u`/`\U` code-point
  escapes, `(?i)`/`(?i:...)` simple Unicode case folding plus multi-code-point
  folding expansions on literals/backreferences, numbered and named
  (`\k<name>`/`(?P=name)`) backreferences, multi-group/named-capture spans,
  positive/negative lookahead and bounded 64-byte lookbehind (bounded
  depth/shared step budget), structural compiled-program validation, strict
  fail-loud step/backtrack/undo/depth limits, explicit compile/runtime error
  codes and deterministic leftmost-first semantics exists
  (`stdlib/regex.lore`); full UCD property/script coverage, expansions inside
  class atoms, conditionals, and linear-time (non-backtracking) matching are
  not implemented.
- **Property testing and verification**: deterministic SplitMix64 sample
  generators (including full-width `i64`/`u64`, `u32` ranges, unit `f64`, and
  raw bytes), bounded strategy descriptors, bounded exhaustive enumerators,
  the `ShrinkRun` automatic shrinking state machine with deterministic traces,
  value shrink helpers, structured `FailureReport` reports with seed/path/
  shrink, seed `PropReceipt` summaries, and `PropStats` with merge exist
  (`stdlib/proptest.lore`); `stdlib/verify.lore` provides `VerifyResult`/
  `VerifyError` checks for ranges, contracts/refinements, slice invariants
  (bounds/monotonic/sorted/unique/linear), and fixed-capacity vector/map
  invariants. Closure/capture-based property runners remain unimplemented (non-capturing
  function values are callable, including `Option`/`Result` callbacks), so
  callers drive sampling and shrinking explicitly; verify checks are runtime helpers rather
  than a solver or formal proof and slice checks take an explicit count.
- **Planned stdlib areas** still unimplemented: arena-returned borrowed views,
  trie/ordered `BTreeMap`/`BTreeSet`/`Deque`/`StringBuilder` types,
  TLS/HTTPS, and async/event network protocols beyond numeric IPv4/IPv6 and
  AF_UNIX TCP/UDP/datagram sockets plus bounded deterministic DNS resolution
  (`stdlib/net.lore`), the bounded numeric-IPv4 HTTP/1.1 client and sequential server
  (`stdlib/http.lore`), fd
  passing/signals, implicit-drop descriptor guards, unbounded whole-file I/O
  beyond the 64 KiB `file_read` cap, named-timezone database/DST conversion and offset/leap-second
  parsing (fixed numeric offsets, UTC parsing/formatting and calendar helpers
  exist in `stdlib/time.lore`; epoch wall-clock access exists in `stdlib/os.lore`),
  truly unbounded JSON or TOML ASTs (JSON and TOML have bounded growable
  DOMs), JSON/TOML DOM callbacks/reflection mapping, TOML streaming
  writers/callback loaders, formatted zstd dictionary headers/IDs/entropy
  tables, treeless-literal encoder emission, and zstd performance benchmarks,
  full UCD regex property/script coverage, folding expansions inside class
  atoms, conditionals and linear-time regex guarantee (lookaround is bounded
  backtracking with explicit step/depth limits), multi-byte CSV delimiters,
  timing-hardened digest computation/generic `Hasher` traits, and
  function-value-based combinators (`map`/`filter`/`fold`).
