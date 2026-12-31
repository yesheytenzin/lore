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
- Generic `From` conversions use an impl-level type parameter:

```lore
impl[T] From for WrapErr[T] {
  fn from(x: T) -> WrapErr[T] { return WrapErr[T](x); }
}
```

  At a `?` site, the destination error type is unified with the impl target
  (`WrapErr[T]`) to infer `T`; the impl is specialized into a concrete impl
  and picked up by the existing IR/VM/native `From` conversion lookup.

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

## Limitations / remaining work

- Projections of associated types through generic bounds (`U::Item` inside a
  generic function/return type) are not yet resolved.
- Default method bodies on generic traits are not attached (`sema` skips
  generic traits for default attachment).
- Orphan/foreign impl rules, blanket impls, trait objects, and explicit
  method type arguments in call syntax remain planned.
