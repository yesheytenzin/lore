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
    check using `pxor`/`pand`/`movmskpd`, trapping `R0002`), bitwise
    `and`/`or`/`xor`, constant-count `shl`, and constant-count arithmetic
    `shr` (`psrlq` plus a per-lane sign mask built with `pshufd $0xB5`,
    `psllq` and `por`, preserving wrapping signed semantics);
  - `i32`: `add`, `sub`, `mul` (packed 64-bit product per lane from
    `pmuludq` plus two sign-correction terms; a `pcmpeqd`/`movmskpd` check
    traps `R0002` when either lane's product exceeds 32-bit signed range),
    bitwise `and`/`or`/`xor`, and constant-count `shl`/`shr` (`psrad` over
    the canonical sign-extended 64-bit slots, with canonical sign extension
    restored after the 32-bit lane mask);
  - `u32`: `add`, `sub`, `mul` (`pmuludq`), bitwise `and`/`or`/`xor` and
    constant-count `shl`/`shr`, all masked to 32 bits per lane.
  The integer grammar is deliberately restricted to a single binary op whose
  operands are leaves (array element at `i` or a literal), and shift counts
  must be literals strictly narrower than the element type (`< 32` for 32-bit
  types, `< 64` for 64-bit types) because the scalar lowering masks the count
  by 31/63. Signed `i64` multiply still needs a packed 128-bit overflow
  check and stays scalar; unsigned `u64` multiply wraps and is vectorized.
- Sub-word packed integer lanes are normalized once per loaded leaf (u32
  masks with `pand`, i32 sign-extends with `psrad`/`pand`/`por`) so the packed
  result is independent of unused upper bits left by a 32-bit producer; the
  broadcast lane masks live in `xmm6`/`xmm7` and are materialized once before
  the packed loop. Results are stored back as canonical sign/zero-extended
  64-bit slots, exactly matching the scalar lowering.
- Element copies work for any primitive array element type (`movdqu` copies
  the 64-bit IR element words).

Anything else — dynamic bounds, chained integer expressions, signed `i64`
multiply overflow checks, min/max or other operations, calls, globals,
strings, nested branches, unknown temporaries, or an unproven array length —
is rejected before emission and runs the exact scalar code.

## Semantics preservation

- **Bounds / arithmetic traps**: `N` is a literal equal to every array
  length, `i` starts at 0 and increments by one without overflow, so all
  packed accesses are provably in bounds and no `R0001` check can fire.
  `f64` operations do not trap. `u64` arithmetic wraps without traps. `i64`
  add/sub checks both lanes for signed overflow with SSE2 bit tricks and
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
- conservative scalar fallback for dynamic bounds, i32 arithmetic and traps
  after observable output;
- deterministic ELF/asm/stats and `vector_*` size receipts through both
  ordinary and `--min-size` paths.
