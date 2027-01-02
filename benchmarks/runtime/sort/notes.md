# sort

Arguments are `a` (derived from `--seed`) and `rounds` (from `bench.toml`).
Each round refills a fixed 256-element `u64` array from the same deterministic
LCG (`x = (x * 1103515245 + 12345) % 2147483647`, value `x % 100000`), sorts
the array in place with the same iterative heapsort in every language, sums
the sorted elements, and updates `acc = (acc * 1000003 + sum) % 1000000007`.
No overflow occurs (`acc < 10^9`, `sum < 2.6 * 10^7`, so the product is below
`10^15`). Lore stores the array in a fixed `u64[256]` local; C, Rust, Go, and
Zig use a stack array/slice of the same size. Output is the final `acc`.
