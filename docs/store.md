# Persistent Content-Addressed Store

Implementation: `src/store/store.h`, `src/store/store.c`, `src/store/sha256.{h,c}`.
Tests: `tests/unit/test_store.c`. This is the Phase 1 persistent query-result
store from `../plan/04-compiler.md` §2.2 with the incremental data model in §4.

The store is a crash-safe cache: it is an optimization only and never changes
compiler semantics. Any corrupt or unknown-format state fails closed (negative
error) or drops damaged entries/tail, never crashes or misreads.

## Directory layout

```
<dir>/
  store.log   append-only record log (source of truth), starts with 16-byte header
  store.idx   atomically replaced index (accelerator; validated and rebuildable)
  lock        flock(2) lock file; absent symlinks are rejected (O_NOFOLLOW)
```

All files inside `<dir>` are opened with `openat(dir_fd, name, ..., O_NOFOLLOW)`
and verified with `fstat` to be regular files. Unique temporary files use
`O_CREAT | O_EXCL | O_NOFOLLOW`; compaction and index replacement install via
`fsync(temp)` + `renameat` + `fsync(dir)`.

File names are fixed ASCII; all integer fields are little-endian.

## Log format (`store.log`)

### File header (16 bytes, at offset 0)

| Offset | Size | Field |
|-------:|-----:|-------|
| 0 | 4 | magic `LSTR` (`4c 53 54 52`) |
| 4 | 4 | format version, currently `1` |
| 8 | 4 | header size, `16` |
| 12 | 4 | reserved, `0` |

Unknown version returns `STORE_ERR_VERSION` without modifying the file. Bad
magic/header size returns `STORE_ERR_FORMAT`.

### Record header (64 bytes) + payload

| Offset | Size | Field |
|-------:|-----:|-------|
| 0 | 4 | record magic `LSR1` (`4c 53 52 31`) |
| 4 | 4 | flags: `0` = data record, `1` = tombstone |
| 8 | 4 | `kind` (opaque caller tag) |
| 12 | 4 | reserved, `0` |
| 16 | 8 | `key` (64-bit content key) |
| 24 | 8 | `payload_len` (for data; tombstones require `0`) |
| 32 | 32 | full SHA-256 digest of the payload |
| 64 | `payload_len` | payload bytes (data records only) |

A tombstone records deletion of `key` durably in the append-only log. Putting a
key again after removal appends a new data record; the latest record wins.

## Index format (`store.idx`)

Written at close/compaction; optional because the log is authoritative.

### Header (32 bytes)

| Offset | Size | Field |
|-------:|-----:|-------|
| 0 | 4 | magic `LSIX` (`4c 53 49 58`) |
| 4 | 4 | index version, `1` |
| 8 | 8 | entry count |
| 16 | 8 | `log_bytes` = log size when the index was written |
| 24 | 8 | first 8 bytes of SHA-256(log 16-byte header) |

### Entry (64 bytes, `count` times)

| Offset | Size | Field |
|-------:|-----:|-------|
| 0 | 8 | key |
| 8 | 4 | kind |
| 12 | 4 | reserved, `0` |
| 16 | 8 | record offset (header start) in `store.log` |
| 24 | 8 | payload length |
| 32 | 32 | full SHA-256 digest |

On open the index is accepted only if its header/version/count/size/log header
hash match, `log_bytes <= log_size` and points at a record boundary, and every
entry's `[offset, offset+64+len]` lies within `[16, log_bytes]` with
`len <= STORE_MAX_PAYLOAD`. Invalid, truncated, wrong-version, or symlinked
indexes are ignored and rebuilt from the log. Records appended after
`log_bytes` are scanned starting at `log_bytes`.

## Content keys and verification

- Key = first 8 bytes of SHA-256(payload) interpreted little-endian
  (`uint64_t`). Deterministic across runs/processes and stable across reopens.
- The full 32-byte SHA-256 digest is stored in both record and index. `get`
  re-reads the record header, checks magic/flags/key/kind/length/digest against
  the index entry, reads the payload, recomputes SHA-256, and only then returns
  it. Mismatch returns `STORE_ERR_CORRUPT`.
- Deduplication: `put` of an existing key with matching full digest appends no
  record and returns the same key; live payload bytes and log size are
  unchanged. Kind is first-writer metadata for a given content key.
- Collision notes: the public key is 64 bits, so a birthday collision is
  possible for very large stores (~2.7e-8 at 1M entries). Full 256-bit digests
  are kept in the index/record; `put` returns `STORE_ERR_COLLISION` if a key
  matches an existing entry with a different full digest, and the scanner skips
  such records instead of overwriting. A 128-bit key API can be added later
  without changing the on-disk digest width.

## Crash safety and recovery

- **Appends**: a record is written at the tracked append offset, then
  `fsync(log_fd)` before `put`/`remove` returns. A crash mid-write leaves a
  partial trailing record; recovery detects short header, bad magic, or
  `len > remaining` and truncates the log back to the last structurally valid
  record boundary.
- **Corrupt records**: a structurally valid record whose payload digest or key
  prefix fails verification is skipped during scanning (not indexed); later
  valid records remain addressable. `compact` re-verifies every live payload
  and drops bad ones.
- **Index crash window**: `rename` of a compacted log or index is atomic. If
  the process dies between log rename and index rename, the old index fails
  validation against the new log and is rebuilt.
- **Compaction**: live records are streamed through SHA-256 into a unique temp
  file sorted by key, fsynced, atomically renamed over `store.log`, directory
  fsynced, then the index is written the same way. A crash before rename
  leaves the old log untouched; stale `*.tmp.*` files are harmless and ignored.
- **Bounded decoding**: all stored lengths are checked against the remaining
  file size and `STORE_MAX_PAYLOAD` (256 MiB); payload hashing/copying is
  chunked; index count is capped (`STORE_MAX_ENTRIES`, 4M) with overflow checks;
  no pointer arithmetic or allocation trusts a stored length.
- **Locking**: every operation takes the in-process `pthread_mutex_t` then
  `flock(LOCK_EX)` on `<dir>/lock`. Before acting it verifies the path inode
  matches the open log fd, reopens on replacement (e.g. another instance
  compacted), and scans any newly appended region. Multiple Store instances
  and processes therefore cannot corrupt the log or index.

## API summary (`src/store/store.h`)

```c
int  store_open(Store **out, const char *dir, int create);
void store_close(Store *s);
int  store_put(Store *s, uint32_t kind, const void *payload, size_t len,
               uint64_t *key_out);
int  store_get(Store *s, uint64_t key, uint32_t *kind_out,
               void **payload_out, size_t *len_out);
int  store_has(Store *s, uint64_t key);
int  store_remove(Store *s, uint64_t key);
int  store_compact(Store *s);
uint64_t store_bytes(Store *s);
int  store_set_budget(Store *s, uint64_t max_bytes);
```

Return conventions: `store_open`/`put`/`compact`/`set_budget` return `STORE_OK`
(0) or negative `STORE_ERR_*`; `store_get` returns 1 found (payload malloc'd,
caller frees; zero-length returns non-NULL), 0 absent, negative corrupt/IO;
`store_has` returns 1/0 or negative; `store_remove` returns 1 removed, 0 absent,
negative. `store_put` returns the same key for duplicate content and never
stores duplicate payloads. `store_bytes` is the sum of live payload lengths.

Errors: `STORE_ERR_IO (-1)`, `NOENT (-2)`, `FORMAT (-3)`, `VERSION (-4)`,
`CORRUPT (-5)`, `BUDGET (-6)`, `COLLISION (-7)`, `RANGE (-8)`, `NOMEM (-9)`.

## Eviction policy

`store_set_budget(s, max_bytes)` sets a byte budget on live payload bytes;
`0` (the default) means unlimited. If current live bytes exceed the budget
(immediately on `set_budget`, or after a `put`), entries are evicted in
least-recently-used order using a monotonic access counter bumped by
`put`/`get`; the just-inserted key is excluded. Eviction appends a durable
tombstone, so it survives reopen, and adjusts `store_bytes`. A new payload
larger than a nonzero budget is rejected with `STORE_ERR_BUDGET` before writing.
The budget is runtime configuration and is not persisted in the store files.

## SHA-256 choice

`src/store/sha256.c` is a compact self-contained SHA-256 implementation (no
external dependencies). It streams payloads in 4 KiB/8 KiB chunks so verifying
large entries does not require extra allocation during scan/compaction.

## Tests and commands

```sh
cc -std=c11 -pthread -Isrc -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE=1 \
  -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wcast-qual \
  -Wstrict-prototypes -Wmissing-prototypes -Wvla -Wformat=2 -fno-common \
  -Werror=implicit-function-declaration -Werror \
  tests/unit/test_store.c src/store/store.c src/store/sha256.c \
  -o build/test_store
./build/test_store
# test_store: 2010 checks, 0 failures
```

Sanitizer run:

```sh
cc -std=c11 -pthread -g -O1 -fsanitize=address,undefined \
  -fno-omit-frame-pointer -Isrc -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE=1 \
  -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wcast-qual \
  -Wstrict-prototypes -Wmissing-prototypes -Wvla -Wformat=2 -fno-common \
  -Werror=implicit-function-declaration -Werror \
  tests/unit/test_store.c src/store/store.c src/store/sha256.c \
  -o build/test_store_asan
ASAN_OPTIONS=detect_leaks=1:abort_on_error=1 \
UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 ./build/test_store_asan
# test_store: 2010 checks, 0 failures
```

Coverage includes binary/zero/1 MiB roundtrips, dedupe, deterministic known
SHA-256 key, reopen persistence, remove/tombstone/compaction, budget LRU
eviction, truncated log, garbage tail, bit-flipped payload, corrupt index,
absurd length header, wrong/bad version headers, 80 randomized file cases,
4-thread shared-store stress, and two Store instances writing one directory.

## Limitations

- The API key is 64-bit truncated SHA-256 (full 256-bit digest stored and
  verified). Collision detection returns an error rather than storing both.
- Single log file: concurrent writers serialize on one advisory `flock`;
  readers also take the exclusive lock for simplicity, not high read
  concurrency.
- `store.idx` is persisted on close/compaction, not after every append; after
  an unclean crash reopen rebuilds/extends the index by scanning the log.
- Corrupt interior records are skipped by scan but remain in the log until
  `compact`; corrupt trailing bytes are truncated on open.
- Payloads larger than 256 MiB are rejected; no compression is implemented
  (the query layer/codecs in later phases may supply compressed payloads).
- `store_set_budget` runtime setting is not persisted; `store_get` returns a
  fresh `malloc` copy (no zero-copy mmap view).
- Compaction allocates an in-memory array proportional to live entry count
  (bounded by `STORE_MAX_ENTRIES`).
