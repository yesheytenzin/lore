# compute

Arguments are `a` (derived from `--seed`) and `iterations` (from `bench.toml`).
Each program parses both as unsigned 64-bit decimal integers, then applies
`x = (x * 1103515245 + 12345) % 2147483647` exactly `iterations` times and
prints `x` in decimal. Inputs come from `argv`, so the work is runtime-opaque.
All intermediate products are bounded below `2^63`, so checked and wrapping
64-bit arithmetic agree across languages; no overflow traps fire.
