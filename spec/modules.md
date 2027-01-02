# 14 — Modules, Imports, and Visibility

Normative keywords follow RFC 2119. Modules provide the compilation and
privacy boundary; imports form an acyclic dependency graph (`plan/03-language.md`
§1, `plan/04-compiler.md` §3.3). Syntax is fixed by `grammar/grammar.ebnf`
(`file`, `import`, `import_spec`, `path`, `item`, `visibility`).

## §14.1 Modules and files

Implementation status: single-file and directory incremental checking,
`import`/`use`/aliases/wildcards/re-exports, `self::`/`super::`, `pub`
visibility (`E0371`), missing imports (`E0341`), cycles (`E0340`), and
cross-module interface hashing are implemented and covered by
`tests/unit/test_driver.c`, `tests/conformance/codes/`, and the LSP suite.
Workspace/multi-package layout and duplicate-module-path layout diagnostics
remain planned.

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
  are an error (layout-conflict detail reserved for a later feature).

## §14.2 Imports and resolution roots

Import declarations use one of the following forms (each can also be written
with the synonymous `use` keyword, which is contextual and remains usable as an
identifier elsewhere):

- `import path;` imports the module at `path` and binds it to a namespace
  alias named by the final path segment. Items are referenced qualified as
  `alias::item` (and enum variants as `alias::Enum::Variant`).
- `import path as alias;` imports the module under an explicit namespace alias.
- `import path::*;` wildcard-imports every public exported item (and re-exported
  namespace) of `path` into unqualified scope. Local top-level declarations
  shadow wildcard-imported names deterministically.
- `pub` may prefix any form (`pub import ...`, `pub use ...`). The binding
  becomes part of the importing module's public interface: `pub import path;`
  re-exports the namespace alias, `pub import path as alias;` re-exports the
  explicit alias, and `pub import path::*;` re-exports every public exported
  name of the target. Re-exports resolve transitively through the acyclic
  module graph and never expose private target items.
- Leading `self::` and `super::` segments select a relative base directory
  before normal path resolution: `self::` keeps the importing file's directory
  and each `super::` moves up one directory. Relative-prefixed imports resolve
  only under the resulting directory (module-root and stdlib search do not
  apply). For example, from `src/a/b.lore`, `import super::util;` resolves
  `src/util.lore` and `import self::helper;` resolves `src/a/helper.lore`.
- Resolution roots for non-relative imports, in order:
  1. the importing file's directory / entry package module root (`src/`
     convention fixed by the package phase);
  2. dependency packages declared in the manifest (`packages.md` §15),
     imported by package-qualified path;
  3. the standard library modules (`stdlib.md` §18) resolved by their
     canonical names (including `import std::math;`);
  4. the prelude auto-import (`§14.3`), lowest priority after explicit
     imports and local declarations.
- An import path MUST resolve uniquely under these roots. Namespace import
  aliases MUST be unique within a module and MUST NOT collide with a top-level
  declaration (`E0100`). Imported names from different wildcard imports MUST
  be unambiguous and MUST NOT collide with an import alias (`E0100`); a local
  declaration shadows a wildcard-imported name. Re-exported namespace aliases
  and names MUST not collide with other exports (`E0100`). Duplicate imports
  that bind the same alias are rejected deterministically.
- Import paths that are not well-formed (`::` syntax, `*` placement, invalid
  alias) are syntax errors `E0001`/`E0002`. Missing/unresolvable import paths
  report `E0341` with the import span; cycles report `E0340`; private
  cross-module references report `E0371`.
- Built-in/stdlib names cannot be redefined in a way that breaks prelude
  contracts; shadowing a prelude item in module scope is permitted only if
  explicit and linted/resolved deterministically (rules fixed with prelude
  implementation; initially module items shadow prelude names).
- Import resolution reads only source/module interfaces and manifest data;
  no network access occurs during resolution (offline rule, `§15`).

## §14.3 Prelude and automatic imports

- Every module implicitly has access to the prelude (`std::prelude` or
  canonical `prelude` module) containing at most 30 public items per
  `spec/budgets.toml` (`prelude_items = 44` cap; initial set `Option`,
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
  defining module. Children cannot see sibling/parent private items absent
  explicit `pub` (including through `super::` references), keeping privacy
  simple and lexical.
- `pub` items are part of the module's public interface and are serialized
  into the interface hash (`plan/04-compiler.md` §3.3): signatures, generic
  bounds, param modes, return type, `needs`, contract summary, trait impls
  visible externally, public type definitions/layout-stable info. Bodies and
  private items are excluded. Test declarations are never part of the exported
  interface.
- Only `pub` declarations and `pub` re-exports may be imported/referenced from
  another module. Referencing a private function, type, constant/global, enum
  variant (through a private enum), namespace import alias, or item brought in
  only by a wildcard import is `E0371`; messages MUST distinguish "not found"
  (`E0100`) from "private" (`E0371`).
- A `pub` declaration's exposed signature MUST NOT name a module-private type
  of the defining module; this includes function/extern parameters and return
  types, public struct field types, public enum payload types, type-alias
  targets, and public const/global types. Violations report `E0371`.
- Struct fields and enum variants inherit the type's visibility as per
  `§06.1`: for a `pub` struct/enum all fields/variants are accessible from
  other modules (public construction and field access are allowed); a
  non-`pub` type cannot be named or constructed across module boundaries.
  Per-field `pub` and private-field refinements remain deferred with a future
  registered diagnostic.
- Re-exports must carry `pub`; non-`pub` import bindings (namespace aliases and
  wildcard imports) are private to the importing module. Visibility is checked
  at every cross-module reference and re-export; interface privacy is a hard
  boundary for incremental invalidation (private changes never propagate
  interface hash changes).

## §14.5 Import cycles (E0340)

- The module import graph MUST be acyclic (a DAG). A cycle (including a
  self-import, `self::` import resolving to the same file, or `super::`
  back-edge) is a compile error reported with code `E0340` at the offending
  import span.
- Cycle detection is deterministic and reports the participating module/edge
  deterministically regardless of resolution order; package-level checks also
  report the ordered cycle path with import spans.
- There is no forward module declaration or cycle-breaking mechanism; cyclic
  dependencies between modules are rejected by design (`plan/03-language.md`
  §1). Within a module, mutually recursive functions/types are allowed via SCC
  grouping (`plan/04-compiler.md` §2.1).
- Because the import graph is acyclic, modules resolve in topological waves
  and can be checked in parallel safely (`plan/04-compiler.md` §2.3).
- Re-export chains follow import edges and therefore cannot introduce cycles;
  `pub import` cycles are rejected with the same `E0340` diagnostic.

## §14.6 Missing modules and items (E0341, E0371)

- `E0341` (missing module/import path): requested module does not exist under
  the applicable roots or relative prefix (`self::`/`super::`), is misspelled,
  or package is not in manifest. Includes the import span and the import path
  spelling.
- `E0371` (module privacy/boundary): cross-module reference to a private
  declaration, field's private type, private enum, private import alias, or
  wildcard-private item; also emitted when a public declaration's exposed
  signature/fields/payloads leak a module-private type. Module-layout conflict
  diagnostics (e.g. duplicate canonical module files) remain reserved for a
  later feature and will use a separately registered detail.
- Unresolved names inside a resolved module report `E0100`; private names are
  reported as `E0371`. No unregistered `E####` codes may be emitted
  (`diagnostics.md` rule).
- Diagnostics include all relevant spans: the import statement/path, and for
  item errors, the reference site (declaration-site notes remain a later
  refinement).

## §14.7 Compilation limits and determinism

- Module graph size, import depth, and number of imports per file are
  bounded by implementation limits (documented, tested; exceeding emits a
  limit diagnostic, never resource exhaustion). Parallel resolution output is
  gathered and sorted deterministically (`§08.5`).
- Every resolved module's public interface is hashed deterministically;
  reordering imports/whitespace/comments must not change interface hashes.
  `pub` interface hashes include contract summaries and effect sets.
- Module-level duplicate definitions, duplicate import bindings (same alias is
  `E0100`; identical wildcard reimports of the same exported item are
  harmless, while differing origins are ambiguous `E0100`), shadowing rules
  (local declarations shadow wildcard imports), and alias collisions are
  tested in conformance tests and must be stable across incremental and cold
  builds.
- Cross-reference: package-level dependency resolution, lockfile, and vendor
  paths are in `packages.md` §15; test-only visibility rules and stdlib
  module names are in `stdlib.md` §18; diagnostics rendering/JSON in
  `08-errors.md` §08.4.
