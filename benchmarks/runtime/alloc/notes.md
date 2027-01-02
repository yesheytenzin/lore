# alloc

Arguments are `a` (derived from `--seed`) and `iterations` (from `bench.toml`).
Each iteration performs one real heap allocation, writes `i + a` into it,
XORs that value into the accumulator, then retires the allocation. After the
loop it XORs `a` into the accumulator so the printed value depends on both
fixture arguments. Escape
barriers keep the allocation observable in optimizing compilers: C uses a
`volatile` pointer sink, Rust uses `std::hint::black_box`, Go stores the
pointer in a package-global `sink`, and Zig uses a volatile store to a global
pointer. Go has no manual free, so retirement is left to its GC; the other
four languages free/destroy each slot immediately. This is the allocation
throughput workload; peak RSS naturally includes each runtime's allocator/GC
footprint.
