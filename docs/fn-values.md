# Function values

Non-capturing function values are implemented end-to-end across the parser,
type checker, monomorphizer, ownership checker, typed IR, VM, direct x86-64,
fast-dev x86-64, direct/fast AArch64, LLVM, direct RISC-V 64, IR text/JSON,
and compact/min-size layout.

## Syntax

```lore
fn inc(x: i32) -> i32 { return x + 1; }

fn apply(f: fn(i32) -> i32, x: i32) -> i32 { return f(x); }


fn main() -> i32 {
  fn(i32) -> i32 f = inc;       // local
  fn(i32) -> i32 g = f;         // Copy, both usable
  i32 y = apply(inc, 4);        // passed as argument
  i32 z = g(y);                 // indirect call
  return z;
}
```

The grammar already provides `fn(T1, T2, ...) -> R` types; no grammar or
keyword change was needed. A missing return type or `-> void` is a void
function type. Function-valued struct or tuple fields can be called directly
through the field (`obj.f(args)` / `tup.0(args)`); a same-named struct field
takes precedence over a method.

Array suffixes bind tighter than a function type's return type, so an array of
function values is written with parentheses around the function type:
`(fn(i32) -> i32)[2] arr = [inc, dbl];`.

## First-slice subset

- Function value sources are top-level read-parameter `fn` names (either a
  non-generic function, or a generic function whose concrete target function
  type determines every type argument), non-capturing closure literals
  `|params| [-> R] body`, and concrete static method paths `Type::method`
  (whose function value takes the receiver as its first parameter). `extern`
  functions, trait method paths, bound receiver methods (`obj.method`), and
  generic functions without a concrete matching target type are rejected.
- At most **8 parameters** per function type (`E0200` beyond the cap).
- Function *type* parameter and return types are `bool`, any integer type,
  `f32`/`f64`, `str`, nested function types, or owning aggregate values:
  named structs/enums/tuples, fixed arrays, and generic type parameters; the
  return type may also be `void` (omitted arrow or `-> void`). Aggregate
  payloads are passed and returned as one pointer-sized value, enabling
  callbacks that transform non-Copy aggregates or return nested
  `Option[T]`/`Result[T, E]` values (including generic `Option`/`Result`
  combinators). Views, trait objects, raw pointers, and `Box`/linear values
  remain rejected with `E0200`. Ordinary function declarations may return a
  function value when their declared return type is a valid function type
  (`fn-typed returns`, e.g. `fn choose(b: bool) -> fn(i32) -> i32`).
- Function handles may be stored in locals, parameters, struct/tuple fields,
  constants, globals, fixed arrays, and enum payloads (including generic
  `Option[T]`/`Result[T, E]`), returned from functions, passed as arguments,
  and read back from any of those places.
- Indirect calls accept any expression callee whose type is a function type:
  direct bindings, struct/tuple fields of arbitrary base expressions,
  array elements and indexes (`arr[i](x)`, `[f, g][0](x)`), and call results
  (`make_fn()(x)`, `choose(true)(x)`). Direct named-function, struct-constructor,
  enum-variant, and method call forms keep their existing resolution.
- Generic functions become values only when the expected target function type
  is concrete and matches the generic signature: the type parameters are
  inferred from that target type, the generic instance is monomorphized, and
  declared trait bounds are checked at instantiation (bound or signature
  failures are `E0200`). A generic function with no concrete target type or
  with an unresolvable target is rejected with `E0200`; no dynamic polymorphic
  function pointer is created.

## Ownership and layout

- A function value is a plain `Copy`, non-null, 64-bit function/code pointer.
  It has no captures, no drop behavior, and no hidden allocation.
- `Send`/`Share` and `@derive(Eq)` reject function-valued fields/types;
  equality and ordering on function values are rejected with `E0200`.
- IR represents function values as `LIR_T_FN` (kind 11, 8-byte pointer-sized
  word) with explicit parameter and return type metadata. Struct fields,
  tuples, arrays, enum payloads, and compact/native layouts treat it as an
  8-byte scalar slot.
- IR uses `fn.addr` for address-of-function and `call.indirect` with stack
  shape `[callee, args...]`; IR text/JSON include the function type metadata
  (`fn_params`, `fn_ret`).

## Diagnostics and unsupported forms

- Non-capturing closure literals `|x: i32| -> i32 { ... }` or
  `|x: i32| x + 1` (and `|| -> ...` for zero parameters) are lifted to
  synthetic top-level functions; expression-bodied closures without `-> R`
  infer their return type. Captures of locals, parameters, `self`, or generic
  parameters and closures inside generic functions/impls are rejected with
  `E0200`; `mut`/`move` closure parameters are rejected with `E0200`.
- Static method paths `Type::method` lower to the hidden impl method address
  with the receiver as the first parameter; they work as values and direct
  calls (`Type::method(recv, args...)`). Trait method paths
  (`Trait::method`), bound receiver methods (`obj.method`), generic-in-impl
  methods, and method paths on generic receiver types are rejected with
  `E0200`.
- Variadic function types, parameter declarations, and call spreads are
  rejected explicitly with `E0001` (no variadic ABI).
- `extern` functions as values and function-pointer types in `extern`
  declarations are rejected with `E0200` (FFI function pointers/callbacks are
  not supported).
- Generic functions with no concrete/matching target function type, trait
  bound failures, `mut`/`move`-parameter functions as values, unsupported
  signature types, >8 parameters, and function-value equality are rejected
  with `E0200` (bound checks may surface from monomorphization after checking).
- Wrong indirect-call arity and explicit type arguments on a function-value
  call are rejected with `E0201`; argument type mismatches are `E0200`.
- Calling an expression whose type is not a function is rejected with `E0200`.

## Backends and tests

- VM (`VK_FN`), direct x86-64 (SSA and stack paths), fast-dev x86-64,
  direct/fast AArch64, LLVM, compact/min-size, and direct RISC-V 64 execute the
  same non-capturing subset with parity. RISC-V 64 lowers `fn.addr` and
  `call.indirect` for its scalar/`str` ABI (first eight args in `a0..a7`,
  indirect target in `t0`, `jalr ra, 0(t0)`); RISC-V's existing aggregate/enum
  and `f64` limitations still fail closed with `E0000` (so `Option`/`Result`
  callback combinators fail closed there even though their scalar/`str`
  function-value ABI is supported).
- `tests/conformance/fn_values.lore`, `tests/vm/fn_values.lore`,
  `tests/vm/fn_values_riscv.lore`, `tests/conformance/option_result_combinators.lore`,
  `tests/vm/option_combinators.lore`, and `err_fn_value_*.lore` /
  `err_option_map_*.lore` / `err_result_map_generic_bound.lore` /
  `err_fn_type_variadic.lore` cover accepted forms and failures;
  `tests/ownership/valid_fn_values.lore` covers ownership;
  `tests/vm/fn_values.lore` and `tests/backend/test_fn_values.py` cover
  VM/native/LLVM/compact/min-size parity plus AArch64 and RISC-V emulator
  execution, IR/IR-JSON checks, calling-convention coverage, and all failure
  fixtures.

## Limits

- Capturing closures, closure receiver binding (`obj.method`), trait method
  paths, variadic calls/types, extern/FFI function pointers, and closures
  inside generic functions/impls remain explicitly unsupported and fail closed.
- Generic function values without a concrete target function type remain
  rejected (no dynamic dispatch or type-erased function pointer).
- Generic higher-order stdlib callbacks work for concrete monomorphized
  function values, including generic functions resolved from a concrete
  target signature and owning aggregate arguments/returns (e.g.
  `prelude::option_map`, `option_and_then`, `option_filter`, `result_map`,
  `result_map_err`, `result_and_then`, `result_or_else`). `Box`/linear or
  view/trait-object/pointer payloads in function-value signatures,
  closures/captures, and generic functions without a concrete target
  signature remain rejected fail-closed (`E0200`/`E0001`).
- No Lean refinement of function values yet.
- Error-set annotations `fails { E, ... }` on Result-returning functions are
  checked in sema: listed errors must be enum types convertible to the return
  error via `From` (or identical), and every `?` source error must be listed.
  `goto` remains deferred and is rejected explicitly with `E0001`.
