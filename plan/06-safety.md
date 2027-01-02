# 06 — Safety, Memory Model, and Verification

Goal: **safest practical systems language** — zero undefined behavior in
well-typed safe code, data-race freedom, deterministic cleanup, and every
unsafe boundary justified by a machine-checked obligation or audited
invariant. "Like Rust" is the floor, not the ceiling: add origin-inferred
borrows without lifetime noise, linear types, refinement facts, and a
verification gate that makes agent/human mistakes fail mechanically.

## 1. Safety layers

1. **Static type + ownership + linearity + capability checks** (compile
   time, per definition, linear-time algorithms).
2. **Runtime checks that trap** (bounds, overflow, division by zero,
   invalid option/result unwraps, contract violations, arithmetic edge
   cases) with stable `R####` codes and source-located frames.
3. **Proof/verification gate** (`lang verify`): contracts, refinement
   predicates, `unchecked` justifications; SMT (Z3) for decidable fragments
   plus runtime fallback; obligations with stable IDs, waiver registry,
   proof cache.
4. **Testing/differential/sanitizer gates**: reference interpreter oracle,
   conformance corpus, property tests, fuzzing, mutation testing, ASan/UBSan/
   TSan, debug sentinels.
5. **Formal proofs (later)**: Lean/Coq for the core calculus (type + move +
   linearity + origin rules), progress/preservation, checked predefined
   IR verifier; trusted computing base documented and kept small.

## 2. Memory safety rules (normative sketch)

- **Initialization**: no uninitialized reads; variables definitely
  initialized on all paths before use.
- **Moves**: use-after-move is a compile error; reassignment re-initializes;
  moved-from values checked on all paths; conditional moves require
  re-initialization on the other branch.
- **Views/origins**: a view `view T`/`view mut T` is valid only while its
  origin is alive and not mutated (for read views: no write to origin; for
  mut views: exclusive). Views can't outlive their origin (return/assign
  checks). No dangling views.
- **Linear types**: must be consumed exactly once on every exit path
  (`return`, `?`, `break`, `continue`, error); `defer`/`errdefer` ordering
  defined; double-consume rejected.
- **Drop**: deterministic reverse-declaration order at scope exit and on
  early exits; recursive drop-managed types bounded (reject recursive
  drop types to keep destruction depth finite); fields destroyed once.
- **Concurrency**: `Send`/`Share` bounds checked; `scope` joins/cancels all
  tasks; channels/mutex/atomics are the only shared-mutable primitives;
  atomics have explicit orderings (relaxed/acquire/release/acq_rel/seq_cst)
  validated; no data races by construction.
- **FFI/unchecked**: raw pointers, slices, pointer arithmetic, string/callback
  FFI, pointer casts only inside `unchecked "reason" { ... }`; each block
  needs a discharged `requires`/invariant or documented invariant + test;
  `lang audit` lists every site and waiver, fails on unjustified entries.

## 3. Traps (defined runtime failures, never UB)

Registered codes and behavior:
- bounds index, slice range, overflow/underflow, division/remainder by zero,
  invalid cast (if checked), unwrap of `None`/`Err`, contract violation,
  capacity/allocation failure (abort or checked result), uncaught error
  boundary, null-like deref in unchecked paths (documented as trap where
  detectable), unreachable.
- VM and every native backend produce identical trap code and report
  shape (module, function, line, col); debug/dev builds include frames;
  release traps flush stderr and exit 101.
- Tests: `// expect-trap: R####`, `// expect-trap-location: L:C func`,
  `// expect-trap-frames: N`.

## 4. `unchecked` discipline

- Lexical `unchecked "reason" { ... }` blocks with optional `requires`
  precondition; compiler records every block (file, line, reason, checks
  waived) into `build/verify/waivers.json`.
- `lang verify` discharges the precondition statically with the SMT
  solver or requires an adjacent `// invariant: ...` document + conformance
  test; unproved waiver = failure unless explicitly allowed by project
  policy (`allow_unproved_unchecked` setting, off by default).
- Stdlib rule: no `unchecked` without a tested invariant; audit report
  published; CI diffs waiver count.

## 5. Contract and refinement system

- Syntax:
  - `fn f(x: T) -> R requires cond ensures cond with result`
  - `type Month = u8 where 1 <= self <= 12`
  - loop contracts (`invariant`, `decreases`) on loops.
- Semantics: checks executed in debug/test builds; `verify` statically
  proves where possible; release builds elide proven checks; unproven
  contracts either stay as runtime checks (default) or fail verification
  in `verified` modules.
- Facts exposed to optimizer: ranges, non-null, alignment, no-alias,
  length relations, monotonic measures (for bounds check elision and LLVM
  metadata).
- Inference: local, predicate-level (no general dependent types); solver
  interactions bounded by a budget; unknown ⇒ runtime check (never
  unsound).
- Reports: `lang verify --list` shows obligation ID, status (proved /
  runtime-checked / unproved / waived), source span, proof time.

## 6. Reference oracle and differential testing

- **Reference interpreter** in Python (independent of the compiler
  implementation): executes the core language semantics; used by every
  conformance test to compare stdout/stderr/exit/trap/frames against the
  bytecode VM and the native backends.
- Conformance tests self-describing with directives:
  `// expect-exit`, `// expect:`, `// expect-error: E####`,
  `// expect-error-span`, `// expect-trap: R####`, `// expect-lint: W####`.
- **Property tests**: random well-typed program generator + small-step
  interpreter checking progress/preservation/determinism; all backends run
  the same programs and match.
- **Mutation testing**: deterministic corpus mutations ensure the suite
  catches broken compiler behavior; negative tests assert required
  rejections.
- **Fuzzing**: libFuzzer targets for lexer, parser, typechecker, borrow
  checker, IR verifier, codecs, store reader, package manifest/lock.
- **Sanitizers**: ASan/UBSan configs of compiler and generated code;
  TSan for concurrency runtime + generated threading code; LeakSanitizer.
- **Debug runtime sentinels**: poison moved values, double-drop detection,
  allocator tracking (debug builds only; off in release as specified).

## 7. Trusted computing base (TCB)

The current audited TCB, trust boundary, supply-chain/toolchain pinning,
FFI/runtime/OS/hardware assumptions, and threat model live in
[`docs/tcb.md`](../docs/tcb.md). Keep the TCB small and documented:

- Front end (lexer/parser/typechecker/borrow checker) + **IR verifier** +
  runtime checks + `librt` primitives (allocation, synchronization,
  syscalls).
- Optimizer and codegen backends are trusted only via: verifier around
  each pass, translation validation tests, golden IR snapshots,
  differential execution vs reference interpreter, and benchmark gates.
- Document every unsafe primitive in `docs/tcb.md` and review additions with
  an RFC.
- Proof checking is audited by `scripts/proof_audit.py` and the checked
  manifest (`proofs/lean/proof-manifest.json`): forbidden proof tokens,
  exact key-theorem signatures, pinned Lean toolchain, kernel `#print axioms`,
  theorem dependency graph, and coverage report.
- Later: Lean proof of type safety/move/origin core rules and verifier
  soundness properties (as in Lore's `verification/lean` direction).

## 8. Safety test matrix (must exist before 0.1)

| Area | Tests |
|---|---|
| Moves/borrows/views | move after use, move in branch, borrow conflict, view outliving origin, return view of local, fields/payloads/arrays of views |
| Linear types | forgot consume, double consume, consume on error path, defer ordering |
| Drops | order, conditional drop flags, match payload ownership, recursive types rejected |
| Traps | each R#### code, exact location/frames across VM/ref/native |
| Concurrency | Send/Share rejection, scope join/cancel, channel close/drain, atomic orderings, TSan suite |
| Contracts/refinement | proved/runtime/unproved classification, waivers, cache, SMT budgets |
| Unchecked | audit listing, unjustified waiver failure, invariant tests |
| FFI | @repr(c) layout, ownership transfer/borrow, callbacks, unchecked gating |
| Compiler robustness | fuzz corpora, malformed store/IR/bytecode, resource limits |

Passing `make gate` (all of the above + spec-check + runtime/memory/size/
compile benchmarks) is the only definition of done for a safety-relevant
change.
