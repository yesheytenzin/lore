# Build Pipeline, IR, Optimizer, Verifier, and Native Backends

This document describes the pipeline under `src/ir/`, `src/codegen/`,
`src/backend/`, and `src/build/`. The production backends are the direct
x86-64 backend (default) and the LLVM backend (via `clang`). There is no C
code-generation path in the Lang build pipeline; C is only an `extern "C"`
FFI ABI target and benchmark competitor.

## CLI and API

`lang build [options] <file>`:

- `--backend=direct|arm64|fast|llvm` (default `direct`; `fast` uses the
  copy-and-patch development backend; `arm64` emits AArch64 asm/object/ELF);
- `--emit=ir|asm|obj|elf` (writes to stdout or `-o PATH`; `asm`/`obj`/`elf`
  use the direct x86-64 backend);
- `--min-size` runs the deterministic IR min-size pass before direct/fast
  emission;
- `-O0..-O3` (IR optimizer for `-O1+`; LLVM optimization level for the
  `llvm` backend);
- LLVM release options: `--lto`, `--pgo=generate|use`, `--pgo-profile=PATH`,
  `--pgo-train`, `--autofdo=PATH`, `--bolt`, `--bolt-profile=PATH`,
  `--llvm-report`, `--keep-temps`;
- `-o PATH` output binary (default: input basename without extension, in the
  current directory);
- `--json` JSON diagnostics on stdout.

`lang link [-o PATH] [--relocatable] [--entry SYM] [--force-plt] [--json]
<object.o>...` links ELF64 x86-64 relocatable objects with the built-in
static linker (sections/symbols/relocations/PLT/GOT, deterministic atomic
output).

`lang run` uses the bytecode VM interpreter for conformance/development.
`lang build` produces freestanding native x86-64 ELF executables with raw
Linux syscalls (no libc/CRT).

The public API lives in `src/build/build.h`:

```c
int lang_build_file(const char *path, const char *out_path, int opt_level,
                    int json);
int lang_build_direct_file(const char *path, const char *out_path,
                           int opt_level, int json);
int lang_build_llvm_file(const char *path, const char *out_path,
                         int opt_level, int json);
int lang_emit_ir_file_opt(const char *path, int opt_level, int json);
int lang_emit_asm_file_opt(const char *path, int opt_level, int json);
int lang_emit_obj_file_opt(const char *path, int opt_level, int json);
int lang_emit_elf_file_opt(const char *path, int opt_level, int json);
int lang_emit_llvm_file_opt(const char *path, int opt_level, int json);
/* Legacy wrappers kept for the CLI: default optimization level 1. */
int lang_emit_ir_file(const char *path, int json);
int lang_run_native_file(const char *path, int json);
```

Return values are `0` success, `1` compile/verify/optimizer/backend failure,
and `2` usage or I/O error. Human diagnostics go to stderr; with `json != 0`
diagnostics use the schema_version 1 JSON document on stdout.

`lang_build_file` is an alias for `lang_build_direct_file`. The direct
backend emits an executable in memory, writes it to a temp file in the
destination directory, marks it `0755`, and installs it with `rename`.
The `--backend=llvm` CLI path goes through `lang_llvm_pipeline_build_path`: it
emits deterministic textual LLVM IR, assembles the shared runtime
`src/runtime/librt_x64.S` to a fixed-name object, links both with `clang -x ir`
(`CLANG` overrides) in a deterministic environment, and installs the output
atomically. `lang_build_llvm_file` is a legacy IR-only wrapper with no CLI
caller; it does not link the shared runtime.

## Pipeline

```
source file
  -> lang_parse_source            (frontend lexer + parser)
  -> lang_ir_inject_builtins      (builtin/constructor synthetic externs)
  -> lang_check_module            (frontend type checker)
  -> lang_ir_lower_module         (typed stack-machine IR)
  -> lang_ir_verify_module        (fails closed with E0000 issues)
  -> lang_ir_optimize_module      (only when opt_level >= 1; -O0 is a no-op)
  -> direct x86-64 backend        (default: asm/obj/freestanding ELF64)
     or LLVM pipeline             (--backend=llvm: emit IR, assemble
                                   src/runtime/librt_x64.S, clang -O<n>)
```

## Typed IR

`src/ir/ir.h` defines a small deterministic stack-machine module IR:

- **Type table**: fixed primitive entries `void, bool, i32, i64, u32, u64,
  f64, str` at indices `0..7`, followed by canonical array types
  (`elem` type index, `len`), struct types (`name`, ordered fields with names
  and type indices), and enum types (`name`, ordered variants with names and
  payload type arrays) in first-use order. Aggregate dependencies always
  precede the aggregate that uses them.
- **String table**: length-delimited byte strings, deduplicated in insertion
  order (binary safe, strings may contain NUL).
- **Globals table**: scalar/str/array/struct/enum globals. Their initializers
  are lowered into a synthetic `__lang_init_globals` function.
- **Function table**: user functions and extern declarations (builtins and
  synthetic struct constructors are handled as dedicated instructions).
  Functions carry parameter/local type tables, a flat instruction list, source
  line/column metadata, and a label count.
- **Instructions** carry an opcode, principal type index, two integer
  operands, and literal values:
  - literals: `push.i32/i64/u32/u64/bool/f64/str`
  - storage: `load/store.local`, `load/store.global`
  - arrays: `array.new`, `array.get`, `array.set`
  - aggregates: `struct.new` (fields in order), `struct.get` (field index),
    `struct.set` (pops struct, value; pushes updated struct), `enum.new`
    (variant index + payload count), `enum.tag` (pushes i32 tag),
    `enum.payload` (variant + payload index; pushes payload)
  - strings: `str.len` (pops str, pushes u32), `str.get` (pops str,index,
    pushes u32 byte), `add` with type `str` (concatenation), and
    `eq/ne/lt/le/gt/ge` with type `str` (bytewise lexical comparison)
  - control flow: `jmp`, `jz`, `jnz`, `label`, `ret`
  - calls: direct `call` and typed `call.builtin`
  - checked arithmetic, division/modulo, bitwise/shift, numeric casts,
    compound assignment lowering.

`lang_ir_emit_text` prints a deterministic textual dump (`ir v1`) with no
pointers, timestamps, or absolute paths.

## Optimizer and verifier

`src/ir/optimize.c` runs only for `opt_level >= 1`: constant folding and
propagation, dead-code elimination, jump cleanup, and unchecked fast paths
where proven. `-O0` is a strict no-op. Every optimized module is re-verified.

`src/ir/verify.c` fails closed with `E0000` issues: structural checks over
types, strings, globals, functions, parameters/locals, labels, jump targets,
instruction field ranges, call arity/types, opcode/type consistency,
abstract-stack typing across CFG joins, and local initialization dataflow.

## Direct x86-64 backend

`src/backend/direct_x64.{h,c}` is a self-contained x86-64 backend with a
parallel binary encoder and AT&T GAS textual emitter:

- 64-bit word value model; booleans are 0/1 words, floats are IEEE-754 f64
  in SSE2 registers;
- per-function stack-depth/type analysis, frame layout, and stack-slot
  lowering with spilling;
- SysV calling convention for calls/returns (up to 6 GP / 8 SSE register
  args, stack args beyond that);
- raw Linux syscalls for I/O and heap allocation (`mmap`-backed arena with
  bump pointer); traps emit the `R0001` (bounds), `R0002` (overflow),
  `R0003` (divide-by-zero) codes and exit `101`; assertion failures exit `1`;
- `direct_x64_emit_asm` emits deterministic GAS assembly;
- an SSA-based lowering path (`lang_ssa_convert_function` + liveness +
  linear-scan allocation) assigns values to callee-saved registers or spill
  slots, with stack-slot lowering as fallback;
- `direct_x64_emit_object` emits a deterministic ELF64 `ET_REL` object with
  `.text/.rodata/.data/.bss`, `.rela.text/.rela.data`, `.symtab`, `.strtab`,
  `.shstrtab`, `.note.GNU-stack`, and DWARF v4 `.debug_line` when linked with
  `dwarf_line.c`;
- `direct_x64_emit_executable` emits a deterministic freestanding x86-64
  Linux `ET_EXEC` executable with `_start`, R+X code, R+W data, no
  interpreter/CRT/libc, entry `_start`, and a deterministic `.debug_line`
  section;
- `direct_x64_free` releases emitter buffers.

The direct backend covers scalars, recursion, arrays, structs, enums/match,
strings, compound assignments, casts, bit operations, calls, `print_*`/
`eprint_*`/`assert`/`str_*` builtins. `lang build` defaults to this backend.

## LLVM backend and release pipeline

`src/codegen/emit_llvm.{h,c}` lowers the same verified IR to deterministic
LLVM IR text (functions, globals, string literals, structs/enums,
SSE2-compatible scalar arithmetic, traps/asserts). It does not define runtime
helpers: the single shared runtime ABI v2 (`src/runtime/librt_x64.S`, with
headers `src/runtime/librt.h` and `src/runtime/librt_llvm.ll`) owns every strong
`lang_rt_*` symbol. Emitted IR declares the shared `lang_rt_*` helpers, and
LLVM-only helpers use private `internal` linkage under `__lang_llvm_*`
(`__lang_llvm_str_eq`, `__lang_llvm_str_cmp`), so linking generated IR with
`librt_x64.S` cannot create duplicate definitions or contradictory trap/print
semantics.

The release pipeline in `src/build/llvm_pipeline.{h,c}` drives `clang` with a
deterministic environment and `-frandom-seed`: it locates
`src/runtime/librt_x64.S` (explicit `runtime_path`, `LANG_LLVM_RUNTIME`, or
repository/executable discovery), assembles it once to `<work>/librt.o`, and
links it with the generated IR. It supports LTO, PGO generate/use
(`llvm-profdata`), AutoFDO sample profiles, and BOLT (`llvm-bolt`) with
deterministic fallback/skip behavior documented in `docs/llvm-pipeline.md`. A
missing runtime source fails cleanly with an error naming `librt_x64.S` and
`LANG_LLVM_RUNTIME`. `--emit=llvm` is available through the API
(`lang_emit_llvm_file_opt`) and emits declarations only; manual linkers must
supply `src/runtime/librt_x64.S` (assembled to a fixed-name object for
deterministic output).

## Fast development backend, min-size, linker, and librt

- `src/backend/fast_dev.{h,c}` is a TPDE-style copy-and-patch x86-64
  development backend (234 pre-encoded template stubs, deterministic ELF
  executable) selected by `--backend=fast`.
- `src/ir/min_size.{h,c}` implements the `--min-size` IR pass (reachability
  GC, dead globals/strings, duplicate string merge, identical-function
  folding); `src/backend/size_pass.{h,c}` remains the section-level
  GC/ICF/compact-layout foundation.
- `src/build/link_pipeline.{h,c}` wraps `src/backend/elf_exec.{h,c}` with the
  CLI-ready static linker pipeline used by `lang link`.
- `src/runtime/librt.h` ABI v2 provides atomics, futex, threads, mutexes,
  bounded channels, tasks, and per-thread frames in `librt_x64.S` and
  `librt_llvm.ll` with tests under `tests/runtime/`. The LLVM backend links
  this same shared runtime (`librt_x64.S`) into every executable; the direct
  backend still emits inline syscall helpers.
- `src/backend/arm64_direct.{h,c}` is the direct AArch64 backend
  (`direct_arm64_emit_asm/object/executable`) used by `--backend=arm64`,
  with Linux syscalls, traps, aggregate/string lowering, and QEMU parity
  tests.

## Supported language subset

- Functions, parameters, recursion, direct calls; `extern "C" fn` calls.
- Scalars: `i32`, `i64`, `u32`, `u64`, `bool`, `f64`, `str` (`isize`/`usize`
  map to `i64`/`u64`; narrow `i8`/`i16` map to `i32`, `u8`/`u16` to `u32`,
  and `f32` to `f64` in IR).
- Locals, constants, scalar/array/struct/enum globals.
- Assignment, arithmetic/comparisons/logical/unary operators, short-circuit
  `&&`/`||`, `if`/`else`/`else if`, `while`, `loop`, `break`/`continue`
  (unlabeled), `for v in array`, `for v in str`, `return`, block expressions.
- Fixed-size arrays with literals, indexing, indexed assignment, `for`
  iteration, and runtime bounds checking.
- Structs: constructor calls `Pair(a, b)`, field reads `p.a`, field writes
  `p.a = v` including nested field lvalue chains. Structs are passed/returned
  by value (heap-represented in the direct/LLVM value model).
- Enums with payloads: unit variants `Shape::Empty`, payload constructors
  `Shape::Circle(r)` / `Shape::Rect(w, h)`, and `match` statements with
  enum-path patterns, wildcard `_`, binding patterns (`k`), integer/bool
  literals, and guards (`if cond`). A non-exhaustive match fails closed at
  runtime with exit `1` (assertion-style runtime error).
- Strings: `str_len` (returns `usize`), `str_concat`, `str + str`
  concatenation, `s[i]` byte indexing with `R0001` bounds traps,
  `==`/`!=` equality, lexical `<`/`<=`/`>`/`>=` ordering, and `for` over
  string bytes.
- Builtins: `print_str`, `print_i32`, `print_i64`, `print_u32`, `print_u64`,
  `print_bool`, `print_nl`, `eprint_str`, `eprint_nl`, `assert`, `str_len`,
  `str_concat` (pre-registered as a prelude surface by the type checker and
  injected as declarations before IR lowering when not already declared).
- Casts: numeric/bool `expr as T` is lowered to `LIR_CAST`; narrow integer
  targets are masked. `unchecked { ... }` blocks execute their body normally
  on VM and native build; `lang audit` still reports them.
- `main` returning `void` or an integer type, with no parameters.

## Imports and module linking

Before type checking and lowering, the build pipeline loads the root file and
all transitive imports (`import std::math;` resolves to `stdlib/math.lore`;
relative imports resolve against the importing file and its `src/` directory).
Imported modules are flattened into one module with module-qualified internal
names; cycles report `E0340` and missing modules report `E0341`. Duplicate
builtin/extern declarations are deduplicated. The IR lowerer only lowers
functions reachable from `main`.

## Limitations (current baseline)

- `lang check` on a single file links imports and checks imported modules
  (`E0340` cycles, `E0341` missing imports); import-free files keep the
  driver's incremental cache/stats. Module privacy diagnostics, import
  aliases, and wildcard imports are not implemented yet.
- No generics/monomorphization, traits, impls, views/references/pointers,
  `defer`, `test` declarations, or `for` over non-array/str iterables.
- Parser grammar has no payload-binding pattern syntax (e.g.
  `Shape::Circle(r)`); enum payloads can be constructed and enum tags
  matched, but payload values cannot be bound/destructured in patterns.
  String patterns are parsed without their literal text and are rejected with
  `E0200`.
- Recursive aggregate types (by value) are rejected with `E0200`.
- No array return types or struct/enum generic instances; zero-length arrays
  have IR length 0 for bounds checks; empty structs have a placeholder field.
- Generated string concatenation allocates heap memory and does not free it.
- The section-level size pass (`src/backend/size_pass.{h,c}`) remains a
  standalone foundation; the CLI `--min-size` path uses `src/ir/min_size.c`.
- Direct and LLVM binaries are deterministic for identical inputs; direct
  objects/executables carry `.debug_line` using the attached source path
  (relative paths are normalized; absolute host directories are stripped to
  the source filename). Modules without an attached path fall back to
  `input.lore`. LLVM builds assemble the shared runtime to a fixed-name object
  inside the build work directory so temp object names do not leak into
  symbol tables.
- `src/runtime/librt` ABI v2 is shared by the LLVM backend executables (and
  tested standalone by `tests/runtime/`); it is currently x86-64 Linux
  assembly. The direct backend still emits inline syscall helpers.
- Signed shift/overflow corner cases follow checked semantics where
  implemented; floating-point fast-math is never enabled.

## Tests

```sh
# from the repository root
tests/build/run_build_tests.sh
```

The script builds `tests/unit/test_ir.c` with strict project warning flags
and again with AddressSanitizer/UBSan, then builds/runs through the direct
backend: hello, arithmetic loops, recursive fibonacci, if/else + array
indexing + for loops, void main + stderr, deterministic IR/asm dumps,
optimizer constant folding/dead-code checks at `-O1/-O2`, compile-error
cleanup, bounds trap exit `101`, struct constructors and nested field
read/write, enums with payloads and match patterns/guards, string
concat/`+`/len/index/comparison/`for`, string bounds trap `R0001`, assert
failure runtime error, compound assignments, and `lang_run_native_file`.
Backend foundations have dedicated Python test suites under `tests/backend/`
and `tests/runtime/`.
