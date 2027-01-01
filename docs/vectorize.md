# Safe SSE2 Packed Loop Vectorization (Direct x86-64)

`src/backend/direct_x64.c` contains a conservative, deterministic SSE2
packed-loop fast path for the direct x86-64 backend. It is deliberately a
**proven-subset** optimization: only canonical counted array loops whose
entire body matches a small pure-expression grammar are vectorized, and every
other loop keeps the ordinary scalar lowering unchanged. There is no
speculative vectorization and no runtime versioning.

## Recognized loop shape

A loop header `LABEL L0` is vectorized only when all of the following hold:

- Immediately before the header, a straight-line preheader stores the I32
  literal `0` into the induction local `i`.
- The header condition is exactly `i < N` (`LOAD_LOCAL i`, `PUSH_I32 N`,
  `LT i32`, `JZ L1`) with a literal `2 <= N <= INT32_MAX`.
- The backedge is the unique branch targeting `L0`, no label or branch sits
  inside the body, and the instruction after the backedge is `LABEL L1`.
- The latch is the canonical `i = i + 1` sequence (`LOAD_LOCAL i`,
  `PUSH_I32 1`, `ADD i32`, `DUP`, `STORE_LOCAL i`, `POP`). The IR optimizer's
  `-O2` 2x partial unroll (`K = 2`, two identical straight-line bodies each
  followed by a latch increment) is also recognized when `N` is even; its two
  bodies become the two packed lanes. Any other shape (including peeled odd
  prologues whose preheader initializer is not zero) falls back to scalar.
- Every array access is indexed by `i` itself. Every referenced fixed-array
  local has length exactly `N`, and every scalar temporary written inside the
  loop is dead after the loop (no `LOAD_LOCAL` outside the loop region).
- The body is one `ARRAY_SET` into a target array local `A`, storing either
  `B[i]` (element copy) or a straight-line expression tree over
  `PUSH_F64`/`PUSH_I32`/`PUSH_U32`/`PUSH_I64`/`PUSH_U64` leaves, array
  elements at `i`, and:
  - `f64`: `add`, `sub`, `mul`, `div` (SSE2 `addpd`/`subpd`/`mulpd`/`divpd`);
  - `u64`: `add`, `sub`, `mul`, bitwise `and`/`or`/`xor`, and constant-count
    `shl`/`shr` (SSE2 `paddq`/`psubq`/`pand`/`por`/`pxor`/`psllq`/`psrlq`,
    exact wrapping semantics; `mul` uses `pmuludq` cross terms
    `a_lo*b_lo + ((a_hi*b_lo + a_lo*b_hi) << 32)` modulo 2^64);
  - `i64`: `add`, `sub` (SSE2 `paddq`/`psubq` plus a packed signed-overflow
    check using `pxor`/`pand`/`movmskpd`, trapping `R0002`), `mul` (see
    below), bitwise `and`/`or`/`xor`, constant-count `shl`, and
    constant-count arithmetic `shr` (`psrlq` plus a per-lane sign mask built
    with `pshufd $0xF5`/`psrad $31`, `psllq` and `por`);
  - `i32`: `add`, `sub`, `mul` (packed 64-bit product per lane from
    `pmuludq` plus two sign-correction terms; a `pcmpeqd`/`movmskpd` check
    traps `R0002` when either lane's product exceeds 32-bit signed range),
    bitwise `and`/`or`/`xor`, and constant-count `shl`/`shr` (`psrad` over
    the canonical sign-extended 64-bit slots, with canonical sign extension
    restored after the 32-bit lane mask);
  - `u32`: `add`, `sub`, `mul` (`pmuludq`), bitwise `and`/`or`/`xor` and
    constant-count `shl`/`shr`, all masked to 32 bits per lane.
  Operands may themselves be nested supported operations of the same type.
  Shift counts must be literals strictly narrower than the element type
  (`< 32` for 32-bit types, `< 64` for 64-bit types) because the scalar
  lowering masks the count by 31/63.
- Expression trees are bounded: at most 32 nodes after expanding shared
  temporaries, 4 distinct source arrays, 8 live `f64` registers
  (`xmm0`-`xmm7`), and 8 saved integer operands (`xmm8`-`xmm15`, used when
  both operands of a node are nested).
- Every signed `add`/`sub`/`mul` in the body must feed the stored value. An
  unused trapping temporary would not be emitted by the packed lowering, so
  such a loop stays scalar to keep its `R0002`.
- Sub-word packed integer lanes are normalized once per loaded leaf (u32
  masks with `pand`, i32 sign-extends with `psrad`/`pand`/`por`) so the packed
  result is independent of unused upper bits left by a 32-bit producer; the
  broadcast lane masks live in `xmm6`/`xmm7` and are materialized once before
  the packed loop. Results are stored back as canonical sign/zero-extended
  64-bit slots, exactly matching the scalar lowering.
- Element copies work for any primitive array element type (`movdqu` copies
  the 64-bit IR element words).

Anything else — dynamic bounds, integer division/modulo, reductions, min/max
or other operations, calls, globals, strings, nested branches, unknown
temporaries, or an unproven array length — is rejected before emission and
runs the exact scalar code.

### Packed `i64` multiply

SSE2 has no 64-bit multiply, so each lane builds the full 128-bit product from
four exact `pmuludq` 32x32->64 partial products:

```
t1 = a_hi*b_lo + (a_lo*b_lo >> 32)
t2 = a_lo*b_hi + (t1 & 0xFFFFFFFF)
hi = a_hi*b_hi + (t1 >> 32) + (t2 >> 32)
lo = (t2 << 32) | (a_lo*b_lo & 0xFFFFFFFF)
hi_signed = hi - (a < 0 ? b : 0) - (b < 0 ? a : 0)
```

The product fits in `i64` iff `hi_signed` equals the sign extension of `lo`,
which is the condition under which scalar `imulq` leaves `OF` clear. A
`pcmpeqd`/`movmskpd` check over both lanes jumps to the ordinary `R0002` stub
otherwise. The scalar tail uses `imulq`/`jo`.

### Why `f64` reductions are not vectorized

Loops such as `s = s + a[i]` and `if a[i] < m { m = a[i]; }` stay scalar:

- **sum**: `f64` addition is not associative. The scalar loop and the VM
  compute the strict left fold `((s + a0) + a1) + ...`; two lanes compute two
  partial sums and combine them at the end, which changes rounding, can
  overflow to infinity differently, and can change the sign of zero. For
  `[1e16, 1, -1e16, 1]` repeated four times, source order gives 1 while two
  lanes give 8. Keeping the order means adding lanes one at a time, which
  leaves no packed arithmetic.
- **min/max**: the language has no `f64` min/max operation, only
  compare-and-branch source patterns, and the matcher rejects branches in the
  body. `minpd`/`maxpd` return the second operand for NaN inputs and for
  `-0.0` versus `+0.0`, so the result depends on operand order and on which
  element reaches which lane: a NaN accumulator, or equal zeros of opposite
  sign, can give a different result from the sequential loop.

## Semantics preservation

- **Bounds / arithmetic traps**: `N` is a literal equal to every array
  length, `i` starts at 0 and increments by one without overflow, so all
  packed accesses are provably in bounds and no `R0001` check can fire.
  `f64` operations do not trap. `u64` arithmetic wraps without traps. Signed
  overflow is checked at every node of a chained tree, so an intermediate
  overflow traps even if the final value would fit. The body has no other
  side effects and `R0002` is its only possible arithmetic trap, so checking
  two elements at once cannot be observed. `i64` add/sub checks both lanes for signed overflow with SSE2 bit tricks and
  jumps to the ordinary `R0002` trap stub if either lane overflows; both
  lanes trap with the same diagnostic and exit code as the scalar loop. The
  same check applies to `i32` add/sub, with the sign bit taken from bit 31 of
  each 64-bit lane (`psllq $32` before `movmskpd`). `u32`/`u64` unsigned
  arithmetic wraps exactly like the scalar lowering; note that the VM traps
  on unsigned add/sub/mul overflow, so `u32` wrapping loops are verified for
  `-O0`/`-O1`/`-O2` direct parity rather than against the VM.
- **Aliasing / value semantics**: the output array local is a fresh heap
  allocation. All source array pointers are loaded from the original locals
  before the output local is rewritten, and all reads come from those
  original snapshots; no source array is mutated in place. Because each
  iteration reads and writes its own index `i` before the next iteration
  touches a different index, the snapshot reads are identical to sequential
  copy-on-write updates even when array locals alias (`b = a`).
  `Array.set` value semantics are preserved for every observable alias.
- **Allocation / OOM**: one fresh result array of the same size as the first
  scalar `ARRAY_SET` allocation replaces `N` intermediate arrays. OOM remains
  a terminal trap at the same first allocation; intermediate garbage
  allocations are eliminated as dead allocations (they are unobservable
  except under resource exhaustion).
- **Scalar tail**: an odd `N` (`K = 1`) leaves one element to a scalar tail
  emitted with the equivalent scalar SSE/GPR instruction sequence. The
  induction local is materialized to `i == N` at exit.
- **Fallback**: if the matcher rejects a loop, the ordinary scalar stack
  lowering executes it instruction-for-instruction; if a function contains a
  vectorizable loop it is routed through the linear stack lowering (SSA
  lowering is skipped for that function) to run the fast path.

## Deterministic receipts

`DirectX64SizeStats` (see `src/backend/direct_x64.h`) now reports:

| Field | Meaning |
| --- | --- |
| `loops_vectorized` | Count of canonical loops lowered to packed code. |
| `vector_packed_elements` | Statically proven element count handled in 2-lane packed pairs. |
| `vector_tail_elements` | Scalar tail element count. |
| `vector_loop_bytes` | Deterministic bytes emitted for the vectorized loop regions. |

They are populated by `direct_x64_emit_executable_stats()` (ordinary
executable) and by `direct_x64_emit_executable_min_size_ex()` (min-size
executable, alongside the existing size/ICF/proof/peephole receipts). The
fields are pure functions of the input IR and codegen mode: identical input
produces identical bytes and identical stats.

## Tests

`tests/backend/test_vectorize.py` compiles `tests/backend/direct_harness.c`
and covers:

- execution across `-O0/-O1/-O2` compared with VM output (including odd tail
  and `-O2` paired-lane unrolled loops);
- `f64` add/sub/mul/div and constant broadcast, `u64` sub/mul (including
  wrapping high-bit products and odd tails), i64 overflow trap parity,
  element copies and alias snapshots;
- broader packed integer ops: `i32` add/sub/mul/bitwise/`shl` with checked
  overflow, `u32` add/sub/mul/bitwise/shift, `i64` `shl`,
  `u64` bitwise/`shl`/`shr`, odd-count scalar tails for integer element
  types, and packed `i32` `R0002` add/multiply trap parity;
- packed `i64` multiply at the `i64` range limits, with `R0002` parity for
  overflow in lane 0, lane 1 and the scalar tail;
- chained `i32`/`u32`/`i64`/`u64` trees (left-deep, right-deep and both
  operands nested), intermediate-node traps, and `i64` `shr` of values beyond
  32 bits. These compare with values computed in Python, because `-O0` also
  uses the vectorizer and is not an independent scalar reference;
- scalar fallback for dynamic bounds, i32 division, unused trapping
  temporaries, `f64` sum/min reductions and traps after observable output;
- deterministic ELF/asm/stats and `vector_*` size receipts through both
  ordinary and `--min-size` paths.
