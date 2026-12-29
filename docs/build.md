# Build Pipeline, IR, Optimizer, Verifier, and Native Backends

This document describes the pipeline under `src/ir/`, `src/codegen/`,
`src/backend/`, and `src/build/`. The production backends are the direct
x86-64 backend (default) and the LLVM backend (via `clang`). There is no C
code-generation path in the Lang build pipeline; C is only an `extern "C"`
FFI ABI target and benchmark competitor.

## CLI and API

`lang build [options] <file>`:

- `--backend=direct|llvm` (default `direct`);
- `--emit=ir|asm|obj|elf` (writes to stdout or `-o PATH`; `asm`/`obj`/`elf`
  use the direct x86-64 backend);
- `-O0..-O3` (IR optimizer for `-O1+`; LLVM optimization level for the
  `llvm` backend);
- `-o PATH` output binary (default: input basename without extension, in the
  current directory);
- `--json` JSON diagnostics on stdout.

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
The `llvm` backend writes temporary IR with `mkstemp`, invokes `clang -x ir`
from `PATH` (`CLANG` overrides), and installs the output atomically.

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
     or LLVM IR emitter           (--backend=llvm: clang -O<n>)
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
- `direct_x64_emit_object` emits a deterministic ELF64 `ET_REL` object with
  `.text/.rodata/.data/.bss`, `.rela.text/.rela.data`, `.symtab`, `.strtab`,
  `.shstrtab`, and `.note.GNU-stack`;
- `direct_x64_emit_executable` emits a deterministic freestanding x86-64
  Linux `ET_EXEC` executable with `_start`, R+X code, R+W data, no
  interpreter/CRT/libc, and entry `_start`;
- `direct_x64_free` releases emitter buffers.

The direct backend covers scalars, recursion, arrays, structs, enums/match,
strings, compound assignments, casts, bit operations, calls, `print_*`/
`eprint_*`/`assert`/`str_*` builtins. `lang build` defaults to this backend.

## LLVM backend

`src/codegen/emit_llvm.{h,c}` lowers the same verified IR to deterministic
LLVM IR text (functions, globals, string literals, structs/enums,
SSE2-compatible scalar arithmetic, traps/asserts). `lang build --backend=llvm`
writes temporary `.ll`, invokes `clang -x ir -O<n> -Wno-override-module` and
installs the linked executable atomically. `--emit=llvm` is available through
the API (`lang_emit_llvm_file_opt`).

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
- The direct backend's linear-scan SSA/regalloc module (`src/ir/ssa.{h,c}`)
  is a tested foundation; the direct emitter currently uses stack-slot
  lowering. ARM64 (`src/backend/arm64.{h,c}`), the built-in static ELF linker
  (`src/backend/elf_exec.{h,c}`), DWARF line info (`src/backend/dwarf_line.*`),
  and the size pass (`src/backend/size_pass.*`) are standalone foundations,
  not yet wired into the default CLI path.
- Direct and LLVM binaries are deterministic for identical inputs; the direct
  backend does not yet emit source-level debug line tables in executables.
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
