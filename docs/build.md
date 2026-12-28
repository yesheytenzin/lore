# Build Pipeline, IR, Optimizer, Verifier, and C Backend

This document describes the pipeline under `src/ir/`, `src/codegen/`,
and `src/build/`.

## Pipeline

```
source file
  -> lang_parse_source            (frontend lexer + parser)
  -> lang_ir_inject_builtins      (builtin/constructor synthetic externs)
  -> lang_check_module            (frontend type checker)
  -> lang_ir_lower_module         (typed stack-machine IR)
  -> lang_ir_verify_module        (fails closed with E0000 issues)
  -> lang_ir_optimize_module      (only when opt_level >= 1; -O0 is a no-op)
  -> lang_emit_c / lang_ir_emit_text
  -> cc -std=c11 -O<n> -Wall -Wextra -Werror -o <tmp> <c> -lm
  -> atomic rename(<tmp>, <out>)
```

`cc` is invoked with `fork` + `execvp` (no shell); the child sets
`LC_ALL=C`. `CC` overrides the compiler (default `cc`). Temp source/output
files are created with `mkstemp`, output is installed with `rename` in the
destination directory, and temp files are always unlinked.

The public API lives in `src/build/build.h`:

```c
int lang_build_file(const char *path, const char *out_path, int opt_level,
                    int json);
int lang_emit_ir_file_opt(const char *path, int opt_level, int json);
int lang_emit_c_file_opt(const char *path, int opt_level, int json);
/* Legacy wrappers (used by the CLI) default to optimization level 1. */
int lang_emit_ir_file(const char *path, int json);
int lang_emit_c_file(const char *path, int json);
int lang_run_native_file(const char *path, int json);
```

Return values are `0` success, `1` compile/verify/optimizer/backend failure,
and `2` usage or I/O error. Human diagnostics go to stderr; with `json != 0`
diagnostics use the schema_version 1 JSON document on stdout.

`lang_build_file` runs the IR optimizer before emission whenever
`opt_level >= 1`; `opt_level == 0` keeps the unoptimized IR path. The explicit
`*_opt` emit helpers expose the same control. The legacy `--emit=ir` /
`--emit=c` CLI entry points currently have no optimization-level parameter in
`src/main.c`, so the legacy wrappers default to `-O1` (optimized IR is visible
with `build/lang build --emit=ir`).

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
  are lowered into a synthetic `__lang_init_globals` function called by the C
  wrapper before `main`.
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
  - unary/binary: `neg, not, bitnot, add, sub, mul, div, mod, bitand, bitor,
    bitxor, shl, shr, eq, ne, lt, le, gt, ge` (comparisons yield `bool`;
    `eq/ne` work for numerics, bool and `str`)
  - stack/control: `dup, pop, label, jmp, jz, jnz, call, call.builtin, ret`
- `call.builtin` carries the builtin's result type: `void` for print/assert,
  `u64` for `str_len`, `str` for `str_concat`.
- Short-circuit `&&`/`||` are lowered into branches, not opcodes.
- Array and struct values are copy values (C struct wrappers); `array.set`
  pops array, index, value and pushes the updated array; `struct.set` pops
  struct, value and pushes the updated struct.
- IR text dumps (`lang_ir_emit_text`) are deterministic: no pointers, host
  paths, timestamps, or unordered tables.

## Optimizer

`src/ir/optimize.h` / `optimize.c` implements verified per-function passes
selected by `opt_level >= 1`:

1. **Constant folding and simple constant propagation** (`const_fold_pass`):
   folds literal unary/binary/bitwise/comparison operations, constant
   `str.len` / `str.get`, constant string concatenation (interning the folded
   string), and propagates constants through `store.local`/`load.local` within
   straight-line blocks. Integer folding is exact-width and refuses to fold
   overflowing/divide-by-zero cases so runtime traps (`R0002`/`R0003`) are
   preserved. Folded operand producers are removed with `nop` and the result
   is emitted as a `push.*`.
2. **Trivial jump / empty-block cleanup** (`jump_cleanup_pass`): folds
   `push.bool; jz/jnz`, threads jumps through jump-only targets, removes
   jumps to fallthrough, converts conditional fallthrough jumps to `pop`,
   removes unreachable non-label instructions, and drops/renumbers unused
   labels.
3. **Dead pure-instruction elimination** (`dead_pure_pass`): removes `nop`s
   and pure zero-pop producers (`push.*`, `load.local`, `load.global`)
   immediately consumed by `pop`.

The driver runs these passes in a deterministic bounded fixpoint (at most 4
rounds). `lang_ir_verify_module` runs before and after every pass; any
verification failure fails closed by appending deterministic `E0000` issues
and aborting before codegen. `opt_level == 0` performs no optimization.
Optimized IR text is deterministic: repeated runs are byte-identical.

## Verifier

`src/ir/verify.h` provides `lang_ir_verify_module`. It runs after lowering,
around every optimizer pass, and before C emission. Every violation appends a
deterministic `E0000` issue with function name and instruction index; codegen
is refused on any failure.

Checks include:

- type table sanity (primitive kinds, array element index ordering and
  non-negative length, struct/enum names, field/payload type ordering and
  non-void types, non-empty names), string data pointers, global names/types;
- function names, return/param/local types, parameter/local agreement,
  label definitions (no duplicate/missing labels), jump targets in range;
- instruction field ranges: local/global/string/function/builtin indices,
  call arity and result type, builtin arity/result, array length/count,
  struct field counts/indices, enum variant/payload indices, opcode/type
  consistency;
- abstract operand-stack typing over the CFG with a worklist: underflow,
  operand type mismatches, exact stack match at control-flow joins, and no
  fall-through off the end of a function;
- local initialization dataflow: parameters start initialized, stores mark
  locals initialized, joins intersect initialized sets, and loading an
  uninitialized local is rejected.

## C backend

`src/codegen/emit_c.h` defines `lang_emit_c`. It emits deterministic plain
C11:

- emitted functions are named `lang_fn_<index>_<sanitized-name>`, globals
  `lang_g_<index>_<sanitized-name>`; string literals are byte arrays
  `lang_str_<index>`;
- abstract stack values are assigned to typed C variables per `(depth, type)`
  slot, so branches/loops share join variables without a runtime stack;
- arrays become `typedef struct LangArr_<index> { Elem data[N]; }` wrappers;
  structs become `typedef struct LangStruct_<index> { ... }` with `f_<n>`
  fields (a `_pad` field for empty structs); enums become
  `typedef struct LangEnum_<index> { int32_t tag; union { ... } u; }` with
  per-variant payload records;
- `LangStr` is `{ const unsigned char *data; size_t len; }`;
- runtime helpers in the generated file implement traps (exit `101`):
  bounds checks (`R0001`), checked signed arithmetic/division (`R0002`),
  divide-by-zero (`R0003`), string equality/ordering, string concatenation
  (heap-allocated; not freed by generated code), string length, assertion
  failure (clear runtime error message, exit `1`, no unregistered `R` code),
  and stdout/stderr printing;
- print/string/assert builtins map to small helpers using `fwrite`/`fprintf`
  with exact bytes for `str` (no NUL termination assumptions) and
  `true`/`false` for bool;
- `int main(void)` runs the synthetic global initializer (if any), calls the
  Lang `main`, and returns its integer result as the process exit status
  (void main returns `0`).

The emitted C is ASCII/byte-exact, contains no timestamps or temp paths, and
compiles cleanly with `cc -std=c11 -O0/-O2 -Wall -Wextra -Werror`.

## Supported language subset

- Functions, parameters, recursion, direct calls; `extern "C" fn` calls
  (non-builtin extern prototypes are emitted).
- Scalars: `i32`, `i64`, `u32`, `u64`, `bool`, `f64`, `str` (`isize`/`usize`
  are mapped to `i64`/`u64`; narrow `i8`/`i16` map to `i32`,
  `u8`/`u16` to `u32`, and `f32` to `f64` in IR/C).
- Locals with initializers, constants (inlined), scalar/array/struct/enum
  globals with runtime initializer function.
- Assignment, arithmetic/comparisons/logical/unary operators, short-circuit
  `&&`/`||`, `if`/`else`/`else if`, `while`, `loop`, `break`/`continue`
  (unlabeled), `for v in array`, `for v in str`, `return`, block expressions.
- Fixed-size arrays with literals, indexing, indexed assignment, `for`
  iteration, and runtime bounds checking.
- Structs: constructor calls `Pair(a, b)` (the type checker validates field
  count/types directly, and `lang_ir_inject_builtins` synthesizes a matching
  extern signature before lowering), field reads `p.a`, and field writes
  `p.a = v` including nested field lvalue chains. Structs are passed/returned
  by value.
- Enums with payloads: unit variants `Shape::Empty`, payload constructors
  `Shape::Circle(r)` / `Shape::Rect(w, h)`, and `match` statements with
  enum-path patterns, wildcard `_`, binding patterns (`k`), integer/bool
  literals, and guards (`if cond`). A non-exhaustive match fails closed at
  runtime with exit `1` (assertion-style runtime error).
- Strings: `str_len` (returns `usize`), `str_concat`, `str + str`
  concatenation, `s[i]` byte indexing with `R0001` bounds traps,
  `==`/`!=` equality, lexical `<`/`<=`/`>`/`>=` ordering, and `for` over
  string bytes. `lang_ir_inject_builtins` rewrites `+` and string ordering to
  internal calls before sema so checked source matches VM semantics.
- Builtins: `print_str`, `print_i32`, `print_i64`, `print_u32`, `print_u64`,
  `print_bool`, `print_nl`, `eprint_str`, `eprint_nl`, `assert`, `str_len`,
  `str_concat` (pre-registered as a prelude surface by the type checker and
  injected as declarations before IR lowering when not already declared).
- Casts: numeric/bool `expr as T` is lowered to `LIR_CAST`; the VM wraps
  integer narrowing and the C emitter masks narrow integer targets
  (`i8/i16/u8/u16`). `unchecked { ... }` blocks execute their body normally on
  VM and native build; `lang audit` still reports them.
- `main` returning `void` or an integer type, with no parameters.

## Imports and module linking

Before type checking and lowering, the build pipeline loads the root file and
all transitive imports (`import std::math;` resolves to `stdlib/math.lore`;
relative imports resolve against the importing file and its `src/` directory).
Imported modules are flattened into one module with module-qualified internal
names; cycles report `E0340` and missing modules report `E0341`. Duplicate
builtin/extern declarations are deduplicated. The IR lowerer only lowers
functions reachable from `main`, so importing a module does not require
lowering unrelated helpers the C backend cannot handle yet.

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
  are represented with a 1-element C backing array (IR length remains 0 for
  bounds checks); empty structs get a `char _pad` C field.
- Generated string concatenation allocates heap memory and does not free it.
- `-O<n>` also passes through to the system C compiler; the IR optimizer runs
  for `opt_level >= 1`. Legacy CLI `--emit=ir` always uses the default `-O1`
  wrapper because `src/main.c` does not thread `-O` into emit calls; use the
  `*_opt` API for explicit `-O0` IR dumps.
- Signed shift/overflow corner cases follow C semantics except checked
  add/sub/mul/div/mod/neg; floating-point fast-math is never enabled.
- Generated native binaries are not guaranteed byte-reproducible across
  compiler versions because the system C compiler is used; the IR and C
  textual outputs are deterministic.

## Tests

```sh
# from the repository root
tests/build/run_build_tests.sh
```

The script builds `tests/unit/test_ir.c` with the strict project warning
flags and again with AddressSanitizer/UBSan, then builds/runs hello,
arithmetic loops, recursive fibonacci, if/else + array indexing + for loops,
void main + stderr, deterministic IR/C dumps (including optimized IR
determinism), optimizer constant folding/dead-code checks visible at `-O1`,
compile-error cleanup, bounds trap exit `101`, struct constructors and
nested field read/write, enums with payloads and match patterns/guards,
string concat/`+`/len/index/comparison/`for`, string bounds trap `R0001`, assert
failure runtime error, and `lang_run_native_file`.
