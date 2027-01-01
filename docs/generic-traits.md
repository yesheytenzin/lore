# Generic Traits, Associated Types, Generic Impls and Generic `From`

This document covers the static-dispatch generics slice implemented in the
frontend/mono/IR/VM/native backends (checklist #26/#29). Existing concrete
traits, `Box[T]`, array returns and concurrency behaviour are unchanged.

## Syntax

```lore
trait Convert[T] {
  type Out;
  fn value() -> T;
  fn out() -> Out;
}

struct Boxed[T] { v: T }

impl[T] Convert[T] for Boxed[T] {
  type Out = bool;
  fn value() -> T { return self.v; }
  fn out() -> bool { return true; }
}

fn ask[U: Convert[i32]](b: U) -> i32 { return b.value() + 1; }
```

- Traits may declare type parameters (`trait Convert[T]`), associated types
  (`type Out;`), and bounds with type arguments (`U: Convert[i32]`).
- Impls may be generic (`impl[T] Trait[T] for Boxed[T]`) with associated-type
  bindings (`type Out = bool;`) and generic methods (`fn wrap[U](x: U) ->
  Boxed[U]`).
- Generic impl bodies and generic methods are checked with impl/method type
  parameters in scope; impl signatures are checked against trait signatures
  after substituting trait type arguments and associated-type bindings.
- Coherence rejects duplicate impls and generic/concrete overlap for the same
  `(trait, type)` with `E0100`; missing/extra associated bindings and
  signature mismatches are `E0200`; trait/bound/type arity errors are `E0201`.
- Explicit method type arguments are accepted in call syntax (`c.put[bool](true)`), checked for arity (`E0201`), inferred when omitted, and threaded through monomorphization into a concrete per-specialization function.
- Generic trait default bodies are cloned/substituted onto concrete and generic impls; an impl generic parameter such as `U` in `impl[U] Show for U` can call sibling trait methods through the impl's own trait during checking.
- Generic `From` conversions use an impl-level type parameter:

```lore
impl[T] From for WrapErr[T] {
  fn from(x: T) -> WrapErr[T] { return WrapErr[T](x); }
}
```

  At a `?` site, the destination error type is unified with the impl target
  (`WrapErr[T]`) to infer `T`; the impl is specialized into a concrete impl
  and picked up by the existing IR/VM/native `From` conversion lookup.

## Blanket impls, orphan rules and trait objects

- **Blanket impl specialization**: blanket impls (`impl[U] Trait for U`)
  resolve generic bounds, method calls, associated-type projections, and
  trait-object coercions through specificity-ordered selection:
  1. Concrete impl (`impl Trait for S`, specificity 2)
  2. Parameterized nominal/compound impl (`impl[T] Trait for Boxed[T]`,
     specificity 1)
  3. Blanket impl (`impl[U] Trait for U`, specificity 0)
  A concrete or parameterized nominal impl may intentionally specialize a
  blanket impl of the same trait regardless of declaration order. Truly
  ambiguous overlaps — duplicate impls, two blanket impls of the same trait,
  or overlapping non-blanket impls (such as `impl[T] Convert[T] for Boxed[T]`
  vs `impl Convert[i32] for Boxed[i32]`) — are still rejected with `E0100`.
  Cross-trait method name collisions remain ambiguous (`E0200`).
- Orphan checking is source-module based: an impl must be in the module that
  defines the trait or the implementing nominal type (`Box[T]` is judged by
  its element). Foreign trait/foreign type impls report `E0200`, including
  blanket impls of a foreign trait.
- **Trait objects (`dyn Trait`, `dyn Trait[T]`, `dyn Trait[Item = U]`)** use a
  closed-world tagged representation: monomorphization keys each distinct
  trait-object instantiation by `(trait, canonical type args, sorted
  associated-type bindings)`, collects the concrete types coerced into it
  (including types propagated through supertrait upcasts), emits a synthetic
  enum with one payload variant per concrete type, wraps each concrete value in
  its variant, and rewrites `obj.method(...)` to a synthetic dispatch function
  that matches the tag and invokes the concrete impl (using direct per-impl
  dispatch functions for generic traits so a concrete type implementing both
  `Convert[i32]` and `Convert[bool]` dispatches without ambiguity). This lowers
  entirely through existing enum/match/call IR, giving VM, direct x86-64,
  fast-dev, ARM64 and LLVM parity while preserving static generic dispatch.
- **Associated types on trait objects**: traits with associated types require
  explicit bindings in trait object types (`dyn Getter[Item = i32]`,
  `dyn Mapper[i32, Out = i32]`; omitting a required binding reports `E0200`,
  and coercing a concrete type whose associated-type binding disagrees reports
  `E0200`). Associated-type projections are supported on trait objects and
  trait-object type aliases (`dyn Getter[Item = i32]::Item`, `IntGetter::Item`).
- **Supertrait upcasts**: calling supertrait methods directly on `dyn Sub`
  works transitively across supertrait hierarchies (including generic
  supertraits `trait Sub[T]: Base[T]`). `dyn Sub` coerces implicitly to
  `dyn Super` and also supports explicit `as dyn Super` casts; monomorphization
  propagates concrete variants along upcast edges to fixpoint and emits a
  tagged-enum converter function `__lang_dyn_upcast_<src>_to_<dst>`. Upcasting
  to an unrelated trait is rejected with `E0200`.
- Object-safety is checked with `E0200`: generic methods (`fn m[U](...)`)
  remain rejected on trait objects (including on supertraits); wrong generic
  trait arity is `E0201`; a concrete value without a matching impl is rejected
  at coercion with `E0200`.
- Trait objects cannot be implemented directly (`E0200`).

## Lowering

- **Concrete generic impls**: monomorphization clones the generic impl with
  substituted target/parameter/return types and a cloned body; it is appended
  as a concrete impl item and skipped by second-pass sema/mono templates, then
  lowered like any concrete impl to hidden per-impl functions in IR/VM/direct
  x86-64/ARM64/fast/LLVM (`impl_method_ir_name`).
- **Generic impl methods**: at a concrete receiver call, impl type arguments
  are inferred by unifying the impl target with the receiver, and method type
  arguments are inferred from arguments and the expected result type. A
  standalone concrete function with an explicit `self` parameter is
  instantiated and the call site is rewritten to a direct call, avoiding
  ambiguity between multiple specializations on the same receiver.
- **Generic bounds**: `mono_type_implements` matches both concrete and generic
  impl templates (with bound type arguments) during bound checking.
- **Associated types**: trait signatures substitute associated-type names with
  concrete impl bindings during conformance checking; impl method signatures
  and bodies may refer to the binding type directly. Generic-bound associated
  projections (`U::Item`, including through supertrait bounds) are resolved in
  all nested type positions (`Maybe[U::Out]`, `U::Out[2]`, `Box[U::Out]`,
  `dyn Getter[Item = U::Out]`), expression path/constructor positions
  (`U::Out::No`, `U::Out::Yes(v)`, `U::Out(a, b)`), and nested match pattern
  positions (`U::Out::Yes(v)`, `Maybe::Some(U::Out::Yes(v))`, `U::Out(a, b)`).

## Tests

- `tests/conformance/generics_traits.lore`, `generic_from.lore`
- `tests/conformance/err_generic_assoc_missing.lore`,
  `err_generic_assoc_extra.lore`, `err_generic_bound_arity.lore`,
  `err_generic_impl_conflict.lore`
- `tests/differential/corpus/generic_traits.lore` and
  `tests/vm/generic_traits.lore` run across VM, direct, ARM64/fast/LLVM engines.

## Tests (complete slice)

- `tests/conformance/generics_traits_complete.lore`,
  `tests/conformance/trait_objects.lore`,
  `tests/conformance/trait_objects_advanced.lore`,
  `tests/conformance/blanket_specialization.lore`,
  `tests/conformance/assoc_projections_nested.lore`
- `tests/conformance/err_explicit_method_arity.lore`,
  `tests/conformance/err_dyn_not_impl.lore`,
  `tests/conformance/err_dyn_assoc.lore`,
  `tests/conformance/err_dyn_assoc_mismatch.lore`,
  `tests/conformance/err_dyn_upcast_unrelated.lore`,
  `tests/conformance/err_dyn_generic_arity.lore`,
  `tests/conformance/err_blanket_duplicate.lore`
- `tests/vm/generics_traits_complete.lore`, `tests/vm/trait_objects.lore`,
  `tests/vm/trait_objects_advanced.lore`,
  `tests/vm/blanket_specialization.lore`,
  `tests/vm/assoc_projections_nested.lore`
  and matching `tests/differential/corpus/*.lore` fixtures

## Limitations / remaining work

- Dynamic dispatch uses a closed-world synthesized tagged enum rather than an
  open-world stable vtable ABI; generic methods on trait objects remain
  rejected (`E0200`).
