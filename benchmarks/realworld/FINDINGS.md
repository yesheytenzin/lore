# Findings from the real-world programs

What writing the twelve benchmarks and the three projects in `examples/projects`
showed about Lore. Each limit was checked with the small program shown, on the
compiler of this commit. Times are user + system CPU time, the best of at least
three runs, on the machine named in `benchmarks/results/realworld.md`, which also has
the full tables.

Entries marked **known** were being worked on elsewhere when this was written.

## Summary

Geometric mean over the twelve programs, relative to C (`cc -O2`):

| | Lore, C backend | Lore, native backend | Rust | Go |
|---|---:|---:|---:|---:|
| CPU time | 2.0x | 2.3x | 1.0x | 1.2x |
| Peak memory | 1.5x | 1.5x | 1.1x | 2.0x |
| Compile time | 1.6x | 0.3x | 1.5x | 0.8x |

Since the baseline run (`3.1x` / `27x` CPU, `5.5x` peak memory, `4.3x` / `0.37x`
compile time), `Vec[Struct]`, automatic freeing of recursive boxed types and
heap `str`, `Vec` `Send`/`Share`, native backend optimizations, channel
fast paths, and live-only split-C compilation brought `lore-native` within
1.1x of `lore-c` (about 12x faster than before), cut peak memory 3.7x (notably
`http` 458.7 MB to 1.6 MB and `logs` 405.5 MB to 53.1 MB), lowered `lore-c`
compile time to 1.6x C (`query` 2.11 s to 0.342 s, 1.1x C), and made `pipeline`
faster than C (`1.00 s` vs `1.49 s` CPU, `0.12 s` vs `0.39 s` wall). `lore-c`
is now faster than Go on `checksum`, `json`, and `exchange`, while remaining
slower than Rust across the twelve programs (`0.7x` to `8.6x` C on `lore-c`,
`0.7x` to `8.5x` C on `lore-native`). `http` CPU time rose from `0.616 s` to
`0.931 s` on `lore-c` because heap strings are now retained, released, and
freed instead of leaked. No engine ever printed a wrong result; the one wrong
result came from the build cache and is fixed.

What still limits ordinary programs most, in order:

1. `spawn` still maps to OS threads rather than an M:N task scheduler, so
   `pipeline` beats C and Go on wall time but spends about twice Go's CPU
   keeping idle stage threads responsive (27).
2. `Vec`/slot access checks are reduced but not fully eliminated: signed
   arithmetic overflow on field-derived lengths, bounds across repeated field
   `Vec.len` loads, capacity/length tests on push/pop, element stride, and the
   VM's tagged slot width remain (30).
Sound ownership restrictions remain by design (9, 10): moving a non-Copy field
through a reference/global/non-local root is `E0407` and out of a
destructor-managed aggregate is `E0349` (direct/nested local field moves are
accepted), reference-typed fixed-array elements and global-array elements are
`E0405`, deferred bodies must still observe references targeting locals
declared before the defer or external/parameter storage (`E0408` otherwise),
and a dynamic fixed-array index observed by a deferred body conservatively
overlaps every element at that level (literal indexes are exact; field/index
paths are tracked up to 64 segments, with deeper paths protecting their
prefix).

## Fixed on this branch

Each has a regression test.

| Problem | Before | Now | Test |
|---|---|---|---|
| `chan_recv` needed a dummy local for its out-parameter (item 26) | `chan_recv`/`chan_try_recv` took `&mut T` and needed a predeclared local | `chan_recv_opt`/`chan_try_recv_opt` return `Option[T]` (`Some(payload)`/`None`) with inferred payload type; existing receives and `select` arms unchanged | `concurrency/chan_recv_opt.lore`, `concurrency/chan_recv_opt_struct.lore` |
| `lore run --release b.lore` could run `a.lore` of the same package, because the build cache key had no entry file | wrong program, no message | the entry is in the key; entries outside the package are not cached | `tests/tools/run_pkg_cache_tests.py` |
| A `&mut T` could not be passed where `&T` is expected | `E0306` | accepted as a shared view for the call | `memory/shared_reborrow.lore` |
| `f(s.a, s.b)` and reads through `&S` of `&mut` fields were refused even when both parameters are shared | `E0402`, `E0404` | accepted; writing or mixing `&mut` and `&` is still refused | `memory/shared_view_fields.lore`, three diagnostics tests |
| No way to write a carriage return, so no HTTP | `E0104` | `\r` | `syntax/string_escape_cr.lore` |
| `lore fmt` wrote `& mut T` for a reference after a comment | changed code | keeps `&mut T` | `tests/tools/run_tool_tests.sh` |
| `lore test` copied a test elsewhere, so it could not import its package, and it treated every module in a directory as a test | `E0341`, `E0315` | compiled in place; only files with directives or a `_test.lore` name | `tests/tools/run_tool_tests.sh` |
| `lore test` ignored leading spaces in `// expect:` lines, so `string_format_specifiers.lore` failed there | false failure | compared exactly, like `tests/run-tests.sh` | same |
| `Vec` held only scalars and `str` (item 2) | `E0343` inside `vec.lore` | holds structs, enums, drop types, and nested `Vec`; all 12 `TODO(vec-of-struct)` sites in `benchmarks/realworld` and `examples/projects` upgraded | `tests/conformance/collections/`, `realworld-test`, `run_projects.py` |
| Heap `str` and recursive boxed enums/structs were never freed in native programs (item 19) | 1M strings leaked 64 MB; `http` peaked at 458.7 MB | recursive boxes freed via `drop`; heap `str` freed via hidden atomic refcount; `http` peaks at 1.7 MB (`logs` 53.1 MB) | `memory/recursive_box_free.lore`, `memory/str_heap_free.lore`, `concurrency/str_rc_threads.lore` |
| `Vec` was neither `Send` nor `Share` (item 24) | `E0332` | `impl[T: Send] Send for Vec[T]` and `impl[T: Share] Share for Vec[T]` | `concurrency/vec_moves_to_threads.lore` |
| Native backend code was 27x slower than C (item 29) | 27.3x C geomean (`render` 50.5x C) | 2.24x C geomean (`render` 1.4x C, `script` 8.9x C, `query` 2.1x C) | `make bench-realworld` |
| Channel hand-off overhead in `pipeline` (item 27) | 1.88 s CPU (1.2x C; Go 0.195 s) | 1.00 s CPU (0.7x C; Go 0.195 s), 0.12 s wall vs C 0.39 s | `concurrency/chan_spin_stress.lore`, `make bench-realworld` |
| Split-C compile time grew faster than program size (item 31) | 4.31x C geomean; `query` 2.11 s | 1.62x C geomean (`lore-native` 0.34x C); `query` 0.342 s (1.1x C) | `tests/tools/run_c_units_tests.py`, `make bench-realworld`, `make bench-strict` |
| Functions with internal `try`/`catch` were still `may_throw`, so callers duplicated unwind cleanup and deferred/destructor calls were `E0369` | `query` main emitted a ~68 KB C body with per-call cleanup; `defer { safe_try(...) }` was `E0369` | throws and throwing calls in a try body are caught locally; only the catch body propagates effects; callers emit no exception checks and deferred calls are allowed | `errors/try_catch_caught_effect.lore`, `tests/tools/run_c_units_tests.py` |
| Exception-frame functions inlined `rt_set_loc` at every potentially trapping instruction | `script`/`logs`/`query` C had hundreds of inlined TLS updates; `script` cc time 0.46 s, runtime 1.21 s | cache `RtTrapFrame *lore_loc` after `rt_frame_enter`, write `line`/`col` directly, and refresh through `rt_frame_current()` around suspending calls for task migration; `script` runtime 0.99 s | `tests/debug/run-debug-tests.sh`, `tests/golden/c/*_o0.c`, `make bench-realworld` |
| Rename left old hard-coded name lengths (`lore_buf_zero`, `__lore_init/fini/drop/retain`) | `logs`/`script` split builds failed with undeclared `lore_buf_zero`; IR goldens differed | full names emitted and `lore_buf_zero` declared in every unit that uses it; `str_starts_with` example/test uses matching prefix `lo` | `tests/golden/check-goldens.sh`, `tests/tools/run_c_units_tests.py`, `tests/conformance/stdlib/string_math.lore` |
| Library modules, test functions, and `tests/` package imports (items 32–33) | `E0315`/`E0341` | `@test` runner, mainless `check`, mainless library `build` objects/`--emit` views, root/`src/` imports | `tests/tools/run_tool_tests.sh`, `syntax/test_attribute.lore` |
| Tool flags, lint, and fmt comment indentation (items 34–36) | `--lto`/`--help` errors; empty-match and `vec_pop` warnings; column-0 parameter continuations | accepted/clean/indented | `tests/tools/run_tool_tests.sh` |
| Missing literals and match patterns (items 13, 16) | `E0202`/`E0352`; single-literal integer match only | hex ints, `\xNN`, `[v; N]`, multi-line/raw strings, `f32`/`f64` constants, trailing commas; named/range/`|` integer patterns | `syntax/hex_literals.lore`, `syntax/string_forms.lore`, `syntax/array_repeat_trailing.lore`, `syntax/match_ranges_alts.lore`, `semantics/const_float.lore` |
| Generic constructors, calls, methods, and local annotations needed explicit type arguments (item 11) | `E0342` | context/argument inference for omitted type arguments, including nested recursive struct/enum literals and local annotations (`Box b = Box { value: 1 }`, `Outer o = Outer { inner: Inner { x: 1 } }`, `Box b = Box::Full(7)`, `vec_push(&mut v, 1)`, `x.to_i64(true)`), declaration/kind-matched constructor ambiguity, bounds checks, `E0342` when uninferrable, explicit args preserved | `semantics/generic_inference.lore`, `semantics/generic_method_inference.lore`, `semantics/generic_annotation_inference.lore`, `semantics/generic_nested_inference.lore`, `modules/generic_constructor_ambiguity.lore`, `diagnostics/e0342_method_inference.lore`, `diagnostics/e0342_nested_generic_inference.lore`, `diagnostics/e0363_inferred_method_bound.lore` |
| Temporary borrows accepted only Copy values (item 9) | `E0405` | non-Copy call/method/struct-literal/enum-variant temporaries are materialized, borrowed, and destroyed at full-expression end | `memory/temp_borrow_noncopy.lore` |
| `defer` could not reference non-Copy outer values (item 10) | `E0357` | read/borrow/mutate/overwrite/move non-Copy outer values with LIFO destructor interleaving and drop-flag clearing on moves | `memory/defer_outer_vec.lore`, `memory/defer_outer_drop_order.lore`, `memory/defer_outer_move.lore`, `memory/defer_outer_mutate.lore` |
| All modules shared one namespace, including private helpers (item 18) | `E0302` for same-named private declarations in different modules | non-`pub` declarations are independently scoped per module; own-private lookup precedes visible `pub`/prelude/builtins; flat shared `pub` namespace is intentional design (duplicate `pub` names remain `E0302`) | `modules/private_helpers.lore`, `diagnostics/e0302_public_duplicate_module.lore` |
| No view of part of a `Vec` (item 15) | functions took the vector plus start and end; slices existed only for arrays | checked `&[T]`/`&mut [T]` views over the full `Vec[T]` element set (structs, enums, nested collections, drop-managed types) for local/field/nested/global/reference stable Vec places, with Copy field reads, `&s[i]`/`&mut s[i]` element refs, reference-returning helpers, mutation, lexical call-result slice locals, and borrow checking | `memory/vec_slices{,_struct,_enum,_nested_collections,_drop,_bases}.lore`, `memory/slice_call_init.lore`, `memory/vec_slice_ref_trap_oob.lore`, `diagnostics/*vec_slice*.lore` |
| Generic constructors and calls needed explicit type arguments (item 11) | `E0342` | context/argument inference for omitted type arguments (`Result::Ok(1)`, `vec_push(&mut v, 1)`, `vec_new()`) | `semantics/generic_inference.lore` |
| Nested field assignment/compound update required a direct `&mut` borrow | rejected/needed workaround | `o.i.x = v`, `o.i.x += v` through locals, `&mut` refs, globals, and non-Copy fields write back once with single destruction across VM/C/LLVM/native/reference | `memory/nested_field_assignment.lore` |
| Temporary borrows accepted only Copy values (item 9) | `E0405` | non-Copy call/method/struct-literal/enum-variant, parenthesized, match-result, and nested field/index temporaries are materialized, borrowed, mutated through `&mut`, bounds-checked, and destroyed at full-expression end (traps skip cleanup) | `memory/temp_borrow_noncopy.lore`, `memory/temp_borrow_extended.lore`, `memory/temp_borrow_index.lore`, `runtime/trap_temp_borrow_index_oob.lore` |
| Local fixed-array elements could not be borrowed (`&a[i]`/`&mut a[i]`) | `E0405` | local, field, and reference-rooted fixed-array element borrows with `R0010` bounds traps, root borrow conflict tracking, reference-local init, and temporary array cleanup/mutation; reference-typed and global array elements stay `E0405` | `memory/array_element_borrow.lore`, `memory/array_element_borrow_ref.lore`, `runtime/trap_array_element_borrow_oob.lore`, `diagnostics/e0402_array_element_borrow_conflict.lore`, `diagnostics/e0405_array_ref_element.lore`, `diagnostics/e0405_global_array_element.lore` |
| Nested fields could not be moved out by value (`o.m.inner`) | `E0407` | direct-local nested field moves track nested move paths across snapshots/control flow, keep disjoint siblings usable/borrowable, clear moved paths recursively on reassignment, and clear the moved source subobject so no double drop occurs across VM/C/LLVM/native NIR/reference; moves through references/globals and out of drop-managed aggregates keep `E0407`/`E0349` | `memory/nested_field_move.lore`, `memory/nested_field_move_cleanup.lore`, `diagnostics/e0401_nested_field_use_after.lore`, `diagnostics/e0349_nested_field_move_drop.lore`, `diagnostics/e0407_nested_field_through_ref.lore`, `diagnostics/e0407_nested_field_global.lore` |
| `defer` could not reference non-Copy outer values (item 10) | `E0357` | read/borrow/mutate/overwrite/move non-Copy outer values including reference-containing aggregates whose references outlive the defer (unsound references `E0408`), precise observed field/index paths so disjoint moves/mutations are allowed while overlapping moves stay `E0357`, LIFO destructor interleaving and drop-flag clearing on moves | `memory/defer_outer_vec.lore`, `memory/defer_outer_drop_order.lore`, `memory/defer_outer_move.lore`, `memory/defer_outer_mutate.lore`, `memory/defer_ref_aggregate.lore`, `memory/defer_path_precision.lore` |
| `defer` paths coalesced after eight fields or at any index | disjoint deep/sibling paths or elements were treated as overlapping | observed paths track field and index segments up to 64 levels, constant literal indexes are exact, dynamic indexes conservatively overlap all elements at that level, and reference-store overlap uses the same rules | `memory/defer_path_deep.lore`, `memory/defer_index_paths.lore`, `diagnostics/e0357_defer_deep_field_move.lore`, `diagnostics/e0408_defer_index_unknown.lore` |
| All modules shared one namespace, including private helpers (item 18) | `E0302` for same-named private declarations in different modules | non-`pub` declarations are independently scoped per module; `pub` keeps the shared namespace; own-private lookup precedes visible `pub`/prelude/builtins | `modules/private_helpers.lore` |
| No view of part of a `Vec` (item 15) | functions took the vector plus start and end; slices existed only for arrays | `&v[..]`/`&mut v[..]` and `&v[lo..hi]`/`&mut v[lo..hi]` return checked `&[T]`/`&mut [T]` views over the vector's live slots, with open ranges and borrow checking | `memory/vec_slices.lore`, `memory/vec_slice_trap_*.lore`, `diagnostics/*vec_slice*.lore` |
| Recursive enums could only be consumed by value (item 6) | `match (e)` on `&E` was `E0326`, `match (*e)` was `E0407` | reference matches read the enum where it lives; Copy payloads bind by copied value, other payloads bind as arm-scoped `&P` views, so a recursive enum is walked repeatedly | `memory/match_reference_walk.lore`, `memory/match_reference_payloads.lore` |
| Reference trap/exception backtraces exposed private-namespace `$pN` keys (item 37) | `in trap_boom$p2` while the compiler reported `in trap_boom` | mangled private functions retain their source name for backtrace frames, matching compiler frame reports | `modules/private_trap_frames.lore` |

## Ownership and borrowing

**1. A field cannot be borrowed** — **fixed** (`&mut d.a` and other field paths
are accepted; see `tests/conformance/memory/field_borrows.lore`). Array-field
indexed assignment and compound updates (`s.h[i] = v`, `s.h[i] += v`, including
through references and global structs) are now accepted as well
(`tests/conformance/memory/field_array_index.lore`, VM/C/native/reference), and
nested field assignment/compound update (`o.i.x = v`, `o.i.x += v` through
locals, references, globals, and non-Copy fields) writes back without double
drops (`tests/conformance/memory/nested_field_assignment.lore`,
VM/C/LLVM/native/reference).

```c
struct D { Vec[i32] a; }
i32 main() {
    D d = D { a: vec_new[i32]() };
    vec_push[i32](&mut d.a, 3);
    return 0;
}
```

**2. `Vec` holds only scalars and `str`** — **fixed** (see table above). All
twelve `TODO(vec-of-struct)` sites in `benchmarks/realworld` and
`examples/projects` now use `Vec[Struct]` directly (and `tinylang` uses
`Vec[Vec[Value]]`).

**3. No two-phase borrows.** All of these are `E0402`:

```c
vec_push[i64](&mut v, vec_len[i64](&v));
f(s, s.n);                 // s is &mut S, n an i64 field
add(s.a, s.b);             // void add(&mut i64 x, &i64 y), different fields
log_push(s, $"at {s.clock}");
```

Each needs a local variable first. The three projects have several dozen of these.

**4. A value moved in a branch that returns counts as moved afterwards** — **fixed**
(move state is path-sensitive: branches that definitely exit no longer poison
following code; `tests/conformance/memory/path_sensitive_moves.lore`). Original
report:

```c
V f(bool c) {
    V v = V { a: 1 };
    if (c) {
        return v;
    }
    return V { a: v.a + 1 };   // E0401: use of moved value
}
```

`spec/05-statements.md` says so ("moved if it was moved in either branch"), but the
code after the branch can only run when `v` was not moved. `tinylang` copies values
to get around it.

**5. `d = push(d, i)` in a loop is `E0401`** — **fixed** when the moved local is
reassigned by the same assignment (`tests/conformance/memory/loop_move_assign.lore`).

**6. Recursive enums can only be consumed** — **fixed** with *reference
matches*: `match (e)` for `e: &E` or `&mut E`, `match (*e)`, and an enum field
or element place reached through a reference (`r.f`, `sl[i]`) inspect the
referenced value without moving, consuming, or dropping it, in both match
statements and match expressions. Copy payloads bind by copied value; any
other payload binds as an arm-scoped shared reference `&P` to the payload
inside the enum, so a recursive `Expr` tree can be walked any number of times
(`Expr::Add(l, r) => eval(l) + eval(r)` with `eval(&Expr)`); writing through
such a binding is `E0404`, moving out of it is `E0407`, escaping the arm is
`E0408`, and binding a payload holding `&mut` is still `E0402`
(`tests/conformance/memory/match_reference_walk.lore`,
`memory/match_reference_payloads.lore`). `tinylang`, `query` and `json` still
use node numbers in vectors, since rewriting them was not part of this fix.
Original report:

```c
enum Expr { Num(i64), Add(Expr, Expr) }
i64 eval(&Expr e) { match (e) { Expr::Num(n) => n, Expr::Add(l, r) => eval(l) + eval(r) } }  // was E0326
```

**7. Nothing can look inside an `Option` or `Result` without consuming it** —
**fixed** with borrowed helpers `option_is_some_ref`, `option_is_none_ref`,
`option_unwrap_or_ref`, `result_is_ok_ref`, `result_is_err_ref`, and
`result_unwrap_or_ref` (`tests/conformance/stdlib/option_ref_helpers.lore`).

**8. Structs are never `Copy`** — **fixed** for opt-in `@copy` plain-data structs
with scalar fields (`tests/conformance/semantics/copy_struct.lore`). Other structs
remain move-only.

**9. A temporary cannot be borrowed** — **fixed** for Copy and non-Copy call,
method, struct-literal, enum-variant, parenthesized, and match-result
temporaries, plus nested field/index places of temporaries (for example
`&mk().f`, `&mk().inner.f`, and `&mut mk().a[i]`), and for local/field/reference
fixed-array elements (`&a[i]`/`&mut a[i]`, with `R0010` bounds checks and root
borrow tracking; reference-typed elements and global-array elements stay
`E0405`), including `rd(&mk())`
(`tests/conformance/semantics/temp_borrow.lore`,
`tests/conformance/memory/temp_borrow_noncopy.lore`,
`temp_borrow_extended.lore`, `temp_borrow_index.lore`,
`array_element_borrow.lore`, `array_element_borrow_ref.lore`,
`runtime/trap_temp_borrow_index_oob.lore`,
`runtime/trap_array_element_borrow_oob.lore`). A borrowed non-Copy temporary
lives through the enclosing call/statement, can be mutated in place through
`&mut` nested places, traps `R0010` on an out-of-bounds index borrow, and is
destroyed at the end of the full expression in reverse creation order,
including `?`/exception cleanup while traps skip destructors.

**Nested field moves** — **fixed** for nested non-Copy field paths rooted at a
direct local aggregate (`o.m.inner`, reassignment, sibling reads/moves/borrows,
and cleanup-bearing fields): sema records nested move paths in snapshots and
control-flow merges, lowering clears the exact moved subobject recursively and
VM zero values are typed zero aggregates so no double drop occurs; VM/C/LLVM/
native NIR and the reference interpreter agree. Moves through references,
globals, or other non-local roots stay `E0407` and moving fields out of
destructor-managed aggregates stays `E0349`
(`tests/conformance/memory/nested_field_move.lore`,
`nested_field_move_cleanup.lore`, `diagnostics/e0401_nested_field_use_after.lore`,
`diagnostics/e0349_nested_field_move_drop.lore`,
`diagnostics/e0407_nested_field_through_ref.lore`,
`diagnostics/e0407_nested_field_global.lore`).

**10. `defer vec_free[i64](&mut v);` is `E0357`** — **fixed**. Deferred bodies
may read, borrow, mutate, overwrite, or move non-Copy outer values, while LIFO
cleanup keeps them live before their automatic destructors; moves clear the
drop flag (`tests/conformance/memory/defer_outer_vec.lore`,
`defer_outer_drop_order.lore`, `defer_outer_move.lore`,
`defer_outer_mutate.lore`). Non-Copy outer aggregates containing references are
allowed when their observed references point to storage declared before the
defer (or parameters/external storage) so they outlive deferred execution;
local/temporary references stored into observed values unsoundly are `E0408`.
Observed field/index paths are tracked precisely: field paths deeper than
eight levels and fixed-array index segments are recorded (constant literal
indexes exactly; dynamic indexes conservatively overlap every element at that
level, and paths deeper than 64 segments keep their protected prefix). Later
moves overlapping an observed path are `E0357`, while moves/mutations of
disjoint fields or provably distinct constant indexes are allowed, and
reference-store checks use the same overlap
(`tests/conformance/memory/defer_ref_aggregate.lore`,
`defer_path_precision.lore`, `defer_path_deep.lore`, `defer_index_paths.lore`,
`diagnostics/e0408_defer_ref_reassign.lore`,
`diagnostics/e0357_defer_nested_field_move.lore`,
`diagnostics/e0357_defer_deep_field_move.lore`,
`diagnostics/e0408_defer_index_unknown.lore`).

## Types and expressions

**11. Constructors need their type arguments** — **fixed** for contextual
omission across constructors/literals, generic function and method calls, and
local variable annotations: `return Result::Ok(1);` in a `Result[i32, str]`
function, generic calls such as `vec_push(&mut v, 1)`, `vec_len(&v)`, and
`vec_new()` in a `Vec[i32]` initializer, generic method calls inferred from
expected result/receiver/arguments with trait-bound checks and `E0342` when
uninferrable (`x.to_i64(true)`, `x.convert()`), and local declarations such as
`Box b = Box::Full(7);`, `Pair p = Pair { a: 1, b: 2 };`, and `Vec v =
vec_one(4);` inferring omitted annotation arguments from their initializer
(`tests/conformance/semantics/generic_inference.lore`,
`generic_method_inference.lore`, `generic_annotation_inference.lore`,
`diagnostics/e0342_method_inference.lore`,
`diagnostics/e0363_inferred_method_bound.lore`). Nested omitted annotations and
struct/enum literals infer recursively through expected field/payload types:
`Box b = Box { value: 1 };`, `Outer o = Outer { inner: Inner { x: 1 } };`,
nested enum constructors, and nested generic call/method arguments
(`tests/conformance/semantics/generic_nested_inference.lore`), while
same-named private enum/struct constructors match their declaration/kind rather
than aliasing visible `pub` templates
(`tests/conformance/modules/generic_constructor_ambiguity.lore`). Explicit type
arguments keep working at every level; uninferrable forms report `E0342`
(`tests/conformance/diagnostics/e0342_nested_generic_inference.lore`), and
except for local variable annotations, type positions still require explicit
arguments (rules in `spec/03-types.md` §03.16).

**12. `?` needs equal success types** — **fixed**: only the error type must
convert via `From` (`tests/conformance/errors/try_success_mismatch.lore`).

**13. Missing literals** — **fixed**: hexadecimal integers `0x`/`0X`,
`[value; N]` repeats, `\xNN` escapes, multi-line `"""..."""` and raw
`r"..."`/`r#"..."#` strings, `f32`/`f64` constants, and trailing commas in
enums, calls, parameters, type arguments, arrays, struct literals, and match
arms (`tests/conformance/syntax/hex_literals.lore`,
`tests/conformance/syntax/string_forms.lore`,
`tests/conformance/syntax/array_repeat_trailing.lore`,
`tests/conformance/semantics/const_float.lore`).

**14. No 8-bit integers and no bytes-to-text conversion** — **fixed**. `i8`
and `u8` work end-to-end (literals/ranges, arithmetic with `R0002` overflow or
byte wrapping, bitwise/shift/compound operators, casts, `print_i8`/`print_u8`,
interpolation, constants/globals, handles, structs/arrays/slices/`Vec`, FFI),
with 1-byte compact `Vec[u8]`/`Vec[i8]` slot layout on the C, LLVM, and direct
native backends. The VM also stores compact byte payloads with a written
bitset for u8/i8 buffers: unwritten slots still trap `R0000`, shared `&T`
references use one stable shadow `Value` cell per referenced index (reused per
index and updated by compact stores/replaces/pushes), while slice views,
mixed-type accesses, and mutable references promote the buffer to tagged
`Value` slots. Compact capacity is guarded at `UINT32_MAX - 7` (headroom so
bitset rounding cannot wrap a 32-bit `size_t`; overflow/oversized promotion
traps `R0013`), intentionally larger than the tagged `Value[]` limit of
`UINT32_MAX / sizeof(Value)` elements, so its `Vec[u8]`/`Vec[i8]` memory is
byte-sized until tagged identity is needed. `text::string` adds
`str_from_byte(u8)` and `str_from_bytes(&[u8])`, and `text::stringbuf` adds
`str_from_bytes_vec(&Vec[u8])` (`tests/conformance/types/i8_u8.lore`,
`tests/conformance/memory/vec_u8_slots.lore`,
`tests/conformance/memory/compact_u8_shared_refs.lore`,
`tests/conformance/memory/compact_u8_mut_ref_promotion.lore`,
`tests/conformance/runtime/trap_compact_reserve_overflow.lore`,
`tests/conformance/stdlib/string_bytes.lore`).

**15. No view of part of a `Vec`** — **fixed** (see table above): `&v[..]`,
`&mut v[..]`, and `&v[lo..hi]`/`&mut v[lo..hi]` produce checked slice views
over a `Vec[T]`'s live slots (with open ranges `[..]`, `[lo..]`, `[..hi]`);
views share the existing `{ptr, len}` slice representation across all
backends. Slices now cover the full `Vec[T]` element set — structs, enums,
nested `Vec`/array collections, and drop-managed types — without moving or
destroying elements through a borrowed view: Copy field reads and nested
fields, `&s[i]`/`&mut s[i]` element references and reference-returning helpers
such as `slice_at`, loops, passing to functions, and mutation/field updates
through `&mut [T]` (replacement destroys the old value once); moving a
non-Copy element value out of a view is `E0407`. Slice bases cover local
`Vec`s, nested struct fields, global `Vec`s/fields in single-threaded
programs, `&Vec`/`&mut Vec` references, dereferenced references, and
call-returned references, and local slice bindings may initialize from
Vec-slice expressions or slice-returning call results with lexical argument
borrows (removing the unnecessary call-result `E0408`). Bounds checks trap
`R0010` for indexing, ranges, and element references on VM, C, LLVM, direct
native, and reference backends. Remaining limits: slice element types still
cannot be references, slices, or `Thread` (matching `Vec[T]`), a by-value
temporary `Vec` result cannot be sliced directly, and reference locals still
cannot be initialized from a call result (call results can be matched/indexed
directly or passed as arguments). Original report: slices existed only for
arrays, so functions took the vector, a start and an end.

**16. `match` on integers takes single literals only** — **fixed**: named
constants, `a..b`, `a..=b`, and `|` alternatives are accepted
(`tests/conformance/syntax/match_ranges_alts.lore`).

**17. `loop { ... }` without `break` is not accepted as the end of a function** —
**fixed**: a loop with no `break` satisfies guaranteed return
(`tests/conformance/semantics/loop_guaranteed_return.lore`).

**18. All modules share one namespace**, private functions included. Two modules
with a private `list_push` give `E0302`, so helpers carry a module prefix —
**fixed for private declarations**: non-`pub` declarations are module-private
and independently scoped (same-named private functions, types, constants,
globals, traits, impls, prototypes, and drop declarations coexist), and
own-private lookup resolves before visible `pub`/prelude/builtins
(`tests/conformance/modules/private_helpers.lore`). The flat shared `pub`
namespace is **intentional design, not a remaining bug**: imports introduce no
module qualifier or alias, all loaded modules form one program with unqualified
public lookup, so two modules cannot export the same public name; the second
`pub` declaration is `E0302`
(`tests/conformance/diagnostics/e0302_public_duplicate_module.lore`).
Module-qualified names and import aliases are not part of M5, so this remains
intentional design rather than a deferred namespace feature. Libraries that
may be loaded together give public exports distinct (commonly module-prefixed)
names; private helpers need no prefix. Reference
trap/exception backtrace frames now preserve source names too
(`tests/conformance/modules/private_trap_frames.lore`).

## Strings and memory

**19. Strings and boxed enums are never freed in native programs** — **fixed**
(see table above). Recursive boxed enums/structs are freed automatically, and
heap-allocated `str` values carry a hidden atomic refcount. A 3M `$"item-{i}"`
loop now runs in ~12.5 MB RSS (flat) instead of leaking ~275 MB. Peak memory on
`http` fell from 458.7 MB to 1.7 MB and on `logs` from 405.5 MB to 53.1 MB.
A `StringBuf` builder (balanced chunk joining) is in `text::stringbuf`.

**20. Building a string longer than 65,535 bytes is a trap** — **fixed**: runtime
`str_concat` and interpolation support results up to 2,147,483,647 bytes across
VM, C, native, and reference execution (`tests/conformance/runtime/string_over_65535.lore`),
and `text::stringbuf` provides `StringBuf` (`tests/conformance/stdlib/string_buf.lore`).

## Library

**21. `Map` and `Set` search linearly** — **fixed**: `Map`/`Set` use a hashed
`KeyTable` index above eight entries; `vec_sort_i64`, `vec_binary_search_i64`,
`vec_at_i64`, `collections::heap` (`BinaryHeap`), and the `StringBuf` byte
buffer were added (`tests/conformance/stdlib/vec_sort_heap.lore`).

**22. No mathematics** — **fixed** with a pure-Lore `math` module:
`math_abs_f64`, `math_floor`, `math_ceil`, `math_sqrt`, `math_pow`, `math_sin`,
`math_cos`, `math_ln`, and `math_exp` (`tests/conformance/stdlib/math_f64.lore`).

**23. No `exit()`**, and no way to list a directory. The exit code must be returned
through `main`.

## Concurrency

**24. `Vec` is neither `Send` nor `Share`** — **fixed** (see table above).
`Vec[T]` now implements `Send` when `T: Send` and `Share` when `T: Share`.
(`render` still has each worker build its own scene because its worker loop was
not rewritten to share one.)

**25. Channels cannot be stored in arrays or vectors** — **fixed**: Copy
handles (`chan`/`mutex`/`atomic`) may be stored in fixed arrays, slices, and
`Vec[T]` (`tests/conformance/concurrency/channels_in_containers.lore`).

**26. `scope { spawn w(); }` is `E0331`** — **fixed**: unnamed scoped spawn is
accepted and the scope joins on exit (`tests/conformance/concurrency/scope_unnamed_spawn.lore`).
Value-returning channel receives `chan_recv_opt(chan[T]) -> Option[T]` and
`chan_try_recv_opt(chan[T]) -> Option[T]` also replace the dummy local needed
by the `&mut T` out-parameter: `chan_recv_opt` blocks while open and empty and
returns `None` when closed and empty, while `chan_try_recv_opt` never blocks
and returns `None` when empty or closed+empty; the received payload moves into
`Some` (`tests/conformance/concurrency/chan_recv_opt.lore`,
`tests/conformance/concurrency/chan_recv_opt_struct.lore`).

**27. `pipeline` channel hand-off overhead** — **improved** (beats C on CPU
and wall, beats Go on wall, still about 2x Go CPU). Bounded channels are now
lock-free multi-producer/multi-consumer rings: enqueue and dequeue positions
live on separate cache lines, each slot carries a release/acquire sequence tag
alternating `2*pos` (free) and `2*pos+1` (filled) so wrap is unambiguous even
at capacity 1 and non-power-of-two capacities, cells are cache-line padded for
capacities up to 4096 (`RT_CHAN_PAD_MAX_CAP`, at most 256 KiB of ring storage)
and otherwise use an 8-byte-rounded `8 + elem_size` stride, element payloads
are limited to 1 MiB (`RT_CHAN_MAX_ELEM_SIZE`; valid typed sizes are 1..1 MiB
with explicit size 0 normalized to 1), and the closed bit lives in the high
bit of the enqueue position so close linearizes with bounded send CASes and
drain waits for already-reserved in-flight slots. Unbounded queues keep their linked nodes
under a per-channel mutex with an atomic count/closed bit, and popped nodes are
still freed under that mutex. OS waiters spin up to 64 relaxations
(`RT_CHAN_SPIN`) on the next cell tag (or count/closed for unbounded), register
with a sequential-consistency fence, then park on per-direction futex wait
words on Linux (POSIX condition fallback
elsewhere); wake calls are skipped when no waiter is registered, condition
variables and per-channel mutexes are off the bounded fast path, and async task
waiters use per-channel task wait lists under `task_mu` with the same
registration protocol. Select arms try their action directly in cyclic
fairness order instead of locking for a separate readiness check, and global
select generation/condition updates remain gated on an active selector; the
task scheduler only scans active timers and signals idle workers. The TSan
build routes C11 fence helpers through `__sync_synchronize()` because GCC
rejects `atomic_thread_fence` under `-fsanitize=thread`. On the full
`make bench-realworld` run (best of 5 interleaved runs, same machine):
`pipeline 200000` Lore-C is `0.395` CPU / `0.045` wall seconds (`0.27x` C CPU,
`0.12x` wall; C `1.485`/`0.377`, Go `0.192`/`0.057`), and Lore-native is
`0.389`/`0.044`. That is down from `1.00` CPU / `0.12` wall before this change
and `1.88` CPU at the branch start (-61% CPU, -63% wall versus the previous
commit); `render`'s bounded-channel worker pipeline also fell from `1.151` to
`0.959` CPU. The remaining CPU gap to Go is structural: `spawn` creates one OS
thread per spawned function with `pthread` TLS, join/detach, and
thread-exception state (spec §10.1), whereas Go multiplexes goroutines on
runtime workers. Mapping `spawn` onto the existing stackful M:N async executor
was re-evaluated and rejected as unsound without changing documented
semantics: the async executor defaults to one cooperative FIFO worker (so
CPU-bound spawned workers would serialize or starve and deterministic
single-worker ordering would replace preemptive concurrent execution), tasks
may migrate and observe the worker's TLS instead of a dedicated per-spawn
thread copy (breaking `@thread_local`), tasks are not scope-joined, their
handles accept `task_cancel`/await semantics that spawned `Thread` handles
reject, fixed 512 KiB task stacks change deep-recursion behavior, and a
blocking syscall/FFI call inside a spawned function would park a scheduler
worker rather than one OS thread. Channel fast paths were optimized instead;
the M:N task scheduler remains an explicit opt-in for `async`
(`task_set_workers`). Remaining limits: idle consumer stages still spin-burn
CPU while a slower stage produces (parking them per item costs ~3x wall time
in futex wake latency), and bounded ring storage stays reachable from the
process-lifetime channel object instead of being freed at close+drain, which
keeps lock-free readers safe from reclamation races at the cost of retaining
the ring until process exit.

## Speed

**28. One `throw` slows the whole program** — **fixed**. C and native frame
tracking is per function (only functions whose bytecode contains `throw`,
`exc_check`, or `exc_take`, which lowering inserts transitively only for
callers that can propagate an exception), and the LLVM backend no longer
turns on frame entry/location tracking for the whole module when one function
throws. `tests/conformance/errors/throw_frame_scope.lore` plus the emitted
C/LLVM assertions in `tests/tools/run_tool_tests.sh` lock this in. Adding an
unreachable `if (arg_count() == 9) { throw ...; }` to `main` now measures
within noise: `json` 0.307 vs 0.306 s, `lz` 0.226 vs 0.223 s, `roads` 0.609 vs
0.602 s on Lore-C; on LLVM `json` changed from 0.620 to 1.013 s (+63%) with
the old whole-module tracking and is 0.609 vs 0.611 s now.

**29. Native backend** — **improved 12x** (see table and
`benchmarks/results/realworld.md`). Geometric mean CPU time dropped from 27.3x C
to 2.24x C (`render` 50.5x to 1.4x, `json` 42.2x to 1.6x, `query` 54.9x to 2.1x,
`script` 162.7x to 8.9x), compiling at 0.32x C.

**30. `Vec` access costs more than the bounds check** — **improved**. Earlier
fixes stopped treating slot/field/scope opcodes as exception-capable so
`vec_at`-style helpers inline and receive check-elision/SSA passes, lowered
`assert` to an inline trap branch, added length-bounded raw slot operations
(`slot_load_len`, `slot_ref_len`, `slot_replace_len`, with proof-elided `_nc`
forms), and moved `Vec` hot paths onto them. This branch extends the range/
flow analysis with interned memory places: repeated struct-field loads such as
`Vec.len` share a tracked field-cell identity (local/parameter/global roots,
field paths, and reference-field dereferences), field stores and unknown
pointer/call mutations invalidate affected or all cells, relations between
locals and cells are carried through copies/equality closure, and CFG joins
keep only facts supported by every actually propagated predecessor (dead
`assert` paths no longer block single-predecessor replacement). Loop widening
is delayed 4 visits, the analysis budget covers functions up to 512 locals,
and final proof flags are cached with a function fingerprint so verification
does not re-run the analysis. This proves field-derived loop increments
(`i + 1` bounded by `v.len`), bounds across repeated `v.len` loads, and hot
`vec_push`/`vec_pop`/`vec_grow`/`vec_at`/`vec_replace` paths (combined
`if`/`else if` guards, single length-bounded access, no duplicate growth
overflow check). The default inlining threshold is 96 instructions, keeping
the small `Vec` helpers inline in the real-world programs. Measured on
full-size real-world inputs (paired best-of-11 CPU seconds on this machine,
baseline commit → this branch): `lz` 0.1976→0.1959 (-0.9%), `query`
0.1855→0.1816 (-2.1%), `roads` 0.5579→0.5562 (-0.3%), `json`
0.2821→0.2704 (-4.2%); the `benchmarks/vec` median fell relative to C from
1.067x to 1.049x (23.95/22.45 ms → 24.87/23.71 ms on the two runs; absolute
times vary with host noise). Remaining cost is capacity/growth checks around
push/pop/insert, element stride (`Vec[i32]` 4 bytes, `i64` 8, `str` 16),
conservative field-cell invalidation across calls/unknown pointer writes, and
checked user arithmetic not bounded by intervals; C/Rust still compile to
unchecked arithmetic and Rust with bounds checks is 0.8-1.3x C. VM u8/i8
buffers now use compact byte payloads plus a written bitset, with shared
references served by per-index shadow `Value` cells and promotion only for
slice/mixed-type/mutable use. Field/optimizer
regression fixtures: `tests/conformance/optimizer/field_len_bounds.lore`,
`field_len_mutation.lore`, `vec_len_bounds.lore`, `vec_slot_ref.lore`, and
`tests/conformance/memory/vec_u8_slots.lore`.

**31. Compile time grows faster than program size** — **improved** (see
`benchmarks/results/realworld.md`). Default C builds emit only functions
reachable from entry points, exports, and initializers, dropping inlined
originals and unused standard-library helpers. Large programs are divided into
at most 64 units of neighbouring live functions (functions larger than the unit
target are isolated in their own unit, and a tiny final block no longer merges
back into an isolated oversized unit), compiled largest-first across up to 16
processes (default the number of processors), with boundaries independent of
`-j` and of body-size edits in other blocks; per-unit cache keys are the unit's
C text, so an edit recompiles only its block. Units declare only the names and
strings their text uses, including the `lore_buf_zero` sentinel.

Exception-effect analysis now recognizes that throws and throwing calls in a
`try` body are caught locally, so only the catch body makes a function
`may_throw`. This removed the duplicated unwind cleanup and propagation checks
from `query`'s main routine (its generated C body fell from ~68 KB to ~15 KB)
and allows deferred/destructor calls to functions with internal `try`/`catch`.
Functions that track exception frames now cache the `RtTrapFrame *` after
`rt_frame_enter` and write `line`/`col` directly instead of inlining
`rt_set_loc` at every trap site, cutting generated C size, C compile time, and
runtime location-update overhead on `query`, `script`, and `logs`.

`lore-c` compile-time geometric mean dropped from `4.31x` C at the baseline
(`3.31x` before live-only split units, `1.72x` before this change) to `1.62x` C,
and `lore-native` is `0.34x` C. `query` dropped from `2.11` s (`6.6x` C;
`1.50` s measured on HEAD before split units, `0.525` s / `1.6x` C before this
change) to `0.342` s (`1.1x` C, C `0.326` s) best of 3 builds; `script` fell
from `0.485` s (`2.7x` C) to `0.356` s (`2.1x` C), `logs` from `0.435` s to
`0.290` s, and `exchange`/`checksum`/`pipeline` remain dominated by fixed front
end and optimizer time plus checked generated C. The cached frame pointer is
refreshed around suspending calls so tasks that migrate to another worker thread
keep updating the current thread's frame stack. Remaining limit: a single
oversized function is still emitted as one C function in an isolated unit (no
internal body splitting); after removing the duplicated cleanup, `query`'s
largest unit is ~77 KB C and checked generated C still takes about 1.0-2.5x C
depending on the program (geomean `1.62x`).

## Tools

**32. `lore check`/`lore test`/`lore build` on a module without `main`** —
**fixed**: `@test` marks a void zero-argument function; `lore test`
synthesizes an entry calling each `@test` function in declaration order, and
`lore check`/`lore build`/`lore lint`/LSP accept any semantically valid
mainless module as a library (including all-private modules and empty files;
`pub` exports and `@test` are not required). `lore build` emits a relocatable
library object (default C/LLVM/native backends, no `main` wrapper/symbol, no
link step) or the requested `--emit` view (`c`, `ir`, `header`, `proof`,
`proof-lean`, `cfg`, `llvm`, `obj`, `asm`), bypassing the executable/object
cache; `lore run` (VM and `--release`) and `lore verify` still require `main`
(`E0315`) (`tests/conformance/syntax/test_attribute.lore`,
`tests/tools/run_tool_tests.sh`).

**33. Tests in `tests/` cannot import package modules** — **fixed**: imports
under a package's `tests/` search beside the test, then the package root and
`src/`, in both the compiler and reference interpreter
(`tests/tools/run_tool_tests.sh`).

**34. `lore run --lto` and reference `--help`** — **fixed**: `run` accepts
`--lto` and `--help`; the reference interpreter accepts `run --help`
(`tests/tools/run_tool_tests.sh`).

**35. Lint `W0106` on empty match arms and `W0103` on discarded `vec_pop`** —
**fixed**: empty match arms are allowed and a discarded `vec_pop(...)` is
exempt from the ignored-value warning (`tests/tools/run_tool_tests.sh`,
`docs/reference/errors.md`).

**36. `lore fmt` parameter-list continuation comments** — **fixed**: lines
following an inline comment inside a parameter list are indented to the
opening parenthesis (`tests/tools/run_tool_tests.sh`).

**37. Reference trap/exception frames exposed private-namespace `$pN` keys** —
**fixed**: the reference interpreter's private-namespace mangler now records
source function names and backtrace frames report `in trap_boom`, matching the
compiler for colliding private functions in different modules
(`tests/conformance/modules/private_trap_frames.lore`).
