# Modules, imports, and packages

## Modules and imports

A file is a module. Top-level `import` declarations load other `.lore` files
before type checking; all declarations share one program namespace. Module
resolution searches the entry file's directory, the stdlib root, then package
dependency roots.

```lore
import text::string;
import math;

i32 main() {
    print_str(str_from_i64(21 as i64)); print_nl(); // expect: 21
    print_bool(str_starts_with("lore", "lo")); print_nl(); // expect: true
    print_u64(math_gcd_u64(48, 18)); print_nl(); // expect: 6
    return 0;
}
```

* `import a;` loads `a.lore` or `a/mod.lore`; `import a::b;` loads `a/b.lore` or
  `a/b/mod.lore`.
* Missing modules are `E0341`; cyclic imports are `E0340`; duplicate
  top-level names across modules are `E0302`.
* `stdlib/prelude.lore` is auto-imported, giving `Option[T]`, `Result[T, E]`,
  `option_is_some`/`option_is_none`/`option_unwrap_or`, and
  `result_is_ok`/`result_is_err`/`result_unwrap_or`.
* Non-`pub` declarations are module-private and may share names across
  modules; `pub` declarations share one public namespace, so two loaded
  modules cannot export the same public name (`E0302`). This flat public
  namespace is intentional: imports do not create module qualifiers/aliases
  (module-qualified names are not part of M5), and public names are used
  unqualified, so public exports use distinct names (often module-prefixed)
  when libraries are combined; duplicate `pub` names remain `E0302`.

## Generics across modules

Generic structs/enums/functions are declared with bracket type parameters and
instantiated with explicit type arguments or contextual inference where the
expected type, receiver, arguments, or local initializer determine them,
including nested omitted struct literals/enum constructors inferred through
expected field/payload types (`Outer o = Outer { inner: Inner { x: 1 } };`)
(`spec/03-types.md` §03.16). Repeated instantiations are cached.

```lore
// no_run: generic declarations overview
struct Pair[T] { T first; T second; }
T first_of[T](Pair[T] p) { return p.first; }
```

## Optional packages (`lore.toml`)

Single-file programs need no manifest. For multi-file projects and path
dependencies, create `lore.toml`:

```toml
name = "demo"
version = "0.1.0"
entry = "main.lore"
compiler = ">=0.5.0"
features = ["fast"]

[dependencies]
util = { path = "../util" }

[features]
fast = []
```

`lore build`/`lore run` in that directory resolve dependencies, verify or
generate `lore.lock`, and cache native builds by content hash. Useful
commands: `lore add util --path ../util`, `lore remove util`, `lore update`,
`lore tree --json`, `lore fetch --locked`, `lore vendor`, `lore vendor
--check`, `lore build --locked --offline --no-cache`.

Dependencies can be local `path`s, `git = "https://..."` (with optional
`rev`), or static `registry = "https://..."` (with a semver `version`
constraint); local `file://` fixtures exercise the same fetch/verification
code in tests. Registry indexes provide per-version archive URLs, `sha256`
digests, optional Ed25519 `signature`s verified through `registry_key` (PEM),
and `yanked` flags; version resolution is deterministic and picks the highest
non-yanked version satisfying all transitive constraints.

`lore.lock` pins dependency names, versions, sources, pinned git commits or
archive checksums/signatures, tree hashes, interface hashes, and features.
Editing a dependency tree or manifest makes the lock out of date (`E0346`)
until `lore update` (or `add`/`remove`/`fetch`/`vendor`) regenerates it.
`--locked` refuses missing or stale locks; `--offline` uses the local source
cache or `vendor/<name>` with lock verification. `lore audit` verifies the
lock and vendor checksums/symlinks. Manifests never allow build scripts; git
and registry fetches require HTTPS (or `file://` local fixtures), checksums,
and optional signatures, and archives are hardened against path escapes and
symlinks.

Package builds emit deterministic per-package interface descriptors and IR
artifacts, cache generic monomorphizations by instantiation key, and schedule
independent dependency packages in parallel with `-j N`; changing a dependency
body rebuilds that package and the final executable without invalidating
unchanged dependent artifacts, while interface changes invalidate dependents.

See [`spec/modules.md`](../../spec/modules.md),
[`spec/packages.md`](../../spec/packages.md), and
[`docs/internals/packages.md`](../internals/packages.md).
