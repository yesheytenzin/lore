# CLI-Ready Static Linker Pipeline

`src/build/link_pipeline.{h,c}` wraps the built-in static ELF64 x86-64 linker
in `src/backend/elf_exec.{h,c}` with the pieces a CLI linker command needs:

- a small public header API (`lang_link_objects`, `lang_link_files`, ...);
- input preflight and structured, object-attributed diagnostics;
- deterministic executable and merged-relocatable output;
- file input loading and atomic output installation (temp file in the
  destination directory, written through the open fd, `fchmod`, file `fsync`,
  `rename`, and parent-directory `fsync`).

It handles the checklist #12 foundation: ELF64 x86-64 ET_REL inputs
(including objects emitted by `direct_x64_emit_object`), section merging,
global/weak/common symbol resolution, supported RELA relocations, GOT slots
for GOTPCREL-family relocations, optional PLT stubs, diagnostics, and atomic
output.  The `lang link` CLI command calls `lang_link_files()` directly,
including the atomic output and input/output overwrite check.

## Public API

```c
#include "build/link_pipeline.h"

int lang_link_objects(const LangLinkInput *objects, size_t object_count,
                      const LangLinkOptions *options,
                      uint8_t **out_buf, size_t *out_len);

int lang_link_object_files(const char *const *paths, size_t path_count,
                           const LangLinkOptions *options,
                           uint8_t **out_buf, size_t *out_len);

int lang_link_files(const char *const *paths, size_t path_count,
                    const LangLinkOptions *options,
                    const char *output_path);

int lang_link_write_file_atomic(const char *path, const uint8_t *data,
                                size_t size, unsigned mode);
```

Convenience helpers:

- `lang_link_options_init(&opts)` zero-initializes default options
  (executable output, entry mode AUTO, default base address, diagnostics to
  stderr when no callback is set).
- `lang_link_error_name(code)` / `lang_link_error_message(code)` return
  stable short names and human descriptions.
- `lang_link_render_diagnostic(stream, &diag, json)` renders one diagnostic
  as human-readable text or as one schema_version-1 JSON object line.
- `lang_link_default_file_mode(kind)` returns `0755` for executables and
  `0644` for relocatable objects.
- `lang_link_free(buf)` releases a buffer returned by the link functions.

All link functions return `0` (`LANG_LINK_OK`) on success and a negative
`LangLinkError` on failure.  Failure codes `-1..-9` intentionally match the
corresponding `ElfExecError` values; `-10` is I/O and `-11` means the built-in
linker was not linked into the current binary (see Build integration).

### Inputs and options

`LangLinkInput` holds borrowed object bytes plus an optional diagnostic label
(use the file path for CLI output).  `LangLinkOptions` selects:

- `output_kind`: `LANG_LINK_OUTPUT_EXECUTABLE` or
  `LANG_LINK_OUTPUT_RELOCATABLE`;
- `entry_mode`: `AUTO` (`_start` if defined, else generated startup calling
  `main`), `SYMBOL` (direct entry symbol, default `_start`), or
  `STARTUP_MAIN` (generated startup calling `entry_symbol`, default `main`);
- `entry_symbol`, `base_vaddr` (0 picks `0x400000`, otherwise page-aligned);
- `options`: `LANG_LINK_OPT_SECTION_TABLE`,
  `LANG_LINK_OPT_SYMBOL_TABLE`, `LANG_LINK_OPT_DEBUG_LINE`;
- `link_flags`: `LANG_LINK_FLAG_FORCE_PLT` to route eligible PLT32 calls
  through generated PLT stubs;
- optional debug-line rows (`lines`, `line_count`, `debug_file`);
- `file_mode` (0 picks the default mode above);
- `on_diagnostic` / `diag_user_data`, or default stderr rendering.

### Diagnostics

Diagnostics are delivered as `LangLinkDiagnostic` records:

```c
typedef struct {
    int severity;          /* note / warning / error */
    int code;              /* LangLinkError, negative on failure */
    size_t object_index;   /* SIZE_MAX when not tied to one input */
    const char *object_name;
    const char *message;
} LangLinkDiagnostic;
```

Without a callback, records are rendered to stderr as:

```
lang: link: <object>: error: <message>
lang: link: error: <message>
```

With `on_diagnostic` set, the callback receives each record and may call
`lang_link_render_diagnostic(stream, diag, 1)` for JSON lines:

```json
{"schema_version":1,"severity":"error","code":-6,"code_name":"undefined","object_index":0,"object":"main.o","message":"undefined symbol 'helper' referenced by main.o"}
```

Preflight mirrors the linker's structural checks so malformed inputs are tied
to a specific object: truncated headers, bad magic/class/endianness, non-ET_REL
or non-x86-64 inputs, bad section/symbol/relocation bounds, unsupported
symbol bindings or alignments, `SHT_REL` relocations, and relocations that
target `.bss`.  Linker failures are enriched where possible:

- undefined strong symbols (with a referencing object) and missing/invalid
  entry points;
- duplicate strong definitions (with both input objects);
- unsupported relocation types in executable output (with section and
  offset).

Diagnostic detail is capped at 32 records per category with a final summary
record, so large failures do not flood the terminal.

## Supported link semantics

The pipeline preserves the behavior of the built-in linker:

- **Sections**: `.text`, `.rodata`, `.data`, `.bss` plus `.text.*`,
  `.rodata.*`, `.data.*`, `.bss.*` subsections are merged in input order with
  alignment.  Non-allocated or unknown sections are ignored.
- **Symbols**: local symbols are object-private; global/weak/common symbols
  are resolved across inputs.  Strong definitions beat weak definitions,
  commons are allocated in `.bss`, weak undefined references resolve to zero,
  duplicate strong definitions fail, and common alignments must be powers of
  two up to `2^24`.
- **Relocations** (`SHT_RELA` only): `R_X86_64_NONE`, `R_X86_64_64`,
  `R_X86_64_PC32`, `R_X86_64_PLT32`, `R_X86_64_GOTPCREL`,
  `R_X86_64_32`, `R_X86_64_32S`, `R_X86_64_PC64`, `R_X86_64_GOTPCRELX`,
  and `R_X86_64_REX_GOTPCRELX`.  Overflow and out-of-range targets fail with
  `LANG_LINK_ERR_RELOC`.
- **GOT/PLT**: GOTPCREL-family relocations get read-only 8-byte GOT slots in
  `.rodata`.  `R_X86_64_PLT32` resolves directly to the target by default;
  with `LANG_LINK_FLAG_FORCE_PLT`, eligible calls go through 16-byte PLT
  stubs (`ff 25 <disp32>` plus NOP padding) backed by a GOT slot.
- **Output**: executables are ET_EXEC Linux x86-64 images with W^X PT_LOAD
  segments (R+X text/rodata, separate R+W data/bss) and no `PT_INTERP`.
  Relocatable output is ET_REL with merged sections, symbol table, and
  `.rela.*` sections; unresolved symbols and unknown relocation types are
  preserved for a later link.  A merged object can be linked again with
  identical results.
- **Determinism**: output is a pure function of input bytes and options: no
  timestamps, build IDs, paths, PIDs, or randomized ordering.  Identical
  inputs/options produce byte-identical files.

## Atomic output

`lang_link_files` and `lang_link_write_file_atomic` create a temporary file
named `.lang-link-XXXXXX` in the destination directory with `mkstemp` and keep
the returned descriptor open for the whole write (no unlink/reopen race).
They write all bytes through that descriptor (retrying short writes and
`EINTR`), `fchmod` it to the requested mode, `fsync` the file, close it,
`rename` over the target, and then open and `fsync` the parent directory so
the rename is durable. `EINVAL`/`EROFS`/`ENOTSUP` from file or directory
`fsync` are treated as filesystem sync being unavailable; other `fsync`,
short-write, close, or rename errors fail the call with `errno` preserved.
On any failure the temporary file is unlinked and the previous target (if
any) is untouched.  `lang_link_files` only performs the write after linking
succeeds, so failed links never create or truncate the output path.

## Build integration

`src/build/link_pipeline.c` is picked up automatically by the existing
`src/build/*.c` wildcard in the Makefile and test scripts.  Because the IR unit
test and build-driver test targets compile `src/build` sources without
`src/backend/elf_exec.c`, the references to `elf_link` and `elf_exec_free`
are weak on GCC/Clang.  In a binary that links `elf_exec.c` (the main `lang`
binary and dedicated linker tests), the real linker resolves normally.  In
a binary that does not, `lang_link_objects` fails cleanly with
`LANG_LINK_ERR_UNAVAILABLE` (-11) and a diagnostic instead of a link error.

## CLI wiring sketch

```c
LangLinkOptions opts;
lang_link_options_init(&opts);
opts.entry_mode = LANG_LINK_ENTRY_AUTO;
opts.options = LANG_LINK_OPT_SECTION_TABLE | LANG_LINK_OPT_SYMBOL_TABLE;
rc = lang_link_files(input_paths, input_count, &opts, output_path);
if (rc != LANG_LINK_OK) {
    return rc == LANG_LINK_ERR_INVALID || rc == LANG_LINK_ERR_IO ? 2 : 1;
}
```

For `--emit=obj`-style merged output, set
`opts.output_kind = LANG_LINK_OUTPUT_RELOCATABLE` and pass the merged object
as output.  Diagnostics can be routed to JSON by installing `on_diagnostic`
and calling `lang_link_render_diagnostic(..., 1)`.

## Tests

`tests/build/test_link_pipeline.py` compiles `tests/build/link_pipeline_harness.c`
with the project's strict warnings-as-errors flags plus
`src/build/link_pipeline.c` and `src/backend/elf_exec.c`, and checks:

- harness selftest (option defaults, error names, atomic writer failure and
  metadata handling);
- handcrafted multi-object ELF64 ET_REL links with PC32/PLT32 relocations,
  determinism, forced PLT stub growth, and actual execution/output/exit code;
- GOTPCREL, GOTPCRELX, and REX_GOTPCRELX resolution into read-only GOT slots;
- merged relocatable output, deterministic rebuilds, relocation preservation,
  and round-trip executable execution;
- file API output modes and atomic replacement/preservation on failures;
- structured diagnostics for undefined symbols, duplicates, missing entry
  points, malformed ELF headers, wrong type/machine, `.bss` relocation
  targets, unsupported relocation types, and missing input files;
- emitting a `.lore` object with the existing direct backend harness, then
  linking it (directly, through files, and through a relocatable round-trip)
  and executing it.

Run:

```sh
python3 tests/build/test_link_pipeline.py
```

## Limitations

- **Static freestanding only**: no dynamic linking, `ET_DYN`/PIE, shared
  objects, `PT_INTERP`, CRT startup files, libc, or runtime library search.
- **No archives/linker scripts**: inputs are individual ET_REL files/objects;
  `.a` members, `--start-group` semantics, `--gc-sections`, and ICF are not
  implemented.
- **x86-64 little-endian ET_REL only**: ARM64 objects, 32-bit objects,
  big-endian files, and non-ET_REL inputs are rejected.
- **RELA only**: `SHT_REL` relocation sections targeting allocated sections are
  rejected as unsupported.
- **Fixed relocation set**: only the relocation types listed above are
  resolved for executables; any other type fails with a precise diagnostic.
  Relocatable output passes unknown relocation types through unchanged.
- **No `.bss` relocations**: relocations targeting `.bss` are rejected (the
  section has no file-backed bytes to patch).
- **PLT policy**: PLT stubs are only generated with
  `LANG_LINK_FLAG_FORCE_PLT`; there is no lazy binding or dynamic symbol
  interposition.  GOT slots are read-only and local to the linked image.
- **Output layout**: fixed default base `0x400000` (configurable page-aligned)
  and simple input-order section concatenation; no linker relaxation beyond
  the built-in emitter, no symbol versioning, no debug info beyond optional
  `.debug_line`, and no relocation/addend diagnostics beyond the reported
  section/offset/type and width overflow errors.
- **Error detail**: relocation overflow errors currently report the generic
  relocation diagnostic (the underlying linker does not retain the exact
  faulting relocation site).
