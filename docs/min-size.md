# IR-Level `--min-size` Pass

`src/ir/min_size.{h,c}` implements a deterministic IR-level size optimization
pass for checklist item 14 (`plan/05-backends.md` §4). It consumes a verified
`LangIrModule` **before native emission** and shrinks the module so backends
never emit dead or duplicated code, globals or string data.

It complements, rather than replaces, the existing generic backend size pass
in `src/backend/size_pass.{h,c}` (see `docs/size-pass.md`). The IR pass works
on semantic functions, strings and globals; `size_pass` works later on raw
native bytes, sections and relocations (GC + ICF + compact layout) for
freestanding ELF writers. See [Integration with the backend size
pass](#integration-with-the-backend-size-pass).

## API

```c
#include "ir/min_size.h"

int lang_ir_min_size_module(LangIrModule *mod,
                            LangIrMinSizeStats *stats, /* optional */
                            LangIrIssueList *issues);  /* required, initialised */
void lang_ir_min_size_stats_init(LangIrMinSizeStats *stats);
```

- `lang_ir_min_size_module()` verifies the input, runs the pass, verifies the
  output and returns `0` on success or nonzero on failure. `issues` receives
  deterministic `E0000` diagnostics on failure.
- `stats` may be `NULL`. When non-NULL it is zeroed on entry and populated on
  success with:

| Field | Meaning |
| --- | --- |
| `functions_before/after/removed` | Function table size before, after and total decrease. |
| `functions_dead` | Unreachable functions removed (`removed = dead + folded`). |
| `functions_folded` | Duplicate reachable bodies folded into representatives. |
| `globals_before/after/removed` | Global table size and dead-global decrease. |
| `dead_global_stores` | `STORE_GLOBAL` instructions rewritten to `POP`. |
| `strings_before/after/removed` | String table size and total decrease (`removed = dead + deduped`). |
| `strings_dead` | Strings referenced only by removed code. |
| `strings_deduped` | Equal live strings merged. |
| `instrs_before/after/removed` | Total instructions across functions. |

The pass is deterministic: it is a pure function of the input IR, with no
timestamps, pointer ordering, randomness or host-endianness dependence.
Running it twice is a no-op on the second run.

Recommended pipeline order for the size profile:

```text
parse -> check -> lower -> verify -> optimize (-O/-Oz) -> min_size -> verify
      -> native backend emission
```

## Pass pipeline

The pass runs in four deterministic stages.

### 1. Reachability / function GC

Roots are the non-extern `main` function and, when `mod->has_init` is set,
`mod->init_func` (the synthesised global initializer called by startup before
`main`). A breadth-first traversal follows every `LIR_CALL` target; all other
functions are unreachable and removed. Extern functions are kept alive only
when called (they are declarations with no body and are never folded).

If no non-extern `main` exists, the pass fails closed with an `E0000` issue
without modifying the module.

### 2. Dead globals

A global that is never the target of a reachable `LIR_LOAD_GLOBAL` is
unobservable: the IR has no pointers to globals and no other op reads them.
Every `LIR_STORE_GLOBAL` targeting such a global is rewritten to `LIR_POP`
(same stack effect), which preserves evaluation of the right-hand side,
including calls, traps and other side effects. The global entry is then
removed and remaining globals are densely renumbered.

**External visibility assumption.** `LangIrGlobal` has no linkage or export
attribute, so the pass cannot ask whether a global is externally visible.
It relies on the conservative structural rule above: only reachable
`LIR_LOAD_GLOBAL`/`LIR_STORE_GLOBAL` instructions in module function bodies
can name a module global. Extern declarations are bodyless functions
(verified to have zero instructions), there is no address-of-global op, and
every backend emits globals under internal/local names (LLVM
`internal global`, direct backends `lang_global_<index>`), so code outside
the module cannot observe or link against them. The decision is isolated in
`global_externally_visible()` in `min_size.c`; if IR ever gains an export /
linkage flag or a pointer-to-global operation, that predicate must treat
such globals as roots so they are never deleted.

After rewriting, a safe local cleanup cancels adjacent pure literal pushes
consumed by `POP` (`PUSH_*; POP`, stack-neutral and non-trapping; labels are
kept so a branch target between the pair prevents cancellation). This lets
dead global initialisers disappear without discarding side effects. A global
that is loaded anywhere is always kept, and writable globals are never merged
or value-deduplicated.

### 3. Strings

Only strings referenced by `LIR_PUSH_STR` in surviving functions are live.
Live strings are merged by exact `(length, bytes)` equality into canonical
entries; the lowest original index represents each unique value. Dead and
duplicate entries are freed and `PUSH_STR` operands are renumbered densely.
Permissions and mutability are not an issue: IR strings are immutable
read-only constants, and the frontend already interns equal literals, so
merging produces identical value semantics.

### 4. Identical function folding (ICF)

Reachable defined functions are folded when they have equal:

- `ret_type`, parameter count and parameter types;
- local count and local types (local names are not semantically observable);
- label count;
- canonical instruction streams: opcode, type and operand fields, with
  `f64` compared by bit pattern and line/column debug metadata ignored.

Call operands are compared by greatest-fixed-point partition refinement:
functions start in one class, then classes are refined using canonical call
targets (target class for defined functions, original index for extern
declarations) until no class splits. This handles recursive and mutually
recursive clones correctly: two structurally identical recursive functions
fold into one, with calls rewritten to the representative.

The representative is the lowest input index in the class, **except** that
`main` is always chosen as its class representative so native backends can
still find the entry function by name. `mod->init_func` is rewritten when the
initializer folds or moves. All surviving `LIR_CALL` targets are remapped to
their new dense indexes; dead and folded function bodies are freed.

## Safety and fail-closed behaviour

- `lang_ir_verify_module()` runs before the pass. Invalid IR (bad opcodes,
  out-of-range table indexes, stack/type errors, malformed control flow)
  returns nonzero with deterministic `E0000` issues and leaves the module
  untouched.
- The pass runs `lang_ir_verify_module()` again after transformation; any
  failure returns nonzero so the caller discards the result.
- Semantics preserved by construction:
  - dead function removal only drops code unreachable from `main`/init;
  - dead-global stores become stack-equivalent `POP`, preserving side
    effects/traps;
  - string merging is exact-value and read-only;
  - function folding requires exact signature/body equivalence modulo
    recursive call classes and keeps `main`.
- OOM or internal errors return nonzero with `E0000`. `stats` is zeroed on
  entry and only published on success, so failures never leave stale or
  partial statistics. Instruction totals and report subtractions are
  overflow-checked. Each stage allocates and validates before mutating, so a
  failing stage leaves its own input intact; earlier stages commit valid
  intermediate transformations, so on a late failure the module may be
  partially but still semantically equivalent. Callers must not continue
  compilation on a nonzero return.
- Dead-global elimination assumes globals are module-private (no IR export
  attribute exists; see [Dead globals](#2-dead-globals)).

## Integration with the backend size pass

`src/backend/size_pass.{h,c}` is a pure, generic pass over `SpInput`
(`SpSection`, `SpFunction`, `SpConstant`, `SpSymbol`, `SpReloc`), independent
of `LangIrModule`. It performs:

1. reachability/GC of functions, constants and sections from `entry_function`
   plus `SP_SYMBOL_F_ROOT`/`SP_SECTION_F_RETAIN` roots;
2. byte-level identical code folding and constant/string merging using
   relocation-aware greatest-fixed-point equivalence;
3. compact deterministic section layout (`CODE`, `RODATA`, `DATA`), alias and
   symbol rewriting, and a full byte/count `SpSizeReport`.

The two passes are intentionally layered:

- `min_size` runs **at IR level**, before native emission, so whole IR
  functions, globals, strings and instructions disappear before any backend
  encodes them. It is backend-independent (direct x64, LLVM, ARM64, future
  backends) and understands IR signatures, calls, globals and strings.
- `size_pass` runs **at native-data level**, after code generation, where
  functions have machine-code bytes and relocations and constants have raw
  bytes. It is the freestanding ELF layout/ICF stage (for example for a future
  `elf_x64` executable writer or `--emit=obj` size profile) and reports exact
  packed-image bytes.

No `LangIrModule -> SpInput` adapter helper was added in this change. The IR
has no per-function native byte buffers or relocation records yet, and the
current direct x64 backend emits straight into its internal `Cg` image rather
than exposing per-function byte/reloc descriptions. Feeding `size_pass`
faithfully therefore requires a backend change (exposing per-function code
bytes and call/data relocations) that was outside this new-files-only change;
duplicating an approximate IR-to-bytes translation would not reflect real
native layout and could disagree with the backend. Once a backend exposes
those descriptions (and a true freestanding size profile has a linker/section
model), an adapter can populate `SpInput` with one `CODE` section per function
group, `RODATA` strings, `DATA` globals and relocations for calls/constants,
call `size_pass_run()`, and consume its `report` and packed layout. In the
meantime `min_size`'s `LangIrMinSizeStats` provides deterministic IR-level
counts suitable for tests and receipts.

## Tests

- `tests/unit/test_min_size.c` – strict C unit harness covering reachability
  GC of dead chains, dead-global store rewriting and init cleanup, dead and
  duplicate string handling, identical and recursive function folding, `main`
  representative preservation, verifier validity, determinism, idempotence,
  stats invariants and fail-closed invalid/missing-main IR.
- `tests/backend/min_size_harness.c` – end-to-end driver (frontend + direct
  x86-64 backend) exposing `stats`, `emit-asm` and `emit-exe` with/without the
  pass.
- `tests/backend/test_min_size.py` – compiles and runs the unit harness and
  end-to-end driver with the project's strict warnings-as-errors flags, then
  asserts reported reductions, smaller assembly/executable output, identical
  program stdout/exit status, and deterministic output.

Run:

```sh
python3 tests/backend/test_min_size.py
```

## Limitations / next steps

- Source lowering already performs source-item reachability and string
  interning, so on plain source programs the pass's main wins are function
  folding, dead-global removal and any dead code introduced by earlier
  transforms/alternate frontends. It still provides full IR GC for consumers
  that hand it unfiltered IR.
- Only literal `PUSH_*; POP` pairs are removed after dead-store rewriting.
  General `-Oz`-class instruction selection, cold outlining, constant
  expression evaluation in dead initialisers, and unused type/local-table
  elimination remain out of scope (see `optimize.c` and future size-profile
  work).
- Functions are folded only when structurally identical; functions with
  different but equivalent instruction sequences are not canonicalised.
- Dead-global elimination cannot detect externally exported globals because
  the IR has no linkage/export attribute; it is only safe because backends
  currently keep globals module-private. Adding cross-module visibility to
  the IR requires extending `global_externally_visible()` first.
- Wired into the CLI: `lang build --min-size` applies this pass for the
  direct/ARM64/fast emitters and `--emit=ir|asm|obj|elf`; the section-level
  `size_pass` remains a separate foundation for future link-time GC.
