# matmul

Arguments are `a` (derived from `--seed`) and `rounds` (from `bench.toml`).
Each round fills two 20x20 `f64` matrices with exact small integers derived
from the round index and `a` (`a[i,j] = (31*i + 17*j + 13*r + a) % 89`,
`b[i,j] = (19*i + 29*j + 7*r + 3*a) % 83`), computes `C = A * B` with the same
row-major i/j/k triple loop and left-to-right accumulation, converts each
result cell to `i64`, and adds it modulo `1000000007` into the checksum. All
intermediate values are exact integers below `2^53`, so the f64 result is
identical bit-for-bit across languages. Matrices use fixed stack arrays
(`f64[400]` in Lore, fixed arrays elsewhere).
