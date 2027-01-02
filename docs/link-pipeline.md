# CLI-Ready Static Linker Pipeline

`src/build/link_pipeline.{h,c}` wraps the built-in static ELF64 x86-64 /
AArch64 / RISC-V 64 linker in `src/backend/elf_exec.{h,c}` with the pieces a
CLI linker command needs:

- a small public header API (`lang_link_objects`, `lang_link_files`, ...);
- input preflight and structured, object-attributed diagnostics;
- deterministic executable, static PIE, shared-object (`ET_DYN`) and
  merged-relocatable output;
- file input loading and atomic output installation (temp file in the
  destination directory, written through the open fd, `fchmod`, file `fsync`,
  `rename`, and parent-directory `fsync`).

It handles the checklist #12 foundation: ELF64 x86-64, AArch64 (EM_AARCH64)
and RISC-V 64 (EM_RISCV) ET_REL inputs (including objects emitted by
`direct_x64_emit_object`, `direct_arm64_emit_object` and
`direct_riscv64_emit_object`), Unix `ar` archives
(`.a`) with on-demand member extraction, section merging, global/weak/common
symbol resolution, supported RELA relocations, GOT slots for GOTPCREL-family
relocations, optional PLT stubs, optional `--gc-sections` section garbage
collection for executables, optional `--icf` identical-code folding (backed
by `src/backend/size_pass.c`; `--min-size` enables GC + ICF), detailed
relocation diagnostics, and atomic output.  The `lang link` CLI command calls
`lang_link_files()` directly, including the atomic output and input/output
overwrite check.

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
- `lang_link_default_file_mode(kind)` returns `0755` for executables/PIE/
  shared objects and `0644` for relocatable objects.
- `lang_link_free(buf)` releases a buffer returned by the link functions.

All link functions return `0` (`LANG_LINK_OK`) on success and a negative
`LangLinkError` on failure.  Failure codes `-1..-9` intentionally match the
corresponding `ElfExecError` values; `-10` is I/O and `-11` means the built-in
linker was not linked into the current binary (see Build integration).

### Inputs and options

`LangLinkInput` holds borrowed object bytes plus an optional diagnostic label
(use the file path for CLI output).  `LangLinkOptions` selects:

- `output_kind`: `LANG_LINK_OUTPUT_EXECUTABLE`,
  `LANG_LINK_OUTPUT_RELOCATABLE`, `LANG_LINK_OUTPUT_PIE` (static PIE), or
  `LANG_LINK_OUTPUT_SHARED` (shared `ET_DYN` object);
- `entry_mode`: `AUTO` (`_start` if defined, else generated startup calling
  `main`), `SYMBOL` (direct entry symbol, default `_start`), or
  `STARTUP_MAIN` (generated startup calling `entry_symbol`, default `main`);
  ignored for relocatable/shared output;
- `entry_symbol`, `base_vaddr` (0 picks `0x400000` for executables; PIE and
  shared output require 0);
- `options`: `LANG_LINK_OPT_SECTION_TABLE`,
  `LANG_LINK_OPT_SYMBOL_TABLE`, `LANG_LINK_OPT_DEBUG_LINE`;
- `link_flags`: `LANG_LINK_FLAG_FORCE_PLT` to route eligible PLT32 calls
  through generated PLT stubs, `LANG_LINK_FLAG_GC_SECTIONS` for executable
  section GC (`lang link --gc-sections`), and `LANG_LINK_FLAG_ICF` for
  executable identical-section folding through the section-level size pass
  (`lang link --icf`; `lang link --min-size` sets GC + ICF);
- `target_machine`: optional expected input ELF machine
  (`LANG_LINK_MACHINE_ANY` = 0, `LANG_LINK_MACHINE_X86_64` = 62,
  `LANG_LINK_MACHINE_AARCH64` = 183, `LANG_LINK_MACHINE_RISCV64` = 243);
  nonzero rejects mismatched inputs with
  a structured `LANG_LINK_ERR_UNSUPPORTED` diagnostic instead of emitting an
  image for the wrong architecture (`lang link --target=...` sets this);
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
or unsupported-machine inputs, bad section/symbol/relocation bounds, unsupported
symbol bindings or alignments, and (for executable/shared/dynamic output)
relocations that target `.bss`; relocatable output accepts and preserves
`.bss` relocations.  SHT_REL inputs are accepted with implicit addends read
from the target field (the signedness follows the relocation width), and
`STT_GNU_IFUNC` symbols are rejected with a structured unsupported-symbol
diagnostic (no resolver call is synthesized, so an indirect function is never
mis-applied as a plain function).  Linker failures are enriched
where possible:

- undefined strong symbols (with a referencing object) and missing/invalid
  entry points;
- duplicate strong definitions (with both input objects);
- unsupported relocation types in executable output (with section and
  offset).

Relocation failures reported by the underlying linker include the
relocation type (number and `R_X86_64_*` name), the referencing input
section and offset, the referenced symbol, the addend and a short overflow
or invalid-target reason, attributed to the input object (for archive
members the label is `lib.a(member.o)`), for example:

```
relocation R_X86_64_32 (type 10) failed in section '.text' at offset 0x1 for symbol 'far' (addend 0): 32-bit unsigned absolute value overflow
```

Diagnostic detail is capped at 32 records per category with a final summary
record, so large failures do not flood the terminal.

## Supported link semantics

The pipeline preserves the behavior of the built-in linker:

- **Archives**: inputs whose first 8 bytes are `!<arch>\n` are parsed as
  Unix `ar` archives (including GNU `//` long names, `/offset` references,
  BSD `#1/<len>` extended names, and skipped symbol-table members `/` and
  `/SYM64/`).  Ordinary ELF64 x86-64/AArch64 ET_REL members are extracted on demand
  in archive order: the initial unresolved symbol set comes from the regular
  input objects (plus the entry symbol candidate for executables), and
  members defining a currently undefined symbol are selected iteratively
  until a fixed point, so unused members do not contribute definitions or
  unresolved references.  Member diagnostics use `archive.a(member.o)`
  labels.  GNU thin archives (`!<thin>\n`) are also supported: inline
  special members (`/`, `//`, `/SYM64/`) are parsed, `//` long-name tables
  may contain directory-qualified or absolute member paths, and normal
  member contents are read from the referenced files (relative names resolve
  against the archive directory, matching GNU ld).  Missing or unreadable
  thin members produce a structured `LANG_LINK_ERR_IO` diagnostic naming the
  member and archive; malformed thin headers/terminators/sizes/long-name
  tables are reported as malformed archives (`LANG_LINK_ERR_BAD_ELF`).
  BSD `#1/<len>` extended member names are supported in thin archives (name
  bytes inline after the header; external file data still read from the
  referenced path); archive symbol tables are not required because members
  are scanned. Failures during eager member reading release all owned buffers
  and leave the output untouched.  The lower-level `elf_link()` API performs
  the same archive detection/on-demand expansion for direct in-memory
  callers and rejects thin archives with an `ElfLinkErrorInfo` detail (use
  the file pipeline for thin archives).
- **Sections**: `.text`, `.rodata`, `.data`, `.bss`, `.tdata` (SHF_TLS) and
  `.tbss` (SHF_TLS, NOBITS) plus `.text.*`, `.rodata.*`, `.data.*`, `.bss.*`
  subsections are merged in input order with alignment.  TLS `.tdata` is laid
  out first, followed by `.tbss` aligned to the combined TLS alignment.
  Non-alloc debug/unwind input sections `.debug_line`, `.debug_info`,
  `.debug_abbrev`, `.debug_str`, `.debug_loc` and `.eh_frame` are merged with
  their `.rela.debug_*`/`.rela.eh_frame` relocations applied for executable,
  PIE, shared, dynamic and dynamic-PIE output; every non-relocatable output
  kind synthesizes a non-alloc `.eh_frame_hdr` (version 1,
  pcrel/udata4/datarel encodings) when `.eh_frame` is present, using final
  relocated section/function addresses. `.debug_line`/`.debug_info`/
  `.debug_loc`/`.eh_frame` address fields are relocated to the final image
  (`.text`-relative object values are resolved to code/section symbols);
  PC-relative debug relocations (for example clang `.eh_frame` zR FDE
  entries) are finalized after layout using each debug section's final
  virtual address. Unsupported debug relocation types, unresolved debug
  symbols, out-of-range offsets/values, and malformed `.eh_frame`/CIE/FDE
  records fail closed with structured `LANG_LINK_ERR_UNSUPPORTED`/
  `UNDEFINED`/`RELOC`/`RANGE` diagnostics rather than emitting guessed
  metadata; GC/ICF-discarded local code referenced only by metadata leaves a
  zero relocation field. Relocatable output preserves the same non-alloc
  `.debug_*`/`.debug_loc`/`.eh_frame` sections and their `.rela.*`
  relocation sections (section symbols and merged offsets are remapped) so
  merged objects can be linked again; version metadata sections are
  preserved too, while `.eh_frame_hdr` is omitted from relocatable output.
- **Linker script subset** (`-T script.ld` / `--script=script.ld`,
  `LangLinkOptions.linker_script_path`): supports `ENTRY(sym)` (used when no
  explicit entry mode was configured), `OUTPUT_FORMAT`/`OUTPUT_ARCH`/
  `OUTPUT`/`SEARCH_DIR`/`INPUT`/`GROUP` accepted as no-ops, `MEMORY { name
  (attrs) : ORIGIN = ..., LENGTH = ... }` (first ORIGIN supplies the base
  when no `.`/base is set), `INCLUDE("file")` (relative to the including
  script, merged into the current script), top-level and
  `SECTIONS` `. = ADDR;` base placement (page-aligned; also accepted as
  `.text ADDR` exact VMA with automatic header padding), `.text ALIGN(n)`
  (`n` a power of two up to 4096), `SECTIONS` entries for `.text`,
  `.rodata`, `.data`, `.bss` with wildcard `*(.section*)` bodies (bodies are
  accepted and skipped; only `.text` placement/`ALIGN` and script assignments/
  base settings take effect), absolute symbol
  assignments `sym = 0x...;` plus `PROVIDE(sym = 0x...);` and top-level
  `ASSERT(expr, "message")` (a zero expression fails the link with the
  message as a `LANG_LINK_ERR_INVALID` diagnostic).  Assignment/ASSERT
  values may use integer expression arithmetic on integer/hex constants:
  `+ - * / % << >> & | ~`, unary minus and parentheses (division by zero is
  rejected).  Explicit addresses/alignment for non-`.text` sections,
  symbol/`.`-relative expressions, comparison operators, and unknown
  directives produce structured `LANG_LINK_ERR_UNSUPPORTED` diagnostics
  with script path and line.
- **Lazy binding** (`--lazy` / `LANG_LINK_FLAG_LAZY_BIND`, x86-64 and
  AArch64 dynamic/shared output): omits `DT_BIND_NOW`, `DF_BIND_NOW` and
  `DF_1_NOW`, reserves `.got.plt[0..2]` for the loader, and emits resolver
  stubs.  x86-64 uses the standard PLT0 plus `push reloc_index; jmp PLT0`
  entries with `.got.plt` slots initialized to `stub+6`; AArch64 uses the
  32-byte PLT0 (`stp x16,x30; adrp/ldr x17/ldr x16; br x17`) and 16-byte
  `adrp x16; ldr x17; add x16; br x17` stubs with slots initialized to PLT0
  so the resolver receives the slot address in x16.  Default output remains
  eager `BIND_NOW`.
- **Symbol versioning**: shared/dynamic output emits `.gnu.version`
  (`SHT_GNU_VERSYM`, `DT_VERSYM`), `.gnu.version_d` (`SHT_GNU_VERDEF`,
  `DT_VERDEF`, `DT_VERDEFNUM`) with the base version (`VER_FLG_BASE`) plus
  all merged named version definitions and parent chains, and
  `.gnu.version_r` (`SHT_GNU_VERNEED`, `DT_VERNEED`, `DT_VERNEEDNUM`)
  combining merged input version needs, named undefined `name@VERSION`
  bindings, and weak (`VER_FLG_WEAK`) entries for unversioned `DT_NEEDED`
  dependencies.  Shared-object `.so` inputs are parsed for both `DT_SONAME`
  and `DT_VERDEF`/`DT_VERDEFNUM` so undefined `name@VERSION` references bind
  deterministically to the matching `DT_NEEDED` library.  Versioned `ET_REL`
  inputs (carrying `.gnu.version`, `.gnu.version_d`, `.gnu.version_r`,
  `name@VER`, or `name@@VER`) are accepted across relocatable, static,
  shared, and dynamic links: multiple `.gnu.version_d`/`.gnu.version_r`
  tables are merged deterministically with remapped `.gnu.version` indices
  and dedicated string tables (`.gnu.version_d.str`/`.gnu.version_r.str` in
  relocatable output, `.dynstr` in shared/dynamic output); `name@@VER`
  defines the default version (resolving unversioned `name` and explicit
  `name@VER` references in static links, and exported as `name` without
  `VERSYM_HIDDEN` in `.dynsym`); `name@VER` defines a non-default hidden
  version (`VERSYM_HIDDEN` in `.gnu.version`).  Malformed `@` suffixes and
  corrupt version tables fail with `LANG_LINK_ERR_BAD_ELF`; undefined
  versioned symbols without any `DT_NEEDED` library fail with
  `LANG_LINK_ERR_UNSUPPORTED`.
- **GNU hash**: dynamic/shared output emits a valid `.gnu.hash` section
  (`SHT_GNU_HASH`, 64-bit bloom filter, one bucket preserving the existing
  `.dynsym` order, chain end-of-bucket LSB markers) and `DT_GNU_HASH` in
  addition to the SysV `.hash`/`DT_HASH` tables.
- **TLS**: `.tdata`/`.tbss` inputs are merged into a unified TLS image with
  deterministic alignment; executables, PIE, shared libraries, and dynamic
  executables emit `.tdata`/`.tbss` sections and a `PT_TLS` program header
  (`.tdata` bytes in the writable segment, `.tbss` NOBITS, `p_memsz` aligned
  to the TLS alignment) and preserve `STT_TLS` symbols with TLS-block
  offsets.  Supported TLS models for both x86-64 and AArch64:
  - **Local-exec (LE)**: x86-64 `R_X86_64_TPOFF64`/`TPOFF32`; AArch64
    `R_AARCH64_TLSLE_ADD_TPREL_HI12`/`LO12`/`LO12_NC`,
    `TLSLE_LDST{8,16,32,64,128}_TPREL_LO12(_NC)`, and
    `TLSLE_MOVW_TPREL_G0..G2(_NC)`.
  - **Initial-exec (IE)**: x86-64 `R_X86_64_GOTTPOFF`; AArch64
    `R_AARCH64_TLSIE_ADR_GOTTPREL_PAGE21`,
    `TLSIE_LD64_GOTTPREL_LO12_NC`, `TLSIE_LD_GOTTPREL_PREL19`.  Static/PIE
    links write static TP offsets into the GOT slot; shared/dynamic links
    emit `R_X86_64_TPOFF64`/`R_AARCH64_TLS_TPREL` in `.rela.dyn` (setting
    `DF_STATIC_TLS` in `DT_FLAGS` for shared libraries).
  - **General-dynamic (GD)**: x86-64 `R_X86_64_TLSGD` (plus direct
    `DTPMOD64`/`DTPOFF64`); AArch64 `R_AARCH64_TLSGD_ADR_PREL21`,
    `TLSGD_ADR_PAGE21`, `TLSGD_ADD_LO12_NC`.  Allocates a 16-byte GOT pair
    (`[1, dtpoff]` for static/PIE; `DTPMOD` + `DTPOFF`/`DTPREL` dynamic
    relocations in `.rela.dyn` for shared/dynamic output).
  - **Local-dynamic (LD)**: x86-64 `R_X86_64_TLSLD`, `DTPOFF32`/`DTPOFF64`;
    AArch64 `R_AARCH64_TLSLD_ADR_PREL21`/`ADR_PAGE21`/`ADD_LO12_NC`/
    `LD_PREL19`, `TLSLD_ADD_DTPREL_HI12`/`LO12`/`LO12_NC`, and
    `TLSLD_LDST{8,16,32,64,128}_DTPREL_LO12(_NC)`.  Shares one module-wide
    16-byte GOT pair (`[1, 0]` for static/PIE; `DTPMOD` with symbol 0 in
    `.rela.dyn` for shared/dynamic output).
  - **TLS descriptors (TLSDESC)**: x86-64 `R_X86_64_GOTPC32_TLSDESC` /
    `TLSDESC_CALL`; AArch64 `R_AARCH64_TLSDESC_LD_PREL19`/`ADR_PREL21`/
    `ADR_PAGE21`/`LD64_LO12`/`ADD_LO12` and relaxation markers
    `TLSDESC_LDR`/`ADD`/`CALL`.  Allocates a 16-byte GOT pair and emits
    `R_X86_64_TLSDESC`/`R_AARCH64_TLSDESC` in `.rela.dyn` for
    shared/dynamic output.
  Impossible combinations (such as local-exec `TPOFF32`/`TLSLE_*` inside a
  shared library, or `TLSDESC` in a static executable without a dynamic
  loader) fail with a structured `LANG_LINK_ERR_UNSUPPORTED` diagnostic.
- **Interposition** (`--interpose` / `LANG_LINK_FLAG_INTERPOSE`): shared
  output routes calls to defined default-visibility functions through PLT
  stubs backed by `JUMP_SLOT` relocations (instead of direct/`RELATIVE`
  binding), so a preloaded or earlier-loaded definition can interpose them.
  Default shared output keeps local direct binding for internal calls.
  Hidden/protected symbols are never interposed.
- **Section GC** (`--gc-sections` / `LANG_LINK_FLAG_GC_SECTIONS`): for
  executable output, allocated `.text`/`.rodata`/`.data` input sections are
  marked reachable from the entry symbol (including generated startup calling
  `main`) through relocation symbol targets, then compacted in deterministic
  input order.  Relocations in dead sections are dropped and dead local/global
  symbols are omitted from the output symbol table.  GC operates at input
  section granularity, so functions must live in separate `.text.*` sections
  to be collected individually.  `.bss` sections are always retained so
  common/local-common allocation stays stable, and relocations targeting
  `.bss`/`.tbss` are preserved for relocatable output (executable output still
  rejects them because those sections have no file-backed bytes to patch).
  Relocatable output GC roots every defined global symbol and collects
  unreferenced local-only sections (`.bss` stays retained, with `.rela.bss`
  emitted).
- **Section ICF** (`--icf` / `LANG_LINK_FLAG_ICF`, combined by `--min-size`):
  for executable output, live allocated `.text*` sections (functions) and
  `.rodata*` sections (constants) are compared by `size_pass_run()` over an
  adapter model of the linker's sections and relocations.  The pass computes
  the exact deterministic fixed point over bytes, relocation layout and
  relocation targets, so identical recursive clones and wrapper/callee chains
  fold; the linker then re-verifies each candidate pair against full ELF
  relocation semantics (sorted offset/type/target/addend records and bytes
  outside relocation fields) before applying it.  Folded duplicates share the
  representative section's address with zero layout footprint; symbols
  defined in folded sections (locals and globals) are rewritten to the
  representative address as aliases, relocations in folded duplicates are
  dropped, and the representative inherits the maximum alignment of its
  members.  `.bss`, absolute, undefined, GOT-slot and FORCE_PLT PLT-stub
  targets are pinned by deterministic keys, so sections that reference
  different ones never fold.  Writable `.data` sections are never folded.
  Relocatable output supports `--gc-sections` and `--icf` too: all defined
global symbols are GC roots (so unreferenced local sections are collected),
and duplicate live sections fold onto one representative.  Sections containing
  `R_X86_64_PC64` or unknown relocation types are excluded from folding;
  size_pass validation failures other than allocation failure make ICF a
  no-op for that link.  AArch64 folds the supported AArch64 relocation set
  (ABS/PREL, ADRP/ADD/LDST low-12, MOVW groups, branches and
  `ADR_GOT_PAGE`/`LD64_GOT_LO12_NC`/`GOT_LD_PREL19`) with exact relocation
  type/target/addend verification; because AArch64 relocations patch only
  selected instruction bits, verification conservatively requires the full
  relocation bytes to match, so only byte-identical sections fold.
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
  identical results.  Shared output is a deterministic ET_DYN shared object
  (see Shared objects below).
- **Determinism**: output is a pure function of input bytes and options: no
  timestamps, build IDs, paths, PIDs, or randomized ordering.  Identical
  inputs/options produce byte-identical files.

## Shared objects (`lang link --shared`)

`LANG_LINK_OUTPUT_SHARED` / `lang link --shared` (and `elf_link_shared()`)
emits a deterministic Linux ELF64 `ET_DYN` shared library (`EM_X86_64`, or
`EM_AARCH64` for AArch64 input objects) from the same ET_REL/archive inputs
as executable linking:

- **Layout**: base virtual address 0 (`base_vaddr` must be 0), `e_entry` 0,
  no entry symbol required, and four program headers: an R+X `PT_LOAD`
  (headers, `.text`, `.plt`, `.rodata`, dynamic read-only tables), a
  separate R+W `PT_LOAD` (`.data`, `.got`, `.got.plt`, `.dynamic`, `.bss`),
  `PT_DYNAMIC`, and a non-executable `PT_GNU_STACK`.  There is no
  `PT_INTERP`, no RWX segment, and no generated startup code.
- **Allocated sections**: `.text`, `.plt`, `.rodata`, `.dynsym`, `.dynstr`,
  `.hash` (SysV ELF hash), `.rela.dyn`, `.rela.plt`, `.data`, `.got`,
  `.got.plt`, `.dynamic` and `.bss` are always emitted with section headers;
  `LANG_LINK_OPT_SYMBOL_TABLE` adds `.symtab`/`.strtab` and
  `LANG_LINK_OPT_DEBUG_LINE` adds `.debug_line`.  Dynamic tables have
  consistent links (`sh_link`/`sh_info`/`sh_entsize`).
- **Dynamic symbols**: every defined global/weak symbol from inputs with
  default or protected visibility is exported in `.dynsym` (with its final
  section index, link-time virtual address and size).  Hidden/internal
  symbols stay local.  Referenced undefined global/weak symbols become
  undefined `.dynsym` entries, so unresolved references can be satisfied by
  the loader (or by `DT_NEEDED` dependencies) rather than failing the link.
- **Dynamic section**: deterministic `DT_HASH`, `DT_STRTAB`, `DT_SYMTAB`,
  `DT_STRSZ`, `DT_SYMENT`, `DT_BIND_NOW`/`DT_FLAGS` (`DF_BIND_NOW`)/
  `DT_FLAGS_1` (`DF_1_NOW`), `DT_RELA`/`DT_RELASZ`/`DT_RELAENT`/
  `DT_RELACOUNT` when needed, `DT_PLTGOT`/`DT_PLTRELSZ`/`DT_PLTREL`
  (`DT_RELA`)/`DT_JMPREL` when `JUMP_SLOT` entries exist, `DT_NEEDED` for
  shared-object inputs, and a terminating `DT_NULL`.  Eager binding avoids
  lazy-binding resolver requirements.
- **Relocations**: the shared prepass accepts the PIC relocation subset:
  - `R_X86_64_GOTPCREL`, `R_X86_64_GOTPCRELX` and
    `R_X86_64_REX_GOTPCRELX` allocate writable `.got` slots.  Slots for
    defined section symbols get an `R_X86_64_RELATIVE` entry with the
    link-time target address as addend; undefined targets get
    `R_X86_64_GLOB_DAT` against the dynamic symbol; absolute symbols are
    written directly.
  - `R_X86_64_PLT32` resolves directly for defined section symbols unless
    `LANG_LINK_FLAG_FORCE_PLT` is set; undefined targets allocate a 16-byte
    `.plt` stub (`ff 25 disp32` + NOP padding) and a `.got.plt` slot with an
    `R_X86_64_JUMP_SLOT` entry in `.rela.plt`.  Forced PLT entries for
    defined symbols use an `R_X86_64_RELATIVE` relocation on their
    `.got.plt` slot in `.rela.dyn` (no `JUMP_SLOT`).
  - `R_X86_64_64` in writable `.data` targeting a defined section symbol
    records `R_X86_64_RELATIVE` with `S + A`; targeting an undefined symbol
    records a dynamic `R_X86_64_64` relocation in `.rela.dyn`; targeting an
    absolute symbol is written directly.  Absolute 64-bit relocations in
    read-only sections are rejected (no text relocations).
  - `R_X86_64_PC32`, `R_X86_64_PLT32` and `R_X86_64_PC64` against defined
    section symbols are resolved at link time (load-bias invariant);
    `R_X86_64_PC32`/`PC64` against absolute or undefined symbols are
    rejected.  `R_X86_64_32`/`R_X86_64_32S` are accepted only for absolute
    symbols; section-relative 32-bit absolutes are rejected as
    non-PIC.
  `.rela.dyn` places `RELATIVE` entries first so `DT_RELACOUNT` is exact;
  `R_X86_64_GLOB_DAT`, `R_X86_64_64` and `JUMP_SLOT` entries follow in
  deterministic input/GOT/PLT order.  Failures report the same structured
  relocation diagnostic as executables.
  - AArch64 objects use the equivalent PIC subset: `ADR_GOT_PAGE`,
    `LD64_GOT_LO12_NC` and `GOT_LD_PREL19` allocate `.got` slots
    (`R_AARCH64_RELATIVE` for defined section targets, `R_AARCH64_GLOB_DAT`
    for undefined targets); `CALL26`/`JUMP26` against undefined symbols
    allocate 16-byte PLT stubs (`adrp x16; ldr x17,[x16,#lo12]; br x17;
    nop`) and `.rela.plt` `R_AARCH64_JUMP_SLOT` entries; `ABS64` in writable
    data targeting a section records `R_AARCH64_RELATIVE` with `S + A`,
    targeting an undefined symbol records `R_AARCH64_ABS64`; ADRP/ADD/LDST
    low-12, `ADR_PREL_LO21`, `PREL*`, `MOVW_PREL*`, `CONDBR19`/`LD_PREL_LO19`/
    `TSTBR14` and branches against defined section symbols are resolved at
    link time.  Absolute MOVW forms and absolute `ADR` forms against
    non-section symbols are rejected for shared output, as are 32/16-bit
    absolute relocations against sections; `GOTREL64/32` are limited to
    fixed-base dynamic executables.
- **Shared object inputs (`.so`)**: with `--shared`, the pipeline
  (`lang link --shared`, `lang_link_objects`) recognizes ET_DYN x86-64 inputs
  (AArch64 `.so` positional inputs are accepted like x86-64 shared objects)
  and parses them from their program headers/`PT_DYNAMIC` segment (no section
  headers required); the lower-level `ElfLinkOptions.needed_libraries` field
  lets `elf_link()`/`elf_link_shared()` callers supply `DT_NEEDED` names
  directly.  Their `DT_SONAME` (or, when absent, the input file basename)
  is emitted as a `DT_NEEDED` entry in `.dynamic`/`.dynstr`, and the input
  is excluded from the ET_REL merge.  Object references to symbols exported
  by that library remain dynamic undefined symbols resolved through
  PLT/GOT/dynamic relocations by the loader.  At least one ET_REL input is
  required; malformed shared inputs (missing `PT_DYNAMIC`, unmapped
  `DT_STRTAB`, truncated headers) fail with object-attributed diagnostics.
  Shared inputs with executable/PIE/relocatable output are rejected with a
  clear `unsupported` diagnostic (no dynamic executable startup/PT_INTERP is
  generated).
- **GC/ICF**: shared output currently ignores `--gc-sections`/`--icf` (all
  allocated input sections are preserved).
- **Determinism**: shared output is a pure function of input bytes/options
  and needed library names: no timestamps, paths, build IDs, or randomized
  ordering; repeated links are byte-identical.

## Dynamic executables (`lang link --dynamic`)

`LANG_LINK_OUTPUT_DYNAMIC` / `lang link --dynamic` / `--dynamic-linker PATH`
(and `elf_link_dynamic()`) emits a deterministic Linux dynamic executable
(`ET_EXEC`, `EM_X86_64` or `EM_AARCH64`) from the same ET_REL/archive
inputs:

- **Layout**: base virtual address defaults to `0x400000` (page-aligned
  override allowed) with two `PT_LOAD` segments (R+X headers/text/`rodata`/
  dynamic read-only tables and a separate R+W data/GOT/`dynamic`/`bss`
  segment), `PT_DYNAMIC`, a non-executable `PT_GNU_STACK`, and a `PT_INTERP`
  program header selecting the dynamic linker.  The interpreter defaults to
  `/lib64/ld-linux-x86-64.so.2` on x86-64 and `/lib/ld-linux-aarch64.so.1`
  on AArch64, and is overridden by `--dynamic-linker PATH` or
  `LinkOptions.dynamic_linker`; an `.interp` section is emitted for the
  interpreter string.  There is no RWX segment.
- **Entry and startup**: entry selection follows the executable rules.
  `--entry SYM` uses that symbol directly.  With AUTO, an input-defined
  `_start` (for example from `--crt /usr/lib/crt1.o` or `crti.o`) is the entry
  point; otherwise a generated `_start` aligns the stack, passes `argc`,
  `argv`, and `envp` to `main`, calls `main`, and then calls libc `exit`
  through a generated PLT slot.  The AArch64 generated startup loads
  `argc`/`argv`/`envp` from the stack, calls `main`, then calls `exit`
  through a PLT stub (32 bytes).  `--crt PATH` (repeatable, `--crt=PATH`)
  adds a CRT object file to the link before positional inputs; CRT objects
  are ordinary ET_REL inputs (their `.text`/`.rodata`/`.data`/`.bss`
  sections participate in the normal merge, and system `crt1.o` works with
  its `_start`/`__libc_start_main` GOT references).  `.init`/`.fini`/
  `.init_array` sections are not merged.
- **Dynamic tables**: `.dynsym`/`.dynstr`/`.hash` (SysV ELF hash),
  `.rela.dyn`, `.rela.plt`, `.plt`, `.got`, `.got.plt`, `.dynamic`; the
  dynamic section contains `DT_HASH`, `DT_STRTAB`, `DT_SYMTAB`, `DT_STRSZ`,
  `DT_SYMENT`, `DT_NEEDED` entries, optional `DT_SONAME` (14),
  `DT_RPATH` (15) / `DT_RUNPATH` (29) metadata, `DT_RELA`/`DT_RELASZ`/
  `DT_RELAENT`/
  `DT_RELACOUNT` when needed, `DT_PLTGOT`/`DT_PLTRELSZ`/`DT_PLTREL`/
  `DT_JMPREL` when `JUMP_SLOT` entries exist, and eager-binding
  `DT_BIND_NOW`/`DT_FLAGS(DF_BIND_NOW)`/`DT_FLAGS_1(DF_1_NOW)` plus
  `DT_NULL`.  Defined globals are exported in `.dynsym`; referenced
  undefined globals (for example `puts`, `printf`, `exit`,
  `__libc_start_main`) become undefined dynamic symbols resolved by the
  loader.
- **Emitted metadata** (`--soname NAME`, `--rpath DIRS`, `--runpath DIRS`,
  `--enable-new-dtags` / `--disable-new-dtags`; library fields
  `LangLinkOptions.soname` / `.rpath` / `.runpath` and
  `ElfLinkOptions.soname` / `.rpath` / `.runpath`): `--soname` emits
  `DT_SONAME` with that string, which consumers record as the `DT_NEEDED`
  name when they link against the `.so`.  `--rpath DIRS` emits
  `DT_RUNPATH` by default (matching modern `--enable-new-dtags`); adding
  `--disable-new-dtags` selects the legacy `DT_RPATH`.  `--runpath DIRS`
  always selects `DT_RUNPATH`.  The strings are appended to `.dynstr` and
  the tags are emitted after `DT_NEEDED`.  They are accepted only for
  `--shared`/`--dynamic` output, empty values are rejected, and `rpath` +
  `runpath` together are rejected (exit code 2 from the CLI, structured
  `LANG_LINK_ERR_INVALID` diagnostics from the library).
- **Libraries**: `--needed LIB` (repeatable) or `LinkOptions.needed_libraries`
  adds explicit `DT_NEEDED` names; `.so` positional inputs are accepted for
  dynamic output and add their `DT_SONAME` (or input basename) as
  `DT_NEEDED` entries while being removed from the ET_REL merge.  With the
  CLI, `--dynamic` defaults to `DT_NEEDED libc.so.6` unless `--needed` is
  given or a `.so` positional input is present; `--needed` values precede
  `.so`-derived names, and duplicate dependency names (repeated `--needed`
  entries or a `.so` whose SONAME matches an explicit name) collapse to one
  `DT_NEEDED` entry in first-seen order.  A custom `.so` stub can therefore satisfy all
  undefined symbols without pulling in system libc (for example with
  `LD_LIBRARY_PATH` at runtime).
- **Relocations/PLT/GOT**: `GOTPCREL`-family relocations allocate writable
  `.got` slots (defined section targets get `R_X86_64_RELATIVE`, undefined
  targets get `R_X86_64_GLOB_DAT`); undefined `PLT32` calls allocate a
  16-byte `.plt` stub and `.got.plt` `R_X86_64_JUMP_SLOT` entry in
  `.rela.plt`; `R_X86_64_64` in writable data targeting a defined section is
  resolved statically (ET_EXEC fixed base, no dynamic relocation), targeting
  an undefined symbol gets a dynamic `R_X86_64_64` entry; PC-relative
  relocations against defined section symbols are resolved at link time;
  `R_X86_64_32`/`32S` are accepted for absolute symbols and, in dynamic
  ET_EXEC mode, for defined section symbols too.  `--force-plt` routes
  defined global function calls through PLT stubs as in shared output.
  AArch64 dynamic executables use the same AArch64 PIC subset as AArch64
  shared objects, with dynamic `R_AARCH64_GLOB_DAT`/`R_AARCH64_ABS64`/
  `R_AARCH64_RELATIVE` in `.rela.dyn` and `R_AARCH64_JUMP_SLOT` in
  `.rela.plt`; the fixed base allows defined section `ABS32/ABS16` and
  absolute MOVW forms while undefined external references still go through
  dynamic symbols/PLT/GOT.  Failures use the same structured relocation
  diagnostics as other modes.
- **GC/ICF**: dynamic output currently ignores `--gc-sections`/`--icf`
  (all allocated input sections are preserved), like shared output.
- **Determinism**: output is a pure function of input bytes, options,
  dynamic linker path and needed-library names/order; repeated links are
  byte-identical.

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
are weak on GCC/Clang.  `elf_exec.c` now calls `size_pass_run()` for ICF, so
targets that compile `elf_exec.c` must also compile
`src/backend/size_pass.c` (the Makefile `src/backend/*.c` wildcard, the unit
and build-driver targets, and both linker test harnesses do).  In a binary that links `elf_exec.c` (the main `lang`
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
as output.  Set `LANG_LINK_OUTPUT_SHARED` (or call `elf_link_shared()` for
the lower-level API) for a shared object; `.so` inputs are accepted in that
mode and become `DT_NEEDED` dependencies automatically.  Set
`LANG_LINK_OUTPUT_DYNAMIC` with `opts.dynamic_linker` and
`opts.needed_libraries` (or call `elf_link_dynamic()`) for a dynamic
executable.  Diagnostics can be routed to JSON by installing
`on_diagnostic` and calling `lang_link_render_diagnostic(..., 1)`.

## Tests

`tests/build/test_link_pipeline.py` compiles `tests/build/link_pipeline_harness.c`
with the project's strict warnings-as-errors flags plus
`src/build/link_pipeline.c`, `src/backend/elf_exec.c` and
`src/backend/size_pass.c`, and checks:

- harness selftest (option defaults, error names, atomic writer failure and
  metadata handling);
- handcrafted multi-object ELF64 ET_REL links with PC32/PLT32 relocations,
  determinism, forced PLT stub growth, and actual execution/output/exit code;
- GOTPCREL, GOTPCRELX, and REX_GOTPCRELX resolution into read-only GOT slots;
- merged relocatable output, deterministic rebuilds, relocation preservation,
  `.bss` relocation GC/relocatable handling, versioned ET_REL metadata and
  relocations, TLS `.tdata`/`.tbss`/`PT_TLS` and local-exec relocations for
  x86-64 and AArch64 (in `test_linker_gaps.py`), and round-trip executable
  execution;
- file API output modes and atomic replacement/preservation on failures;
- structured diagnostics for undefined symbols, duplicates, missing entry
  points, malformed ELF headers, wrong type/machine, `.bss` relocation
  targets, unsupported relocation types, relocation overflows (including
  type/section/offset/symbol), and missing input files;
- Unix archive inputs: on-demand iterative member extraction, unused-member
  and duplicate-member suppression, GNU long-name and BSD extended-name
  parsing, malformed/thin archive diagnostics;
- `--gc-sections` section GC: dead text/rodata/data removal, symbol table
  filtering, deterministic output, and GOT/data retention for reachable code;
- `--icf` / `--min-size` folding: identical function section folding with
  alias symbols and execution parity, GC+ICF dead removal, fixed-point
  wrapper/callee folding, conservative non-folding of distinct targets,
  rodata merging with writable data preserved, determinism, and the
  `lang link --icf` / `--min-size` CLI flags and help text;
- emitting a `.lore` object with the existing direct backend harness, then
  linking it (directly, through files, and through a relocatable round-trip)
  and executing it;
- `lang link --shared` output shape, determinism, help/flag validation and
  shared diagnostics.

Run:

```sh
python3 tests/build/test_link_pipeline.py
python3 tests/build/test_shared_link.py
python3 tests/build/test_dynamic_link.py
python3 tests/build/test_linker_gaps.py
python3 tests/build/test_riscv64_link.py
```

`tests/build/test_riscv64_link.py` compiles the strict linker harness and checks
RISC-V ET_EXEC/PIE/shared/relocatable linking: HI20/LO12, PCREL_HI20/
PCREL_LO12_I/S, BRANCH, JAL, CALL/CALL_PLT (+forced PLT), GOT_HI20, 32/64,
ADD32/SUB32, RELAX/ALIGN no-ops, TLS Variant I LE/IE/GD (multi-object
`.tdata`/`.tbss` merge, `PT_TLS`, relocatable TLS round-trip, shared
`DTPMOD64`/`DTPREL64`/`TPREL64`/`STATIC_TLS`, fail-closed TLSDESC/shared LE),
deterministic bytes, shared dynamic RELATIVE/R_RISCV_64/JUMP_SLOT tables,
`--lazy` and unsupported-reloc/overflow/unpaired-LO12/machine-mismatch
failures, direct `--backend=riscv64` object linking including a linked
aggregate/f64/Box/view program, `lang build --target=riscv64...`, and LLVM
pipeline RISC-V object/assembly target selection.  Static executables/PIE
(including TLS and the linked aggregate/f64 program) run on the independent
RV64I+RV64D ELF emulator from `tests/backend/test_riscv64_direct.py` and on
`qemu-riscv64-static` when available.  `tests/runtime/test_shared_runtime.py`
additionally links direct RISC-V objects with `src/runtime/librt_riscv64.S`
through the built-in linker and runs the resulting shared-runtime
executables under QEMU (`tests/runtime/test_librt_riscv64.py` checks the
runtime's 220-symbol parity and syscall helpers directly).

`tests/build/test_shared_link.py` compiles `tests/build/shared_link_harness.c`
with `link_pipeline.c`, `elf_exec.c` and `size_pass.c` and additionally checks
shared-object internals and runtime behavior: `.dynsym`/`.dynstr`/`.hash`
consistency (including ELF hash lookup), `.dynamic` tags and targets,
`.rela.dyn`/`.rela.plt` relocation types/target symbols, deterministic bytes,
`readelf -h/-l/-S/-d/-r/-s` parsing when available, `.so` input `DT_NEEDED`
handling, optional `.symtab` emission, and `dlopen`/`ctypes` smoke tests for
exported functions/data, `RELATIVE` pointers, `GLOB_DAT`, `JUMP_SLOT`/PLT,
dynamic `R_X86_64_64` and forced PLT.

`tests/build/test_dynamic_link.py` compiles
`tests/build/dynamic_link_harness.c` (and the shared harness to build a
stub `.so`) and checks `--dynamic`/`--dynamic-linker`/`--needed`/`--crt`
CLI and API output: `ET_EXEC` + `PT_INTERP`/`PT_DYNAMIC`/two `PT_LOAD`
invariants, `DT_NEEDED`, `.dynsym` undefined `puts`, `.rela.plt`
`JUMP_SLOT` for `puts`/`exit`, `BIND_NOW` tags, determinism across
`elf_link_dynamic`/pipeline/CLI, execution of a handcrafted object against
system libc (including piped stdout and exit status), a C program compiled
with the system compiler when available, a `--crt` object supplying
`_start` (plus system `crt1.o` when present), a custom `.so` stub used as a
`DT_NEEDED` dependency without libc, `readelf -h/-l/-S/-d/-r/-s` diagnostics
when `readelf` is present, and CLI validation/diagnostic errors.

## AArch64 support

When all inputs are `EM_AARCH64` ET_REL objects (for example objects from
`direct_arm64_emit_object`), the built-in linker merges `.text`/`.rodata`/
`.data`/`.bss`, resolves symbols and emits `EM_AARCH64` executables/PIE or
merged relocatables.  Relocations implemented for executable/PIE output:

- `R_AARCH64_ABS64/32/16`, `PREL64/32/16`, `GOTREL64/32`;
- `R_AARCH64_ADR_PREL_PG_HI21(_NC)`, `ADR_PREL_LO21`, `ADD_ABS_LO12_NC`,
  `LDST8/16/32/64/128_ABS_LO12_NC`;
- `R_AARCH64_MOVW_UABS_G0..G3` (and NC forms), `MOVW_SABS_G0..G2`,
  `MOVW_PREL_G0..G3` (and NC forms);
- `R_AARCH64_LD_PREL_LO19`, `TSTBR14`, `CONDBR19`, `JUMP26`, `CALL26`;
- `R_AARCH64_ADR_GOT_PAGE`, `LD64_GOT_LO12_NC`, `GOT_LD_PREL19` (GOT slots
  in read-only `.rodata` for ET_EXEC and writable `.data` with
  `R_AARCH64_RELATIVE` entries for static PIE);
- `--force-plt` builds 16-byte AArch64 PLT stubs for defined `CALL26`/
  `JUMP26` targets.

`R_AARCH64_LD64_GOTPAGE_LO15` is implemented for static/shared GOT page-relative
addressing; other unlisted GOTOFF/relaxation relocation forms are not
implemented and unsupported types fail with a structured diagnostic.  AArch64
supports static ET_EXEC, static PIE ET_DYN, `--shared` ET_DYN shared objects,
`--dynamic` ET_EXEC and dynamic PIE executables (with
`/lib/ld-linux-aarch64.so.1` default `PT_INTERP` and libc symbol resolution),
merged relocatable output, `.so` positional inputs, `--lazy` PLT binding,
TLS (LE/IE/GD/LD/TLSDESC), symbol versioning, `--gc-sections` and `--icf`
(relocation-aware folding via size_pass, see above).

## RISC-V 64 support

When all inputs are `EM_RISCV` ET_REL objects/archive members and/or clang/
`--backend=riscv64` objects, `lang link --target=riscv64` (or
`--target=riscv64-linux-gnu`, setting `LANG_LINK_MACHINE_RISCV64`) emits
deterministic W^X `ET_EXEC`, static PIE `ET_DYN`, shared `ET_DYN`, dynamic
`ET_EXEC`/dynamic PIE, or merged relocatable `ET_REL` output.  Input machine
homogeneity is checked strictly: mixing x86-64/AArch64/RISC-V objects or
targeting the wrong architecture fails with a structured `unsupported`
diagnostic, and unsupported relocation types are never guessed.

Supported relocations (little-endian ELF64 `RELA` inputs only; `SHT_REL` is
rejected for RISC-V) include:

- absolute data/debug: `R_RISCV_32`, `R_RISCV_64`;
- PC-relative branches/calls: `R_RISCV_BRANCH` (12-bit B-type),
  `R_RISCV_JAL` (20-bit J-type), `R_RISCV_CALL`/`CALL_PLT` (AUIPC+JALR pair),
  `R_RISCV_32_PCREL`, `R_RISCV_PLT32`;
- local/PC-relative data addressing: `R_RISCV_PCREL_HI20` with paired
  `R_RISCV_PCREL_LO12_I`/`LO12_S` (the LO12 resolves the AUIPC/GOT_HI20 at
  its referenced local label), and absolute `R_RISCV_HI20` with
  `LO12_I`/`LO12_S`;
- PIC/GOT: `R_RISCV_GOT_HI20` (GOT slot in `.rodata` for static ET_EXEC,
  writable `.data` + `R_RISCV_RELATIVE` for PIE, `.got` for shared/dynamic);
- arithmetic/relaxation markers: `R_RISCV_ADD8/16/32/64`,
  `R_RISCV_SUB8/16/32/64`; `R_RISCV_RELAX` and `R_RISCV_ALIGN` are accepted
  as no-ops (no linker relaxation/alignment compaction is performed);
- `R_RISCV_NONE`.

Static PIE/`--pie` uses `R_RISCV_RELATIVE` entries in `.rela.dyn` and a
fixed-length RV64I self-relocating `_start` that computes the load bias,
applies relative relocations, optionally calls `__lang_rt_init`/global
initialization, calls the entry function, and exits with `exit_group`.  Shared
and dynamic output emits RISC-V dynamic tables and:
- `R_RISCV_RELATIVE` for local section data/GOT slots,
- `R_RISCV_64` for dynamic absolute/GOT references to external symbols,
- `R_RISCV_JUMP_SLOT` in `.rela.plt` with 16-byte
  `auipc t3; ld t3; jalr t1,t3; nop` PLT stubs for `CALL_PLT` calls,
and defaults to eager `BIND_NOW` binding.  `--lazy` is rejected for RISC-V
(explicit fail-closed diagnostic); `--interpose`/`--force-plt` work through
the same PLT/GOT machinery.  RISC-V uses TLS Variant I like AArch64 (`tp`
points to the start of the TLS block, so `TPREL = S + A`, no negative memsz
bias) and supports:
- local-exec (TLSLE) `R_RISCV_TPREL_HI20`, `TPREL_LO12_I`, `TPREL_LO12_S`,
  `TPREL_ADD`, and the `TPREL_I`/`TPREL_S` 12-bit forms in static ET_EXEC,
  static PIE, and dynamic executables with a defined thread-local target;
- initial-exec `R_RISCV_TLS_GOT_HI20` with paired `PCREL_LO12_I/S` (8-byte
  GOT slot holding the static TP offset; `R_RISCV_TLS_TPREL64` in `.rela.dyn`
  and `DF_STATIC_TLS` for shared output);
- general-dynamic/local-dynamic `R_RISCV_TLS_GD_HI20` with paired
  `PCREL_LO12_I/S` (16-byte GOT pair `[1, dtpoff]` in static/PIE, or
  `R_RISCV_TLS_DTPMOD64` + `R_RISCV_TLS_DTPREL64` in `.rela.dyn` for
  shared/dynamic output; RISC-V has no separate `TLSLD` relocation, local
  dynamic uses `TLS_GD_HI20` on the local symbol);
- `.tdata`/`.tbss` merge and `PT_TLS` emission for all RISC-V output kinds.
`R_RISCV_TLSDESC_*`/`R_RISCV_TLSDESC` fail closed with an explicit
`RISC-V TLSDESC TLS model is not supported` diagnostic (no instruction
relaxation or descriptor resolver is implemented), as do local-exec
relocations in `--shared`, compressed-instruction (`RVC_*`), GP-relative,
ULEB128, `IRELATIVE`, and unknown types.  Missing `PCREL_LO12` pairs, malformed
instruction encodings for patched fields, `R_RISCV_32`/branch/jal/call/pcrel
range overflows, and absolute relocations against sections in PIE/shared
output fail with structured `LANG_LINK_ERR_RELOC`/`LANG_LINK_ERR_UNSUPPORTED`
diagnostics naming the type, section, offset, symbol and addend.  Merged
relocatable output preserves RISC-V relocation sections (including TLS and
`RELAX`/`ALIGN`) and round-trips through a later link.

Non-alloc debug/unwind merging accepts RISC-V `R_RISCV_64`, `R_RISCV_32`, and
`R_RISCV_32_PCREL` (deferred section-relative fixup), and `.eh_frame_hdr`
synthesis uses the linked final addresses. Direct `--backend=riscv64` objects
emit `.debug_line`/`.debug_info`/`.debug_abbrev`/`.debug_str`/`.eh_frame`
with `.rela.debug_*`/`.rela.eh_frame` section-symbol `R_RISCV_64`/`R_RISCV_32`
relocations; linking merges and relocates them, `--relocatable` preserves
them for a later link, and unsupported debug relocation types fail closed.  RISC-V dynamic/shared output has
not been executed under a RISC-V dynamic loader in this environment; its
tables/relocations are checked structurally and via `readelf`/`llvm-readelf`,
while static ET_EXEC/PIE (including TLSLE/TLSIE/TLSGD with a local
`__tls_get_addr`) and relocatable round-trips are executed by the independent
Python RV64I emulator (and by `qemu-riscv64-static` when installed).

## Static PIE

`lang link --pie` (and `lang build --emit=pie` for direct, fast, and arm64 sources)
emits a deterministic `ET_DYN` static PIE based at virtual address 0:

- load segments are position-independent and a generated `_start` recovers the
  load bias with RIP-relative addressing, walks the in-image `PT_DYNAMIC`
  table, and applies `R_X86_64_RELATIVE` relocations before calling `main`;
- absolute pointer relocations that are not representable as RELATIVE/PIC are
  rejected with a structured diagnostic; PC-relative calls and GOT slots are
  rewritten for position independence;
- output remains freestanding (no `PT_INTERP`, CRT/libc or dynamic symbol
  lookup), deterministic and atomic-installed.
- AArch64 static PIE is supported with the same layout rules: `_start`
  computes the page-aligned load bias from its PC, applies every
  `R_AARCH64_RELATIVE` entry in `.rela.dyn` (ABS64 data pointers and
  GOT/PLT slots patched at runtime) and calls the entry function; ADRP/ADD
  and LDST low-12 relocations are load-bias invariant, while absolute MOVW
  and 32-bit section-relative absolutes are rejected as non-PIC.  AArch64
  forced PLT stubs are 16-byte `adrp x16; ldr x17,[x16,#lo]; br x17; nop`
  sequences through a GOT slot.

## Limitations

- **Freestanding vs dynamic**: default executables and `--pie`/`--emit=pie`
  remain freestanding (no `PT_INTERP`, CRT or libc); `--emit=pie` emits a
  self-relocating static PIE (`ET_DYN` with `PT_DYNAMIC` and
  `R_X86_64_RELATIVE`/`R_AARCH64_RELATIVE` entries) at base 0.  `--dynamic` /
  `--dynamic-linker` / `--crt` emit a dynamic `ET_EXEC` (or dynamic PIE
  `ET_DYN` with `DF_1_PIE`) executable with `PT_INTERP`, `DT_NEEDED`,
  `PT_DYNAMIC`, PLT/GOT and CRT object inputs.  Shared/dynamic outputs
  default to eager `BIND_NOW` binding (`--lazy` selects lazy PLT resolution
  on both x86-64 and AArch64), emit optional `DT_SONAME`/`DT_RPATH`/
  `DT_RUNPATH`, GNU hash, `PT_TLS` and dynamic TLS relocations, and full
  symbol-version metadata (`.gnu.version`, merged `.gnu.version_d`/
  `.gnu.version_r`, named `@`/`@@` bindings, and versioned `.so` inputs),
  but do not emit `DT_INIT_ARRAY`/CTORS.  `.so` positional inputs are
  accepted for `--shared`/`--dynamic` output on both x86-64 and AArch64, and
  `.init`/`.fini` CRT sections are ignored (CRT objects work through their
  `.text` code and normal relocations).  `--shared` binds defined symbols
  locally via `RELATIVE` unless `--interpose` routes them through
  `JUMP_SLOT` stubs.
- **Archive/linker-script limits**: ordinary and GNU thin `ar` archives are
  supported for ELF64 ET_REL members, including BSD `#1/<len>` extended
  names in both ordinary and thin archives; 32-bit/big-endian/non-ELF members
  are not supported.  Archive symbol tables are not required because members
  are scanned.  `--start-group`/`--end-group` (and the `-(` / `-)`
  short forms) are accepted and validated (unbalanced delimiters are
  rejected with exit code 2), but the built-in linker already rescans every
  archive to a fixed point, so group delimiters do not change resolution
  order; there is no single-pass positional archive semantics.  Thin archive
  members are read eagerly from disk when the archive is parsed, so a
  missing member fails even if it would not be selected.  Linker scripts
  support the subset listed above: `ENTRY`, no-op `OUTPUT*`/`SEARCH_DIR`/
  `INPUT`/`GROUP`, `MEMORY` (first ORIGIN supplies the base), `INCLUDE`
  (merged relative to the including script), `. = ADDR` base placement,
  `.text ADDR`/`ALIGN(n)`, absolute `sym = ...`/`PROVIDE`, integer-constant
  `ASSERT` arithmetic, and syntactically accepted `.text`/`.rodata`/`.data`/
  `.bss` entries with `*(...)` bodies.  Section bodies are parsed and skipped,
  so there is no wildcard matching/placement semantics.  Explicit VMAs or
  alignment for non-`.text` sections, `AT>`, `OVERLAY`, symbol or
  `.`-relative expressions, and comparison operators are rejected; expression
  arithmetic covers integer/hex constants with `+ - * / % << >> & | ~` and
  parentheses.
- **GC/ICF limits**: `--gc-sections` and `--icf` are section-granular
  (functions in one shared `.text` section stay together; use `.text.*`
  input sections to collect or fold functions individually), retain `.bss`,
  never fold writable data, and affect executable, PIE and relocatable output
(shared/dynamic output still ignores them).  Direct
  x86-64 objects emit one `.text.<sanitized-name>` section per
  function/helper/trap/startup and per-constant `.rodata.<name>` /
  `.data.<name>` sections with `.rela.<section>` relocations and local/global
  symbols, so direct functions and constants collect/fold individually under
  `lang link --gc-sections` / `--icf` / `--min-size` (relocatable direct
  objects round-trip through `--relocatable`; `.bss` remains a single
  retained section and direct object DWARF keeps flat-code-relative
  addresses).  ICF is computed by `src/backend/size_pass.{h,c}` through the
  ELF adapter/verifier in `elf_exec.c`; the size pass's packed layout and
  report are not used as the linker's final ELF layout (the direct `lang
  build --min-size` / `--emit=elf` writer consumes the packed layout and
  `DirectX64SizeStats`), `R_X86_64_PC64`/unknown relocation sections are
  excluded from folding.  Relocatable GC roots every defined global symbol and
collects unreferenced local-only sections; relocatable ICF folds duplicate
live sections onto one representative and is deterministic.
- **x86-64/AArch64/RISC-V 64 little-endian ET_REL inputs only**: the machine
  type must be EM_X86_64, EM_AARCH64, or EM_RISCV and homogeneous across a
  link (mixing them is rejected with a diagnostic).  32-bit objects,
  big-endian files, and non-ET_REL inputs are rejected.  AArch64 supports
  static ET_EXEC, static PIE ET_DYN, `--shared`, `--dynamic`, merged
  relocatable output, archives, GC and ICF; AArch64 `.so` positional inputs
  are accepted for `--shared`/`--dynamic` output (x86-64 retains
  CRT/archive/GC/ICF behavior).  RISC-V 64 supports static ET_EXEC, static
  PIE, `--shared`, `--dynamic`/`--dynamic-pie`, merged relocatable output,
  archives, GC and ICF for the relocation subset above, but not `--lazy`,
  RISC-V TLSDESC, or RISC-V `.so` inputs (`EM_RISCV` `.so` inputs are not
  parsed).  RISC-V TLSLE/TLSIE/TLSGD/LD (Variant I) are supported as
  documented above.
- **RELA and REL inputs**: `SHT_RELA` and `SHT_REL` relocation sections are
  accepted; `SHT_REL` addends are read from the relocation field in the target
  section (including signed 32-bit PC-relative and 64-bit absolute cases).
- **Fixed relocation set and loud rejection**: only the relocation types listed
  above are resolved for executables/shared/dynamic output (plus the TLS and
  dynamic-relocation forms documented in those sections); any other type,
  and any `STT_GNU_IFUNC` symbol, fails with a precise
  `LANG_LINK_ERR_UNSUPPORTED` diagnostic.  Relocatable output preserves
  unknown relocation types unchanged for a later link.
- **`.bss` relocations**: relocatable output preserves relocations targeting
  `.bss` (`.rela.bss`); executable/shared/dynamic output rejects them because
  the section has no file-backed bytes to patch.  Direct per-symbol `.bss.*`
  sections are still merged into the single output `.bss` section/group.
- **TLS scope**: local-exec, initial-exec, general-dynamic, local-dynamic,
  and TLSDESC TLS models (x86-64 and AArch64; LE/IE/GD/LD for RISC-V 64 with
  TLSDESC explicitly unsupported/fail-closed), `.tdata`/`.tbss` merge across
  multiple objects, `PT_TLS` emission, and dynamic TLS relocations (`DTPMOD`,
  `DTPOFF`/`DTPREL`, `TPOFF`/`TPREL`, plus `TLSDESC` on x86-64/AArch64) are
  supported; impossible combinations (such as local-exec relocations in
  `--shared`, or `TLSDESC` in a static executable without instruction
  relaxation) produce structured `LANG_LINK_ERR_UNSUPPORTED` diagnostics.
  x86-64 uses Variant II TLS (`TPOFF = S + A - align_up(tls_memsz,
  tls_align)`), while AArch64 and RISC-V 64 use Variant I offset addressing
  relative to the TLS block base (`TPREL = S + A`).  `tests/build/test_tls_runtime.py`
  validates `readelf`/`llvm-readelf` structure and actual execution: x86-64
  multi-object local-exec static/PIE/relocatable, initial-exec static/shared,
  shared GD/LD/TLSDESC/IE with per-thread isolation, dynamic and dynamic-PIE
  TLSGD, and AArch64 TLSLE/TLSIE static/PIE under QEMU plus shared
  dynamic-relocation tables. `tests/build/test_riscv64_link.py` validates
  RISC-V multi-object TLSLE/TLSIE/TLSGD static/PIE execution on the Python
  RV64I emulator (and qemu-riscv64-static when installed), relocatable TLS
  round-trips, shared `PT_TLS`/`DF_STATIC_TLS`/`DTPMOD64`/`DTPREL64`/`TPREL64`
  readelf tables, and fail-closed TLSDESC/shared-LE/non-TLS/malformed
  diagnostics.  Thread-local storage is not part of the safe-language surface
  (`spec/concurrency.md`); this is an ELF/FFI ABI surface for runtime and
  foreign objects.
- **PLT policy**: for executable output PLT stubs are only generated with
  `LANG_LINK_FLAG_FORCE_PLT`; for shared output undefined `PLT32` calls
  always use PLT stubs with `JUMP_SLOT` entries and `FORCE_PLT` also routes
  defined calls through stubs.  Shared/dynamic output defaults to eager
  `BIND_NOW`; `LANG_LINK_FLAG_LAZY_BIND` (`--lazy`) selects lazy PLT
  resolution on both x86-64 and AArch64.  Executable GOT slots are read-only and local to
  the linked image; shared output uses writable `.got`/`.got.plt` with
  `RELATIVE`/`GLOB_DAT`/`JUMP_SLOT` relocations and non-interposable
  (`-Bsymbolic`-style) bindings for defined symbols unless `--interpose`
  routes them through `JUMP_SLOT` stubs.  Symbol versioning supports
  deterministic merging of multiple `.gnu.version_d`/`.gnu.version_r` tables,
  named `name@VER`/`name@@VER` bindings in static and dynamic links, and
  versioned `.so` inputs.
- **Output layout**: default base `0x400000` (configurable page-aligned or
  via linker script `. = ADDR` / `.text ADDR`) and simple input-order section
  concatenation; no linker relaxation beyond the built-in emitter.  Merged
  debug/unwind sections are non-alloc metadata (not mapped by `PT_LOAD`);
  `.eh_frame_hdr` is emitted for executable/PIE/shared/dynamic/dynamic-PIE
  output when `.eh_frame` is present, and relocatable output preserves those
  sections/relocations unchanged (remapping merged offsets and section
  symbols) while omitting `.eh_frame_hdr`. Relocation diagnostics remain
  section/offset/type/width based.
- **Error detail**: relocation overflow diagnostics report the first failing
  relocation site (type/name, input section, section offset, symbol, addend
  and reason) via `ElfLinkErrorInfo`; subsequent sites are not enumerated.

## Linker-provided pseudo-symbols

GNU `as` emits an undefined strong `_GLOBAL_OFFSET_TABLE_` symbol whenever a
GOT relocation is present; the pipeline ignores this pseudo-symbol in
unresolved-symbol diagnostics because `elf_exec` materializes GOT slots
directly for each relocation's named target (weak undefined `__lang_bt_meta`
still resolves to zero when absent). Real unresolved symbols continue to fail
closed with their object/reference diagnostics.
