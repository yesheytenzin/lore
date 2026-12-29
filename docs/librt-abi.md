# librt — Shared ABI-versioned runtime (foundation, ABI v1)

`src/runtime/librt.h` + `src/runtime/librt_x64.S` define the first
foundation slice of checklist task #13: a shared runtime ABI for the direct
x86-64 and LLVM backends. `src/runtime/librt_llvm.ll` mirrors the header as
an LLVM IR declaration module. The runtime is freestanding: GNU `as`
assembly, raw Linux x86-64 syscalls, no libc, no CRT, no C compiler or C
codegen path. `librt.o` has no undefined symbols.

## Versioning and ABI identity

- `LANG_RT_ABI_VERSION` is `1` (`LANG_RT_ABI_VERSION_MAJOR` 1,
  `MINOR` 0) in `librt.h` and `.equ lang_rt_abi_version` in
  `librt_x64.S`; both must stay in sync.
- `uint64_t lang_rt_abi_version(void)` returns the ABI version in `rax`.
  Linked programs should compare it at startup; the self-test asserts the
  header macro, assembly constant, and runtime return value agree.
- The runtime header/hash and ABI version are intended to be part of build
  cache keys and object metadata (`spec/runtime.md` §12.4/§12.7).
- Breaking changes to a symbol signature, struct layout, or observable
  behavior require bumping `LANG_RT_ABI_VERSION`.

## Calling convention

System V AMD64 ABI: integer arguments in `rdi, rsi, rdx, rcx, r8, r9`;
integer result in `rax`; callee-saved `rbx, rbp, r12-r15` are preserved by
every runtime function. All lengths/sizes are unsigned 64-bit.

`LangStr` is a by-value two-eightbyte struct (same layout as the existing C
emitter's `LangStr`):

```c
typedef struct LangStr { const uint8_t *data; uint64_t len; } LangStr;
```

- first `LangStr` argument: `data` in `rdi`, `len` in `rsi`;
- second `LangStr` argument: `data` in `rdx`, `len` in `rcx`;
- returned `LangStr`: `data` in `rax`, `len` in `rdx`.

`bool` arguments are passed in the low byte of the register (`%dil`,
zero-extended `i1` from LLVM); only bit 0 is inspected.

`LangRtFrame` descriptors (32 bytes, emitted by codegen in read-only data):

| offset | field | type |
|---|---|---|
| `+0` | `func` | `const char *` (NUL-terminated, required) |
| `+8` | `file` | `const char *` (NUL-terminated, required) |
| `+16` | `module` | `const char *` (NUL-terminated, optional/NULL) |
| `+24` | `line` | `uint32_t` |
| `+28` | `column` | `uint32_t` |

## Exported symbols (61)

### Identity / process control
`lang_rt_abi_version`, `lang_rt_exit` (raw `exit(2)` syscall, noreturn).

### Heap
`lang_rt_alloc`, `lang_rt_free`, `lang_rt_realloc`, plus
`lang_rt_memcpy`, `lang_rt_memset`.

- Allocator is a deterministic mmap-backed bump pointer (64 KiB chunks,
  page-rounded dedicated chunks for large requests) plus a first-fit
  free list. Blocks have a 16-byte header (capacity at `ptr-16`); returned
  pointers are 16-byte aligned.
- `alloc(0)` returns a unique non-NULL 16-byte block; allocation failure
  returns `NULL`.
- `free(NULL)` is a no-op. Freed blocks go on the free list and may be
  reused by later allocations. Invalid/double frees are outside the ABI
  contract (debug sentinels are a later item).
- `realloc(NULL, n)` = `alloc(n)`; `realloc(p, 0)` frees `p` and returns
  `NULL`; growing allocates, copies `min(old_capacity, new_size)` bytes,
  frees the old block; shrinking keeps the same pointer/capacity. On failure
  it returns `NULL` and leaves the original allocation valid.
- ABI v1 allocator state is process-global and **not thread-safe**; the
  concurrency runtime will replace/extend it with thread-safe primitives.

### Output
`lang_rt_write`, `lang_rt_print_str`, `lang_rt_print_i32`,
`lang_rt_print_i64`, `lang_rt_print_u32`, `lang_rt_print_u64`,
`lang_rt_print_bool`, `lang_rt_print_nl`, `lang_rt_eprint_str`,
`lang_rt_eprint_nl`.

- All output is unbuffered raw `write(2)` on fd 1/2.
- `lang_rt_write(fd, buf, len)` loops over partial writes and `EINTR`,
  returning total bytes written (`>= 0`) or negative errno if nothing was
  written.
- Integer formatting is decimal; `print_i32/i64` handle `INT*_MIN`
  correctly; `print_bool` emits `true`/`false`.

### Traps and checked arithmetic
`lang_rt_trap`, `lang_rt_fatal`, `lang_rt_assert`,
`lang_rt_trap_bounds`, `lang_rt_trap_overflow`, `lang_rt_trap_divzero`,
`lang_rt_bounds`, and the checked helpers `lang_rt_{add,sub,mul,neg}_{i32,i64}`,
`lang_rt_{div,mod}_{i32,i64,u32,u64}`.

- `lang_rt_trap(code, msg)` writes exactly
  `lang: runtime error [R####]: msg\n` to stderr, then active frame lines
  innermost-first (`  at [module::]func (file:line:column)\n`), then exits
  **101**. `code` must be a registered `R####` string.
- `lang_rt_fatal(msg)` writes `lang: runtime error: msg\n` and exits **1**
  (used for non-trap fatal conditions such as OOM in string concat).
- Registered trap mappings match the spec and existing backends:
  - `lang_rt_bounds(index, len)` and `lang_rt_trap_bounds`: `R0001`
    `index out of bounds` (exit 101).
  - signed add/sub/mul/neg overflow and `MIN / -1`, `MIN % -1`, plus
    `lang_rt_trap_overflow`: `R0002` `integer overflow` (exit 101).
  - div/mod by zero and `lang_rt_trap_divzero`: `R0003` `divide by zero`
    (exit 101).
- `lang_rt_assert(false)` calls `lang_rt_fatal("assertion failed")`.

### Strings
`lang_rt_str_len`, `lang_rt_str_concat`.

- `lang_rt_str_len(s)` returns `s.len` (no scanning).
- `lang_rt_str_concat(a, b)` allocates `a.len + b.len` bytes, copies both
  views (no implicit NUL), and returns the new `LangStr` (caller frees the
  data via `lang_rt_free`). Length overflow calls
  `lang_rt_fatal("string too large")`; allocation failure calls
  `lang_rt_fatal("out of memory")`.

### Frame / backtrace hook
`lang_rt_frame_push`, `lang_rt_frame_pop`, `lang_rt_frame_reset`,
`lang_rt_backtrace_print`.

- Fixed process-global shadow frame stack of `LANG_RT_MAX_FRAMES` (256)
  `const LangRtFrame *` entries; pushes beyond the cap are dropped;
  `push(NULL)` is a no-op; `pop` on empty is a no-op.
- `lang_rt_backtrace_print(fd)` writes active frames innermost-first.
  `lang_rt_trap` calls it on fd 2 only when frames are active, so a trap
  with no frames produces exactly the single error line.
- ABI v1 frame state is process-global/single-threaded; per-thread frame
  stacks arrive with the thread runtime.

### Reserved concurrency ABI placeholders (stubs)
`lang_rt_atomic_{load,store,cas,fetch_add}_i64`,
`lang_rt_thread_{spawn,join,yield}`,
`lang_rt_chan_{create,send,recv,close}`,
`lang_rt_task_{spawn,join,cancel,yield}`.

These reserve stable symbol names/signatures for checklist items 76–78
(atomics/threads/channels/tasks). In ABI v1 every stub ignores its
arguments and returns `LANG_RT_STUB_RESULT` = `-ENOSYS` (`-38`) in `rax`.
Codegen must not emit calls to them until a later ABI revision implements
them; semantics/orderings are documented in `spec/concurrency.md` and
`spec/runtime.md` §12.4.

## Building and linking

```sh
as --64 --fatal-warnings -o librt.o src/runtime/librt_x64.S
ld --build-id=none -z noexecstack -o prog prog.o librt.o
```

The assembly includes `.note.GNU-stack` (no executable stack) and accepts
normal SysV callers; generated machine code or LLVM IR can call any symbol
directly. `src/runtime/librt_llvm.ll` can be verified with
`llvm-as -o /dev/null src/runtime/librt_llvm.ll`.

## Self-test

```sh
python3 tests/runtime/test_librt.py
```

The Python harness invokes only GNU `as`/`ld`/`nm` (no C compiler):

1. assembles `librt_x64.S` and `tests/runtime/selftest_x64.S` with
   `--fatal-warnings`, links them statically with `ld`;
2. checks the linked binary is `ET_EXEC` x86-64 with no `PT_INTERP` /
   `PT_DYNAMIC`;
3. checks `librt.o` exports exactly the functions declared in `librt.h` and
   has zero undefined symbols;
4. checks header/assembly/runtime ABI version agreement (v1) and validates
   `librt_llvm.ll` declarations against the header (and with `llvm-as` when
   available);
5. runs 20 modes of the freestanding test binary, checking exact
   stdout/stderr/exit codes for printing edge values, heap alloc/realloc/
   free/large chunks, string length/concat, checked arithmetic success and
   trap paths (`R0001`/`R0002`/`R0003`, exit 101), direct trap formatting,
   fatal/assert exit 1, frame push/pop/backtrace output, custom exit code,
   reserved stubs, and the ABI version.

## Remaining runtime work (follow-up checklist items)

- Real atomics (`atomic[T]`, all orderings, lock-free widths) and TSan-clean
  stress tests; ARM64 implementation and ABI parity.
- OS threads, futex wait/wake, mutex/RwLock, bounded lock-free channels,
  structured task scopes, cancellation/timers, and the work-stealing M:N
  scheduler (checklist 76–78); replace concurrency stubs and make allocator
  and frame stack thread-aware.
- Startup/entry glue (`_start` stack/args/env, global init/fini ordering,
  cleanup/flush, `main` call) and dynamic-profile (libc-linked) librt variant.
- Allocator refinement: arenas/regions, debug poison/sentinel/double-free
  tracking, checked allocation-result boundary, leak tracking.
- Broader string/buffer helpers (eq/cmp/index/slices/formatted output) and
  stdlib formatting primitives.
- Codegen integration: emit `LangRtFrame` descriptors, push/pop calls, trap
  call sites and runtime header hash in cache keys/object metadata; verify
  direct-vs-LLVM parity; add `librt` build/self-test to the gate once the
  backend calls it.
