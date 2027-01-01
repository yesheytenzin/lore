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

- Blanket impls (`impl[U] Trait for U`) resolve generic bounds and method calls
  through the normal impl template matching path. Coherence rejects a blanket
  impl overlapping any concrete or other applicable generic impl of the same
  trait/type with `E0100`; there is no user-facing specialization override.
- Orphan checking is source-module based: an impl must be in the module that
  defines the trait or the implementing nominal type (`Box[T]` is judged by
  its element). Foreign trait/foreign type impls report `E0200`, including
  blanket impls of a foreign trait.
- `dyn Trait` trait objects use a closed-world tagged representation:
  monomorphization collects the concrete types coerced into the object, emits
  a synthetic enum with one payload variant per concrete type, wraps each
  concrete value in its variant, and rewrites `obj.method(...)` to a synthetic
  dispatch function that matches the tag and invokes the concrete impl. This
  lowers entirely through existing enum/match/call IR, giving VM, direct x86-64,
  fast, ARM64 and LLVM parity and preserving static generic dispatch.
- Object-safety is checked with `E0200`: generic traits, associated types,
  supertraits and generic methods are rejected for `dyn Trait`; a concrete
  value without a matching impl is rejected at coercion with `E0200`.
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
  and bodies may refer to the binding type directly.

## Tests

- `tests/conformance/generics_traits.lore`, `generic_from.lore`
- `tests/conformance/err_generic_assoc_missing.lore`,
  `err_generic_assoc_extra.lore`, `err_generic_bound_arity.lore`,
  `err_generic_impl_conflict.lore`
- `tests/differential/corpus/generic_traits.lore` and
  `tests/vm/generic_traits.lore` run across VM, direct, ARM64/fast/LLVM engines.

## Tests (complete slice)

- `tests/conformance/generics_traits_complete.lore`,
  `tests/conformance/trait_objects.lore`
- `tests/conformance/err_explicit_method_arity.lore`,
  `tests/conformance/err_dyn_not_impl.lore`,
  `tests/conformance/err_dyn_assoc.lore`
- `tests/vm/generics_traits_complete.lore`, `tests/vm/trait_objects.lore`
  and matching `tests/differential/corpus/*.lore` fixtures

## Limitations / remaining work

- Trait objects are closed-world and object-safe only: no generic traits,
  associated-type projections or supertrait-upcast trait objects yet; dynamic
  dispatch uses a synthesized tag enum rather than a stable vtable ABI.
- Blanket impl specialization overrides are rejected as overlap (`E0100`)
  rather than selected by specificity.
- Generic-bound associated projections (`U::Item`) are resolved for bound
  methods and function/substitution types, but not yet for every nested
  pattern/path position.
