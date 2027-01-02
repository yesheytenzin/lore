# Freestanding `--min-size` Optimization Pass

`src/backend/size_pass.{h,c}` is the foundation of the `size` profile's
`--min-size` pipeline (`plan/05-backends.md` §4, checklist item 14). It is a
pure, deterministic, self-contained C11 pass over a generic section /
function / constant / relocation description. It does not emit ELF itself;
its result is consumed by the direct x86-64 backend's `--min-size` executable
writer (`direct_x64_emit_executable_min_size_ex`, which packs code/rodata/data
from the result and reports stats) and by the built-in static linker's
link-time ICF path (`src/backend/elf_exec.c`, `--icf` / `--min-size`).

## Pipeline

1. **Reachability / GC** from roots: `entry_function`, every symbol with
   `SP_SYMBOL_F_ROOT`, and every item in a section flagged
   `SP_SECTION_F_RETAIN`. Relocations are followed transitively through both
   functions and constants (pointer tables in data are handled). Dead
   functions, dead constants and sections with no surviving output
   representative are removed.
2. **Canonical ICF / merging.** Live items are partitioned by an exact
   canonical equivalence: item kind, constant kind, section permission class
   (`RODATA` vs `DATA`, so read-only data never merges into writable data),
   bytes, normalized relocations (offset, kind, target kind, addend) and
   transitively equivalent targets. Deterministic partition refinement
   computes the greatest fixed point, so structurally identical recursive
   clones fold while self/mutual references remain correct. The lowest
   input index is the representative; merged alignments become the maximum.
   Output `digest` is an FNV-1a 64-bit key over the canonical record
   (targets represented by final class id), used for diagnostics only;
   equality is always checked structurally.
3. **Compact deterministic layout.** Output sections are ordered by
   permission class (`CODE`, `RODATA`, `DATA`) and input index. Items inside
   each section are stably sorted by `(size, name, input index)`. Section
   alignment is raised to cover its largest item alignment. Offsets are
   packed from image offset 0 with alignment padding counted in the report.
4. **Alias and symbol rewriting.** Input function/constant aliases map to
   output indexes (or `SP_NO_INDEX` when dead) and mark folded/merged
   entries. Output symbols mirror input symbols with targets rewritten to
   the surviving representative, so no symbol points at dead or folded code.

## API

```c
#include "backend/size_pass.h"

int size_pass_run(const SpInput *input, SpResult *out);
void size_pass_result_init(SpResult *result);
void size_pass_result_free(SpResult *result);
```

`SpInput` contains:

- `sections[]`: name, kind (`SP_SECTION_CODE`, `SP_SECTION_RODATA`,
  `SP_SECTION_DATA`), alignment (0/1 or power of two), flags
  (`SP_SECTION_F_RETAIN`).
- `functions[]`: name, CODE section, raw bytes, alignment, and a reloc list.
- `constants[]`: optional name, RODATA/DATA section, kind
  (`SP_CONST_STRING` / `SP_CONST_BLOB`), bytes, alignment, reloc list.
- `symbols[]`: name, target kind/index, flags (`SP_SYMBOL_F_ROOT`).
- `entry_function`: input function index or `SP_NO_INDEX`.

A relocation is `{ offset, kind, target_kind, target_index, addend }` with
`SP_RELOC_ABS64` (8 bytes), `SP_RELOC_ABS32` or `SP_RELOC_PC32` (4 bytes).
Input relocations may be unsorted but must not overlap; they are validated
and normalized. Semantics are `S + A` for ABS and `S + A - P` for PC32,
where `S` is the target item address and `P` is the address of the field.

`SpResult` contains:

- `sections[]`: output section metadata, packed `offset`, `size`,
  `payload_bytes`, `padding_bytes`, item counts, effective alignment.
- `functions[]` / `constants[]`: layout-ordered surviving items with
  `input_index` (representative), `offset` (section-relative),
  `image_offset` (packed-image relative), `size`, `alignment`, remapped
  `relocs` (target indexes are output indexes), `digest`, `alias_count`.
- `function_aliases[]` / `constant_aliases[]`: input -> output map, alive /
  folded / merged flags and representative input index.
- `symbols[]`: rewritten symbol table, including dead non-root symbols
  (`alive = 0`, `output_index = SP_NO_INDEX`).
- `image_size`, `image_alignment`, `entry_output_function`.
- `report`: counts and byte breakdown (`input_*`, `live_*`, `dead_*`,
  `icf_saved_bytes`, `merged_saved_bytes`, `gross_saved_bytes`,
  `output_code/rodata/data/payload/image_bytes`, `layout_padding_bytes`).

All names in the result are borrowed from the input. Relocation arrays and
all result tables are owned by the result and released with
`size_pass_result_free()`. On error `size_pass_run` leaves an initialized
empty result and returns a negative `SpError`.

Empty results are valid: inputs with no sections/items (or whose items all
die under GC) succeed with `SP_OK`, zero counts, `image_size == 0`, and
`NULL` output tables for every zero-length table. Zero-count allocations are
never reported as `SP_ERR_NOMEM` (`sp_calloc`/`sp_malloc` return `NULL` for
zero count by design; all call sites guard on the requested count).

## Consuming the result from ELF writers

### Object writer (`--emit=obj`)

- Emit one section per `result.sections[i]`, with flags from `kind`
  (`CODE`: `SHF_ALLOC | SHF_EXECINSTR`, `RODATA`: `SHF_ALLOC`, `DATA`:
  `SHF_ALLOC | SHF_WRITE`), alignment `section.alignment`, and size
  `section.size`.
- Copy bytes at `section.offset + item.offset` from the representative
  input item (`functions[input_index].code` / `constants[input_index].data`);
  fill alignment gaps with zero.
- For each output item and each remapped relocation, emit a static ELF
  relocation at `section.offset + item.offset + reloc.offset` against the
  output item referenced by `reloc.target_index` (in `result.functions` or
  `result.constants` for `target_kind`), with `reloc.addend`. Folded and
  merged input symbols already resolve to the same output target, so the
  writer can emit only live output items or the rewritten `result.symbols`.

### Direct executable writer (`--min-size`, implemented)

`direct_x64_emit_executable_min_size_ex()` in `src/backend/direct_x64.c` is
the production executable consumer of this pass (selected by `lang build
--min-size` and `--emit=elf` for the direct x86-64 backend):

- The direct encoder's emitted code segments (functions, runtime helpers,
  shared cold `lang_trap_*` assert/contract/bounds/overflow/divzero/OOM trap
  stubs, startup) and data constants become `SpFunction` /
  `SpConstant` items in one `CODE`, `RODATA` and `DATA` section; code fixups
  become PC32 relocations and data descriptor pointers become ABS64
  relocations.  `_start` is `entry_function`.  Mutable `.bss` symbols are
  modeled as DATA constants with a unique trailing tag so zero-initialized
  globals can never merge.
- `size_pass_run()` supplies the exact GC root closure, fixed-point ICF /
  constant merges, aliases and compact per-section item order/offsets.
- The writer assembles code+rodata in a packed R+X segment (honoring the
  size pass's section order and inter-section gap, with the common file base
  aligned to the maximum code/rodata section alignment so shifted item
  offsets remain aligned) and places writable DATA at a page-aligned R+W
  segment offset, preserving each item's section-relative offset.  In the
  size profile the direct encoder places immutable string descriptors in
  RODATA instead of DATA, so programs with only read-only data emit a single
  R+X `PT_LOAD`; for `hello --min-size` the size report is
  `output_code_bytes=91`, `output_rodata_bytes=22`, `output_data_bytes=0`,
  `output_image_bytes=120`, and the ELF file is 248 bytes (<= 4096-byte
  budget, previously 4112 bytes with a 16-byte R+W segment at `0x1000`).
  Every output item relocation is patched as:
  - `ABS64`: `(target_addr + addend) & 0xffffffffffffffff`
  - `ABS32`: `(target_addr + addend) & 0xffffffff`
  - `PC32`: `(target_addr + addend - place_addr) & 0xffffffff`
  where `target_addr` is the relocated item's final virtual address and
  `place_addr` is the patched field's virtual address.
- ELF entry is the final address of `entry_output_function`.  The size path
  omits the section table, DWARF/unwind sections and symbol table; only the
  ELF header and 1-2 `PT_LOAD` program headers are emitted.  The deterministic
  `SpSizeReport` is exposed as `DirectX64SizeStats` (function/constant
  counts, dead/folded/merged counts, input/live/output bytes, dead/ICF/merge
  savings, packed image size, plus `outlined_trap_functions` /
  `outlined_trap_bytes` byte receipts for surviving outlined cold trap stubs,
  `proof_checks_elided` from the direct SSA constant/range proof-check
  elimination pass, and `isel_peepholes` / `isel_peephole_saved_bytes` for
  the `-Oz` encoder instruction-selection peepholes).  Verified by the direct harness
  `emit-sections-exe-min`, `test_direct_ssa_dwarf.py`, `test_direct.py` and
  `test_min_size.py`.

## Link-time consumer (production path)

`src/backend/elf_exec.c` consumes this pass for link-time section ICF:

- `ELF_LINK_FLAG_ICF_SECTIONS` (`LANG_LINK_FLAG_ICF`, CLI `lang link --icf`)
  folds live executable/read-only section duplicates;
- `ELF_LINK_FLAG_GC_SECTIONS | ELF_LINK_FLAG_ICF_SECTIONS`
  (`LANG_LINK_FLAG_GC_SECTIONS | LANG_LINK_FLAG_ICF`, CLI `lang link
  --min-size`) first garbage-collects unreachable sections with the
  linker's section GC, then folds the surviving duplicates.

Direct x86-64 objects now emit one `.text.<sanitized-name>` section per
function/helper/trap/startup and one `.rodata.<name>`/`.data.<name>` section
per constant, so the adapter folds/collects individual direct functions and
constants.  The adapter in `elf_exec.c` builds an `SpInput` from the live
allocated input sections: each live `.text*` section becomes one `SpFunction`
(CODE) and each live `.rodata*`/`.data*` section becomes one `SpConstant`
(RODATA/DATA), with
all three output sections marked `SP_SECTION_F_RETAIN` so the linker's GC
decision is preserved. Relocations are mapped as `R_X86_64_64` → `ABS64`,
`R_X86_64_32`/`32S` → `ABS32`, and `R_X86_64_PC32`/`PLT32`/`GOTPCREL`/
`GOTPCRELX`/`REX_GOTPCRELX` → `PC32`. Targets that resolve into an eligible
allocated section are represented item-relative (the target offset is folded
into the canonical addend); `.bss`, absolute, undefined, GOT-slot and
(FORCE_PLT) PLT-stub targets are pinned by deterministic keys and modelled as
unique 16-byte phantom constants. `size_pass_run()` then computes the exact
greatest-fixed-point fold classes (including recursive clones and wrapper/
callee chains).

Before applying a fold, the linker re-verifies each candidate pair against
full ELF relocation semantics under the current fold map: equal group/size,
identical sorted (offset, ELF relocation type, canonical target, addend)
records and identical non-relocation bytes. Verification runs to a fixed
point, so an un-fold invalidates only dependent folds (deterministic and
conservative). Applied folds mark duplicate sections as folded onto their
representative: the representative is laid out with the maximum member
alignment, folded sections take the representative's offset with zero
footprint, symbols defined in folded sections (including globals) are
rewritten to the representative address, and duplicate relocations in folded
sections are dropped. Writable `.data` sections are never folded even though
`size_pass` can merge identical DATA constants; only `.rodata` constant
classes without phantom members are used. Relocatable output applies the
same ICF flag (and GC, with every defined global symbol as a root).

## Tests

`tests/backend/test_size_pass.c` verifies dead stripping (functions,
constants, sections, symbols), ICF with relocations and duplicate constants,
recursive-clone folding, string/blob deduplication with alignment and
permission-class safety, deterministic results (including normalized reloc
ordering), packed-layout/report accounting, and validation failures.

`tests/backend/test_size_pass_link.py` (also run by
`tests/backend/test_size_pass.py`) compiles the built-in linker with
`size_pass.c` and verifies the production path: dead section removal plus
identical function folding with GC+ICF, alias symbol and relocation rewriting,
fixed-point folding through targets (wrappers/callees, recursive clones,
ABS64 pointer tables), conservative non-folding (different bytes/targets/
addends, writable data, different bss targets, FORCE_PLT symbol keys),
GOTPCREL handling, cross-object local section-symbol relocations,
deterministic output and execution parity.

Run manually from the repository root:

```sh
cc -std=c11 -Isrc -Wall -Wextra -Wpedantic -Wshadow -Wconversion \
  -Wcast-qual -Wstrict-prototypes -Wmissing-prototypes -Wvla -Wformat=2 \
  -fno-common -Werror=implicit-function-declaration -Werror \
  src/backend/size_pass.c tests/backend/test_size_pass.c -o /tmp/test_size_pass
/tmp/test_size_pass
```

or with the strict-flag Python wrapper (unit tests plus link integration):

```sh
python3 tests/backend/test_size_pass.py
```

## Scope and residual limitations

`src/backend/size_pass.{h,c}` is wired into two deterministic production
paths: the direct x86-64 executable writer for `lang build --min-size` /
`--emit=elf` (`direct_x64_emit_executable_min_size_ex`, which uses the
compact layout and report), and the linker's `--icf` / `--min-size` path
(`lang link --icf` / `--min-size`).  `lang build --min-size` for other
backends/emit modes still uses the IR-level pass in `src/ir/min_size.{h,c}`
(CFG dead blocks, dead/pure expressions, unused locals/types, globals/strings,
duplicate folding); direct `--emit=obj --min-size` uses that IR pass plus
per-section object output for later link-time GC/ICF.  At link time,
`--gc-sections` alone uses the linker's own section GC; `--min-size` runs that
GC and then routes the ICF fold decision through `size_pass_run()`.  The
linker still keeps its own W^X segment layout and uses the size pass
alias/class result rather than its packed offsets/report; the direct min-size
executable writer uses the packed layout and reports stats.

Link-time ICF is section-granular: functions must live in separate `.text.*`
sections to fold individually; direct x86-64 objects now emit one
`.text.<sanitized>` section per function/helper/trap/startup and one
`.rodata.<name>`/`.data.<name>` section per constant, so direct objects
collect/fold individual functions and constants.  Sections containing
`R_X86_64_PC64` or unknown relocation types are excluded from folding
(conservative), `.bss` is a single retained section, writable data is never
folded at link time, and `--min-size`/`--icf` only affect executable output.
Object-local DWARF sections retain deterministic flat-code-relative addresses
(no debug relocations), and the direct min-size executable omits
DWARF/unwind metadata and the section header table.  The section pass itself
does not do `-Oz`-class instruction selection, cold path outlining,
enum/struct layout packing, linker-script segment placement, or emit ELF
sections.
