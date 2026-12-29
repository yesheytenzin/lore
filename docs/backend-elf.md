# Freestanding ELF64 x86-64 Backend (Spike C)

> **Historical foundation:** this document describes the early `elf_x64` spike
> retained for focused tests. The production x86-64 backend is
> `src/backend/direct_x64.c` (docs/build.md), with the linker in
> `src/build/link_pipeline.c` / `src/backend/elf_exec.c` (docs/link-pipeline.md).

`src/backend/elf_x64.{h,c}` emits tiny, deterministic Linux x86-64
executables in-process — no external assembler, linker, libc or CRT. It is
the seed of the `size` profile's freestanding direct ELF writer described
in `plan/05-backends.md` (sections 1, 4, 7).

## API

```c
#include "backend/elf_x64.h"

int elf_x64_build_hello(const char *message, uint8_t **out_buf, size_t *out_len);
int elf_x64_emit_executable(const ElfX64Program *prog, uint8_t **out_buf, size_t *out_len);
void elf_x64_free(uint8_t *buf);
```

Programs are described as an ordered list of syscall ops over data blobs:

- `ElfX64Blob { const uint8_t *data; size_t len; }` — blobs are concatenated
  in order into the data area.
- `ElfX64Op { kind, fd, blob, offset, length, exit_code; }` where `kind` is
  `ELF_X64_OP_WRITE` (raw `write` syscall 1 from `blob[offset:offset+length]`
  to `fd`) or `ELF_X64_OP_EXIT` (raw `exit` syscall 60 with `exit_code`).
- `ElfX64Program { blobs, blob_count, ops, op_count, data_writable }`.
  If the last op is not `EXIT`, an implicit `exit(0)` is appended.
  `data_writable` moves the data area to a separate page-aligned R+W
  `PT_LOAD` segment (two program headers); otherwise data lives in the
  single R+X segment (smallest output).
- Emitters return `ELF_X64_OK` (0) or a negative `ElfX64Error`
  (`INVALID`, `NOMEM`, `BAD_OP`, `BAD_BLOB`, `BAD_RANGE`, `TOO_LARGE`).
  Buffers returned via `out_buf` are caller-owned (`elf_x64_free`).

`elf_x64_build_hello` is a convenience wrapper: one write op of `message`
(NUL-terminated, empty allowed) to fd 1 followed by exit 0.

## ELF layout

Base virtual address `ELF_X64_BASE_VADDR = 0x400000` (Linux x86-64 ET_EXEC).

Single-segment (default, read-only data):

| File offset | Virtual address | Contents |
|---|---|---|
| `0x0000` | `0x400000` | ELF64 header (64 B) |
| `0x0040` | `0x400040` | 1 `PT_LOAD` R+X program header (56 B) |
| `0x0078` | `0x400078` | Code, entry at `code_vaddr` |
| `code_end` | `0x400000+code_end` | Blob data (read-only, in same R+X segment) |

Two-segment (`data_writable != 0` and data non-empty):

- Header + two `PT_LOAD` headers (64 + 112 = 176 B).
- `PT_LOAD` #0: R+X, offset 0, vaddr `0x400000`, covers headers + code.
- `PT_LOAD` #1: R+W, offset and vaddr page-aligned (`0x1000`,
  `0x401000`, ...), covers the blobs.

Both layouts satisfy `p_offset ≡ p_vaddr (mod 0x1000)`, `p_align = 0x1000`.
There is no `PT_INTERP`, `.dynamic`, `.eh_frame`, section table
(`e_shoff = 0`, `e_shnum = 0`), symbol table, notes or relocations.
`e_type = ET_EXEC`, `e_machine = EM_X86_64`, `e_entry = code_vaddr`.

## Syscall code sequence

For each `WRITE` op (24 bytes):

```
mov eax, 1                      ; b8 01 00 00 00
mov edi, fd                     ; bf <fd:u32>
lea rsi, [rip + disp32]         ; 48 8d 35 <disp:u32>
mov edx, length                 ; ba <len:u32>
syscall                         ; 0f 05
```

The RIP displacement is computed against the address of the next
instruction and resolves to `data_vaddr + blob_offset + op.offset`.

For `EXIT` (9 bytes for code 0, 12 bytes otherwise):

```
mov eax, 60                     ; b8 3c 00 00 00
xor edi, edi                    ; 31 ff          (nonzero: mov edi, code)
syscall                         ; 0f 05
```

The hello sequence is exactly:

```
mov eax,1; mov edi,1; lea rsi,[rip+msg]; mov edx,len; syscall;
mov eax,60; xor edi,edi; syscall
```

## Determinism and size

- Output is a pure function of the program description: no timestamps,
  build IDs, random values, PIDs, host paths or pointer values are emitted.
  Identical input yields byte-identical output.
- Hello binary size = `120 (headers) + 33 (code) + message_len` bytes
  (plus no padding). For `"hello, world\n"` that is **166 bytes**, far
  below the `hello_freestanding_bytes = 4096` budget in
  `spec/budgets.toml`. Writable-data binaries start at one extra 4 KiB
  page plus blob bytes.
- Output grows linearly in code and data lengths.

## Tests

`tests/backend/test_elf.py` compiles a C harness (`tests/backend/elf_harness.c`)
with strict flags (`-Wall -Wextra -Wpedantic -Wshadow -Wconversion
-Wcast-qual -Wstrict-prototypes -Wmissing-prototypes -Wvla -Wformat=2
-fno-common -Werror=implicit-function-declaration -Werror`) and checks:

- hello size <= 4096, empty and long messages, multi-write + exit(7),
  writable two-segment layout;
- ELF header/program-header invariants parsed with Python `struct`
  (ET_EXEC, EM_X86_64, only `PT_LOAD`, no `PT_INTERP`, alignment,
  entry inside R+X segment, R+W page-aligned when requested);
- actual execution: stdout matches message and exit code matches;
- determinism: two builds are byte-identical.

Run:

```sh
python3 tests/backend/test_elf.py
```

## Limitations / next steps

Current spike limits:

- Only the fixed `write`/`exit` op vocabulary; no general arithmetic,
  control flow, stack setup, `mmap`, `read`, or traps yet.
- Read-only data shares the R+X segment (tiny, but not W^X-separate);
  `data_writable` gives a real R+W page at a 4 KiB size cost.
- No section table, symbols, debug line info or relocations (intended for
  size mode); no `ET_DYN`/PIE, no dynamic linking, x86-64 Linux only.
- Blob `write` lengths are limited to 32 bits; one PT_LOAD pair only.

Next steps toward the real backend:

1. Replace the op-list front end with verified IR lowering to x86-64
   machine code (a real code buffer + label/relocation fixups), keeping
   the ELF writer, header emission and deterministic buffer builder.
2. Add `_start` stack setup, aligned stack for calls, trap helpers
   (`ud2` or exit with diagnostic) and a trap/frame message blob.
3. Support multiple code/data sections, string merging/constant dedup,
   function-section GC/ICF, and an optional minimal section table.
4. Size optimization: shorter encodings (`push/pop`, `xor`, RIP-relative
   immediates, register reuse), delta/overlapping segment layout where
   legal, and packed exit/write sequences for `--min-size`.
5. ARM64 backend: same `ElfX64Program`-style description or shared ELF64
   writer with an `EM_AARCH64` phdr/entry and raw `svc #0` syscall
   emitter; keep parity tests across targets.
6. Wire into `lang build --min-size` and the size CI budget tests once
   the compiler front end exposes IR.
