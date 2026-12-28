# 05 — Backends, Codegen Tiers, and Binary Size

All backends consume the **same verified IR** and must pass the same
parity/differential suites. Backends are selected per build profile; none
changes language semantics.

## 1. Profiles

| Profile | Backend | Purpose | Flags / defaults |
|---|---|---|---|
| `dev` (default `build`/`run`) | **Fast baseline** single-pass SSA→machine code (TPDE-style, or copy-and-patch stencils) | milliseconds-to-low-seconds feedback, dev builds, incremental builds | `-O0`-class, no LTO, no debuginfo beyond line tables |
| `release` | **LLVM** (-O3) + LTO + PGO + BOLT | maximum runtime performance | `--release`, LTO/PGO/BOLT default-on in distribution builds; can opt out |
| `size` | LLVM `-Os`/`-Oz` or dedicated size optimizer + **freestanding direct ELF writer** | smallest binaries | `--min-size`, no libc/CRT, raw syscalls, no unwind/RTTI, section GC/ICF, string merging |
| `obj`/`asm` inspection | fast baseline emitter | deterministic ELF64 objects / textual listing, cross-target emission | `--emit=obj|asm`, `--target=x86_64-linux|aarch64-linux` |
| `wasm` (later) | LLVM wasm or direct wasm emitter | browser/WASI targets; Blood shows 25–27% smaller gz than Rust achievable | `--target=wasm32-*` |

## 2. Fast baseline backend (the dev-build fix)

Why: Blood's measured weakness (9.48 s vs Cargo 743 ms for a 1M-LOC leaf
dev build) is caused by LLVM on the dev path. Avoid it.

Design (choose one, benchmark both in a spike):
1. **TPDE-style single-pass SSA backend** (recommended):
   - Reuse the existing SSA NIR from this repo's direct native backend
     (`src/codegen/nir*.c` lineage) or implement a small SSA IR for the new
     compiler.
   - One cheap analysis pass (liveness, block order, loops), then a single
     pass doing instruction selection + register allocation + encoding.
   - Outcomes from the paper: **8–24× faster than LLVM -O0** (12.15×
     x86-64, 18.96× ARM64), runtime **±9%** of LLVM, code **10–30% larger**,
     `<8k LOC` for x86-64+ARM64. Use TPDE (C++ library, open source,
     `github.com/tpde2/tpde`) directly behind a C ABI, or implement the
     two-pass algorithm in C. Evaluate licensing and integration cost in a
     1-week spike.
2. **Copy-and-patch stencils** (alternative/experimental):
   - Precompile operation templates (from LLVM/clang objects) at compiler
     build time; at runtime copy+punch holes to emit a function.
   - **100–1000× faster than LLVM** (two orders vs -O0, three vs -O2/3),
     generated code ~14% faster than LLVM -O0 for high-level code (per
     paper; Wasm 4.9–6.5× faster compile than Liftoff with better code).
   - Needs a stencil library per target CPU/target; good for JIT-like
     instant feedback; less general for all features (unwinding, complex
     ABI) — assess against language requirements.
- Either way, **verify the emitted IR before codegen** and run parity tests
  against VM/reference/LLVM release output; never skip checks/traps to go
  faster.
- Targets: x86-64 Linux (SSE2 baseline / x86-64-v3 opt-in) and ARM64
  Linux (AAPCS64) first; ELF64 writer in-process; link with system
  `ld`/CRT/libc via wild/mold when linking dynamically, or emit objects
  for external linking. Deterministic object output (stable symbol names,
  no timestamps; zeroed mtime in `.debug_line`).
- Line tables: emit DWARF v4 `.debug_line` for source-mapped traps/frames
  (full DWARF DIE debug info can be an LLVM-tier feature).

## 3. Release backend (LLVM + LTO + PGO + BOLT)

- Lower verified IR directly to textual LLVM IR in-process (no C
  intermediate) or emit C and compile via clang — measure both; direct IR
  allows precise metadata and avoids C UB pitfalls.
- Feed **contract/refinement facts** into IR metadata: range (`!range`),
  nonnull, `noalias`, dereferenceable, alignment, noundef, `inbounds`,
  branch weights (from PGO/simd hints), `llvm.assume` only when proven.
- Release defaults for distribution builds: `-O3`, LTO (thin/fat),
  PGO/AutoFDO, **BOLT** post-link layout; profile recipes are reproducible
  and stored with benchmarks. Document that clang/LLVM toolchain is
  required for this tier; the fast baseline tier and hello-sized programs
  don't need it.
- Runtime library: minimal `librt` (allocation, strings/buffers, threads,
  traps/frames, panic=abort, exceptions-as-values cleanup, atomics); no
  C++ runtime dependency; only libc/libpthread (or raw syscalls in the
  freestanding profile).
- Cache keys: compiler build id + flags + target + IR hash + runtime
  header hash + PGO profile digest; byte-identical on cache hits.

## 4. Size profile (smallest binaries)

Goal: **hello ≤ 4 KiB**, suite binaries ≤ Zig/C on the size suite.

Techniques (all default in `--min-size`):
1. **Freestanding ELF emitter**: in-process writer emitting ELF64
   executable directly; no linker, no CRT, no `.dynamic`, no relocations
   for static programs; entrypoint `_start` (or kernel-style) sets up stack
   and calls `main`; raw Linux syscalls for write/exit/mmap/etc.
2. **No libc dependency** by default in size profile; optional libc mode
   for programs needing it.
3. **No unwinding**: `panic=abort`; traps = `ud2`/exit syscall + message;
   no `.eh_frame`/`.gcc_except_table`; error cleanup via explicit
   `defer`/error paths (value-based errors don't need unwinding).
4. **Dead stripping & merging**: function/data sections + GC, identical
   code folding (ICF), string literal merging/dedup, constant dedup,
   `-Oz`-class size optimization, outline cold paths, compact enums/niche
   packing (layout planner), optional field reordering for padding
   elimination, small-string inline, avoid monomorphization bloat (share
   generic code or specialize only hot instances; size-mode prefers
   sharing/dictionaries where runtime allows).
5. **Metadata-elimination**: no RTTI/type names/reflection tables unless
   explicitly requested; minimal symbol table (stripped by default in
   size mode); no build-id or 8-byte note if avoidable; section header
   table omitted or minimal.
6. **Linker script / segment layout**: one R+X and one R+W segment, no
   page-alignment padding where possible, tiny headers (custom ELF header
   emission rather than generic linker).
7. **Dynamic profile** (`build` default out of size mode): normal dynamic
   ELF linked against libc with wild/mold for speed; hello ≤ 16 KiB target.
8. **Inspection tests**: assert no `.eh_frame`, no `RTTI`, section sizes,
   syscall count, and binary size budgets per benchmark; a "size CI" jobs
   prevents regressions.

Realism note: hand-written asm will remain smaller for hello (~2–8 KiB vs
target 4 KiB); the claim is "smallest generated binaries from a safe
high-level language", gated on the suite, and we publish every comparison.

## 5. Targets and ABI

- Tier 1: Linux x86-64 (baseline SSE2; x86-64-v3 opt-in) and Linux ARM64
  (AAPCS64), little endian, System V ABI for Linux.
- Cross-emit objects/asm for either target on any host; linking for a
  foreign target is an explicit error (use `--emit=obj` + target toolchain).
- C FFI: `@repr(c)` types, explicit ownership/borrow attributes, callback
  function pointers, slices/strings/pointers under `unchecked`; headers
  generated from signatures; interop tests via C harness.
- Wasm32 (WASI/browser) later, mirroring Blood's Wasm size story.
- Runtime ABI versioned; `librt` built with identical ABI for VM and
  native; trap/frame layout stable and tested.

## 6. Profile selection and flags

```
lang build [file]              # dev profile: fast baseline backend, line tables only
lang build --release           # LLVM -O3 + LTO + PGO/BOLT (if profile dir given)
lang build --min-size          # freestanding size backend/LLVM -Oz + size opts
lang build --emit=obj|asm|ir|c # inspection artifacts (deterministic, in-process)
lang run [file]                # compile (dev) + run; `--release` selects release
lang check [file]              # stop after sema (no codegen)
lang test [paths]              # query-engine-selected tests; `--native` runs native binary
lang verify [file]             # contract obligations + waivers + proof cache
```

Validation rules: `--emit` never touches build caches; `--release` requires
the LLVM toolchain for that tier (clear error if missing, no silent
fallback); `--min-size` reports size breakdown; conflicting flags are usage
errors (exit 2); missing toolchain is exit 1.

## 7. Spike plan (to de-risk backends early)

- **Spike A (1 week)**: TPDE integration via C ABI on x86-64: lower a
  trivial IR subset, measure compile speed vs LLVM -O0, compare runtime on
  a small loop benchmark; verify licensing/build reproducibility.
- **Spike B (1 week)**: copy-and-patch prototype for arithmetic/control
  flow; measure compile throughput and code quality on 3 small benchmarks.
- **Spike C (1 week)**: freestanding ELF emitter hello ≤ 4 KiB on Linux
  x86-64 with raw syscalls; measure against Zig ReleaseSmall / C musl /
  asm references; test static/dynamic program needs.
- **Spike D (1 week)**: wild vs mold link times on a large synthetic build;
  check determinism and reproducibility.
- Spike results decide the dev backend and size profile details; all
  spikes keep parity tests from day one.
