# chain

Arguments are `a` (derived from `--seed`) and `iterations` (from
`bench.toml`). Each program allocates one linked-list node per iteration
holding `i + a`, links it onto the head, then traverses the whole chain and
prints the sum. All nodes remain reachable until the traversal completes, so
the measured peak RSS reflects live heap growth. Nodes are intentionally not
reclaimed before exit in C, Rust, Zig, and Lore (the process exit reclaims
them; Rust uses `mem::forget` to avoid recursive drop); Go relies on process
exit as well. This is the live-memory/RSS workload.
