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
  io::write_i32_line(math::gcd_i32(48, 18));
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
| prelude | `stdlib/prelude.lore` | `Option[T]`, `Result[T, E]`, `Error`, concrete bootstrap `OptionI32`/`ResultI32`, tag/error helpers |
| core | `stdlib/core.lore` | min/max/abs/clamp/sign, copy/swap-pair helpers, integer limits |
| math | `stdlib/math.lore` | gcd/lcm, integer powers, overflow-safe modular arithmetic, integer sqrt, f64 helpers |
| text | `stdlib/text.lore` | length/concat, byte access, prefix/suffix/contains/search/count, repeat, slice/substr/trim/split fields, ASCII predicates |
| collections | `stdlib/collections.lore` | fixed-capacity `i32[4]`, `i32[8]`, `i64[4]` helpers plus monomorphic `VecI32`/`VecI64`/`VecU32`/`MapI32`/`SetI32`/`MapString` (capacity 16), functional update APIs, and slot/element iteration helpers |
| format | `stdlib/format.lore` | integer/unsigned/bool decimal formatting, zero-padded hex, `hex_byte`, left padding, 3-way concat |
| hash | `stdlib/hash.lore` | FNV-1a 32/64, DJB2, CRC-32, Adler-32 (one-shot and streaming init/update/final), `mix_u64`, explicit wrapping |
| encoding | `stdlib/encoding.lore` | raw `byte_to_str`, hex/Base64/percent encoding and decoding, validation predicates |
| crypto | `stdlib/crypto.lore` | pure-Lang SHA-256 and HMAC-SHA256 (raw and lowercase hex) |
| blake3 | `stdlib/blake3.lore` | pure-Lang BLAKE3 hash mode with streaming init/update/final state, chunk CV helper and multi-chunk Merkle tree up to 256 chunks (256 KiB) |
| compress | `stdlib/compress.lore` | PackBits-style RLE, bounded-window LZ77/LZSS, RFC 1951 fixed-Huffman/stored DEFLATE and RFC 1950 zlib with Adler-32 checksums |
| unicode | `stdlib/unicode.lore` | UTF-8 validation/error offsets/decode/encode/replacement, chunk-boundary helpers, codepoint counting/slicing, simple Latin-1/Greek/Cyrillic case mapping/capitalization/swapcase, approximate grapheme helpers, `U+` formatting |
| json | `stdlib/json.lore` | JSON tokenizer/scanner, validator, string escaping, compact serializer, value builders |
| csv | `stdlib/csv.lore` | CSV record/field counting and access, quoting/unquoting, row formatters |
| toml | `stdlib/toml.lore` | TOML subset validator, table/key lookup, typed getters, serialization helpers |
| regex | `stdlib/regex.lore` | byte-oriented regex subset matcher (literals, `.`, anchors, classes, `*`/`+`/`?`) |
| io | `stdlib/io.lore` | stdout/stderr wrappers plus in-memory buffered `StringWriter` and immutable `StringReader`/parse helpers |
| os | `stdlib/os.lore` | process args, environment lookup, process exit, cwd/chdir, basic file exists/read/write/remove, wall-clock epoch |
| testing | `stdlib/testing.lore` | assertion helpers over the `assert` builtin |
| proptest | `stdlib/proptest.lore` | deterministic SplitMix64 sample generators, shrinking helpers, `PropStats` accumulator |
| sync | `stdlib/sync.lore` | ordering constants, `chan`/`mutex`/`rwlock`/`atomic` monomorphic wrappers |
| tasks | `stdlib/tasks.lore` | `yield_now`, cancellation, sleeps, `now_ns`, typed join/cancel wrappers |
| time | `stdlib/time.lore` | proleptic Gregorian calendar conversions/formatting, epoch-seconds conversion/formatting, monotonic clock/sleep wrappers (wall-clock source lives in `std::os`) |

Public names are short inside each module; callers qualify them with the module
name (`core::min_i32`, `math::gcd_i32`, `text::contains`,
`collections::sum_i32_4`, `io::write_line`, `testing::assert_eq_i32`,
`prelude::is_some`).

## `stdlib/prelude.lore`

```lore
pub enum Option[T] { None, Some(T) }
pub enum Result[T, E] { Ok(T), Err(E) }
pub enum Error { InvalidArgument, OutOfRange, Overflow, Unsupported, NoValue }
```

The generic `Option[T]` and `Result[T, E]` declarations parse and typecheck as
declarations, and payload patterns typecheck against concrete instantiations
in the frontend. One limitation prevents using generic payload variants in
expressions/builds today:

1. An enum constructor such as `Option::Some(1)` is typed as the bare named enum
   `Option` rather than an instantiated `Option[i32]`, and true generic enum
   instantiation/monomorphization across IR and native backends is still
   tracked under checklist item #20.

To keep helpers executable now, `prelude.lore` also provides concrete
monomorphic enums `OptionI32 { None, Some(i32) }` and
`ResultI32 { Ok(i32), Err(Error) }` plus:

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
supported in `match`. Named unwrap helpers (`unwrap_or`, `expect`, etc.)
remain planned.

## `stdlib/core.lore`

- `min_i32`, `max_i32`, `abs_i32`, `clamp_i32`, `sign_i32`
- `min_i64`, `max_i64`, `abs_i64`, `clamp_i64`
- `min_u32`, `max_u32`, `clamp_u32`
- `min_u64`, `max_u64`, `clamp_u64`
- `copy_i32`, `copy_i64`, `copy_str`
- `swap_pair_i32(a, b) -> i32[2]`, `swap_pair_i64(a, b) -> i64[2]`
- limit functions: `i8_min/max`, `i16_min/max`, `i32_min/max`, `i64_min/max`,
  `u8_max`, `u16_max`, `u32_max`, `u64_max`, `isize_min/max`, `usize_max`

Notes:

- `abs_i32(i32::MIN)` and `abs_i64(i64::MIN)` trap because the negation is not
  representable (checked arithmetic, `R0002`).
- Limits are exposed as functions because top-level `const` values are not yet
  evaluated by the VM.
- Parameters are passed by value in the VM; `swap_pair_*` returns a fresh
  two-element array instead of mutating caller storage.

## `stdlib/math.lore`

- `gcd_i32`, `gcd_i64`, `lcm_i32`, `lcm_i64`
- `pow_i32(base, exp)` (returns 0 for negative exponent), `pow_u64(base, exp)`
- `mul_mod_u64(a, b, m)` (overflow-safe doubling/masking arithmetic; returns 0
  for `m == 0`)
- `pow_mod_u64(base, exp, m)` (0 for `m == 0` or `m == 1`)
- `isqrt_u64`, `isqrt_i32` (floor square root; `n <= 0` yields 0 for `i32`)
- `f64_abs`, `f64_min`, `f64_max`, `f64_clamp`, `f64_sign`, `f64_is_nan`

`mul_mod_u64` avoids overflowing `a * b` by adding/doubling modulo `m`.
All integer operations use the language's checked arithmetic (`R0002` overflow
trap, `R0003` divide-by-zero trap).

## `stdlib/text.lore`

- `len(s)`, `concat(a, b)`, `is_empty(s)`
- `byte_at(s, idx) -> u8` (bounds trap `R0001`)
- `eq(a, b)`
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
- ASCII predicates: `is_ascii_digit`, `is_ascii_upper`, `is_ascii_lower`,
  `is_ascii_alpha`, `is_ascii_alphanumeric`, `is_ascii_space`

Strings are byte strings; indices and lengths are byte counts. Slicing builds
strings by linear concatenation (quadratic in slice length) and never traps.
UTF-8 decoding/encoding lives in `std::unicode`.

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

Generic structs require explicit type arguments and generic struct constructors
are rejected (`E0201`), and the runtime has no growable heap vector, so the
containers are monomorphic structs of capacity 16 (`container_capacity()`) with
functional update APIs: every mutating operation takes the container by value
and returns the updated container, which the caller assigns back
(`v = collections::vec_i32_push(v, x)`). Passing a container to a read-only
helper copies it; assigning one local container to another is a move checked by
`lang own`, so use the returned value instead of aliasing.

- `VecI32 { data: i32[16], len: i32 }`: `vec_i32_new`, `vec_i32_len`,
  `vec_i32_is_empty`, `vec_i32_is_full`, `vec_i32_get`, `vec_i32_set`,
  `vec_i32_push` (no-op when full), `vec_i32_pop`, `vec_i32_clear`,
  `vec_i32_index_of` (-1 when absent), `vec_i32_contains`, `vec_i32_sum`,
  `vec_i32_reverse`
- `VecI64 { data: i64[16], len: i32 }`: `vec_i64_new`, `vec_i64_len`,
  `vec_i64_is_empty`, `vec_i64_is_full`, `vec_i64_get`, `vec_i64_set`,
  `vec_i64_push` (no-op when full), `vec_i64_pop`, `vec_i64_clear`,
  `vec_i64_index_of` (-1 when absent), `vec_i64_contains`, `vec_i64_sum`
- `VecU32 { data: u32[16], len: i32 }`: `vec_u32_new`, `vec_u32_len`,
  `vec_u32_is_empty`, `vec_u32_is_full`, `vec_u32_get`, `vec_u32_get_or`,
  `vec_u32_set`, `vec_u32_push`, `vec_u32_pop`, `vec_u32_clear`,
  `vec_u32_index_of`, `vec_u32_contains`, `vec_u32_sum` (wrapping),
  `vec_u32_reverse`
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
- `concat3(a, b, c)`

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
- Streaming state triples: `fnv1a_32_init/update/final`,
  `fnv1a_64_init/update/final`, `djb2_32_init/update/final`,
  `crc32_init/update/final`, `adler32_init/update/final` (states are plain
  integers; folding chunks in any split reproduces the one-shot digest)

These are non-cryptographic hashes for tables, checksums and fingerprinting.
Cryptographic digests live in `stdlib/crypto.lore` (SHA-256/HMAC) and
`stdlib/blake3.lore` (single-chunk BLAKE3).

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
value is ambiguous with invalid input. There is no streaming/binary-buffer API
yet.

## `stdlib/crypto.lore`

Pure-Lang SHA-256 and HMAC-SHA256 over the raw bytes of strings, using the
wrapping helper `hash::add_wrap_u32_wide` so no operation can trap `R0002`:

- `sha256_raw(s) -> str` (32 raw digest bytes)
- `sha256_hex(s) -> str` (64 lowercase hex digits)
- `hmac_sha256_raw(key, msg) -> str` (32 raw bytes; keys longer than the
  64-byte block size are hashed first)
- `hmac_sha256_hex(key, msg) -> str`

Vectors for the empty message, `"abc"`, the 56-byte NIST message, and HMAC
(RFC 4231-style key/message and an 80-byte key) are checked in
`tests/stdlib/driver_crypto.lore` against Python `hashlib`/`hmac`. The code is
pure Lang and works identically on VM and native backends; it is not
constant-time. Single-chunk BLAKE3 lives in `stdlib/blake3.lore`.

## `stdlib/blake3.lore`

Pure-Lang BLAKE3 hash mode (no keyed or derive-key modes, no XOF):

- `blake3_raw(s) -> str`, `blake3_hex(s) -> str`: one-shot full hash mode
  including multi-chunk Merkle tree hashing up to 256 chunks (256 KiB)
- `Blake3State` streaming API: `blake3_init()`, `blake3_update(state, s)`,
  `blake3_final(state) -> str` (32 raw bytes), `blake3_final_hex(state)`
  (64 lowercase hex characters); state tracks the current block/chunk CV and
  an 8-level parent stack, so splits at arbitrary byte boundaries match
  one-shot digests
- `blake3_chunk_raw(s) -> str`: single root-chunk helper for <= 1024 bytes
  (`""` over the limit); `blake3_supported_len(s) -> bool` reports whether
  `s` fits the fixed tree-stack capacity (<= 262144 bytes)

The driver checks the official BLAKE3 vectors for `""` and `"abc"`, a
multi-chunk 1026-byte input against a reference tree hash, and split/streaming
state equivalence. Inputs beyond the fixed stack capacity are not hashed
correctly; keyed mode, derive-key mode, XOF output and an unbounded tree stack
remain unimplemented.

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

RFC 1951 DEFLATE and RFC 1950 zlib subset (pure Lang, fixed-Huffman/stored
blocks):

- `deflate_fixed_encode(s) -> str`: raw DEFLATE stream with one final
  fixed-Huffman block (BFINAL=1, BTYPE=01); LZ77 matches use length 3..=258
  and distance 1..=256
- `deflate_fixed_decode(s) -> str`: decodes any sequence of stored
  (BTYPE=00) and fixed-Huffman blocks; dynamic-Huffman blocks (BTYPE=10) are
  rejected and malformed input returns the decoded prefix
- `deflate_fixed_is_valid(s) -> bool`: exact stream check (no trailing bytes)
- `deflate_fixed_roundtrips(s) -> bool`
- `zlib_compress(s) -> str`: `0x78 0x01` header + fixed-Huffman DEFLATE +
  big-endian Adler-32 (`hash::adler32`) trailer
- `zlib_decompress(s) -> str`, `zlib_is_valid(s) -> bool` (header, exact
  DEFLATE stream and matching Adler-32; returns `""`/false on failure),
  `zlib_roundtrips(s) -> bool`

The stdlib harness cross-checks the emitted zlib stream with Python `zlib`
and decodes Python's stored-block output in Lang. Dynamic Huffman encoding
(two-pass code-length optimization), preset dictionaries, gzip framing and
streaming compression state are not implemented.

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
- `to_lower(s)`, `to_upper(s)`: simple one-to-one mappings for ASCII,
  Latin-1 letters (U+00C0..U+00DE / U+00E0..U+00FE, excluding U+00D7/U+00F7
  and expansion U+00DF), basic Greek (U+0391..U+03AB / U+03B1..U+03CB; final
  sigma U+03C2 uppercases to U+03A3, U+03A3 lowercases to U+03C3) and basic
  Cyrillic (U+0410..U+044F, U+0400..U+040F / U+0450..U+045F); invalid UTF-8
  input is returned unchanged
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

Validation rejects overlong encodings, UTF-16 surrogates, truncated sequences
and code points above U+10FFFF. Full Unicode case mapping (expansions such as
U+00DF -> `SS`, U+0130, titlecase, other scripts), normalization, and exact
grapheme segmentation/collation are not implemented.

## `stdlib/json.lore`

Subset: `null`, booleans, numbers (leading-zero and exponent checks), strings
with `\" \\ \/ \b \f \n \r \t \uXXXX` escapes, arrays and objects.

- Tokenizer/scanner: `scan_string(s, start) -> i32`, `scan_number(s, start) ->
  i32` (end offset or `-1`), `parse_value(s, start) -> i32`
- Validation: `validate(s) -> bool` (exactly one value, optional surrounding
  whitespace, no trailing content)
- Serializer: `escape_string`, `quote`/`string`, `number_i64`/`number_i32`/
  `number_u64`, `boolean`, `null`, `array_empty`/`array1`/`array2`/`array3`,
  `object_empty`/`object1`/`object2`, and `compact(s)` (validates, then
  removes insignificant whitespace while preserving string contents)
- Value builders accept already-encoded JSON strings

There is no generic/dynamically allocated JSON AST or pretty-printer yet, and
`\uXXXX` surrogate pairs are validated lexically but not decoded/re-encoded
(surrogate escapes pass through verbatim). Serialization of arbitrary
descending structures is left to caller composition of the builders.

## `stdlib/csv.lore`

RFC 4180 subset for single-line records:

- `row_count(text)`, `row_at(text, row)` (LF/CRLF records; trailing LF does
  not add an empty row), `row_field(text, row, col)`
- `field_count(line)`, `field_at(line, col)` (quoted fields, `""` escapes,
  commas inside quotes)
- `format_field(s)`, `format_row1`/`format_row2`/`format_row3` (quote only
  when the field contains `,`, `"`, CR or LF)

Quoted fields containing embedded newlines are not supported (records are
split on LF before field parsing), and there is no streaming reader/writer.

## `stdlib/toml.lore`

Line-oriented TOML 1.0 subset parser/validator and serializer helpers:

- `validate(s) -> bool`: comments (`# ...`), blank lines, CRLF/LF,
  `[table]` headers (bare or dotted literal names), `key = value` with bare or
  quoted keys, and single-line values
- Values: basic strings with escapes (`\b \t \n \f \r \" \\ \uXXXX
  \UXXXXXXXX`), literal strings (`'...'`), booleans, decimal integers (sign
  and `_` separators, no leading zeros), and single-line arrays of those
  values (trailing comma allowed)
- Lookup: `find_value(s, table, key) -> i32` (byte offset or -1),
  `has_key(s, table, key)`, `get_raw(s, table, key)`,
  `get_string(s, table, key)` (unquotes/unescapes, non-strings returned raw),
  `get_i64(s, table, key)` (0 when absent/invalid), `parse_i64(raw)`,
  `get_bool(s, table, key)`, `section_count(s)`, `section_at(s, index)`
- Serialization: `quote_string`, `quote_key`, `entry_str`, `entry_i64`,
  `entry_bool`, `entry_raw`, `header`, `array_strings`

`table ""` denotes the root table; a dotted header such as `[a.b]` is matched
as the literal name `"a.b"` (no nested-table synthesis). Floating-point values,
dates/times, inline tables, multi-line strings, multi-line arrays, and
duplicate key/table diagnostics are not implemented.

## `stdlib/regex.lore`

Byte-oriented matcher subset:

- `matches(pattern, text) -> bool` (search; leading `^` anchors to start)
- `full_match(pattern, text) -> bool` (whole string)

Syntax: literal bytes, `.`, `^`, `$`, `[abc]` classes, ranges `[a-z]`,
negated classes `[^...]`, escapes (`\n`, `\t`, `\r`, literal punctuation),
and `*`, `+`, `?` quantifiers over one atom. No alternation, grouping,
backreferences, Unicode classes, or capture extraction; matching uses
recursive backtracking bounded by pattern/text length (exponential worst case).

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

`std::io` remains limited to stdio printing and in-memory readers/writers;
console/pipe/network I/O and trait-based `Read`/`Write` interfaces remain
planned per `spec/stdlib.md` §18.4. Basic OS/process and file operations are
provided separately by `std::os` through capability-gated runtime builtins
(below).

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
  errno), `file_remove(path) -> i32`.
- Wall clock: `wall_time_secs() -> i64`, `wall_time_ns() -> i64` (Unix epoch
  from `CLOCK_REALTIME`; negative errno on clock failure).

Limitations: no file descriptors, append mode, directories/stat metadata,
permissions/ownership, symlinks, pipes/sockets, `fork`/`exec`/`wait`, signals,
timezone-local wall time, or Windows/macOS native syscall backends. Native
`file_read`/arg/env buffers are bounded (64 KiB); the VM uses host libc for
equivalent calls. Paths are byte strings passed as NUL-terminated copies, so
embedded NUL bytes truncate the path; `extern "C"` remains unavailable to
pure Lang and the native runtime remains freestanding.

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
- Formatting: `format_date(year, month, day)`, `format_date_from_days(days)`
  (`YYYY-MM-DD`), `datetime_from_epoch_seconds(secs) -> DateTime`,
  `format_datetime(secs)` (`YYYY-MM-DDTHH:MM:SSZ`, UTC only, floor semantics
  for negative seconds so `-1` is `1969-12-31T23:59:59Z`)
- Epoch conversion: `epoch_seconds_from_datetime(year, month, day, hour,
  minute, second) -> i64` (inverse of `datetime_from_epoch_seconds`)
- Clock wrappers: `clock_ns()` (monotonic nanoseconds via `monotonic_ns`),
  `sleep_nanoseconds(ns)`, `sleep_microseconds(us)`, `sleep_milliseconds(ms)`,
  `sleep_seconds(s)` (return false if interrupted/cancelled),
  `elapsed_since_ns(start_ns)`, `elapsed_since_ms(start_ns)` (clamped at 0)

Limitations: timezone/offset conversion, civil timezone-aware date arithmetic
beyond epoch days, calendar parsing, and duration formatting/ZonedDateTime
APIs are not implemented; `clock_ns` is monotonic and unrelated to Unix epoch
time. Wall-clock epoch access is exposed by `std::os` as `wall_time_secs` /
`wall_time_ns` (`CLOCK_REALTIME`), not by `std::time`.

## `stdlib/testing.lore`

Declares the `assert` builtin as `extern "lang" fn assert(cond: bool);` and
provides:

- `check`, `check_not`
- `assert_eq_i32`, `assert_ne_i32`, `assert_lt_i32`, `assert_le_i32`
- `assert_eq_i64`, `assert_eq_u32`, `assert_eq_u64`, `assert_eq_bool`
- `assert_eq_str`, `assert_ne_str`

On failure the VM/native runtime reports `assertion failed` and exits non-zero.
Structured expected/actual formatting and generic equality helpers are planned
once generics and formatting APIs are usable.

## `stdlib/proptest.lore`

Deterministic property-testing building blocks (no external RNG or clock):

- `splitmix64(state)`, `sample_u64(seed, index)`, `sample_u32(seed, index)`,
  `sample_i32(seed, index)`, `sample_range_i32(seed, index, lo, hi)`,
  `sample_bool(seed, index)`, `sample_byte(seed, index)`,
  `sample_ascii_str(seed, index, len)`
- Samples are addressed by `(seed, index)` so tests never depend on call order
  and are identical across VM and native builds.
- `shrink_i32(x)`, `shrink_i32_at(x, attempt)` (halving chain toward zero)
- `PropStats { checks, failures }`: `stats_new`, `stats_record`,
  `stats_record_n`, `stats_checks`, `stats_failures`, `stats_all_ok`,
  `assert_all_ok`, `assert_in_range_i32`, `assert_same_u64`, `stats_summary`

Because the language has no callable function values or closures yet, the
caller writes its predicate in a loop over `sample_*` values and records
results with `stats_record`; automatic shrinking of a failing predicate and
generic value generators remain unimplemented.

## Tests

Run the stdlib test harness with the built CLI:

```sh
python3 tests/stdlib/test_stdlib.py
```

The harness (`tests/stdlib/test_stdlib.py`, Python stdlib `unittest`) checks:

1. Every `stdlib/*.lore` file passes `build/lang check` and `build/lang own`
   with exit 0 (and the expected twenty-three modules exist).
2. Each driver (`tests/stdlib/driver_*.lore`) is a standalone program that
   imports its stdlib module (`import std::math;`, `math::gcd_i32(...)`) and is
   executed with `build/lang run`; stdout is compared exactly. A Python
   `zlib` cross-check also verifies `compress::zlib_compress` decodes in
   Python and Python stored-block zlib output decodes in Lang.
3. Every driver (including `format`, `float`, `hash`, `encoding`,
   `containers`, `crypto`, `blake3`, `compress`, `unicode`, `toml`, `proptest`,
   `json`, `csv`, `regex`, `time`, `os` and `os_exit`) is also built with `build/lang build` and
   the resulting native binaries are checked for byte-identical stdout and exit
   status. The `containers` driver exercises `VecI32`/`VecI64`/`MapI32`/`SetI32`;
   `time` exercises the deterministic calendar/formatting helpers plus
   `clock_ns`/`sleep_ns(0)` completion; `os` exercises args/env/cwd/basic
   file round-trip/wall-clock and `os_exit` verifies process exit status 7;
   `sync`/`tasks` are not part of this deterministic driver table because they
   depend on threads/timing.
4. Module-linking tests cover local relative imports (`import util;`), nested
   imports, aliases/wildcards/`pub` re-exports, `self::`/`super::` prefixes,
   missing-import `E0341`, cycle `E0340`, privacy `E0371`, and alias collision
   `E0100` diagnostics.
5. A failing assertion in the testing module exits non-zero and reports
   `assertion failed`.
6. Standalone idiom programs (`tests/stdlib/idioms_*.lore`) exercise arrays,
   strings, enums/match/guards, loops, recursion, and structs directly on the
   VM. All are `lang run`-clean and `lang check`-clean, including struct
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
  surface (`print_*`, `eprint_*`, `assert`, `str_len`, `str_concat`), so
  single-file `lang check` accepts calls to them without an
  `extern "lang" fn ...;` declaration. A module-level declaration of the same
  name takes precedence; stdlib modules still declare the externs explicitly
  for documentation. The IR build injects declarations for undeclared
  builtins before lowering, and the VM resolves them at run time.
- **Generic enum payloads**: generic enum declarations parse/check and
  frontend payload patterns substitute concrete type arguments, but true
  generic constructor instantiation/monomorphization (#20) is not implemented.
  Concrete `OptionI32`/`ResultI32` shims support executable tag helpers and
  immutable payload pattern bindings (`Some(v)` / `Ok(v)` / `Err(e)`).
- **Structs**: struct declarations, field access, and constructor calls
  `Point(3, 4)` check; the constructor must supply every field in declaration
  order with matching types, and generic struct constructors are not supported
  yet (`E0201`). The VM and native build execute constructor calls.
- **Unsized arrays**: `T[]` is accepted in parameter declarations but does not
  unify with fixed arrays at call sites, so collection helpers are monomorphic
  over lengths 4 and 8.
- **Constants**: `const`/`global` declarations check and the VM loads them into
  scope; the stdlib limit helpers remain functions for the current API shape.
- **String operators**: `str + str` and relational `str` comparisons are
  rejected by the single-file checker even though the VM/native build rewrite
  and support them; use `text::concat`.
- **Mutation**: VM parameters are passed by value, so `mut` parameter helpers
  such as in-place swap are deferred until reference/place semantics reach the
  VM.
- **Containers**: `VecI32`/`VecI64`/`VecU32`/`MapI32`/`SetI32`/`MapString`
  are fixed-capacity (16) monomorphic structs with functional copy-and-return
  updates and slot-wise iteration helpers (`*_slot_live`/`*_slot_key`/
  `*_slot_val`, `vec_i32_first/last`). Growable heap-backed generic
  `Vec[T]`/`Map[K, V]`/`Set[T]` need generic struct constructors (`E0201`)
  and dynamic allocation/slices. `f64` container variants and function-value
  iteration/callback helpers (`map`/`filter`/`fold`) are not implemented.
- **Formatting**: integer/bool/hex formatting and deterministic `f64_to_str`
  / `f64_fixed` exist (`stdlib/format.lore`); shortest-roundtrip float
  formatting, width/alignment specifiers other than left zero/space padding,
  and `Display` trait integration are not implemented.
- **Hashes / crypto**: non-cryptographic FNV-1a/DJB2/CRC-32/Adler-32 and
  wrapping arithmetic exist (`stdlib/hash.lore`); pure-Lang SHA-256 and
  HMAC-SHA256 exist (`stdlib/crypto.lore`); pure-Lang BLAKE3 hash mode exists
  with streaming block/chunk state and multi-chunk tree hashing up to 256
  chunks/256 KiB (`stdlib/blake3.lore`). The non-cryptographic hashes and
  BLAKE3 have incremental init/update/final state; SHA-256/HMAC streaming
  state, BLAKE3 keyed/derive modes, an unbounded tree stack and constant-time
  compares are not implemented.
- **Encodings**: hex, Base64 and percent encodings plus raw `byte_to_str`
  exist (`stdlib/encoding.lore`); incremental/streaming state for Base64 is
  not implemented (hex encodes byte-by-byte, and hash streaming state lives in
  `stdlib/hash.lore`/`stdlib/blake3.lore`), nor are other radix encodings.
- **Data formats**: JSON validation/scanning/escaping/compact serialization,
  CSV single-line records, and a TOML subset validator/lookup/serializer exist
  (`stdlib/json.lore`, `stdlib/csv.lore`, `stdlib/toml.lore`). Generic JSON
  AST parsing/serialization, pretty-printing, full TOML (floats, dates,
  inline/multi-line values), and CSV multi-line quoted fields are not
  implemented.
- **Compression**: PackBits-style RLE, a bounded-window LZ77/LZSS token codec,
  and an RFC 1950/1951 zlib/DEFLATE subset (fixed-Huffman encode, stored and
  fixed-Huffman decode, Adler-32 checksums) exist (`stdlib/compress.lore`);
  dynamic-Huffman blocks, preset dictionaries, gzip framing and streaming
  compression state are not implemented.
- **Unicode**: UTF-8 validation/error offsets/decoding/encoding, codepoint
  slicing, ASCII plus simple Latin-1/Greek/Cyrillic case mapping and
  approximate UAX #29 grapheme clusters exist (`stdlib/unicode.lore`); full
  Unicode case mapping (expansions, titlecase, other scripts), the complete
  grapheme property table, normalization and collation are not implemented.
- **Regex**: subset matcher exists (`stdlib/regex.lore`); alternation,
  grouping, backreferences, Unicode classes, captures and linear-time engines
  are not implemented.
- **Property testing**: deterministic SplitMix64 sample generators, shrinking
  candidates and `PropStats` exist (`stdlib/proptest.lore`); predicate-driven
  runners and automatic shrinking are blocked because function values
  `fn(T) -> R` are not callable yet.
- **Planned stdlib areas** still unimplemented: growable/generic collections
  (no heap container allocation or generic constructors),
  file/pipe/network I/O beyond basic `std::os` files and trait-based
  readers/writers, timezone conversion and calendar parsing (the deterministic
  calendar/formatting and monotonic clock helpers exist in `stdlib/time.lore`,
  and epoch wall-clock access exists in `stdlib/os.lore`),
  full TOML, JSON AST/pretty printer, dynamic-Huffman DEFLATE/zlib and
  gzip, unbounded multi-chunk BLAKE3 tree/keyed modes and streaming
  SHA-256/HMAC, `verify` helpers, and generics-based combinators.
