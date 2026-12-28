# Lore M5 — Modules and Imports

This section defines the M4 module/import model, prelude auto-import, and
generic monomorphization boundaries. Module loading is a front-end phase that
runs before semantic analysis; all loaded modules are compiled as one program.

## §14.1 Imports and module resolution

A module is a single `.lore` file. An import is a top-level declaration:

```lore
import math;
import collections::vec;
```

* Syntax: `import identifier { "::" identifier } ";"` (`import_decl`). An
  import is allowed only at top level (among declarations), not inside a
  block; a block `import` is `E0201` at `import`. Import path segments are
  identifiers; at most 8 segments (`E0205` "import path too deep" at the
  offending segment).
* Resolution for import path `a::b` tries, in order, under each search root:
  1. the directory containing the entry `.lore` file (for an in-memory/LSP
     buffer, the directory of its display path);
  2. the standard library root (`$LORE_STDLIB`, or `<dir-of-lore>/../../stdlib`,
     `<dir-of-lore>/../stdlib`, `<dir-of-lore>/stdlib` — the first existing
     directory);
  3. each dependency package root supplied by the package manager, in
     deterministic sorted dependency-name order.
  The relative file path is `a/b.lore` or `a/b/mod.lore` (the `.lore` file wins
  over `mod.lore` when both exist). A missing or unreadable module file is
  `E0341` ("module not found") at the `import` keyword, with the module name
  as detail.
* Modules use per-module private declaration namespaces plus a shared public
  namespace. Top-level `struct`, `enum`, `function`/prototype, `extern`,
  `drop`, `const`, `global`, `trait`, and `impl` declarations may be prefixed
  with `pub` (§01.5). A `pub` declaration is exported from its defining module
  and may be referenced from any other loaded module. A declaration without
  `pub` is **module-private**: it is visible only to declarations/initializers
  compiled in the same source module (identity follows the loaded module's
  source-map range, not the package), including private helper calls from that
  module's public functions. Unqualified lookup inside a module resolves the
  module's own private declaration first, then visible `pub` declarations
  (including prelude items), then builtins. Private functions, prototypes,
  `drop` declarations, structs, enums, constants, globals, traits, and impls
  with the same name in different modules coexist independently; inside its
  module an own private declaration shadows a same-named `pub` declaration from
  another module. Duplicate names in the same module, and duplicate `pub`
  names across modules, are `E0302` at the second declaration (program/source
  order); a private and a `pub` declaration from different modules may share a
  name. Referencing a non-`pub` declaration of another module (when no visible
  `pub` declaration of that name resolves) reports `E0371` at the reference
  token (callee/type/constant/global/trait/impl identifier). `pub` applies to
  the declaration, not to trait/impl method members; a private `impl` is not
  considered by trait dispatch outside its module, and private impls in
  different modules do not conflict with each other. Generic instantiations
  inherit the visibility and module of their template. Inside a struct, `pub`
  marks a field that other modules may read; a struct with a marked field is
  sealed (§03.9): other modules cannot name its unmarked fields, change any
  field, build it, or give it a destructor (`E0371`). A struct without marked
  fields is open wherever it is visible. A prototype and its definition must
  agree on `pub` (`E0359` otherwise); a private prototype pairs only with a
  private definition in the same module, while pub prototypes pair with pub
  definitions in the shared public namespace. The single shared public
  namespace is an intentional M5 design choice, not a defect: imports do not
  introduce module qualifiers or aliases (module-qualified names are not part
  of M5), all loaded modules compile as one program, and public declarations
  are referenced by unqualified name. Two
  modules therefore cannot export the same `pub` name into one program; the
  second declaration is diagnosed as `E0302` rather than being shadowed,
  overloaded, or qualified. Programs and libraries that may be loaded together
  give public exports distinct names (commonly module-prefixed), while private
  helper names are module-scoped and need no prefix.
  Module constants and mutable module globals follow the same rules: only
  `pub const`/`pub global` items are readable/referencable from other modules;
  non-`pub` constants/globals are module-private (`E0371` when referenced
  outside their module) and may reuse names independently across modules.
  Mutable globals are initialized before `main`:
  pure bool/integer constants are installed statically, while all other
  initializers run in deterministic dependency order (ties by combined
  declaration/load order across modules) with self/cyclic dependencies and
  reachable `spawn` rejected (`E0358`); hidden `__lore_init`/`__lore_fini`
  functions run before `main` and after normal return (§06.14), and
  initializers cannot reference any mutable global. Block-scope constants
  (§06.13) are always local to their block/function, never exported, and never
  part of a module interface; a block constant may reference imported `pub`
  module constants in its initializer. Stdlib/prelude declarations are `pub`;
  package interface descriptors export only `pub` declarations (§15.5).
* The same canonical file imported more than once is loaded once (dedup by
  `realpath`); an explicit `import prelude;` when the prelude is already
  auto-imported is a no-op. A module that (directly or transitively) imports
  itself while still loading is a cyclic import: `E0340` ("cyclic import") at
  the `import` keyword that closes the cycle. Import nesting deeper than 256
  also reports `E0340` at offset 0.
* Every module is lexed and parsed into the shared arena/AST; a lexical or
  syntax error in any module is reported with that module's path and local
  span. Semantic checking runs once over the combined program after all
  imports are loaded and the source map is finalized.
* Import paths are case-sensitive; `A::B` resolves `A/B.lore` or
  `A/B/mod.lore`. Path traversal segments (`.`/`..`) cannot be written because
  only identifiers are accepted. Imports never execute code; there are no
  build scripts or module initializers.

## §14.2 Prelude auto-import

When the stdlib directory is available, every compilation (including `lore
check`, `lore run`, `lore build`, `lore verify`, `lore lint`, and LSP analysis)
auto-imports `stdlib/prelude.lore` before resolving entry imports, unless the
entry itself is that file. The prelude declares:

```lore
enum Option[T] { None, Some(T) }
enum Result[T, E] { Ok(T), Err(E) }
bool option_is_some[T](Option[T] value)
bool option_is_none[T](Option[T] value)
T option_unwrap_or[T](Option[T] value, T default_value)
bool result_is_ok[T, E](Result[T, E] value)
bool result_is_err[T, E](Result[T, E] value)
T result_unwrap_or[T, E](Result[T, E] value, T default_value)
```

Prelude items are ordinary Lore source declarations; they follow generic,
move, and match rules. They are stable (§18.1); a missing stdlib directory
simply disables the prelude (programs not using it still compile).

## §14.3 Module compilation, package artifacts, and cache keys

Modules are compiled together into one typed program for a compilation unit
(bytecode v9 module and native C translation unit). Within that unit every
module file is lexed and parsed once, deduplicated by canonical path; the
stdlib and entry directories are resolved once per compilation rather than
per import. A lexical or syntax error in any module is reported with that
module's path and local span; semantic checking runs once over the combined
program.

Package builds add separate per-package compilation artifacts (§15.5):
stable interface descriptors (public `pub` exports/types/generic
signatures/ABI/layout hashes, including public module constant and global
names, types, and initializer text plus prototype signatures/contract clauses
so edits invalidate dependents; non-`pub` declarations are excluded),
content-addressed normalized IR per
package keyed by
compiler/IR/ABI/target/flags/features/source/dependency-interface hashes,
and a monomorphization cache keyed by template source + concrete
instantiation. Dependency packages compile independently and are scheduled in
DAG order with `-j` parallelism; a body-only change to a dependency rebuilds
that package and the final executable but leaves unchanged dependent package
artifacts untouched, while interface changes invalidate dependents. The root
executable cache key includes the full source/lock/interface hashes as in
§15.4. Default native emission stays whole-program deterministic C; opt-in
`--lto` package builds compile deterministic per-module units (C or direct
LLVM IR) across dependency/root module boundaries and link them with full LTO
bitcode/objects, preserving multi-module symbol resolution and deterministic
artifacts/cache keys.

Module and import limits are normative implementation limits; exceeding them
produces diagnostics/traps listed in `spec/diagnostics.md` and never unbounded
resource use.
