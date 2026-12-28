# Lore standard library (`stdlib/`)

The standard library is written in Lore and compiled by the same compiler as
user code (only documented runtime primitives live in `src/runtime/`). Every
public item carries a doc comment validated by `lore doc --check`, and the
module graph is acyclic and checked in CI (`tools/docs/check_stdlib_dag.py`).

## Modules and stability

| Module | File | Stability | Responsibility |
|---|---|---|---|
| `prelude` (auto-imported) | `prelude.lore` | stable | `Option<T>`, `Result<T, E>`, unwrap/predicate helpers |
| `core` | `core/mod.lore` | stable | numeric min/max/clamp/abs, checked conversions |
| `collections::vec` | `collections/vec.lore` | stable | growable `Vec<T>` over explicit slot buffers; `&v[..]`/`&v[lo..hi]` give checked slice views for sliceable element types |
| `collections::map` | `collections/map.lore` | stable | insertion-ordered hash `Map<K, V>` with linear fallback for small maps |
| `collections::set` | `collections/set.lore` | stable | `Set<T>` over explicit slot buffers |
| `collections::lockfree` | `collections/lockfree.lore` | stable | unchecked-gated raw-pointer Treiber stack and Michael-Scott queue |
| `collections::arena` | `collections/arena.lore` | stable | growable RAII region allocator `Arena` for `i64` slots |
| `collections::heap` | `collections/heap.lore` | stable | generic binary min-heap `BinaryHeap<T>` over `Ordered` values |
| `text::string` | `text/string.lore` | stable | byte-string prefix/search/trim/format/parse and slice/byte-to-text conversion helpers |
| `text::stringbuf` | `text/stringbuf.lore` | stable | `StringBuf` balanced-chunk text builder and `Vec[u8]` byte-to-text helper |
| `io` | `io/mod.lore` | stable | stdout/stderr line helpers |
| `math` | `math/mod.lore` | stable | unsigned gcd/lcm/isqrt, float sqrt/exp/ln/pow/sin/cos/floor/ceil, clamp, seedable LCG `Rng` |
| `os` | `os/mod.lore` | stable | platform constants, channel/mutex/atomic wrappers |
| `testing` | `testing/mod.lore` | stable | assertion helpers (explicit import) |
| `sync` | `sync.lore` | stable | RAII `MutexGuard` over `mutex` handles |

## Dependency graph (enforced)

Declared imports between stdlib modules must match this DAG:

```text
prelude      (no imports; auto-imported by every compilation)
math     -> core
sync     (builtins + drop only; no stdlib imports)
text::stringbuf -> collections::vec, text::string
collections::heap -> collections::vec
all other modules: no stdlib module imports
```

`tools/docs/check_stdlib_dag.py` parses every `stdlib/**/*.lore` import and
fails if an edge is missing/extra, if a module imports a non-stdlib module,
or if the graph has a cycle.

## Conventions

- Functions `snake_case`, types `PascalCase`, constructors `*_new`, checked
  fallible APIs return `Option<T>` or `Result<T, E>`.
- Public functions/types have doc comments with a summary, `@param` for each
  parameter, `@returns` for non-void results, `@panics` when a trap is
  possible, `@cost` when allocation or non-trivial work occurs, and an
  `@example` fenced `lore` block that is compiled and run by `lore test --docs`.
- Allocation is explicit: `Vec`/`Map`/`Set` use runtime slot buffers and
  provide `*_free` functions; `str_concat` allocates tracked process-lifetime
  storage. No hidden allocation, locking, or global mutable state.
- Type parameters (`T`, `K`, `V`, `E`) are monomorphized by the compiler.
  Collection elements must be Copy scalar types or `str` (enforced by the
  compiler intrinsic used for slot storage); `Map`/`Set` keys must support
  `==` (`bool`, integer types, or `str`).
- The stdlib uses explicit documented `unchecked` buffer-release sites
  (`collections::vec`, `collections::map`, `collections::set`, and
  `collections::arena`), with `stdlib-vec-free-001` recorded in
  `spec/unchecked-waivers.toml` and inline invariant annotations for
  map/set/arena; `lore audit` reports them and all other stdlib source avoids
  `unchecked`.

## Tests

- Conformance: `tests/conformance/stdlib/<module>/*.lore` (including `string_bytes.lore` for the `u8` byte-to-text helpers)
- Doc examples: `lore test --docs`
- Hot-path benchmarks: `benchmarks/vec/`, `benchmarks/strings/`
- `lore verify` runs over stdlib contracts; `lore lint` and `lore fmt --check`
  are clean on all stdlib sources.
