# Internals: modules, imports, generics, and the standard library

Normative contracts: `spec/modules.md` §14 and `spec/stdlib.md` §18.

## Loading (`src/driver/frontend.c`)

`lore_compile_load_path` / `lore_compile_load_text` load the entry `.lore`,
optionally auto-import `stdlib/prelude.lore`, then recursively process
`import a::b;` declarations. For each import the loader constructs
`a/b.lore` or `a/b/mod.lore` under:

1. the entry file's directory,
2. the stdlib root (`$LORE_STDLIB` or paths relative to the `lore` binary),
3. dependency package roots supplied by `pkg_prepare` (sorted by name).

Canonical paths (`realpath`) deduplicate modules; a module already in the
loading state closes a cycle (`E0340`); missing/unreadable modules are
`E0341` at the `import` keyword. Every module is lexed/parsed into the shared
arena and source map. Top-level value declarations (functions, prototypes,
externs, drop declarations, constants, globals) and type declarations
(structs, enums, traits) each have per-module private namespaces plus a shared
`pub` namespace: duplicates within one module and duplicate `pub` names
across modules are `E0302`, while same-named private declarations in different
modules coexist. The flat shared public namespace is intentional design, not
an unfinished namespace feature: loaded modules form one program with
unqualified public lookup, so an exported name must be unique across the
program (private helpers are already module-scoped and need no prefix).
Module-qualified names/import aliases are not part of M5; duplicate `pub`
declarations remain `E0302` by design.
Lex/syntax errors report the module's path and local span. The source map maps
global offsets for diagnostics and LSP.

## Visibility (`pub`)

Top-level declarations carry `is_pub` parsed from an optional `pub` prefix
(`TK_KW_PUB`). Sema derives a declaration's module from its name/span offset
via `prog->srcmap` (`sema_module_of_offset`); generic instances copy `is_pub`
and their template offset. Name tables keep every declaration under a name
with its module and visibility; resolution prefers the current module's own
private declaration, then visible `pub` declarations (including prelude), then
builtins, and only falls back to a foreign private declaration so
`require_visible` reports `E0371`. The checker tracks the current module per
top-level item/function body/initializer (`cur_mod`). Impl matching, inherent
method resolution, trait dispatch, prototype matching, and drop attachment all
use the declaration's own module while resolving private type names, and impl
coherence ignores pairs of private impls from different modules. Generic
instantiation temporarily switches to the template's module while resolving
signatures/fields, and impl dispatch skips non-visible impls. Same-module
private helpers remain accessible; prototypes must match definition
visibility (`E0359`) and private prototypes match only definitions in their
own module. `pkg_interface_describe` emits only `pub` declarations, so private
edits leave the package interface hash and dependent artifact keys stable
while changing the package source hash. The reference interpreter mirrors
these rules by assigning colliding private declarations distinct internal
keys and rewriting their owning module's references while keeping a
representative under the source name for `E0371` checks. Mangled private
function declarations retain their source name for trap/exception backtrace
frames (`source_name`/`_frame_func_name`), matching compiler frame names
without exposing `$pN` keys.

## Semantic model (`src/sema/sema.c`)

* **Generics:** struct/enum/function templates carry up to 8 type parameters
  with optional trait bounds. Use sites with explicit type arguments
  instantiate a concrete clone (`origin` points to the template) cached by
  (template, resolved TypeId tuple). Omitted type arguments are inferred for
  enum/struct expected-type contexts, generic function and method calls
  (expected result, receiver, argument probes with rolled-back side effects),
  and local variable annotations from their initializers (`infer_unify`,
  `infer_call_type_args`/`infer_method_call_type_args`,
  `infer_annotation_expr`); argument/annotation inference recurses through
  nested omitted generic struct literals and enum variant constructors using
  expected field/payload types (`infer_expr_against_type`,
  `infer_expr_type_standalone`, `typeref_subst_params`); inferred arguments
  are bounds-checked (`E0363`) and uninferrable uses report `E0342`. The body pass typechecks each concrete
  instance with its parameter bindings (`sema_push_bind`); recursion depth is
  capped at 32.
* **Traits/impls:** top-level `TraitDecl`/`ImplDecl` metadata is validated
  structurally before type/field resolution (supertrait cycles, method sets/
  signatures, coherence overlap by target pattern unification), then concrete
  implementations resolve targets and instantiate method bodies; generic
  implementation/method instances use the same `InstMap` cache keyed by
  `(method template, Self + impl args + method args)`. Method calls resolve
  statically to an implementation method instance and lower to direct calls.
* **Arrays/nested aggregates:** `TY_ARRAY` types are interned by
  (element TypeId, length); arrays are Copy only for Copy scalar elements.
  Struct fields and enum payloads may contain nested aggregates/arrays but not
  by-value recursion or `Thread`. Layout is computed in `src/ir/layout.c`.
* **Prelude:** `Option[T]`/`Result[T, E]` and helpers are ordinary source
  functions compiled with the program; no special compiler cases are needed
  beyond generic monomorphization.
* **Bytecode v8:** lowered modules include the globals table and global load/store ops, array/place ops, generic aggregate
  layouts, string/buf/slot builtins, and the new trap paths; verifier/decoder
  reject mismatched versions.

## Standard library (`stdlib/`)

Modules are plain Lore source with validated `//` docs (`lore doc --check`)
and a DAG enforced by `tools/docs/check_stdlib_dag.py`: `prelude` has no
imports, `math -> core`, `collections::heap -> collections::vec`, `text::stringbuf -> collections::vec`, `text::string -> {collections::vec, text::stringbuf}`, and the other modules are leaves. Collections use the
`buf_*`/`slot_load[T]`/`slot_store[T]` intrinsics with explicit `*_free`
ownership. `make test` compiles stdlib conformance tests, `tests/stdlib`,
doc examples (`lore test --docs`), and checks `lore fmt --check`/`lore lint`
cleanliness.
