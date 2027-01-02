# hash

Arguments are `a` (derived from `--seed`) and `n` (from `bench.toml`). Each
iteration advances the shared LCG by one step, takes its low byte, and folds it
into an FNV-1a 32-bit state (`h = ((h ^ b) * 16777619) & 0xffffffff`). The
first byte is never streamed from a prebuilt buffer, so allocation is not part
of the timed workload; this measures integer/loop throughput and hash mixing.
All intermediates fit checked 64-bit arithmetic and all languages mask to
32 bits explicitly. Output is the final 32-bit hash as decimal.
