# strbuild

Arguments are `a` (derived from `--seed`) and `n` (from `bench.toml`).
Starting from the empty string, each iteration advances the shared LCG and
appends one of four fixed word tokens (`alpha`, `beta`, `gamma`, `delta`)
chosen by `x % 4`. The final length and FNV-1a 32-bit hash of the built string
are printed as `len hash`.

Lore has no mutable string builder, so `str_concat` produces a fresh string
each append; C, Rust, Go, and Zig use the same immutable-append algorithm
(allocate a new buffer, copy the old prefix and token, free the old buffer)
rather than a preallocated growable builder, so all five languages perform the
same quadratic-copy allocation pattern and exercise allocator/string
retention behavior. This is an honest string-building allocation workload for
the current Lore string surface, not a best-case builder comparison. The
committed untimed probe reports allocation bytes with the shared
per-language allocation counter methods.
