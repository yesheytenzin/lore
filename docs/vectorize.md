# Safe Packed Loop Vectorization (Direct x86-64 SSE2/AVX2 and AArch64 NEON)

`src/backend/vector_loop.c` provides the shared conservative, deterministic
loop matcher used by both `src/backend/direct_x64.c` (SSE2/AVX2) and
`src/backend/arm64_direct.c` (NEON). It is deliberately a **proven-subset**
optimization: only canonical counted array loops whose entire body matches a
small pure-expression map grammar or the canonical integer min/max reduction
shape are vectorized, and every other loop keeps the ordinary scalar lowering
unchanged. There is no speculative vectorization,
no external assembler, and no compiler `-mavx2` requirement: both backends
encode the packed instructions directly.

The direct x86-64 backend probes the host CPU at runtime with baseline-safe
CPUID/XGETBV and selects 4x64-bit-lane AVX2 (VEX-encoded) lowering when
available, otherwise falling back to baseline-safe 2x64-bit-lane SSE2 (or
scalar for AVX2-only comparison loops). The emitted executables contain no
VEX/AVX instructions on the SSE2 path, so a baseline build still runs on
non-AVX2 CPUs. The direct AArch64 backend emits base FP/SIMD/NEON (ASIMD),
the same architectural baseline already required for its scalar `f64`
lowering; it does not perform runtime HWCAP dispatch.

## Recognized map loop shape

A loop header `LABEL L0` is vectorized as a map loop only when all of the
following hold:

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
  `B[i]` (element copy), a bare scalar literal (constant-splat broadcast
  store added for both backends), or a straight-line expression tree over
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
    constant-count `shl`/`shr`, all masked to 32 bits per lane;
  - unary `neg` and bitwise `~` (`BITNOT`) on all four integer element types,
    and unary `neg` on `f64`: integer signed `neg` checks both lanes for the
    single overflowing value `INT_MIN` and traps `R0002` (the scalar tail uses
    `neg`/`jo`); unsigned `neg` computes wrapping `0 - x` with the lane mask;
    `BITNOT` uses a packed all-ones `pcmpeqd`/`pxor` and restores canonical
    sub-word lanes; `f64` `neg` flips both sign bits with a broadcast
    `0x8000000000000000` XOR (the scalar tail uses the low lane);
  - comparisons `==`, `!=`, `<`, `<=`, `>`, `>=` over the four integer types
    or `f64`, storing canonical `bool` (`0`/`1`) results into a `bool[N]`
    array. Packed comparison is an **AVX2-only** feature (4x64-bit lanes,
    using `vpcmpeqq`/`vpcmpgtq` plus unsigned bias for `u64`, and ordered
    `vcmppd` predicates for `f64` with scalar-compatible NaN behavior:
    `EQ_OQ`/`NEQ_UQ`/`LT_OQ`/`LE_OQ`/`GT_OQ`/`GE_OQ`). On SSE2-only hosts
    and AArch64 the matcher rejects comparison loops and the exact scalar
    lowering runs. Comparison operands may contain any supported arithmetic
    tree, so intermediate signed overflow still traps `R0002`.
  Operands may themselves be nested supported operations of the same type.
  Shift counts must be literals strictly narrower than the element type
  (`< 32` for 32-bit types, `< 64` for 64-bit types) because the scalar
  lowering masks the count by 31/63.
- Expression trees are bounded: at most 32 nodes after expanding shared
  temporaries, 4 distinct source arrays, 8 live `f64` registers
  (`xmm0`-`xmm7`), and 8 saved integer operands (`xmm8`-`xmm15`, used when
  both operands of a node are nested).
- Every signed `add`/`sub`/`mul`/`neg` in the body must feed the stored value.
  An unused trapping temporary would not be emitted by the packed lowering, so
  such a loop stays scalar to keep its `R0002`.
- Sub-word packed integer lanes are normalized once per loaded leaf (u32
  masks with `pand`, i32 sign-extends with `psrad`/`pand`/`por`) so the packed
  result is independent of unused upper bits left by a 32-bit producer; the
  broadcast lane masks live in `xmm6`/`xmm7` and are materialized once before
  the packed loop. Results are stored back as canonical sign/zero-extended
  64-bit slots, exactly matching the scalar lowering.
- Element copies work for any primitive array element type (`movdqu` copies
  the 64-bit IR element words).

Anything else — dynamic bounds, integer division/modulo, general reductions,
non-integer min/max, other operations, calls, globals, strings, nested
branches, unknown temporaries, or an unproven array length — is rejected
before emission and runs the exact scalar code. Canonical **integer min/max
reductions** are handled by the separate reduction matcher documented below;
float reductions and arithmetic-sum reductions remain scalar.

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
`pcmpeqd`/`movmskpd` check over all lanes (2-bit mask `0x3` on SSE2, 4-bit mask
`0xF` on AVX2) jumps to the ordinary `R0002` stub otherwise. The scalar tail
uses `imulq`/`jo`.

### Packed integer min/max reductions

A canonical integer reduction loop of the form

```
i = 0; while i < N {
  if a[i] < m { m = a[i]; }   // or >, <=, >= with either operand order
  i = i + 1;
}
```

is matched by `vec_match_reduction()` in `src/backend/vector_loop.c` and
lowered by both packed backends when the element type is `i32`, `u32`, `i64`
or `u64` and the array is a fixed `N`-element array whose length equals the
literal loop bound. The initial accumulator is an arbitrary existing local
value (it need not be an element of the array); the matcher reads it at loop
entry and combines every element with it. Equivalent comparison orientations
(`a < m`, `a <= m`, `m > a`, `m >= a` for min; the `>`/`<` mirrors for max)
are normalized to one of the two reduction kinds, and both the optimized
`LABEL skip` shape and the unoptimized `JMP merge; LABEL skip; LABEL merge`
if-without-else shape are accepted. Strict `==`/`!=` conditions, arithmetic
updates, dynamic bounds, f64 element types, array writes, calls/globals, and
any other side effect in the body fail closed to the exact scalar lowering.

Why this subset is semantics-preserving:

- integer min/max are associative, commutative and idempotent, and no
  arithmetic instruction or trap exists in the body, so reordering elements
  across lanes (including repeating an initial `a[0]` or combining an odd
  scalar tail) produces the exact same total result;
- signed `i32`/`i64` and zero-extended `u32` values are canonical 64-bit
  slots, so a signed 64-bit compare orders signed 32-bit lanes and both
  signed/unsigned comparisons for 32/64-bit values are exact; `u64` XORs the
  sign bit before `vpcmpgtq` (and the equivalent sign-bit bias in NEON `.2d`
  lanes) and XORs it back afterward;
- the array is read-only in the loop and the accumulator/induction locals are
  the only written locals, so alias snapshots and every observable local
  value after the loop are preserved; the induction local is materialized to
  `N` at exit;
- on x86-64 AVX2 emits 4x64-bit packed compare/select lanes plus a scalar
  horizontal combine and `0..3` scalar tail via `vpcmpgtq`/`vpandn`/
  `vextracti128`/`vpextrq`; baseline SSE2 hosts, and counts below four, keep
  the whole reduction scalar (explicit fallback, never a partial rewrite);
- direct AArch64 NEON emits 2x64-bit lanes with `cmgt .2d` + bitwise select
  (`not`/`and`/`orr`) and scalar horizontal combine/`0..1` tail, including the
  `u64` sign bias;
- `f64` min/max and all `f64`/integer sum reductions remain scalar: floating
  point addition is non-associative and NaN/`-0.0` operand order is
  observable, and integer checked-sum trap timing cannot be reordered without
  changing which intermediate overflows first. Only min/max reductions with
  no arithmetic traps are admitted.

### Why `f64` and sum reductions are not vectorized

Loops such as `s = s + a[i]` and `if a[i] < m { m = a[i]; }` over `f64` stay
scalar:

- **sum**: `f64` addition is not associative. The scalar loop and the VM
  compute the strict left fold `((s + a0) + a1) + ...`; two lanes compute two
  partial sums and combine them at the end, which changes rounding, can
  overflow to infinity differently, and can change the sign of zero. For
  `[1e16, 1, -1e16, 1]` repeated four times, source order gives 1 while two
  lanes give 8. Keeping the order means adding lanes one at a time, which
  leaves no packed arithmetic.
- **integer sum**: signed addition traps `R0002` on intermediate overflow, so
  reordering lane partial sums could skip or move the trap; unsigned native
  wrapping and VM overflow traps are already documented as distinct, so no
  packed integer sum is claimed.
- **f64 min/max**: the language has no `f64` min/max operation, only
  compare-and-branch source patterns. `minpd`/`maxpd` return the second
  operand for NaN inputs and for `-0.0` versus `+0.0`, so the result depends
  on operand order and on which element reaches which lane: a NaN accumulator,
  or equal zeros of opposite sign, can give a different result from the
  sequential loop. Integer min/max reductions have no such nondeterminism and
  are vectorized as described above.

### AArch64 NEON lowering

The direct AArch64 backend consumes the same shared `VecLoopMatch` and lowers
packed pairs in 2x64-bit NEON lanes over the 8-byte IR element slots:

- `f64`: `fadd`, `fsub`, `fmul`, `fdiv` and `fneg` `.2d`;
- `i32`/`u32`/`i64`/`u64`: `add`/`sub` `.2d`, bitwise `and`/`orr`/`eor`,
  `not`, `neg`, constant-count `shl`/`sshr`/`ushr` `.2d`;
- `u32` multiply uses `mul .4s` (canonical zero-extended 32-bit lanes);
- `i32` multiply uses `uzp1` + signed widening `smull .2s->.2d` plus a
  canonical-low-32 range check; `u32`/`i64`/`u64` multiply uses `uzp1`/`uzp2`
  + `umull` partial products with the same exact high-half sign-correction
  and overflow test as the SSE2 path;
- loads/stores use `ldr q`/`str q` (AArch64 normal-memory Q accesses are
  unaligned-safe); constants are broadcast with `fmov d` + `dup v.2d`; the
  zero register is materialized once with `movi v31.2d, #0`.

Signed `i32` add/sub/neg/`shl` and `i32` multiply detect range overflow by
canonical sign-extension of the low 32 bits and comparing it with the exact
64-bit lane result; signed `i64` add/sub use the packed sign-bit formula and
`i64` neg compares the operand/result sign. Signed `i32`/`i64` multiply detect
overflow from the exact product or high half. Any failing lane traps `R0002`
through `cmeq`/`addp`/`fmov` + conditional branch to the ordinary trap stub.
Unsigned operations wrap modulo the declared width and canonicalize sub-word
lanes. Odd tails are emitted with scalar GPR/fp code using the same checked
arith helpers, so lane/tail trap diagnostics, exit code and prior stdout match
the VM and scalar lowering. Integer `div`/`mod`, dynamic bounds, general reductions,
and unsupported expressions are rejected by the matcher and run the exact
scalar lowering with unchanged `R0003` (division by zero) and `R0002`
(`INT_MIN / -1`) traps. There is no SVE lowering or AArch64 runtime HWCAP dispatch;
unsupported target extensions/operations fall back explicitly to scalar code
rather than emitting an instruction the baseline does not guarantee.

## x86-64 runtime AVX2 dispatch

`direct_x64.c` probes AVX2 without compiling any AVX instructions into the
compiler itself: CPUID leaf 0 checks the maximum leaf, leaf 1 requires
`OSXSAVE` and `AVX`, `XGETBV(0)` requires `XCR0` SSE+AVX state bits, and
CPUID leaf 7 subleaf 0 requires `EBX.AVX2`. The probe result chooses the
packed-loop emitter per compilation (`use_avx2`); the selection is
deterministic for a given host and environment.

Explicit override for reproducible builds and fallback testing is available
through the documented environment variable `LANG_X64_VECTOR_ISA`:

| Value | Behavior |
| --- | --- |
| `auto` (default when unset) | Use runtime CPUID/XGETBV detection. |
| `sse2` | Force the baseline 2-lane SSE2 lowering (no VEX bytes emitted). |
| `avx2` | Require AVX2; fail closed with an `E0000` diagnostic if the host/OS lacks it. |
| anything else or empty | Fail closed with an `E0000` diagnostic (never silently ignore). |

On AVX2, every supported packed operation runs in 4x64-bit YMM lanes over
32-byte `vmovdqu` loads/stores (all existing SSE2 integer/f64 operations:
add/sub/mul, bitwise, constant shifts, unary neg/bitnot, f64 div, element
copy, constant splat, plus the AVX2-only comparisons). VEX helpers encode
explicit 3-byte prefixes for maps 0F/0F38 and YMM8..YMM15; immediate AVX2
shifts use `VEX.vvvv` as the non-destructive destination as required by the
ISA. The scalar tail is now a generic loop over the remaining `0..lanes-1`
elements (0..3 for AVX2, 0..1 for SSE2) emitted with the same scalar
expression lowering and checked arithmetic/trap stubs. Loops whose element
count is below 4 use SSE2 when available; comparison loops with fewer than
4 elements stay scalar.

On SSE2-only hosts, the existing baseline 2-lane emitter runs unchanged and
emits legacy SSE2 instructions only; AVX2-only comparison loops fall back to
the exact scalar lowering. There is no silent emulation of an unsupported
feature and no automatic SSE2/AVX2 code mosaic in one binary.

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
  on SSE2; on AVX2 `N % 4` elements remain for the generic scalar tail loop
  (0..3 iterations) emitted with the equivalent scalar SSE/GPR sequence. The
  packed and tail loops use the same checked arithmetic lowering, so lane and
  tail trap diagnostics (`R0002`), exit code and prior stdout ordering match
  the VM/scalar path. The induction local is materialized to `i == N` at exit.
- **Comparisons**: packed AVX2 comparisons produce canonical `0`/`1` bool
  lanes matching the scalar comparison semantics (ordered predicates for
  `f64`, NaN ordered behavior matching `ucomisd`, signed integer compares and
  explicit sign-bit bias for `u64`). Comparison operands evaluate through the
  same packed arithmetic walkers, so intermediate overflow traps `R0002`.
  Non-AVX2 hosts execute comparison loops with the ordinary scalar lowering.
- **Fallback**: if the matcher rejects a loop, the ordinary scalar stack
  lowering executes it instruction-for-instruction; if a function contains a
  vectorizable loop it is routed through the linear stack lowering (SSA
  lowering is skipped for that function) to run the fast path. Unsupported
  `LANG_X64_VECTOR_ISA=avx2` or invalid selector values fail compilation with
  `E0000` rather than falling back silently.

## Deterministic receipts

`DirectX64SizeStats` (see `src/backend/direct_x64.h`) now reports:

| Field | Meaning |
| --- | --- |
| `loops_vectorized` | Count of canonical loops lowered to packed code (SSE2 or AVX2). |
| `vector_packed_elements` | Statically proven element count handled in packed lanes (2-lane SSE2 or 4-lane AVX2). |
| `vector_tail_elements` | Scalar tail element count (0..1 SSE2, 0..3 AVX2). |
| `vector_loop_bytes` | Deterministic bytes emitted for the vectorized loop regions. |
| `vector_avx2_loops` | Count of loops emitted through the VEX/AVX2 path (zero on SSE2-only hosts or with `LANG_X64_VECTOR_ISA=sse2`). |
| `vector_avx2_packed_elements` | Packed element count inside AVX2 loops. |
| `vector_avx2_loop_bytes` | Deterministic bytes of AVX2 loop regions. |
| `vector_reduction_loops` | Count of integer min/max reduction loops lowered to packed code (subset of `loops_vectorized`). |
| `vector_reduction_elements` | Total source elements consumed by those reduction loops (packed lanes plus scalar tail). |

They are populated by `direct_x64_emit_executable_stats()` (ordinary
executable) and by `direct_x64_emit_executable_min_size_ex()` (min-size
executable, alongside the existing size/ICF/proof/peephole receipts). For a
fixed input IR, codegen mode and ISA selection environment, identical input
produces identical bytes and identical stats; auto-selected AVX2 vs forced
SSE2 intentionally produce different (deterministic) artifacts and receipts.

The direct AArch64 backend publishes the same fields plus the two reduction
fields in `DirectArm64Stats` via `direct_arm64_emit_executable_stats()`; its
vector loop bytes are measured on the same deterministic code buffer used for
ELF output. Tests assert identical receipts and byte-identical ELF output across
repeated runs.

Functions containing a vectorizable loop are lowered through the linear
stack path, which also consumes the shared `lang_ir_range_proof_compute`
flags for assert/contract checks and scalar bounds/arithmetic checks outside
the vectorized region; those elisions are included in the same
`proof_checks_elided` receipt and leave dynamic trap/backtrace paths intact.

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
- packed unary `NEG`/`BITNOT` across all four integer element types and `f64`
  `NEG`, covering odd scalar tails, `i32`/`i64` `INT_MIN` overflow trap parity
  in packed lanes and the tail, unsigned wrapping results, and deterministic
  vector receipts;
- chained `i32`/`u32`/`i64`/`u64` trees (left-deep, right-deep and both
  operands nested), intermediate-node traps, and `i64` `shr` of values beyond
  32 bits. These compare with values computed in Python, because `-O0` also
  uses the vectorizer and is not an independent scalar reference;
- scalar fallback for dynamic bounds, i32 division, unused trapping
  temporaries, `f64` sum/min reductions and traps after observable output;
- deterministic ELF/asm/stats and `vector_*` size receipts through both
  ordinary and `--min-size` paths;
- packed integer min/max reductions (`i32`/`u32`/`i64`/`u64`, both compare
  orientations, `<=`/`>=`, arbitrary initial accumulator, odd tails 1/2/3,
  count below four scalar fallback, forced-SSE2 scalar fallback with zero
  reduction receipts, AVX2 reduction receipts/assembly markers, deterministic
  min-size receipts) and scalar f64 reduction fallback.
`tests/backend/test_arm64_direct.py` (`check_neon_vectorize`) builds the
AArch64 harness, checks deterministic NEON assembly/receipts/ELF bytes,
cross-assembles the rendered NEON text with clang, and runs the generated
AArch64 executables under `qemu-aarch64-static` for:

- `f64` add/sub/mul/div/neg odd-tail loops and exact `loops_vectorized=1`,
  `vector_packed_elements=16`, `vector_tail_elements=1` receipts;
- `i32`/`i64`/`u32`/`u64` add/sub/mul/bitwise/shift/neg/bitnot chains, odd
  tails, constant-splat stores and alias snapshots, with x86-64 direct and VM
  parity (native unsigned wrapping parity against x86-64);
- `R0002` trap parity for signed `i32`/`i64` add/multiply/neg overflow in
  lane 0, lane 1 and the scalar tail, and scalar `R0003` divide-by-zero /
  `R0002` `INT_MIN / -1` fallback traps;
- scalar fallback receipts (all zero) for division, `f64` reductions and
  dynamic bounds.

The same suite exercises the AVX2 path on AVX2 hosts (`auto` default) and
adds:

- explicit `LANG_X64_VECTOR_ISA=auto|sse2|avx2` dispatch tests: forced SSE2
  emits no VEX instructions, records zero AVX2 receipts, executes identically
  and is byte-deterministic; explicit AVX2 runs only when supported and
  otherwise fails loudly with `E0000`; invalid selector values fail loudly;
  min-size stats expose the same receipts;
- AVX2 packed comparisons `EQ`/`NE`/`LT`/`LE`/`GT`/`GE` across `i32`, `i64`
  and `f64` with odd tails (including tail sizes 2 and 3), VM parity,
  compare-operand `R0002` overflow trap parity in packed lanes and scalar
  tails, and scalar fallback receipts on forced-SSE2 hosts;
- `tests/unit/test_ir.c` verifies the AVX2/SSE2 dispatch receipt selection,
  compare-loop scalar fallback and fail-closed invalid/unsupported override.

`tests/differential/corpus/optimizer_vectorize.lore`,
`optimizer_vectorize_trap.lore`, `optimizer_vectorize_compare.lore` and
`optimizer_vectorize_reduce.lore` extend the direct-vs-LLVM and VM-vs-direct
differential corpus with packed loops, odd tails, constant stores, signed
multiply, trap ordering, AVX2 comparisons/bool results and signed/unsigned
integer min/max reductions with scalar f64 fallback.

Limits: runtime dispatch is host-probed at compile time (there is no
in-binary multi-ISA code mosaic or runtime per-function dispatch), AVX-512
and SVE are not implemented, AArch64 has no HWCAP-selected wider lowering,
x86-64 packed min/max reductions require AVX2 (SSE2 and counts below four
stay scalar), integer/f64 sum and f64 min/max reductions remain scalar, and
there are still no formal translation-validation certificates for the packed
lane transforms. Runtime CPUID probing and external assembler/linker
are trusted implementation/TBC components as documented in `docs/tcb.md`.
