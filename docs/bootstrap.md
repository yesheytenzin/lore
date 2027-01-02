# Bootstrap Frontend and IR Lowering (Stage 0) — Status and Contract

This document records the current slice of the self-hosting plan in
[`spec/bootstrap.md`](../spec/bootstrap.md): a Lore-written lexer, parser,
name resolver, static type checker, deterministic ownership/borrow/linear/
cleanup checker, bounded contract checker (`requires`/`ensures`/`assert`),
canonical AST/JSON emitter, canonical token-layout printer, checked/typed AST
emitter, deterministic stack-IR lowerer, a Lore-written static x86-64 ELF64
backend for the scalar/string/aggregate/view/call/contract/bitwise IR subset,
two Lore-written stage1 artifact drivers, and real Lore-compiled stage1
frontend/backend ELF compiler binaries with native self-source parity,
stage1/stage2 byte-identical ELF fixpoint, and dual stdlib compilation. The
backend remains a bounded subset with `E0200` for unsupported constructs and
does not yet cover the complete production compiler outside the closed subset;
exact scope, receipts, and remaining gaps are stated below.
## Layout

| Path | Purpose |
| --- | --- |
| `bootstrap/src/stage0.lore` | Stage0 frontend/checker (types, ownership/borrow/linear/cleanup, bounded contracts)/IR lowerer written in the bootstrap subset itself. |
| `bootstrap/src/backend_x64.lore` | Lore-written x86-64 ELF64 static backend consuming documented `bootstrap-ir` JSON and emitting deterministic static ELF bytes directly (no `cc`/`as`/`ld`, no process spawn, no file writes); supports the `os_args_count`/`os_arg`/`os_file_exists`/`os_file_size`/`os_file_read`/`encoding::byte_to_str` builtins and rejects unsupported IR/items/builtins loudly with `E0200`. |
| `bootstrap/src/stage1_driver.lore` | Lore-written stage1 AST/IR artifact driver (modes `ast`, `ir`, `fixpoint`) compiled by the Lore-written stage0+backend_x64 and run under the independent emulator; checks canonical AST/IR envelopes, JSON byte syntax, schema, and byte-identical fixpoint equality. |
| `bootstrap/src/stage1_elf_driver.lore` | Lore-written stage1 ELF artifact driver (modes `elf`, `fixpoint`) compiled by the Lore-written stage0+backend_x64 and run under the independent emulator; validates static ELF64 ET_EXEC/EM_X86_64 layout, two PT_LOAD RX/RW W^X segments, page congruence, non-overlap, entry and heap bss, plus ELF fixpoint equality. |
| `bootstrap/stdlib/encoding.lore` | Documented bootstrap-visible stdlib subset (hex/Base64/URL encodings, explicit integer literal widths, `pub` markers) compiled by host, stage0 and stage1. |
| `bootstrap/probe/stdlib_encoding_main.lore` | Self-test main fragment concatenated with the bootstrap-visible encoding module into the deterministic single-file stdlib bundle. |
| `bootstrap/corpus/bitwise.lore` | Closed-subset corpus fixture exercising `<<`, `>>`, `&`, `|`, `^`, and `~` on integer operands. |
| `bootstrap/corpus/valid_subset.lore` | Closed-subset corpus exercising declarations, structs, globals, arrays, control flow, casts, indexing, calls, and literals. |
| `bootstrap/corpus/ir_scalar.lore` | Scalar/function/locals/control-flow/print corpus whose emitted IR is also executed by an independent test-side stack interpreter. |
| `bootstrap/corpus/contracts.lore` | Positive bounded-contract corpus exercising `requires`/`ensures`, global/parameter/result contract references, `assert`, and `contract_check` IR lowering. |
| `bootstrap/corpus/elf_program.lore` | ELF backend corpus exercising globals, strings/`str_concat`/equality/`str_len`, scalar casts, calls, contracts, control flow, and `print_*`. |
| `bootstrap/corpus/elf_aggregates.lore` | ELF backend aggregate/view/ownership corpus exercising structs, struct arrays, field/index assignment, string bytes, shared/mut views, linear `defer`, contracts/`assert`, and `print_*`. |
| `bootstrap/subset.json` | Machine-readable allowlist of supported items/statements/expressions/types/builtins, semantic rules, diagnostics, and explicit exclusions. |
| `bootstrap/stage0.lock.json` | Pinned host compiler version, `VERSION` hash, host source-tree hash, vendored stdlib digest, subset manifest hash, backend, and build flags. |
| `scripts/bootstrap.py` | Offline, deterministic build/run/receipt driver, including deterministic `backend_x64` builds, ELF corpus emission across the canonical chain, and independent emulator checks. |
| `scripts/bootstrap_elf_emulator.py` | Independent Python ELF64 structural validator and x86-64 emulator (`write`/`exit_group` syscalls only) used to execute emitted ELF bytes without the host compiler or system loader. |
| `tests/bootstrap/test_bootstrap.py` | Fixpoint, native build/default-run parity, determinism, failure-path, IR execution, lock-mismatch, and no-cheating self-tests. |
| `tests/bootstrap/fixtures/err_*.lore` | Deterministic lexical/syntax (`E0001`/`E0002`) and semantic (`E0100`/`E0200`/`E0201`/`E0301`–`E0305`) failure fixtures with exact spans. |
| `tests/bootstrap/fixtures/elf_*.lore` | ELF backend contract/assert/divide-by-zero/array-bounds/string-bounds trap fixtures; `elf_readonly_view.ir.json` exercises the `R0008` read-only-view trap and `elf_unsupported_builtin.ir.json` exercises unsupported-builtin `E0200` rejection. |
| `tests/bootstrap/fixtures/valid_ownership.lore`, `valid_defer.lore`, `valid_contracts.lore`, `valid_file_io.lore` | Positive ownership/borrow/linear/defer/contract and ELF file/argv builtin fixtures whose typed AST, IR, and emulator behavior are asserted by the tests; `contract_trap.lore` is statically valid and traps `R0004` under the IR interpreter for `requires`/`ensures`/`assert`. |
| `build/bootstrap/` | Generated stage0 binaries, stage artifacts, and `receipt.json` (not committed). |

## Supported subset and semantic checks

The authoritative allowlist is `bootstrap/subset.json`. In summary:

- **Items**: plain `import path;`, non-generic `struct` with named typed
  fields, mutable `global name: Type = expr;`, non-generic `fn` with typed
  parameters and optional `-> Type` (`void` when omitted), and zero or more
  contextual function contract clauses `requires expr` / `ensures expr`
  between the return type and the body.
- **Statements**: typed `Type name = expr;` declarations, `linear Type name =
  expr;` linear local declarations, `view Type v = &x;` / `view mut Type m =
  &mut x;` local view declarations, `target = expr;` assignments (including
  member/index targets and `*view = expr`), `expr;` statements, `return
  [expr];`, `if` / `else` / `else if`, `while`, `break;`, `continue;`, and
  `defer { ... }`.
- **Expressions**: identifiers and `a::b` paths, integer literals
  (decimal/hex/binary/octal with `_` and suffixes), string literals with
  `\\ \" \n \r \t \0 \xNN` escapes, booleans, parentheses, array literals
  `[e1, e2, ...]`, unary `!`/`-`/`~`/`move local`/`&local`/`&mut local`/
  `*view`, binary `|| && == != < <= > >= + - * / % << >> & ^ |` with the
  documented C-like precedence, calls, member access, indexing, and `as`
  casts. Optional `pub` on accepted top-level items is preserved in canonical
  source and ignored by single-file subset semantics. Bitwise/shift operators
  require matching integer operand types. Function parameters may carry the
  `move` modifier (`fn f(move x: T)`), and move parameters require call
  arguments written `move expr` (non-move parameters reject `move` arguments).
- **Types**: primitive names (`i8/i16/i32/i64/u8/u16/u32/u64/isize/usize`,
  `bool`, `str`), declared structs, fixed-size array types `T[N]` with
  positive decimal lengths (nested suffixes allowed), `linear T` local binding
  markers, and local-only `view T`/`view mut T` view types. Prefixed types are
  rejected on struct fields, globals, parameters and returns (`E0200`);
  `void` is only a function return type.
- **Builtins**: `assert(bool)`, `print_str`, `print_nl`, `eprint_str`,
  `eprint_nl`, `str_concat`, `str_len`, `os_args_count`, `os_arg`,
  `os_file_exists`, `os_file_size`, `os_file_read`, and
  `encoding::byte_to_str`.
- **Name resolution and typing**: top-level declarations are collected
  before checking (so order-independent function/global/struct references
  work); duplicate declarations/fields/params/locals in the same scope are
  rejected; locals have lexical block visibility; calls check callee
  existence/arity/argument types; member/index/cast/assignment/return/if/while
  operations are typed; non-void functions must definitely return on all
  paths; `break`/`continue` require an enclosing loop. Structs are checked
  against direct/indirect by-value recursion.
- **Ownership, borrowing and cleanup**:
  - Explicit `move local` consumes a local binding. Reads, nested-lvalue uses,
    moves, and possibly-moved uses after moves report `E0301` with exact
    spans; reassignment reinitializes. Branch and loop joins conservatively
    mark changed non-linear state as possibly moved, and moving an outer
    linear binding in a loop reports `E0304`.
  - Linear locals (`linear T x`) must be consumed exactly once on every exit
    path via `move`, a move-parameter call argument, bare `return x`, or a
    `defer` capture. Unconsumed exits/overwrites report `E0303`; double,
    conditional-double or loop consumption reports `E0304`.
  - View declarations record a lexical loan from `&x`/`&mut x` on a local
    origin until the view's scope exits. Writing, moving, or exclusively
    borrowing an origin while a view is active, reading it while a `view mut`
    is active, or mutating through a read-only view reports `E0302`.
    Returning a view of a local origin reports `E0305`. View paths are local
    variables only (no field/index view paths, arrays, parameters, globals, or
    linear origins).
  - `defer { ... }` bodies are type/ownership-checked in declaration context
    and restricted to straight-line `var`/assignment/`expr` statements (no
    `return`/`break`/`continue`/`if`/`while`/nested `defer`; those are
    `E0200`). The lowerer emits deferred cleanup in reverse declaration order
    (LIFO) at lexical fallthrough, `return`, `break` and `continue` exit
    sites, so each reachable exit path executes the body exactly once.
    `errdefer` is rejected with `E0200` because the subset has no
    error-propagation surface.
- **Bounded contracts and `assert`**:
  - Function `requires`/`ensures` clauses are conjunctive and type-checked as
    pure `bool` expressions over non-move parameters, globals, and `result`
    (allowed only in `ensures` of a non-void function; otherwise `E0100`).
    Contract expressions reject calls, `move`, borrow, and dereference with
    `E0200`; body locals are not visible and move parameters are rejected with
    `E0200`. `invariant`/`decreases` clauses parse in AST/canon mode for
    stable diagnostics and fail `E0200` in semantic modes.
  - `assert(cond)` is a one-argument `bool` builtin returning `void`; wrong
    arity/type uses `E0201`/`E0200` with the call/argument span.
  - Lowered IR emits `contract_check` (`kind`: `requires`/`ensures`/`assert`,
    `function`, `index`; `assert` uses index `-1`). `requires` checks execute
    at function entry, `ensures` checks on every return path after `defer`
    cleanup (non-void return values are preserved through a hidden `$result`
    local), and `assert` checks execute at the call site. A false condition
    traps `R0004` in the documented IR interpreter semantics.
- **Diagnostics**: registered codes only — `E0001` lexical errors, `E0002`
  unexpected tokens/unsupported syntax, `E0100` undefined names/fields or
  duplicate declarations, `E0200` type mismatch/invalid cast/index/member/
  control-flow/return/modifier/unsupported-defer/contract errors, `E0201`
  call arity mismatch, `E0301` use after move, `E0302` borrow conflict,
  `E0303` linear value unconsumed/overwritten, `E0304` linear double consume,
  and `E0305` view escape. All carry exact source spans (first error
  deterministically).

Explicit exclusions (rejected with `E0002`/`E0001` or documented semantic
errors): enums, traits/impls, generics, `match`/`for`/`loop`/`drop`/
`errdefer`, error propagation, `invariant`/`decreases` and loop/refinement
contracts, impure/call/generic contract expressions, `old()` snapshots,
`pub`/aliased/wildcard imports, unsized arrays/views/tuples/pointers/box,
interpolated strings, character/byte/float literals, non-ASCII source bytes
outside comments, and comments in canonical output (comments are validated
and skipped by the lexer). `errdefer`, prefixed non-local types,
nested/looping defer bodies, and view field/index paths are rejected loudly
with `E0200`.

## Stage0 CLI and output schemas

The built stage0 program reads one file with `os_file_read` (a 262144-byte
bootstrap source read limit enforced up front; the x86-64/AArch64 runtime,
VM and `backend_x64` file-read caps were raised to 4 MiB so full IR artifacts
can be consumed) and has five modes:

- `stage0 ast <file.lore>` — syntax-only canonical span-free AST JSON
  (`{"schema_version":1,"items":[...]}`), including `array` expression nodes
  and array type text (`i32[3]`), `move`/`deref`/`borrow` unary expression
  nodes, `defer`/`errdefer` statement nodes, prefixed type text,
  `"move":true` on move parameters, and function `"contracts"` arrays
  (`kind` plus `expr`).
- `stage0 canon <file.lore>` — syntax-only canonical token layout (2-space
  brace indentation, deterministic spacing, trailing newline, comments
  removed).
- `stage0 check <file.lore>` — syntax + name resolution + type checking +
  ownership/borrow/linear/cleanup checking; prints deterministic diagnostics
  JSON on stdout and exits `0`/`1`:
  `{"schema_version":1,"ok":...,"diagnostics":[...]}`.
- `stage0 typed <file.lore>` — checking plus checked/typed AST JSON:
  `{"schema_version":1,"kind":"bootstrap-checked-ast","items":[...]}`.
  Items preserve import/struct/global/fn order; `fn` has `params`, `returns`
  (`"void"` when omitted), `contracts`, `body`; every expression node carries its
  inferred `"type"`, identifiers carry `"binding":"local|global"`, call
  callees carry `"role":"fn|builtin|struct"`, and `var` declarations carry
  their resolved local `"slot"`. Ownership/cleanup nodes are emitted as
  `move`, `borrow` (`mode`, `origin`, `expr`), `deref`, and `defer` (`body`),
  move parameters carry `"move":true`, and functions include a typed
  `"contracts"` array whose expressions use the same typed expression schema
  (with `result` bound as a local only in non-void `ensures`; rejected
  `invariant`/`decreases` clauses fail before typed output).
- `stage0 ir <file.lore>` — checking plus lowered typed stack-IR JSON:
  `{"schema_version":1,"kind":"bootstrap-ir","items":[...]}`. `global` items
  have an `init` instruction list; `fn` items have `params`, `returns`,
  `locals` (non-param slots with explicit `slot` indices after params), and
  `instrs`. Instruction ops are `const`, `load_local`/`store_local`,
  `load_global`/`store_global`, `addr_local`/`addr_global`/`addr_field`/
  `addr_index` (which also carries its base array type), `load`/`store`,
  `struct_new`, `member_get`, `array_new`/`array_get`, `str_get`, `cast`,
  `unary`, `binary`, `call`, `call_builtin`,
  `pop`, `label`, `jmp`, `jz`, `ret`, ownership ops `borrow` (`origin` slot,
  `mode`: shared/mut), `view_get` and `view_set`, and `contract_check`
  (`kind`: `requires`/`ensures`/`assert`, `function`, `index`); `&&`/`||`
  lower to labels/branches with short-circuit evaluation, `if`/`while`/
  `break`/`continue` lower to labels and jumps, `defer` bodies are appended
  in LIFO order at exit sites (an unreachable lexical block-end copy may
  follow an unconditional `return`), and contract checks appear at entry,
  every return path after defers, and assert call sites. Global initializers
  run in declaration order.

`ast`/`canon` validate syntax only; semantic failures are reported by
`check`/`typed`/`ir`. For `typed`/`ir`, semantic/syntax errors go to stderr
as `path:line:col: E####: message` and exit `1` with empty stdout; usage/
missing-file/oversize errors exit `2`. The Lore program performs all
lexing/parsing/checking/lowering/emission itself. It never spawns a process
and never writes files (`os_spawn`/`os_wait`/`process_run`/`os_file_write`
are absent and asserted absent by tests); the Python driver only redirects
its stdout into artifact files.

## Lore-written x86-64 ELF64 backend (`backend_x64.lore`)

`bootstrap/src/backend_x64.lore` is a second Lore program in the bootstrap
subset. It reads one `bootstrap-ir` JSON document (`backend_x64 <ir.json>`),
validates it, and writes a deterministic freestanding static Linux x86-64
ELF64 executable (`ET_EXEC`) to stdout. Usage/missing/oversize input errors
exit `2`; malformed IR and unsupported constructs fail loudly with
`backend_x64: E0200: ...` on stderr, empty stdout, and exit `1` (no partial
ELF is emitted). It never spawns a process, invokes `cc`/`as`/`ld`, or writes
a file.

Supported IR subset (exact list in `bootstrap/subset.json` `elf_backend`):

- **Items/types**: `import` (ignored), declared `struct` items (max 32
  structs, 32 fields per struct, 256 fields total; fields are ordered 8-byte
  slots), `global`, and non-generic `fn`; scalar types `i8/i16/i32/i64/u8/
  u16/u32/u64/isize/usize`, `bool`, `str`, fixed arrays `T[N]` (nested,
  positive decimal length <= 16384 per dimension), declared struct names, and
  local-only `view T` / `view mut T` (non-array base). `void` is only a
  return/control type. Unknown/malformed types, view arrays, linear-prefixed
  types, unknown structs/fields, field/element type mismatches, `array_new`
  count mismatches, borrow mode/type mismatches, and duplicate declarations
  fail with `E0200`.
- **Ops**: `const`, `load_local`/`store_local`, `load_global`/`store_global`,
  `addr_local`/`addr_global`/`addr_field`/`addr_index`, `load`/`store`,
  `struct_new`/`member_get`, `array_new`/`array_get`, `str_get`, `borrow`,
  `view_get`/`view_set`, `binary` (`add/sub/mul/div/mod`,
  `shl/shr/bitand/bitor/bitxor` selected by `operand_type`, and
  `eq/ne/lt/le/gt/ge` with signed/unsigned selection; string `eq/ne`),
  `unary` (`not`/`neg`/`bitnot`), integer `cast` (typed no-op in the
  documented 64-bit slot representation), `contract_check`
  (`requires`/`ensures`/`assert`), `pop`, `label`/`jmp`/`jz`, `call`, `ret`.
  `&&`/`||` arrive already lowered to `jz`/`jmp`/labels.
- **Builtins**: `print_str`, `print_nl`, `eprint_str`, `eprint_nl`, `str_len`,
  `str_concat` (monotonic allocation from the RW bss heap initialized in
  `_start`), `assert` lowered to `contract_check`, `os_args_count`, `os_arg`,
  `os_file_exists`, `os_file_size`, `os_file_read`, and
  `encoding::byte_to_str`. The `_start` prologue saves the original argv stack
  pointer; `os_args_count`/`os_arg` read it and copy NUL-terminated argv
  entries into heap string descriptors. File builtins copy the Lore path to a
  NUL-terminated heap buffer and issue `open`/`lseek`/`read`/`close`/`access`
  syscalls, returning `false`/`-1`/an empty descriptor on failure and reading
  into a NUL-safe descriptor from the monotonic heap. Unknown builtin names
  fail `E0200` before any ELF bytes are printed.
- **Aggregate/view semantics**: every scalar/aggregate value occupies one
  64-bit slot; structs and fixed arrays are single 64-bit handles to heap
  objects of contiguous 8-byte slots (struct fields use declared order at
  `field_index*8`; fixed arrays index at `index*8`; nested aggregates store
  nested handles). `struct_new`/`array_new` allocate in execution order from
  the deterministic RW bss heap initialized by `_start`; its size is
  `1048576 + instructions * 65536` bytes (bounded by signed 32-bit ELF
  `p_memsz`), and allocation beyond the heap end traps `R0001`. There is no
  heap reclamation/drop in this backend subset; the heap is zero-filled by
  the RW bss segment.
  `addr_field`/`addr_index` consume a slot address holding an aggregate handle
  (dereference once, then add offset), while `member_get`/`array_get` consume
  the aggregate handle directly. `array_get`, `addr_index`, and `str_get`
  bounds-check the unsigned index against the declared fixed array dimension
  or runtime string length and trap `R0001`. `borrow` pushes the origin local
  slot address, tagging shared/read-only views in bit 0; `view_get` clears the
  tag and loads the origin slot's 8-byte value; `view_set` rejects tagged
  read-only views with `R0008` before storing. View loan validity/escaping is
  enforced by the stage0 checker; the backend emits no runtime `R0007`
  descriptor/freshness check in this subset.
- **Layout and calling convention**: two `PT_LOAD` segments — RX for ELF
  headers, code, and aligned string/rodata blobs; RW (page-aligned file
  offset, congruent vaddr) for 8-byte global slots, a heap-pointer slot, a
  heap-end slot, an original-argv stack-pointer slot, and the deterministic
  zero-filled heap. No sections, dynamic
  linking, timestamps, paths, build ids, or random data. `_start` initializes
  the heap pointer/end, initializes globals in declaration order, then calls
  `main` (zero parameters) and exits via `exit_group` with `main`'s return
  value. Internal calls use an internal stack-argument convention (64-bit
  slots) with all locals/params in an 8-byte slot frame; functions are
  limited to 256 slots.
- **Strings/traps**: a string value points at an 8-byte little-endian length
  followed by raw bytes (NUL-safe); literals are deduplicated in first-use
  order. A failing `contract_check` writes the runtime error line beginning
  with `lang` followed by `: runtime error [R0004]: contract violation\n` to
  stderr and exits `101`; bounds failures write
  `: runtime error [R0001]: bounds error\n`; mutation through a read-only
  view writes `: runtime error [R0008]: mutation through read-only view\n`;
  divide-by-zero and signed `INT64_MIN / -1` write the registered
  `R0003`/`R0002` messages and exit `101`.
- **Deterministic bounded limits**: 256 functions, 192 globals, 131072 IR
  instructions, 2048 string-pool entries, 1024 string literals, 32 rodata
  blobs, 262144 fixups, 256 labels per function, 32 structs, 32 fields per
  struct, 256 total struct fields, 128 slots per function, 16384 elements per
  array dimension, and a deterministic heap of
  `1048576 + instructions * 65536` bytes (bounded by signed 32-bit ELF
  `p_memsz`). Instruction/fixup records use append-only chunked byte blobs
  (28-byte instruction records, 16-byte fixup records) and emitted text/ELF
  bytes use bounded chunks and pairwise joining, so the full stage0/backend
  self-sources compile without giant literal arrays. Exceeding any limit fails
  `E0200` (or traps `R0001` at runtime for heap exhaustion); there is no heap
  reclamation/drop or runtime `R0007` view descriptor in this subset (lexical
  loans reject view escapes statically).

## Lore-written stage1 compiler artifacts and fixpoint

The full self-sources `bootstrap/src/stage0.lore` and
`bootstrap/src/backend_x64.lore` are lowered by stage0 `ir` and compiled by
`backend_x64` from every canonical IR chain link into deterministic static
Linux x86-64 ELF64 binaries (`stage1_compiler/stage1_stage0.elf` and
`stage1_compiler/stage1_backend.elf` in the workdir). These are real stage1
compiler binaries produced entirely by the Lore-written pipeline, not host
`lang build` outputs:

- `stage1_stage0` natively executes `ast`/`canon`/`check`/`typed`/`ir` on the
  full `stage0.lore`, `backend_x64.lore`, all corpus files (including
  `bitwise.lore`), the bootstrap-visible stdlib module and the stage1 driver
  sources; every output is compared byte-for-byte against the pinned host
  stage0 artifacts.
- `stage1_backend` consumes the stage1-produced IR for `stage0.lore`,
  `backend_x64.lore` and the stdlib bundle and reproduces the corresponding
  stage1 ELF bytes exactly (`stage2 == stage1` fixpoint).
- Both stage1 compiler ELFs pass the independent Python `parse_elf`
  structural validator (two PT_LOAD RX/RW W^X segments, entry, bounds, bss),
  and `stage1_stage0` is executed by the independent sparse-memory x86-64
  emulator on a tiny virtual source (`check` output compared with host
  stage0), using only the offline virtual file table.

## Dual stdlib compilation

`bootstrap/stdlib/encoding.lore` is a documented bootstrap-visible subset of
`stdlib/encoding.lore` (hex/Base64/URL encoding helpers using explicit integer
literal widths and `pub` markers). It is accepted by the full host compiler,
stage0 and the stage1 compiler, and its artifacts are checked across the
canonical fixpoint chain. Concatenating it with
`bootstrap/probe/stdlib_encoding_main.lore` creates the deterministic
single-file `stage0_extra/stdlib_encoding_bundle.lore`; stage0 lowers its IR,
`backend_x64` emits a static ELF that is structurally validated and executed
in the independent emulator and natively to `stdlib-ok\n` (exit `0`), and the
stage1 compiler/stage1 backend reproduce the bundle IR and ELF byte-for-byte.

Every full `stdlib/*.lore` file outside the bootstrap-visible subset is
checked by stage0 twice and by the compiled stage1 frontend: all fail closed
with deterministic registered diagnostics (`E0001`/`E0002`/`E0100`/`E0200`/
`E0201`/`E0301`–`E0305`), empty stderr, exit `1`, and byte-identical stage1
diagnostics. Constructs outside the subset (generics, traits, attributes,
`for`/`match`, implicit literal typing, module import resolution, etc.) are
therefore reported loudly, never silently skipped or partially compiled.

## Lore-written stage1 artifact drivers

Two additional Lore programs in the closed subset are compiled by the
Lore-written pipeline itself (stage0 `ir` -> `backend_x64` -> static ELF64),
not by the host compiler, and are then executed by the independent Python
x86-64 emulator with an offline virtual file table (no host file access):

- `bootstrap/src/stage1_driver.lore` — `ast <file>` / `ir <file>` /
  `fixpoint <kind> <a> <b>`. It reads an artifact through `os_file_read`,
  checks the canonical AST/IR envelope, canonical JSON byte syntax (balanced
  strings/escapes and braces/brackets, no whitespace outside strings, only
  the trailing newline), schema bytes, and byte-identical fixpoint equality
  between artifact links, printing a stable one-line summary.
- `bootstrap/src/stage1_elf_driver.lore` — `elf <file>` / `fixpoint <kind>
  <a> <b>`. It reads ELF bytes and independently validates the canonical
  static ELF64 structure: `ET_EXEC`/`EM_X86_64`/v1, two `PT_LOAD` headers,
  RX-then-RW flags (W^X), page-congruent `p_offset`/`p_vaddr`, `p_paddr ==
  p_vaddr`, aligned segments, non-overlap, RX/RW file bounds, entry inside
  RX, RW bss heap, and byte-identical fixpoint equality.

The emulator services only `write`/`exit_group` plus the deterministic
offline file syscalls (`open`/`read`/`lseek`/`close`/`access`) against the
supplied virtual file table and argv stack; no host filesystem path is
opened. Driver usage errors exit `2`; malformed artifacts, unsupported
constructs, missing files, short reads, oversized artifacts (>262144 bytes),
and fixpoint/tamper mismatches fail loudly with `stage1[-elf]: error: ...`
on stderr, empty stdout, and exit `1`. Python independently canonical-JSON
parses AST/IR artifacts (including exact canonical re-serialization and
schema checks) and structurally parses ELF artifacts before checking exact
driver stdout/exit/no-trap, so the Lore-written validation and Python
validation are separate implementations. The drivers check canonical AST/IR
artifacts for the six ELF corpus files (including `bitwise.lore`) plus their
own self-source (the two driver sources) across both canonical chain links,
validate every corpus and driver ELF, and check ELF fixpoint chain links; the
full `stage0.lore`/`backend_x64.lore` self-source artifacts are covered by the
host stage0 fixpoint checks and by the compiled native stage1 compiler ELFs
plus the independent emulator probe described above, rather than by the
bounded 262144-byte emulated artifact drivers.

## Pin, offline reproducibility, and fixpoint gate

`make bootstrap-check` (or `python3 scripts/bootstrap.py --workdir DIR`) runs:

1. **Pin verification**: `bootstrap/stage0.lock.json` is checked against the
   live host compiler (`build/lang version --json`), `VERSION`, a sorted
   content digest of all `src/` files plus `VERSION`, the vendored `stdlib/*.lore`
   digest, and the `bootstrap/subset.json` hash. Mismatches fail loud and require
   an explicit `--update-lock` review step. No network access is used.
2. **Deterministic stage0/backend build**: `build/lang build -O2
   --backend=direct --no-cache` (the pinned `build_flags` disable the host
   build cache so stale entries cannot mask source changes) is run twice for
   both `bootstrap/src/stage0.lore` and `bootstrap/src/backend_x64.lore`;
   each pair of binaries must be byte-identical.
3. **Self-parse and corpus parse**: stage0 `check`, `ast`, and `canon` run on
   every `bootstrap/src/**/*.lore`, `bootstrap/corpus/**/*.lore`, and
   `bootstrap/stdlib/**/*.lore` file with deterministic sorted paths.
4. **Artifact fixpoint**:
   - `ast(original) == ast(canon(original)) == ast(canon(canon(original)))`
     byte-for-byte;
   - `canon(original) == canon(canon(original)) == canon(canon(canon(original)))`
     byte-for-byte;
   - `typed(original) == typed(canon(original)) == typed(canon(canon(original)))`
     byte-for-byte;
   - `ir(original) == ir(canon(original)) == ir(canon(canon(original)))`
     byte-for-byte.
   - For the six ELF corpus files (`ir_scalar.lore`, `contracts.lore`,
     `elf_program.lore`, `elf_aggregates.lore`, `valid_subset.lore`,
     `bitwise.lore`), `backend_x64` emits ELF bytes from each canonical IR
     stage; all ELF
     outputs must be byte-identical and repeated backend runs must reproduce
     the same bytes. Each ELF is structurally validated and executed by the
     independent Python emulator with expected stdout/exit and no
     stderr/trap.
   These are stage0/stage1/stage2 **artifacts**, not self-hosted compiler
   binaries.
5. **Stage1 artifact drivers**: the two driver sources are lowered by stage0
   `ir` and compiled by `backend_x64` from each canonical IR stage to
   byte-identical static ELF64 binaries (repeated backend runs must reproduce
   the same bytes). Each driver ELF is then structurally validated and run by
   the independent emulator with the virtual file table: the AST/IR driver
   verifies canonical AST/IR artifacts and both adjacent fixpoint links for
   all six corpus files and both driver self-sources, and the ELF driver
   validates all six corpus ELFs plus both driver ELFs and both adjacent ELF
   fixpoint links, comparing exact Lore stdout, exit `0`, empty stderr and no
   trap against independent Python validation.
6. **Stage1 compiler ELFs and dual stdlib**: the full self-sources are
   compiled by `backend_x64` across the canonical IR chain into deterministic
   `stage1_stage0.elf`/`stage1_backend.elf`; `stage1_stage0` natively
   reproduces host stage0 outputs for every bootstrap source and every mode,
   `stage1_backend` reproduces the stage1 ELFs (stage2 == stage1), the
   bootstrap-visible stdlib module + probe bundle compiles/executes to
   `stdlib-ok\n` under the independent emulator and natively, and every full
   `stdlib/*.lore` file is recorded as deterministic fail-closed diagnostics
   with matching stage1 diagnostics.
7. **Native parity**: the stage0 source is executed through the default
   native `build/lang run` CLI and native-build stdout bytes must match
   exactly for all five modes on every corpus/backend/driver/stdlib module
   source and `check` on the stage0 source itself (the corpus/driver runs
   exercise every mode's parser/checker/emitter; the stage0 self-check
   exercises the full checker on its own source). With eleven bootstrap
   sources this is 51 comparisons (10 non-stage0 sources x 5 modes + stage0
   self `check`). No VM or `LANG_VM_MAX_STEPS` override is required.
8. **Receipt**: `build/bootstrap/receipt.json` (`schema_version: 1`,
   `kind: "bootstrap-frontend-receipt"`) records host version/binary and source
   hashes, pin hashes, stdlib file hashes, stage0 and `backend_x64` build
   hashes/reproducibility, per-source artifact hashes, fixpoint flags, parity
   counts, per-ELF corpus hashes/sizes/emulator step counts/exit/trap results,
   and the `stage1_drivers` driver binary/artifact/ELF/fixpoint check records.
   It contains no timestamps or absolute paths; repeated runs in different
   directories produce byte-identical receipts and artifacts.

Current receipt (after `make bootstrap-check`): `ok: true`, `offline: true`,
`network: false`, `stage: "stage1-self-hosting-compilers-and-dual-stdlib"`,
11 sources (`bootstrap/corpus/bitwise.lore`, `bootstrap/corpus/contracts.lore`, `bootstrap/corpus/elf_aggregates.lore`, `bootstrap/corpus/elf_program.lore`, `bootstrap/corpus/ir_scalar.lore`, `bootstrap/corpus/valid_subset.lore`, `bootstrap/src/backend_x64.lore`, `bootstrap/src/stage0.lore`, `bootstrap/src/stage1_driver.lore`, `bootstrap/src/stage1_elf_driver.lore`, `bootstrap/stdlib/encoding.lore`),
`stage0_build.reproducible: true` (`stage0_build.binary_sha256` prefix `105cfd6fe852`, stage0 source 139739 bytes), `elf_backend.reproducible: true`,
`elf_backend.binary_sha256` = `elf_backend.rebuild_sha256` prefix `91ed814e73d3`, backend source 110243 bytes,
all eight `fixpoint.*` flags `true`, `native_parity.equal: true` with 51 comparisons, lock prefix `97ca37611c7e`
(lock file `97ca37611c7ef567d72131735160d6f6b16892d17457a0a79889b1f206731e3e`), host source tree prefix `9b3e2ba8f0e3`, subset manifest prefix `7a7d388c3fb5`, stdlib digest prefix `47293b3c0618`, and 19 self-tests passing.
Stage1 drivers: `stage1_driver.lore` ELF 8232 bytes / sha256 `e912baed5ec8…` / IR `1ffc6d9ac582…`; `stage1_elf_driver.lore` ELF 12328 bytes / sha256 `0a1c69d945f9…` / IR `a0aae41f2ac1…`; 16 artifact checks, 8 ELF checks, and 44 fixpoint checks all exit `0` with no trap/stderr.
Stage1 compiler `stage1_stage0` ELF 213720 bytes / sha256 `6c9fe57099f3…` / IR `49303f0f93e6…`;
Stage1 compiler `stage1_backend` ELF 250960 bytes / sha256 `8d59fba3c774…` / IR `3139aaccca60…`;
55 native self-source mode parity checks and 2 byte-identical stage1→stage2 ELF fixpoint checks pass; emulator check of `stage1_stage0` on `tiny.lore` `check` = 86491 steps, exit 0. Bootstrap-visible stdlib bundle `6a2245576c13…` ELF 12312 bytes / sha256 `5d13577509e7…` emits `stdlib-ok\n` in 7166 emulator steps and natively (stage2 ELF `5d13577509e7…`, equal); 26 full stdlib files fail closed with deterministic registered diagnostics and 26 stage1 parity matches.
ELF corpus:
`bitwise.lore` 4120 bytes / sha256 `c97d6a52548c…` / 143 emulator steps / exit 0;
`contracts.lore` 4128 bytes / sha256 `ec9670f7b65e…` / 286 emulator steps / exit 0;
`elf_aggregates.lore` 4136 bytes / sha256 `df0111949d10…` / 653 emulator steps / exit 0;
`elf_program.lore` 4128 bytes / sha256 `b73daad33535…` / 530 emulator steps / exit 0;
`ir_scalar.lore` 4120 bytes / sha256 `4483a58d8afa…` / 395 emulator steps / exit 0;
`valid_subset.lore` 4136 bytes / sha256 `605778ecd215…` / 787 emulator steps / exit 46. Check the generated receipt for full content hashes.

## Failure-path receipts and tests

`make bootstrap-check` runs `tests/bootstrap/test_bootstrap.py`, which covers:

- repeated runs into separate work directories produce byte-identical receipts
  and outputs (including typed AST and IR artifacts);
- every `tests/bootstrap/fixtures/err_*.lore` produces the exact expected
  `E0001`/`E0002` code, line, column, and message in `check` JSON and in
  single-line `ast`/`canon` stderr, with empty stdout on failure;
- semantic failure fixtures produce exact `E0100`/`E0200`/`E0201`,
  ownership/cleanup `E0301`–`E0305`, and bounded-contract/`assert` diagnostics
  in `check` JSON and `typed`/`ir` stderr while syntax-only `ast`/`canon`
  still succeed;
- usage errors, unknown modes, missing inputs, and files over the 262144-byte
  read cap fail with exit `2`;
- tampering with a pin digest fails lock verification;
- the Lore source contains no spawn/write/host-compiler invocation and the
  driver contains no network or process-spawning escape;
- canonical stage1 source is accepted by the host `build/lang check`;
- positive ownership/borrow/linear/defer fixtures check typed AST nodes
  (`move`/`borrow`/`deref`/`defer`, move params), IR ownership ops
  (`borrow`/`view_get`/`view_set`), and LIFO defer placement at exits;
- positive contract fixtures check typed `contracts` clauses, `contract_check`
  IR ops (`requires` entry, `ensures` at returns after defers with hidden
  `$result`, `assert` at call sites), successful execution, and deterministic
  `R0004` traps (kind/function/index) for failing `requires`/`ensures`/`assert`;
- typed AST has inferred types/bindings/callee roles on every expression and
  lowered IR for `bootstrap/corpus/ir_scalar.lore` is executed by a test-side
  stack interpreter to check `main` returns `0` and prints `ok\n` (and
  `add(6, 3) == 10`), alongside VM/native agreement on corpus modes;
- emitted ELF files for `ir_scalar.lore`, `contracts.lore`,
  `elf_program.lore`, `elf_aggregates.lore`, and `valid_subset.lore` pass the
  independent structural validator and emulator with exact stdout/exit/no
  trap, recompilation from fresh IR yields identical bytes, and
  `contract_trap.lore` / `elf_assert_trap.lore` / `elf_ensures_trap.lore`
  trap `R0004`, `elf_divzero_trap.lore` traps `R0003`,
  `elf_bounds_trap.lore` / `elf_str_bounds_trap.lore` trap `R0001`, and
  `elf_readonly_view.ir.json` traps `R0008` (all stderr text and exit `101`
  checked);
- `valid_file_io.lore` exercises `os_args_count`/`os_arg`/`os_file_exists`/
  `os_file_size`/`os_file_read`/`encoding::byte_to_str` including argv order,
  virtual file contents, missing-file false/`-1`/empty failure results, and
  exact stdout/exit under the emulator;
- malformed aggregate IR (unknown field mutation of `valid_subset` IR) and an
  unsupported builtin (`elf_unsupported_builtin.ir.json`) fail `backend_x64`
  with empty stdout, stderr `E0200`, and exit `1`; backend usage/missing-file
  errors exit `2`;
- the Lore-written stage1 drivers run under the independent emulator on the
  virtual file table with exact canonical AST/IR/ELF summaries, reject
  whitespace-tampered AST, envelope-mismatched IR, tampered W^X ELF flags,
  missing files, mismatched fixpoints, and usage errors with the documented
  exit codes and empty stdout on failure; receipt `stage1_drivers` records
  both driver ELFs, per-target artifact checks, ELF checks, fixpoint link
  checks, emulator steps, and exact stdout hashes.

- the compiled stage1 frontend/backend ELFs are structurally validated and
  re-executed natively on the full self-source/corpus/stdlib set for
  byte-identical artifact/fixpoint checks, and `stage1_stage0` is
  emulator-tested on a tiny virtual source; the bootstrap-visible stdlib
  bundle executes under the emulator to `stdlib-ok\n`, and full stdlib files
  fail closed with deterministic registered diagnostics and stage1 parity.

## Remaining gaps (explicit)

This milestone advances items 119–121 substantially without claiming full
production-compiler self-hosting:

- **119**: ownership/borrow/linear/cleanup checking covers explicit local
  moves, linear locals, lexical local views, and `defer` lowering for the
  closed subset (`E0301`–`E0305`); bounded function `requires`/`ensures`
  clauses and `assert` lower to `contract_check` IR ops with `R0004` trap
  semantics. Bitwise/shift operators (`<< >> & ^ | ~`) and ignored `pub`
  visibility markers are accepted in the subset. Remaining intentional
  limits: lexical view-loan lifetime rather than NLL last-use, explicit
  `move`/move-param annotation only (no implicit non-Copy moves; `str` and
  unmarked aggregates stay copyable), no field/element partial moves, no
  `linear`/`view` params/fields/globals/returns, no `errdefer`/error
  propagation or `drop`-declaration checking, no `invariant`/`decreases`/
  loop/refinement contracts, no `old()` snapshots, no calls or
  move/borrow/deref/body-local references inside contract expressions, no
  generic/trait declarations or monomorphization. The Lore-written static
  x86-64 ELF64 backend handles the full stage0/backend self-sources and the
  bounded corpus with blob-backed append-only tables, chunked text/ELF
  assembly, adaptive deterministic heap sizing, bitwise/shift ops, and
  independent structural/emulation validation, but still has no heap
  reclamation/drop and no runtime `R0007` view descriptor (lexical loans
  reject escaping views statically; the subset has no concurrency or shared-
  state races).
- **120**: the Lore pipeline emits real stage1 `stage1_stage0` and
  `stage1_backend` static ELF compiler binaries from the full self-sources;
  native stage1 execution reproduces host stage0 artifacts for all modes, and
  stage1_backend reproduces both stage1 ELFs byte-for-byte (stage2 == stage1
  fixpoint, plus the bootstrap-visible stdlib bundle). Independent emulator
  validation covers the stage1 frontend on a tiny virtual source, the stage1
  artifact drivers on the virtual file table, and all bounded ELF corpus
  programs. What remains open: a full production compiler inside a
  self-hostable subset covering generics/traits/stdlib imports and the
  complete language/toolchain; stage1/2/3 fixpoint for that full compiler and
  all tier-1 targets.
- **121**: dual stdlib compilation is implemented for the documented
  bootstrap-visible subset (`bootstrap/stdlib/encoding.lore` + probe bundle)
  across host, stage0 and stage1 with emulated/native ELF execution, while
  every full `stdlib/*.lore` file outside that subset is recorded fail-closed
  with deterministic registered diagnostics and byte-identical stage1
  diagnostics. Offline pinned lock/receipt hashes cover host sources,
  vendored stdlib files, subset manifest, build flags (`--no-cache`), and
  repeated-run byte identity. Compiling the complete full stdlib inside the
  closed bootstrap subset (rather than rejecting outside constructs) remains
  open.

Next concrete steps: extend the closed subset with error-path `errdefer`/
`drop` checking, generic/trait monomorphization and module resolution, add
runtime view freshness/reclamation if the surface grows beyond lexical local
views, broaden the backend ELF target coverage, and then gate full
stage2 == stage3 binary equality plus full stdlib compilation.
