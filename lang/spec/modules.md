# 14 — Modules, Imports, and Visibility

Normative keywords follow RFC 2119. Modules provide the compilation and
privacy boundary; imports form an acyclic dependency graph (`plan/03-language.md`
§1, `plan/04-compiler.md` §3.3). Syntax is fixed by `grammar/grammar.ebnf`
(`file`, `import`, `path`, `item`, `visibility`).

## §14.1 Modules and files

- Each source file defines one module; a directory may be a module namespace
  whose children are modules (layout mapping frozen with the module feature).
  The entry file's directory is the package root for module lookup.
- Module paths are sequences of identifiers separated by `::`
  (`path := IDENT ("::" IDENT)*`). A module's canonical identity is its
  package + normalized module path; its `ModuleId`/`DefId` are derived from
  that identity for the query engine (`§12.7`).
- Files declare `import` statements at the top of the file before items
  (`file := import* item*` per grammar); imports are order-independent among
  themselves for resolution, and there are no inline imports inside item
  bodies in the initial grammar.
- Declaration order inside a module is irrelevant for resolution (`§02.1`);
  name lookup for an imported/own item resolves against the module symbol
  table built before typechecking.
- A module with syntax errors still yields partial interface information
  (syntactically valid declarations) but semantic checking of dependents MUST
  not emit cascading bogus errors; interface hash marks error status so
  dependents see "unknown/errored" consistently (`§08.1`).
- A file without any items is valid (empty module). Duplicate module
  declarations for the same canonical path (two files mapping to one module)
  are an error (reserved; register with feature).

## §14.2 Imports and resolution roots

- `import path;` imports a module/namespace. Items are referenced by
  qualified path or brought into scope per the import form (glob/wildcard
  imports are deferred; initial form is explicit `import a::b;` and qualified
  or selective `use` if added by grammar). `use` keyword is reserved in
  `§01.3` but its final grammar is a Phase 1 decision.
- Resolution roots, in order:
  1. the entry file/package module root (files relative to the package
     source root, `src/` convention fixed by the package phase);
  2. dependency packages declared in the manifest (`packages.md` §15),
     imported by package-qualified path;
  3. the standard library modules (`stdlib.md` §18) resolved by their
     canonical names;
  4. the prelude auto-import (`§14.3`), lowest priority after explicit
     imports (or shadowing rules fixed below).
- An import path MUST resolve uniquely under these roots. Ambiguity between
  a local item/module and an imported/prelude name is resolved by explicit
  local declaration shadowing only where allowed (`§14.4`); otherwise a
  duplicate/undefined-name diagnostic (`E0100` for unresolved; ambiguity
  detail reserved with feature).
- Import paths that are not well-formed (`::` syntax) are syntax errors
  `E0001`/`E0002`; imports may be relative to the current module by a
  documented rule (initial: absolute from module root only; relative prefix
  `self::`/`super::` planned and deferred).
- Built-in/stdlib names cannot be redefined in a way that breaks prelude
  contracts; shadowing a prelude item in module scope is permitted only if
  explicit and linted/resolved deterministically (rules fixed with prelude
  implementation; initially module items shadow prelude names).
- Import resolution reads only source/module interfaces and manifest data;
  no network access occurs during resolution (offline rule, `§15`).

## §14.3 Prelude and automatic imports

- Every module implicitly has access to the prelude (`std::prelude` or
  canonical `prelude` module) containing at most 30 public items per
  `spec/budgets.toml` (`prelude_items = 30` cap; initial set `Option`,
  `Result`, core error/marker traits, `?` support types, etc. per
  `stdlib.md` §18.2).
- Prelude names are in scope without an import at lowest precedence; an
  explicit `import` or local module declaration with the same name shadows
  the prelude name deterministically. No implicit glob imports from other
  stdlib modules occur—users import `std::fs`, `std::io`, etc. explicitly.
- The prelude MUST remain small and stable; adding items requires budget and
  design-review approval (`plan/03-language.md` §8). All prelude names are
  documented and covered by conformance tests.
- Prelude interface changes are tracked in interface hashes for all modules
  (prelude is a dependency of every module); edits to prelude bodies do not
  invalidate user modules when interface hash is unchanged.

## §14.4 Visibility (`pub`)

- An item without `pub` is module-private: accessible only within its
  defining module (and its child modules only if the module tree rules say
  children can see parent private items—initial rule: children cannot see
  sibling/parent private items absent explicit `pub`, keeping privacy simple
  and lexical).
- `pub` items are part of the module's public interface and are serialized
  into the interface hash (`plan/04-compiler.md` §3.3): signatures, generic
  bounds, param modes, return type, `needs`, contract summary, trait impls
  visible externally, public type definitions/layout-stable info. Bodies and
  private items are excluded.
- Only `pub` items may be imported/referenced from another module; referencing
  a private item is an error (reserved diagnostic detail; register with
  feature). Error messages MUST distinguish "not found" (`E0100`) from
  "private" once the code is registered.
- Struct fields and enum variants inherit the type's visibility as per
  `§06.1`; public types expose field access only under the field visibility
  rule decided with the struct feature (initial: fields are accessible when
  the type is visible and public struct literal construction is allowed for
  `pub` types; private fields/constructors are a later refinement requiring a
  registered diagnostic).
- Visibility is checked at every cross-module reference and re-export (if
  re-exports are added, they must carry `pub` and resolve transitively with
  cycle checks); interface privacy is a hard boundary for incremental
  invalidation (private changes never propagate interface hash changes).

## §14.5 Import cycles (E0340)

- The module import graph MUST be acyclic (a DAG). A cycle (including
  self-import) is a compile error reported with code `E0340` (reserved code
  per `diagnostics.md`; it MUST be registered in `diagnostics.md` with a
  conformance test when module cycles are implemented).
- Cycle detection reports the cycle path deterministically (start module and
  ordered edges) with exact import spans for every edge in the reported cycle.
  Reporting order is deterministic regardless of parallel resolution.
- There is no forward module declaration or cycle-breaking mechanism; cyclic
  dependencies between modules are rejected by design (`plan/03-language.md`
  §1). Within a module, mutually recursive functions/types are allowed via SCC
  grouping (`plan/04-compiler.md` §2.1).
- Because the import graph is acyclic, modules resolve in topological waves
  and can be checked in parallel safely (`plan/04-compiler.md` §2.3).
- The reserved code `E0340` MUST NOT be emitted before registration with a
  conformance test; the implementation may initially reuse a generic error
  only if consistent with `diagnostics.md` (no unregistered codes rule,
  `§08.7`).

## §14.6 Missing modules and items (E0341, E0371)

- `E0341` (reserved): missing/unresolvable module or import path error —
  requested module does not exist under roots, is misspelled, or package not
  in manifest. Includes the import span and the searched-root explanation
  (without leaking absolute host paths in deterministic JSON).
- `E0371` (reserved): module/package layout or visibility boundary error
  reserved for module-system path/layout failures as allocated in
  `diagnostics.md` (e.g. module file mapping conflict/invalid layout).
  Exact meaning is fixed when the module feature is implemented; both codes
  MUST be registered with conformance tests before emission.
- Until registered, unresolved imports that are not ordinary unknown names
  are reported through the closest registered diagnostic documented in the
  feature change (e.g. `E0100` for unknown name within a resolved module);
  no unregistered `E####` codes may be emitted (`diagnostics.md` rule).
- Diagnostics include all relevant spans: the import statement/path, and for
  item errors, the reference site plus the declaration site when visible.

## §14.7 Compilation limits and determinism

- Module graph size, import depth, and number of imports per file are
  bounded by implementation limits (documented, tested; exceeding emits a
  limit diagnostic, never resource exhaustion). Parallel resolution output is
  gathered and sorted deterministically (`§08.5`).
- Every resolved module's public interface is hashed deterministically;
  reordering imports/whitespace/comments must not change interface hashes.
  `pub` interface hashes include contract summaries and effect sets.
- Module-level duplicate definitions, duplicate imports of the same path
  (harmless or error fixed by feature; duplicate wildcard imports deferred),
  and shadowing rules are tested in conformance tests and must be stable
  across incremental and cold builds.
- Cross-reference: package-level dependency resolution, lockfile, and vendor
  paths are in `packages.md` §15; test-only visibility rules and stdlib
  module names are in `stdlib.md` §18; diagnostics rendering/JSON in
  `08-errors.md` §08.4.
