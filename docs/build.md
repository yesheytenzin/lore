# Build Pipeline, IR, Optimizer, Verifier, and Native Backends

This document describes the pipeline under `src/ir/`, `src/codegen/`,
`src/backend/`, and `src/build/`. The production backends are the direct
x86-64 backend (default) and the LLVM backend (via `clang`). There is no C
code-generation path in the Lang build pipeline; C is only an `extern "C"`
FFI ABI target and benchmark competitor.

## CLI and API

`lang build [options] <file>`:

- `--jobs N` (or `--jobs=N`, 1..1024; default 1) sets the frontend module
  parse worker count. Imported modules are pre-parsed in parallel waves on a
  temporary work-stealing `LangParPool` (per-worker deques with local
  back-pop, round-robin victim front-steal, and a `lang_par_pool_steals`
  receipt) when N > 1 and then consumed in the original deterministic DFS
  order, so diagnostics, IR, objects, executables, and LLVM output are
  byte-identical to `--jobs 1` (tested for direct builds,
  `--emit=ir-json`, error diagnostics, missing/cyclic imports, and repeated
  runs). Invalid or trailing `--jobs` values exit 2 with a `--jobs`
  diagnostic. `lang check --jobs N` uses the same parse pool for discovery
  parsing and a work-stealing/help-on-wait `Qe` pool for query check bodies
  (`docs/query-engine.md`). Parse-result arenas grow geometrically and
  recycle freed blocks through a bounded per-size-class pool
  (`LangArenaStats` receipts);
- Deterministic build cache: `--cache-dir DIR` (or `LANG_BUILD_CACHE_DIR`,
  default `.lang-cache/build`) stores native executable artifacts (single
  source `lang build`), per-source relocatable objects and final linked
  executables for multi-input `lang build <src...> [objects...]` builds,
  standalone `--emit=*` outputs (`emit-ir`, `emit-ir-json`, `emit-asm`,
  `emit-obj`, `emit-elf`, `emit-pie`, `emit-c-header`, and direct LLVM text
  emission), and LLVM pipeline outputs (`llvm-executable`, `llvm-object`,
  `llvm-assembly`, `llvm-ir`, `llvm-shared`). Keys cover the cache format,
  compiler version and running compiler executable SHA-256, artifact kind,
  options (backend, target, opt level,
  layout, debug, min-size, runtime mode, LLVM LTO/PGO/AutoFDO/BOLT/seed/
  target/tool overrides, IR-profile and profile-out paths/content), the
  complete ordered module graph (canonical module path, source SHA-256,
  public-interface SHA-256, and import edges), and toolchain/profile state:
  resolved clang/lld/llvm-profdata/llvm-bolt and native assembler tool
  path + content SHA-256, shared-runtime source content SHA-256, sysroot
  path + filesystem state, and PGO (primary/extra)/AutoFDO/BOLT profile
  content SHA-256. LLVM multi-input links hash every ordered input (Lang
  source module graphs, `.ll` files, `.o`/`.a`/`.so` contents) and all
  pipeline options. Native multi-input final-link keys cover the ordered
  source object keys or external object/archive/shared-library path +
  content SHA-256, backend/target/optimization/min-size/layout and link flags;
  a hit installs the cached executable atomically without invoking the
  linker. `--no-cache` (or `LANG_BUILD_CACHE=0|false|off|no|disabled|none`)
  disables reads and writes without creating cache directories; outputs are
  byte-identical either way. Multi-input Lang sources are emitted concurrently
  on the `--jobs N` `LangParPool` (`jobs=1` sequential) and linked in input
  order; editing one source rebuilds only that object (hit objects are
  reused), invalidates the final-link key, and relinks, with output
  byte-identical for any `--jobs` count. Cache entries carry a metadata
  size/key/digest and are verified on read; malformed, truncated, or
  digest-mismatched entries emit a `lang: warning: build cache ... is corrupt
  (...); rebuilding` diagnostic, are removed, and are rebuilt safely. Per-unit
  reference files report stale entries when content, interface, options,
  profiles, or toolchain/sysroot/linker state change. `--cache-report PATH`
  (or `LANG_BUILD_CACHE_REPORT`) writes an atomic deterministic
  schema-version-1 JSON receipt for builds, multi-input links, LLVM builds,
  and standalone emits with `summary` (`lookups`, `hits`, `misses`, `stale`,
  `corrupt`, `disabled`, `writes`, `relinked`) and per-unit `entries`
  (`artifact`, `unit`, `key`, `status`, backend/options, module paths with
  content/interface SHA-256 hashes, `artifact_bytes`, `relinked`). Direct
  `lang_llvm_pipeline_build_module` calls are not cached (the CLI/source-path
  and `lang_llvm_pipeline_link` entry points are); `--backend=llvm` builds
  with `--pgo=generate`, `--pgo-train`, `--keep-temps`, or `--verbose` bypass
  caching to preserve their side effects/diagnostics; import graphs are still
  one whole-program artifact per root input (no per-import object reuse), and
  `--backend=lean-x64` executable output is not cached by this cache (the wrapper has its own content-addressed result cache; see docs/lean-verification.md);
- Shared source query graph: when persistent caching is enabled, `build`,
  `--emit` and in-language `test` (and `check`/LSP/lint/fix) read source files
  through the persisted `source-v1` query graph in the store selected by
  `LANG_STORE` (default `.lang/store` for CLI commands, package store for
  `check`, LSP cache dir for LSP). Canonical-path nodes keyed by stat
  fingerprint/content SHA-256 serve unchanged sources without disk rereads,
  recover from corrupt/evicted payloads, and obey the store budget; `--no-cache`
  disables the graph along with other cache reads/writes (`docs/query-engine.md`,
  `docs/store.md`).

- Deterministic precompiled stdlib interface/header cache:
  `lang stdlib-cache build|verify|list [--stdlib DIR] [--out PATH|--cache PATH]
  [--json]` (and `make stdlib-cache`, writing
  `build/cache/stdlib-headers.lph` next to the compiler binary by default;
  `LANG_STDLIB_CACHE` overrides the path or disables the cache with
  `0|false|off|no|disabled|none`). The artifact is binary little-endian with
  magic `LOREPHC1`, format version, header size, payload length/SHA-256,
  compiler SHA-256 (SHA-256 of the running compiler executable), and sorted
  entries keyed by relative stdlib module path. Each entry carries source
  content SHA-256, public-interface SHA-256 plus canonical interface text
  (exports/types/effects/derive markers), export name/kind lists, type
  declarations, effect (`needs`) names, `@derive` markers, import edges, and
  an AST payload with its own SHA-256. `lang check`, `lang run`, `lang build`,
  and package/driver module parsing consult the artifact only for paths
  resolved from the stdlib tree (or `LANG_STDLIB`) after reading the source
  and verifying its content SHA-256; a hit strictly validates format/compiler
  match, payload digest, entry metadata digest, AST codec bounds/limits and
  re-computed public interface hash, then skips lex/parse and reuses the
  decoded AST. Any missing artifact/entry, compiler/version mismatch, content
  change, digest mismatch, malformed/truncated codec payload, or interface
  mismatch falls back silently to source parsing and never changes
  diagnostics, IR, executable bytes, or stdout/stderr. `--no-cache` disables
  the stdlib cache too; missing prebuilt and `--no-cache` produce
  byte-identical results. `LANG_STDLIB_CACHE_REPORT=PATH` writes a
  deterministic schema-version-1 JSON receipt (`summary` with lookups/hits/
  misses/stale/corrupt/disabled/rebuilt/artifact_entries and sorted `entries`
  with module/status/content+interface SHA-256/metadata counts). Limits: this
  skips stdlib lex/parse only; merge/rewrite, sema, ownership checking,
  monomorphization, lowering and backend emission still run in deterministic
  DFS order, runtime C/assembly headers and builtin injection are outside the
  artifact, and the artifact must be generated explicitly (`make
  stdlib-cache` or CLI) rather than by `make all`;
- `--backend=direct|arm64|fast|llvm|riscv64|lean-x64|auto` (default `direct`;
  `fast` uses the copy-and-patch development backend; `arm64` emits AArch64
  asm/object/ELF; `riscv64` emits the bounded direct RV64I subset as
  asm/object/ELF; `lean-x64` runs the bounded verified Lean x86-64 backend,
  see below);
  `--target=x86_64|aarch64|riscv64` or a Linux ELF triple
  (`x86_64-linux-gnu`, `aarch64-linux-gnu`, `riscv64-linux-gnu`,
  `*-unknown-linux-musl`, ...) selects the target for LLVM and the
  direct/ARM64/fast/RISC-V paths.  A Linux `aarch64` triple with
  `--backend=direct` (default) selects the direct ARM64 backend and links with
  the built-in AArch64 ELF linker; a `riscv64` target selects the direct
  RV64I backend and the built-in RISC-V ELF linker (`--backend=riscv64`
  accepts matching RISC-V targets); `--backend=arm64` accepts matching
  AArch64 triples and rejects mismatched architectures.
  macOS/Darwin and Windows triples (for example `x86_64-apple-darwin`,
  `aarch64-apple-macos`, `x86_64-pc-windows-msvc`, `x86_64-w64-mingw32`) are
  rejected with an explicit "unsupported target" usage error (exit 2) and no
  output; they are not silently redirected to ELF output.  `--sysroot DIR`
  validates that `DIR` is a readable directory and passes `--sysroot=DIR` to
  every clang/gcc-driver invocation (LLVM pipeline and shared-runtime
  assembly); direct GNU `as` has no sysroot flag.  Tool discovery for the
  AArch64 shared runtime probes `LANG_RUNTIME_AS`, `AS`,
  `aarch64-linux-gnu-as`, `CLANG`/`clang`, then
  `aarch64-linux-gnu-gcc`/`aarch64-linux-gnu-cc`, failing loudly with the
  tried tools when none can assemble; x86-64 probes `LANG_RUNTIME_AS`, `AS`,
  `as`, `CLANG`/`clang`.
- `--emit=ir|ir-json|asm|obj|elf|pie|shared|c-header` writes to stdout by
  default, or atomically to `-o PATH` when given. `c-header` emits a
  deterministic FFI C header from the checked module's `extern "C"` and
  `@repr(c)` declarations (`docs/ffi.md`). `ir-json` emits versioned
  `lore-ir` JSON for the
  Lean backend handoff regardless of backend selection. `ir` is the textual
  Lang IR dump with the direct backend; `--backend=llvm --emit=ir` emits LLVM
  IR. `asm`/`obj`/`elf` use the direct x86-64 backend, the AArch64 backend with
  `--backend=arm64`, or the bounded RV64I backend with
  `--backend=riscv64`/`--target=riscv64` (which rejects `--emit=pie|shared`). `--backend=fast` also supports
  `--emit=asm|obj|pie`, and
  `--backend=llvm` supports object/assembly/IR/shared outputs through its
  pipeline (see `docs/llvm-pipeline.md`); `--backend=arm64` rejects
  `--emit=ir`. `--backend=lean-x64` emits a static Linux x86-64 ELF64
  executable from real compiler `ir-json` through
  `scripts/lean-x64-backend.py` and `proofs/lean/RealBackendX64.lean` without
  `cc`/`as`/`ld`/LLVM; it requires the pinned Lean 4.10.0 toolchain and Python
  only when that backend is explicitly selected, so normal builds never need
  Lean. Supported source/IR coverage is the bounded scalar/string/f64/
  aggregate/memory subset (`bool`, `i32`, `i64`, `u32`, `u64`, `f64`, `str`,
  arrays, structs, enums, Box/pointers/views/laddr, integer/narrow casts,
  loops, globals, direct calls <=32 params, `str_len`/`str_get`, print/eprint/
  assert/contract, trap outcomes); unsupported features (extern calls,
  function values, `str_concat`, f64<->int casts, aggregate+print
  combinations, narrow memory casts, dynamic linking) fail loudly with no
  silent fallback (script exit `3`, CLI exit `1` and no output; explicit
  `--fallback` only under `--backend=auto`).
  `--emit=ir`/`ir-json` remain backend-independent; `--emit=asm|obj|elf|pie|
  shared|c-header`, `--runtime=shared`, `--target`, `--ir-profile`,
  `--profile-out`, and extra link inputs are rejected with exit `2`. The
  standalone wrapper accepts a `.lore` source or `--ir-json FILE` and emits
  the same deterministic ELF64 (`python3 scripts/lean-x64-backend.py ...`);
  it verifies the pinned Lean version (`--lean`/`LANG_LEAN`), caches Lean
  dependency `.olean`s and emitted ELF results under `build/lean-x64-cache`
  (with parallel dependency compilation, content-addressed result hits,
  corruption recovery, `--cache-report` receipts and `--no-cache` bypass), runs
  Lean with `PATH=/nonexistent`, and validates the ELF header/machine before
  atomic install. `--backend=auto` selects the verified Lean path for
  supported programs and fails closed on unsupported IR; native fallback is
  never silent and occurs only with an explicit
  `--fallback=native|direct|fast` (for `--backend=auto`; `none` is default).
- `--min-size` runs the deterministic IR min-size pass before direct,
  arm64, fast, and LLVM native builds, and before `--emit=ir` / direct and
  arm64 `--emit` modes.  For direct x86-64 executable output (`lang build
  --min-size` and `--emit=elf`) it additionally runs the section-level
  `src/backend/size_pass.c` GC/ICF/compact-layout stage over the emitted
  function/constant sections and reports deterministic `DirectX64SizeStats`;
  `--emit=obj` emits per-function/per-constant sections so `lang link
  --gc-sections` / `--icf` / `--min-size` can collect/fold them;
- `--runtime=inline|shared` (executable builds with `--backend=direct`,
  `arm64`, or `fast`; default `inline`, but executable entry points
  automatically select the shared runtime when a module references shared
  `__lang_*`/`lang_rt_*` externals or OS builtins such as concurrency/Box
  helpers). `--runtime=shared` (synonym `--link-runtime`) suppresses
  the inline allocator/print helpers and routes print, alloc, assert, bounds
  checks, trap blocks, `str_len` and checked arithmetic/div/mod calls directly
  to the shared ABI v6 `lang_rt_*` symbols (the fast backend keeps its inline
  arithmetic/bounds instruction templates where caching is involved but
  routes traps/assert/print/alloc/str_len through the shared ABI). It links
  `src/runtime/librt_x64.S` or `src/runtime/librt_arm64.S` plus a fixed-name
  adapter object converting the inline descriptor-pointer string convention
  to the shared by-value `LangStr` ABI (`__lang_rt_str_concat`,
  `__lang_rt_str_eq`, `__lang_rt_str_cmp`); all 223 `lang_rt_*` symbols are
  exposed, including concurrency, allocation, trap, print, string equality/
  ordering and checked-arithmetic entry points. On ARM64 the adapter also
  keeps `__lang_rt_init` for BSS string descriptors. The runtime and adapter are
  assembled with deterministic fixed names: GNU `as`/`aarch64-linux-gnu-as`,
  `clang`'s integrated assembler, or a gcc/clang driver (first working tool
  wins; `LANG_RUNTIME_AS` overrides and must be executable). Both x86-64 and
  AArch64 linking use the built-in ELF linker (the AArch64 static ET_EXEC
  path), so no external `ld`/`ld.lld` or `aarch64-linux-gnu-ld` is required
  and output is deterministic byte-for-byte. The flag is rejected for
  `--emit` builds and invalid with `--runtime=inline` for `--backend=llvm`;
  missing tools/sources fail cleanly with a diagnostic naming the missing
  tool, `LANG_RUNTIME_AS`, or `LANG_RUNTIME_SRC`;
- `-O0..-O3` (IR optimizer for `-O1+`; LLVM optimization level for the
  `llvm` backend). `--emit=ir` defaults to `-O1` when no `-O` flag is given;
  other emit/build modes default to `-O0`;
- Deterministic profile-guided IR layout: `--ir-profile=PATH` (or
  `--ir-profile PATH`) with `-O1`..`-O3` applies the strict
  `lore-ir-profile v1` entry/block/edge/call profile described in
  `docs/optimizer.md` to the shared IR for all backends (hot/cold block layout
  plus stable function reordering); legacy entry/block-only v1 profiles remain
  accepted. Malformed/unknown/duplicate/non-CFG-edge/unknown-call or
  unreadable profiles fail with `E0372`, and `-O0` rejects the flag. Without it
  outputs are unchanged;
- Runtime entry/block/edge/call collection and merging: `--profile-out=PATH`
  (or `--profile-out PATH`) instruments an executable build with entry/block
  counters, conditional branch target/fallthrough edge counters and direct
  call counters, and writes canonical `lore-ir-profile v1` text to `PATH` on
  normal return from `main` (stale file removed first; traps/early exits leave
  no profile; single-threaded programs only; supported on direct/fast/ARM64/
  LLVM and rejected on `riscv64`, `--emit`, multiple inputs, and combined
  `--ir-profile` with exit 2). `lang profile merge [-o PATH] PROFILE...`
  deterministically sums/normalizes entry/block/edge/call profiles;
  malformed/duplicate/unknown/overflow inputs fail with `E0372`, and merged
  output feeds back directly via `--ir-profile`. The instrumentation path is
  part of the build-cache key.
- LLVM release options: `--lto`, `--pgo=generate|use`, `--pgo-profile=PATH`,
  `--pgo-train`, `--autofdo=PATH`, `--bolt`, `--bolt-profile=PATH`,
  `--llvm-report`, `--keep-temps`. These require `--backend=llvm`; the CLI
  rejects LLVM-only flags with any other backend (exit 2). `--bolt-profile`
  requires `--bolt`, `--pgo-profile` requires `--pgo=generate|use`,
  `--pgo-train` requires `--pgo=generate`, and `--pgo=use` requires
  `--pgo-profile=PATH`;
- `-o PATH` output path. For a native build the default strips a trailing
  `.lore`; every other input (including extensionless files) gets `.out`
  appended, so the output can never be the source path. Input and output
  resolving to the same path string, device/inode, or canonical target
  (hardlinks, symlinks, relative aliases) are rejected with exit 2 before
  compiling or writing. The same check applies to `--emit=... -o PATH` and
  `lang link -o`;
- `--json` JSON diagnostics on stdout. All emit and JSON diagnostic writes
  check `fflush(stdout)`/`ferror(stdout)` and return exit 2 on stdout write
  failure.

`lang link [-o PATH] [--relocatable|--pie|--shared|--dynamic|--dynamic-pie]
[--target=x86_64|aarch64|LINUX-TRIPLE]
[--dynamic-linker PATH] [--needed LIB]... [--crt PATH]... [--soname NAME]
[--rpath DIRS|--runpath DIRS] [--enable-new-dtags|--disable-new-dtags]
[--start-group|--end-group] [--lazy] [--interpose] [--entry SYM]
[--force-plt] [--gc-sections] [--icf] [--min-size] [--json]
<object.o|lib.a|lib.so>...` links ELF64 x86-64 relocatable objects and Unix
`ar` archives (`.a`, ELF64 ET_REL members extracted on demand) with the
built-in linker (sections/symbols/relocations/PLT/GOT, optional executable
section GC, optional `--pie` static ET_DYN PIE, optional `--icf`
identical-section folding backed by `src/backend/size_pass.c`, `--min-size` =
GC + ICF, deterministic atomic output).  `--shared` emits a deterministic
ET_DYN shared object with `.dynsym`/`.dynstr`/`.hash`, `.rela.dyn`/`.rela.plt`,
`.plt`, `.got`/`.got.plt`, exported global symbols, dynamic
`RELATIVE`/`GLOB_DAT`/`JUMP_SLOT`/`R_X86_64_64` relocations and eager
`BIND_NOW` binding; with `--shared`, `.so` inputs are accepted and become
`DT_NEEDED` dependencies (resolved to `DT_SONAME` or the input basename),
while executable/PIE/relocatable output rejects `.so` inputs.  `--dynamic`
(or `--dynamic-linker PATH`) emits a deterministic fixed-base (`0x400000`)
`ET_EXEC` dynamic executable with `PT_INTERP` (default
`/lib64/ld-linux-x86-64.so.2`), `PT_DYNAMIC`, `.dynsym`/`.dynstr`/`.hash`,
`.rela.dyn`/`.rela.plt`, `.plt`/`.got`/`.got.plt`, eager `BIND_NOW`, and
`DT_NEEDED` (`libc.so.6` by default, `--needed LIB` explicit, or positional
`.so` inputs' SONAME/basename); `--soname NAME` emits `DT_SONAME`, and
`--rpath DIRS` emits `DT_RUNPATH` by default or legacy `DT_RPATH` with
`--disable-new-dtags` (`--runpath DIRS` always emits `DT_RUNPATH`).
`--start-group`/`--end-group` (and `-(`/`-)`) are accepted and
balanced-delimiter-checked; archive rescanning is already unconditional, so
unbalanced delimiters are rejected with exit code 2 while groups do not
change resolution order.  Undefined symbols such as libc `puts`/`exit`
are resolved by the dynamic linker through PLT/GOT/`JUMP_SLOT`/`GLOB_DAT`.
A generated `_start` calls `main` and libc `exit` when no input defines
`_start`; `--crt PATH` (repeatable) adds a CRT ET_REL object (for example
`/usr/lib/crt1.o`) before positional inputs, whose `_start` is then used.
Dynamic executables support `ET_EXEC` and dynamic PIE (`ET_DYN` with
`DF_1_PIE`) and ignore GC/ICF.  GNU hash (`.gnu.hash`/`DT_GNU_HASH`), AArch64
lazy PLT binding, shared-library interposition (`--interpose`), BSD extended
and GNU long archive member names (ordinary and thin archives), link-time
`--gc-sections`/`--icf` for executable, PIE and relocatable output, linker-script
`MEMORY`/`INCLUDE` plus `.text` placement/alignment and integer symbol
assignments, and full symbol-version metadata (`.gnu.version`/
`.gnu.version_d`/`.gnu.version_r` with `DT_VERSYM`/`DT_VERDEF`/`DT_VERNEED`,
merged versioned relocatable inputs and named `@`/`@@` bindings) are
supported.  TLS models LE/IE/GD/LD/TLSDESC (x86-64 and AArch64) and LE/IE/
GD/LD Variant I (RISC-V 64; TLSDESC explicitly rejected) with dynamic TLS
relocations are supported as documented in `docs/link-pipeline.md`, but
`DT_INIT_ARRAY`/`DT_FINI_ARRAY`/CTORS, linker instruction relaxation (for
example TLSDESC to TLSLE in static executables), and GC/ICF on shared/dynamic
output remain unimplemented.  See `docs/link-pipeline.md` for the complete
relocation, TLS, script and limitation details.
`--shared`/`--dynamic` cannot be combined with `--pie` or `--relocatable`;
relocation failures report type, section, offset and symbol.  `--target` sets
the expected input ELF machine (`EM_X86_64`/`EM_AARCH64`) and rejects
mismatched objects with a diagnostic; unsupported macOS/Windows triples are
rejected at argument parsing, and `--sysroot` is rejected for `lang link`
because the built-in linker links explicit object/archive/CRT paths rather
than searching system libraries.  `STT_GNU_IFUNC` symbols and unknown
relocation types fail with structured `unsupported` diagnostics for both
architectures (relocatable output still preserves unknown relocation types
for a later link).

`lang lint [--json] <file>...` runs deterministic loader/semantic-aware lint
rules and exits `0` when clean, `1` when any warning (or source diagnostic) is
produced, and `2` on I/O/usage errors. Registered rules: `W0101` unused value,
`W0102` unused local (local/loop/pattern binding never referenced), `W0103`
unused parameter, `W0104` unreachable statement after a guaranteed terminator
(`return`/`break`/`continue`, exhaustive terminating `if`/`match`/`scope`),
`W0105` unused explicit `as` alias or wildcard import declaration (plain
module imports and `pub` re-exports are exempt), `W0106` redundant cast whose
semantically resolved operand and target types are equal, and `W0200`
reference to a declaration annotated with `@deprecated` or
`@deprecated(REPLACEMENT)` (`spec/06-declarations.md` §06.16), including
references to imported declarations resolved through aliases, wildcards, and
re-exports. Imported modules are loaded through the shared loader with
overlay support (`lang_lint_findings_overlay` for unsaved LSP buffers;
deterministic 64-bit content hashes exposed by `lang_program_module_hash` /
`lang_program_content_hash`), and type-aware rules use the merged program's
semantic analysis. Identifiers starting with `_` are exempt from
`W0102`/`W0103`. Suppression comments use `// @allow(W0102)` /
`// @suppress(W0101, W0102)` (or `*`/`all`; a W0199 comment naming the code
also works) and suppress only the named codes on the annotated line and the
next line. `--json` emits each diagnostic with its optional structured
`"fix":{"label":...,"edits":[{"start":N,"end":N,"replacement":"..."}]}` and
reports `"suppressed":N` when non-zero.

`lang fix [--rule NAME] [--check] [--apply|--write] [--json] <file>...`
applies the shared structured fixes deterministically (atomic temp-file
rename, conflict detection, convergence checked in bounded passes). Rules:
`unused-value` (`W0101` statement removal), `unused-local` (`W0102` removal
only when the initializer is absent or side-effect-free), `unreachable`
(`W0104` statement removal), `unused-import` (`W0105` unused alias/wildcard
import removal), `redundant-cast` (`W0106` cast-suffix removal preserving
source parentheses/order), `deprecated` (alias `migration`; rewrites `W0200`
reference sites to the `@deprecated(REPLACEMENT)` name when it resolves in
the reference scope, including across imports), `lint` (all structured lint
fixes), `whitespace`/`format` (canonical formatter), and `all` (lint fixes
then formatting). Suppressed findings are never fixed. Compatibility tiers,
deprecation cycle, and migration corpora are documented in
`docs/stability.md` and `docs/migration.md` and tested by
`tests/compat/test_compat.py`.

`lang run` compiles and executes with the native direct backend by default
(`LANG_ENGINE=native` is the documented safe default; the legacy tree-walking
VM is opt-in via `--vm`/`--engine=vm`/`LANG_ENGINE=vm` and requires a compiler
built with `make WITH_VM=1`, otherwise VM requests fail closed with exit 2).
`lang build` produces freestanding native x86-64 ELF executables with raw
Linux syscalls (no libc/CRT).

`lang test [--json] [--engine=vm|native] [--list] [--changed|--all]
[--cache-dir DIR] [--filter SUBSTR] <file.lore>...` runs in-language
`test "..."` declarations with the native direct engine by default
(`--native`/`--engine=native` are explicit aliases; `--vm`/`--engine=vm` select
the opt-in legacy VM and fail closed when the compiler was built without
`WITH_VM=1`). Test/import reachability is computed from the loader's resolved
module graph: each test receipt hashes its declaration slice plus the non-test
source of its declaring module and transitively imported modules, keyed by
engine so native and legacy-VM receipts stay separate. Receipts live under `--cache-dir` (or
`$LANG_TEST_CACHE`, default `.lang-cache/test`). `--list` prints selected
tests (`--json` adds digest/changed fields) without executing;
`--changed` executes only missing or invalidated tests and reports cached
tests separately; `--all` forces execution and is mutually exclusive with
`--changed`. Plain `.lore` execution remains the default and directories
still delegate to `scripts/run_conformance.py`.

The public API lives in `src/build/build.h`:

```c
int lang_build_file(const char *path, const char *out_path, int opt_level,
                    int json);
int lang_build_direct_file(const char *path, const char *out_path,
                           int opt_level, int json);
int lang_build_llvm_file(const char *path, const char *out_path,
                         int opt_level, int json);
int lang_paths_refer_to_same_file(const char *a, const char *b);
int lang_emit_ir_file_opt(const char *path, int opt_level, int json);
int lang_emit_ir_file_opts(const char *path, int opt_level, int json,
                           int min_size);
int lang_emit_ir_file_opts_path(const char *path, int opt_level, int json,
                                int min_size, const char *out_path);
int lang_emit_asm_file_opt(const char *path, int opt_level, int json);
int lang_emit_obj_file_opt(const char *path, int opt_level, int json);
int lang_emit_elf_file_opt(const char *path, int opt_level, int json);
int lang_emit_llvm_file_opt(const char *path, int opt_level, int json);
int lang_emit_llvm_file_opts(const char *path, int opt_level, int json,
                             int min_size);
int lang_emit_llvm_file_opts_path(const char *path, int opt_level, int json,
                                  int min_size, const char *out_path);
/* Direct/arm64 emit `_opts` and `_opts_path` variants follow the same shape. */
int lang_build_direct_file_runtime(const char *path, const char *out_path,
                                   int opt_level, int json, int min_size,
                                   int runtime_mode); /* LANG_RUNTIME_* */
int lang_build_arm64_file_runtime(const char *path, const char *out_path,
                                  int opt_level, int json, int min_size,
                                  int runtime_mode);
int lang_build_fast_file_runtime(const char *path, const char *out_path,
                                 int opt_level, int json, int min_size,
                                 int runtime_mode);
int lang_build_lean_x64_file_runtime(const char *path, const char *out_path,
                                     int opt_level, int json, int min_size,
                                     int runtime_mode);
/* Legacy wrappers kept for the CLI: default optimization level 1. */
int lang_emit_ir_file(const char *path, int json);
int lang_run_native_file(const char *path, int json);
```

The plain `lang_emit_*` functions write to stdout and verify stdout was
flushed successfully. Every emit family also has `*_opts_path(...,
min_size, out_path)` variants: `out_path == NULL` writes to stdout, while a
non-NULL path installs the output atomically and refuses an output path that
refers to the input file. Text outputs (IR/assembly) and relocatable objects
are created with mode `0644`; ELF executables and native builds use `0755`.

The `--backend=llvm` CLI path goes through `lang_llvm_pipeline_build_path`: it
emits deterministic textual LLVM IR, assembles the shared runtime
`src/runtime/librt_x64.S` to a fixed-name object, links both with `clang`
(`CLANG` overrides) in a deterministic environment, and installs the output
atomically. `lang_build_llvm_file` is a thin wrapper over the same pipeline
with deterministic defaults.

Return values are `0` success, `1` compile/verify/optimizer/backend failure,
and `2` usage or I/O error (including stdout write failures). Human
diagnostics go to stderr; with `json != 0` diagnostics use the schema_version
1 JSON document on stdout.

`lang_build_file` is an alias for `lang_build_direct_file`. The
direct/ARM64/fast backends emit into memory and install atomically as
described below.

## Pipeline

```
source file
  -> lang_parse_source            (frontend lexer + parser)
  -> lang_ir_inject_builtins      (builtin/constructor synthetic externs)
  -> lang_check_module            (frontend type checker)
  -> lang_ir_lower_module         (typed stack-machine IR)
  -> lang_ir_verify_module        (fails closed with E0000 issues)
  -> lang_ir_optimize_module      (only when opt_level >= 1; -O0 is a no-op)
  -> direct x86-64 backend        (default: asm/obj/freestanding ELF64)
     or direct RV64I backend      (--backend=riscv64/--target=riscv64:
                                   bounded scalar/string subset -> asm/ET_REL/
                                   static ELF64, objects link via built-in
                                   RISC-V linker)
     or verified Lean x64 backend (--backend=lean-x64: real ir-json through
                                   proofs/lean/RealBackendX64.lean -> static
                                   ELF64 with no cc/as/ld; Lean required only
                                   for this backend)
     or LLVM pipeline             (--backend=llvm: emit IR, assemble
                                   src/runtime/librt_x64.S, clang -O<n>)
     or --runtime=shared          (direct/arm64/fast: emit shared-ABI object,
                                   assemble librt_x64.S/librt_arm64.S and the
                                   string-concat adapter, link)
```

## Typed IR

`src/ir/ir.h` defines a small deterministic stack-machine module IR:

- **Type table**: fixed primitive entries `void, bool, i32, i64, u32, u64,
  f64, str` at indices `0..7`, followed by canonical array types
  (`elem` type index, `len`), struct types (`name`, ordered fields with names
  and type indices), and enum types (`name`, ordered variants with names and
  payload type arrays) in first-use order. Aggregate dependencies always
  precede the aggregate that uses them.
- **String table**: length-delimited byte strings, deduplicated in insertion
  order (binary safe, strings may contain NUL).
- **Globals table**: scalar/str/array/struct/enum globals. Their initializers
  are lowered into a synthetic `__lang_init_globals` function.
- **Function table**: user functions and extern declarations (builtins and
  synthetic struct constructors are handled as dedicated instructions).
  Functions carry parameter/local type tables, a flat instruction list, source
  line/column metadata, and a label count.
- **Instructions** carry an opcode, principal type index, two integer
  operands, and literal values:
  - literals: `push.i32/i64/u32/u64/bool/f64/str`
  - storage: `load/store.local`, `load/store.global`
  - arrays: `array.new`, `array.get`, `array.set`
  - aggregates: `struct.new` (fields in order), `struct.get` (field index),
    `struct.set` (pops struct, value; pushes updated struct), `enum.new`
    (variant index + payload count), `enum.tag` (pushes i32 tag),
    `enum.payload` (variant + payload index; pushes payload)
  - strings: `str.len` (pops str, pushes u32), `str.get` (pops str,index,
    pushes u32 byte), `add` with type `str` (concatenation), and
    `eq/ne/lt/le/gt/ge` with type `str` (bytewise lexical comparison)
  - control flow: `jmp`, `jz`, `jnz`, `label`, `ret`
  - calls: direct `call` and typed `call.builtin`
  - checked arithmetic, division/modulo, bitwise/shift, numeric casts,
    compound assignment lowering.

`lang_ir_emit_text` prints a deterministic textual dump (`ir v1`) with no
pointers, timestamps, or absolute paths.

## Optimizer and verifier

`src/ir/optimize.c` runs only for `opt_level >= 1`. `-O0` is a strict
no-op. Every pass is bracketed by the verifier, which fails closed with
`E0000` if any rewrite would produce invalid IR. At `-O1` the per-function
cleanup fixpoint runs:

- constant folding and basic-block local constant/copy propagation
  (`LOAD_LOCAL` rewritten to literal pushes or the copied source local);
- bounded cross-block CFG constant/copy propagation: a deterministic forward
  must-analysis merges constants/aliases of locals over reachable predecessor
  edges and rewrites a `LOAD_LOCAL` to a literal push or to the source local
  when every reachable path agrees. The analysis is skipped (no rewrite) if
  the fixed budget is exceeded (`n_instrs > 50000`, `n_locals > 4096`, or
  `blocks * locals > 262144` cells) or if it does not converge within 64
  rounds, so it can only ever run on validated converged facts;
- redundant local-store lowering (storing a local's current constant/alias
  back is a `POP`) plus CFG liveness-based dead local-store cleanup: a
  `STORE_LOCAL` with no path to a subsequent `LOAD_LOCAL` before an overwrite
  is lowered to a stack-balanced `POP`, preserving RHS evaluation, traps and
  side effects;
- pure-expression CSE/GVN: hash-consed scalar expressions over literals,
  versioned local loads, versioned/read-only scalar global loads and pure
  unary/binary/cast/string-length ops are merged within a basic block, and
  read-only-local/constant/read-only-global expressions are shared across
  blocks when the first occurrence's block dominates later ones. Integer
  commutative operators and equality/inequality canonicalize operand value
  numbers (`a + b` and `b + a` share), while f64 add/mul stay ordered. Global
  loads are versioned across `STORE_GLOBAL`/`LIR_CALL` or treated as
  function-wide read-only keys when never mutated or called through. The
  first computation stores a copy to a `$cse<N>` temporary and later complete
  expression trees become a load of that temporary; overlapping trees are
  resolved outermost-first, trapping ops are safe under dominance, and heap
  accesses/calls are never shared (see `docs/optimizer.md`);
- safe algebraic identity strength cleanup (`x + 0`, `x - 0`, `x * 1`,
  `x / 1`, `x ^ 0`, `x | 0`, `x & ~0`, shift-by-zero on integer types only);
  operations that can trap on overflow/divide/range (including float
  identities that change signed-zero/NaN behaviour) are not rewritten;
- proof-backed strength reduction / check elision for provably safe
  constant operands: unsigned `x / 2^k` becomes `x >> k`, unsigned
  `x % 2^k` becomes `x & (2^k-1)` (the literal non-zero power-of-two divisor
  proves R0003 cannot fire and removes the division entirely), integer
  `x * 0` / `x & 0` materialise a literal 0 after dropping the already-evaluated
  operand, `x | ~0` materialises all-ones, `x ^ ~0` becomes `BITNOT`, integer
  `x % 1` materialises literal 0, and same-kind casts are removed without
  losing constant facts. In-range constant checked casts (including narrow
  integer targets such as `u8`/`u16` and checked `u32 -> i32`) fold to typed
  literal pushes using the exact VM bounds; an out-of-range constant cast is
  deliberately left in place so its R0002 trap is preserved. Trapping
  algebraic identities (`x + 0`, `x - 0`, `x * 1`, `x / 1`, shifts by 0) also
  count their eliminated overflow/divide/shift checks; operations whose
  overflow or truncation behavior is not identical are left untouched (in
  particular signed division/shift and out-of-range checked casts);
- dead pure-instruction elimination (`PUSH`/`LOAD_LOCAL`/`LOAD_GLOBAL`/`DUP`
  immediately discarded by `POP`);
- constant conditional-branch folding (`PUSH_BOOL; JZ/JNZ`), NOT-feed branch
  inversion (`NOT; JZ/JNZ` becomes the opposite branch with the `NOT`
  removed, which is safe because the branch is the only consumer of the
  boolean), jump threading through label-only trampoline blocks,
  fallthrough-jump removal, and CFG unreachable-block cleanup with dense label
  compaction.

At `-O2`/`-O3` additional deterministic passes run between cleanup fixpoints
(see `docs/optimizer.md` for pass details, receipts and remaining scope):

- **Self tail-call elimination**: a direct self call immediately followed by
  its matching `RET` (with only NOPs between, so `defer`/drop cleanup keeps it
  out of scope) becomes reverse-order parameter stores and a jump to a loop
  label at function entry when stack depth at the call is exactly the
  parameter count. Deep direct tail recursion runs in constant stack space;
  argument order, checks, traps and stdout are preserved, while eliminated
  recursive frames no longer appear in trap backtraces. Counter:
  `self_tail_calls`.
- **Native tail-call lowering**: independent of `-O2`, direct/fast x86-64,
  direct/fast AArch64, direct RV64I and LLVM codegen lower eligible direct
  `CALL`+`RET` tail positions (scalar register-only signatures, exact return
  type, no aggregate/variadic/ABI-marshal requirement) to native frame-teardown
  jumps or LLVM `musttail`; unsupported sites remain ordinary calls and RISC-V
  unsupported constructs fail closed with `E0000`. See `docs/optimizer.md`;
  counters `DirectX64SizeStats`/`FastDevStats`/`DirectArm64Stats`
  `tail_calls_native`.
- **Bounded counted-loop unrolling** for canonical straight-line loops
  (`label L; load iv; push limit; cmp; jz/jnz exit; body; load iv; push step;
  add/sub; dup; store iv; pop; jmp L; label exit`) whose initial `iv` is a
  literal constant established in the fallthrough preheader, whose header
  has no other incoming jumps, and whose body contains no labels, jumps,
  returns or other `iv` stores. Iterations are evaluated by checked constant
  folding; at most `LOOP_UNROLL_MAX_ITERS=8` iterations with at most 32 body
  instructions are unrolled. The latch increment is removed only when every
  intermediate increment is proven non-trapping; otherwise (larger/unbounded
  trip counts or any possible overflow) the loop is left unchanged so exact
  R0002/R0003 trap order is preserved. Each cloned body substitutes the
  iteration's constant for `iv` and the final constant is stored back so
  post-loop uses observe the same value.
- **Bounded 2x counted-loop unrolling** for the same canonical loops when the
  literal trip count is larger than the full-unroll cap but at most
  `LOOP_UNROLL2_MAX_TRIP=1024` and every intermediate increment is proven
  non-trapping. The straight-line body and latch increment are cloned twice
  per iteration with one header comparison per pair; an odd trip count peels
  one leading iteration before the preserved loop header. Every intermediate
  increment stays at its original position so exact R0002/R0003 trap order is
  preserved, while statically true intermediate loop conditions (which have
  no side effects) are dropped. Stats report `loops_partially_unrolled`,
  `loop_partial_unroll_pairs` and `loop_partial_unroll_instrs_added`.
- **Small-function inlining**, only for non-extern callees. Argument
  evaluation order, source line metadata and all tracing/trapping instruction
  order are preserved; callee `ret` points become jumps to a fresh
  continuation label and callee locals/labels are remapped into freshly
  appended slots. Budgets are fixed
  (`LANG_IR_INLINE_MAX_CALLEE_INSTRS=24`, `LANG_IR_INLINE_MAX_SITES=64`,
  `LANG_IR_INLINE_MAX_ADDED=512`, `LANG_IR_INLINE_MAX_DEPTH=2` in
  `src/ir/optimize.h`); call-graph cycles are rejected by a cycle guard.
- **Affine induction strength reduction** for canonical straight-line counted
  loops with literal step and no external header entries: adjacent `iv * k`
  expressions (k literal, either order) become a `$aff` accumulator, with
  decrement latches (`iv -= step`) deriving the exact negative delta. Loops
  with literal initial value and limit use bounded static simulation (up to
  65536 iterations) to prove every original product, the extra post-latch
  product and the delta exact in the declared integer type, so zero-trip
  loops and possible R0002 traps are not rewritten. Loops with a non-literal
  initial value or limit instead use an exact peeled first iteration: the
  preamble checks the original condition, the peeled body computes the
  original checked `MUL` into `$aff`, and the main loop performs a checked
  `ADD` of the exact delta at the same source position, preserving trap
  outcome/order and zero-trip behavior across the VM and all backends.
  Counters: `affine_strength_reductions`, `affine_temporaries`,
  `affine_peeled_loops`. Nested counted loops become fully unrollable after
  inner cleanup removes the inner labels (driver retries unrolling up to
  eight rounds within the existing bounds).
- **Loop-invariant pure-expression hoisting** for natural single-header loop
  regions (validated so no external edge enters the loop interior). Only a
  contiguous, self-contained expression made of literal pushes, loads of
  locals not written anywhere in the loop region, and provably non-trapping
  operations (bitwise ops, `not`, integer/bool/float/string comparisons) is
  hoisted. The copied expression and a fresh `$licm<N>` temporary store are
  placed at a new preheader label before the loop header; external entries
  are retargeted to the preheader while backedge jumps keep targeting the
  header, and the original body slice becomes a load of the temporary.
  Overflowing arithmetic, division/remainder, checked casts, memory writes
  and calls are never hoisted, so zero-trip loops cannot gain traps. Hoisting
  adds a store+load pair and a temporary local while removing dynamic work
  from the loop; static instruction count can grow by two per hoist.

`lang_ir_optimize_module_stats()` publishes deterministic counters for
folded constants, copy propagations, cross-block propagated constants/copies,
redundant/dead local stores, constant branch folds, NOT-branch inversions,
jump threading, unreachable instructions removed, algebraic simplifications,
proof-backed strength reductions and elided trap checks, unrolled loops /
cloned iterations / instructions added by unrolling, 2x partially unrolled
loops / cloned pairs / instructions added, loop-invariant hoists,
inlined sites/added instructions plus recursive/budget/depth rejections,
CSE eliminated expressions / local and global reuses / temporaries /
commutative reuses / global-load reuses, self tail calls lowered, and affine
induction reductions/temporaries/peeled loops. Cross-block
rewrites also increment the aggregate folded-constant / copy-propagation
counters. Stats are zeroed on
entry and only published on success. Dead-global/string/local-table cleanup
is performed by the separate `--min-size` pass (`docs/min-size.md`).

`src/ir/verify.c` fails closed with `E0000` issues: structural checks over
types, strings, globals, functions, parameters/locals, labels, jump targets,
instruction field ranges, call arity/types, opcode/type consistency,
abstract-stack typing across CFG joins, and local initialization dataflow.

## Direct x86-64 backend

`src/backend/direct_x64.{h,c}` is a self-contained x86-64 backend with a
parallel binary encoder and AT&T GAS textual emitter:

- 64-bit word value model; booleans are 0/1 words, floats are IEEE-754 f64
  in SSE2 registers;
- per-function stack-depth/type analysis, frame layout, and stack-slot
  lowering with spilling;
- SysV calling convention for calls/returns (up to 6 GP / 8 SSE register
  args, stack args beyond that);
- raw Linux syscalls for I/O and heap allocation (`mmap`-backed arena with
  bump pointer; size rounding overflow, `heap_cur + size` overflow, and
  `mmap` errors in the Linux `[-4095, -1]` range all trap with "out of
  memory" and exit `1`); traps emit the `R0001` (bounds), `R0002`
  (overflow/cast-out-of-range), `R0003` (divide-by-zero) codes and exit
  `101`; assertion failures exit `1`;
- the SSE2 encoder accepts the full XMM0..XMM15 register set with REX.R/REX.B
  extension bits; `direct_x64_encode_xmm_high_probe` emits a raw executable
  probe mixing XMM8..15 with XMM0..7 sentinels, exercised at runtime by
  `tests/backend/test_direct_ssa_dwarf.py`;
- the stack-depth/type analyzer is also exposed as
  `direct_x64_analyze_module` for fail-closed diagnostics; malformed IR
  (stack underflow, type mismatch, invalid call/builtin/label) is rejected
  by the analyzer or SSA validation with `E0000` issues instead of falling
  back to code generation;
- `direct_x64_emit_asm` emits deterministic GAS assembly;
- an SSA-based lowering path (`lang_ssa_convert_function` + liveness +
  linear-scan allocation) assigns values to callee-saved registers or spill
  slots, with stack-slot lowering as fallback;
- `direct_x64_emit_object` emits a deterministic ELF64 `ET_REL` object with
  one `.text.<sanitized-function-name>` section per emitted function/runtime
  helper/trap block/startup, one `.rodata.<name>` / `.data.<name>` section
  per constant (`.bss` stays one NOBITS section), matching
  `.rela.<section>` relocation sections (PC32 for labels/data, PLT32 for
  calls, R_X86_64_64 for descriptor pointers), `.symtab` (local section and
  runtime-helper symbols plus globals/undefined externs), `.strtab`,
  `.shstrtab`, `.note.GNU-stack`, and non-alloc DWARF v4
  `.debug_line/.debug_info/.debug_abbrev/.debug_str` plus `.eh_frame` when
  linked with `dwarf_line.c`/`dwarf_info.c`; object debug addresses use
  `.text`-relative values plus `.rela.debug_line`/`.rela.debug_info`/
  `.rela.eh_frame` so the built-in linker can merge and relocate them.
  Object emission
  does not require `main` and does not define a strong `_start` by default
  (`direct_x64_emit_object_ex(..., include_startup=1)` opts into startup
  emission); `lang link` synthesizes startup when linking objects that define
  `main` without `_start`.  Per-function/per-constant sections let
  `lang link --gc-sections` and `--icf` / `--min-size` drop/fold individual
  direct functions and constants;
- `direct_x64_emit_executable` emits a deterministic freestanding x86-64
  Linux `ET_EXEC` executable with `_start`, R+X code, R+W data, no
  interpreter/CRT/libc, entry `_start`, and non-alloc DWARF v4 line/info
  sections plus `.eh_frame` and `.eh_frame_hdr`;
- `direct_x64_emit_executable_min_size_ex` (used by `lang build --min-size`
  and `--emit=elf`, with `direct_x64_emit_executable_min_size` as a
  no-stats wrapper) feeds the direct per-function/constant sections and
  PC32/ABS64 relocations into `size_pass_run()`, then emits a compact
  freestanding `ET_EXEC` from the result: `_start` is the GC root, dead
  functions/helpers/traps/constants are dropped, identical machine-code
  functions and read-only constants fold/merge, code+rodata share the packed
  R+X segment, and writable data gets a page-aligned R+W segment.  The
  section header table and DWARF/unwind metadata are omitted in this size
  mode; `DirectX64SizeStats` carries the deterministic size report.  When
  `size_pass.c` is not linked into a standalone harness it falls back to
  `direct_x64_emit_executable` with zero stats;
- `direct_x64_free` releases emitter buffers.

`src/backend/dwarf_info.{h,c}` builds deterministic DWARF v4 compile-unit
metadata: one `DW_TAG_compile_unit`, deterministic type DIEs, and one
`DW_TAG_subprogram` per source function. The direct and fast x86-64/ARM64
backends build a `DwarfTypePool` from `LangIrModule.types` so aggregate kinds
are full DIE trees instead of opaque base types:

- scalar types are `DW_TAG_base_type` (`bool`, `i32`, `i64`, `u32`, `u64`,
  `f64`, `char`);
- aggregate and string values use the backend's 8-byte word representation:
  the value type is a `DW_TAG_pointer_type` (byte size 8) to the aggregate
  DIE. Structs are `DW_TAG_structure_type` with `DW_AT_byte_size = 8*fields`
  and `DW_TAG_member` children carrying names, type references and
  `DW_AT_data_member_location = 8*k`; fixed arrays are `DW_TAG_array_type`
  with element type, byte size, `DW_AT_byte_stride = 8` and a
  `DW_TAG_subrange_type` with `DW_AT_count`; enums are
  `DW_TAG_enumeration_type` with an underlying signed integer type and
  `DW_TAG_enumerator` children (`DW_AT_const_value` = variant index); `str`
  is a `DW_TAG_structure_type` named `str` with `data` (pointer to `char`)
  and `len` (`u64`) members. Struct member/array element/enum underlying and
  pointer target references are patched after DIE emission, so the pool may
  reference forward types deterministically. Callers that supply no pool keep
  the legacy opaque 8-byte base-type encoding;
- subprograms carry `DW_AT_name`, `DW_AT_low_pc`/`DW_AT_high_pc`,
  `DW_AT_decl_file` (file 1 of `.debug_line`), `DW_AT_decl_line` (exact
  declaration line from `LangIrFunction.decl_line`, falling back to the
  first real IR instruction line or 1 for synthetic/empty bodies),
  `DW_AT_frame_base` = `DW_OP_call_frame_cfa`, and `DW_AT_type` resolving to
  the aggregate/scalar return type. Formal parameters are
  `DW_TAG_formal_parameter` children with names, declaration lines, resolved
  types and location expressions. Locals live in nested
  `DW_TAG_lexical_block` scopes: direct x86-64, direct ARM64 and fast ARM64
  emit a conservative nested chain (equal-range locals grouped into one
  block) whose PC ranges are suffix unions of the locals' observed live-range
  PCs (first/last local reference in the emitted code), so every variable's
  block contains its live range while sibling blocks never overlap and child
  ranges stay inside their parent. Fast x86-64 now emits the same
  suffix-union nested lexical blocks and a `.debug_loc` location list for
  caller-saved pinned locals (`R10`/`R11`): register locations
  `DW_OP_reg10`/`DW_OP_reg11` while live and CFA-relative
  `DW_OP_fbreg` spill slots across clobbering calls, with `.rela.debug_loc`
  relocations in objects (and absolute base-address lists in executables);
  locals pinned to RBX/R12/R13 use `DW_OP_regN`, stack-slot locals use
  `DW_OP_fbreg`, and rematerialised constant pins have no location while
  clobbered instead of guessing a stale register. The builder also accepts
  an arbitrary nested block tree and a legacy function-body block when no
  blocks are supplied. Locations are `DW_OP_fbreg` offsets relative to the CFA for ARM64
  stack slots and x86-64 frame/SSA debug home slots (maintained on prologue
  parameter initialization and local stores); the builder API also supports
  register location expressions. The builder
  emits `.debug_abbrev`, a deduplicated sorted `.debug_str`, and `.eh_frame`
  CIE/FDE records. The x86-64 CFI uses `rsp+8` at entry with `rip` at CFA-8,
  the `push rbp; mov rsp,rbp` prologue (`rbp+16` body rule), and at the
  post-prologue PC emits `DW_CFA_offset` rules for each callee-saved register
  stored in the frame: direct x86-64 uses CFA-16-8*k, while fast x86-64
  supplies explicit factored CFA offsets for its spill-area save slots
  (`DwarfFuncInfo.saved_factored`). The AArch64 CFI uses
  `sp+0` at entry and the `stp x29,x30,[sp,#-16]!` + stack-adjustment
  prologue (`sp+16`..`sp+16+framesize`, `x29` at CFA-16, `x30` at CFA-8).
  The direct RISC-V CFI uses return column `x1` (`ra`), `sp+0` at entry, and
  the `addi sp,sp,-16`/`sd ra`/`sd s0`/`mv s0,sp` prologue (`sp+16` then
  `s0+16`, `ra` at CFA-8, `s0` at CFA-16). All emit one FDE with a PC range
  per source function.

Addresses follow the `.debug_line` convention (`.text`-relative for objects,
final virtual addresses for executables). Relocatable objects emit
`.rela.debug_line`/`.rela.debug_info`/`.rela.eh_frame` (and `.rela.debug_loc`
when present) for address-bearing fields; the built-in linker merges and
relocates those sections into executable/PIE/shared/dynamic outputs.
`.eh_frame` and debug sections are non-alloc `SHT_PROGBITS` metadata.
Direct/fast x86-64 and ARM64 **executables**, plus built-in linker
executable/PIE/shared/dynamic/dynamic-PIE outputs, carry a non-alloc
`.eh_frame_hdr` section built by `dwarf_eh_frame_hdr_build()` (standalone
ARM64 also has its equivalent writer helper): version 1 with
`eh_frame_ptr_enc = DW_EH_PE_pcrel|sdata4 (0x1b)`,
`fde_count_enc = DW_EH_PE_udata4 (0x03)`,
`table_enc = DW_EH_PE_datarel|sdata4 (0x3b)`, and a binary-search table
sorted by FDE initial location whose entries point at the matching FDE
records in `.eh_frame`. The header builder accepts both the minimal
empty-augmentation CIE layout and standard `zR` augmentation records emitted
by clang/LLVM (including PC-relative FDE initial locations), validates the
CIE version/augmentation/encoding, rejects malformed/truncated records,
FDEs whose CIE pointer does not reference an earlier valid CIE, unsupported
indirect/value encodings, and counts or PC/data-relative displacements that
do not fit the encoded width. `.eh_frame`/`.eh_frame_hdr` section headers
carry their final virtual addresses (`link base + file offset`) so
PC/data-relative encodings are self-consistent for every link mode; the
sections remain non-alloc and are not mapped by a PT_LOAD, matching the
freestanding no-dynamic-unwinder design. The linker applies PC-relative debug
relocations (including clang `R_X86_64_PC32`/`R_AARCH64_PREL32` `.eh_frame`
fields) after layout using the final debug-section addresses, and fails
closed with structured diagnostics on unsupported debug relocation types,
unresolved symbols, out-of-range offsets/values, or malformed header input;
GC/ICF-dropped local code referenced only by metadata leaves a zero field
rather than inventing an address. Relocatable objects and relocatable
`lang link --relocatable` output carry the merged non-alloc
`.debug_*`/`.debug_loc`/`.eh_frame` sections and their `.rela.*` relocations
(so a merged object can be linked again); objects/relocatables omit
`.eh_frame_hdr`.

Debug-line rows are recorded only for instructions that actually emit code:
zero-code NOP/POP/label rows and unreachable tails produce no rows, duplicate
addresses are suppressed, row addresses are clamped to `.text`, and each
function's end-sequence address is clamped to the function/text end.

The direct backend covers scalars, recursion, arrays, structs, enums/match,
strings, compound assignments, casts, bit operations, calls, `print_*`/
`eprint_*`/`assert`/`str_*` builtins. Casts follow VM semantics: f64→integer
traps `R0002` for NaN/infinity/out-of-range (`[-2^63, 2^64)`), unsigned
targets map negative values to 0 and handle `>=2^63`, and f32 casts round
via binary32. `str.len` canonicalizes its `u32` result, debug line rows are
only recorded for emitted code, malformed IR produces analyzer/SSA `E0000`
diagnostics, and encoder/OOM failures propagate. `lang
build` defaults to this backend.

## Direct RISC-V 64 backend (bounded subset)

`src/backend/riscv64.{h,c}` is a deterministic RV64I instruction encoder and
fixup/relocation finalizer, and `src/backend/riscv64_direct.{h,c}` lowers a
verified `LangIrModule` directly to RV64I machine-code ELF64 objects
(`--emit=obj`), freestanding `EM_RISCV` executables (`--emit=elf` / build),
and GAS-style assembly (`--emit=asm`) with no external assembler, linker,
libc, or CRT. It is selected with `--backend=riscv64` or matching
`--target=riscv64[‑linux-gnu]`; its objects link through the built-in RISC-V
ELF linker (`lang link --target=riscv64...` and `docs/link-pipeline.md`) for
static ET_EXEC/PIE/shared/dynamic/relocatable output, including TLS Variant I
LE/IE/GD/LD (`R_RISCV_TPREL_*`, `TLS_GOT_HI20`, `TLS_GD_HI20`, `.tdata`/
`.tbss` merge, `PT_TLS`, dynamic `DTPMOD64`/`DTPREL64`/`TPREL64`;
`R_RISCV_TLSDESC_*` and `--lazy` fail closed). The direct backend has no
source-level TLS global surface and emits no TLS sections. Direct-backend
`--emit=pie|shared` and mismatched targets are rejected with explicit exit-2
diagnostics, while `--runtime=shared` links `librt_riscv64.S` and an adapter
object through the built-in RISC-V linker. `--backend=llvm
--target=riscv64...` supports object/assembly/IR emission (RV64I) and fails
closed for executable/shared output. Objects and executables carry
deterministic non-alloc `.debug_line`/`.debug_info`/`.debug_abbrev`/
`.debug_str` and RISC-V CFI `.eh_frame` sections (objects also carry
`.rela.debug_line`/`.rela.debug_info`/`.rela.eh_frame` with
`R_RISCV_64`/`R_RISCV_32`; executables also carry `.eh_frame_hdr`), with no
`.debug_loc`, allocated unwind metadata, or strip-debug flag. See
`docs/riscv64-direct.md` for the complete supported subset, frame/value/ABI
model, ELF layout, relocations, DWARF/unwind model, and limitations.

Current scope is fail-closed for unsupported constructs and covers scalars
(`bool`, `i32`, `u32`, `i64`, `u64`, `f64`), checked
arithmetic/bitwise/shift/comparison operations, casts, control flow, calls
with arbitrary argument counts (first eight in registers, remainder on the
stack), globals, string literals plus length/byte/equality/ordering/
concatenation helpers, print/assert/contract/exit builtins, raw Linux
`write`/`exit_group`/`mmap` syscalls, arrays, structs, enums/match, Box
cells, raw pointers, borrowed views, and extern `"C"` calls with
scalar/`bool`/`str`/`f64` signatures. Other OS builtins and extern aggregate
ABI shapes are rejected with `E0000` diagnostics before any bytes are emitted.
RV64I multiply/divide are emitted as software helpers and `f64` uses scalar
double-precision FP instructions (no RV64M/A/C instructions in the direct
backend). `tests/backend/test_riscv64_direct.py` validates ELF
objects/executables with `readelf`/`llvm-objdump` where available and executes
the emitted binaries on an independent Python RV64I+RV64D ELF loader/emulator
(stdout/exit parity with the VM); `tests/build/test_riscv64_link.py`,
`tests/runtime/test_librt_riscv64.py`, and `tests/runtime/test_shared_runtime.py`
cover linked aggregate/f64 programs, the RISC-V shared runtime, and
inline/shared parity. The Lean `RiscvElf` emitter is separate and does not
refine this C backend.
## LLVM backend and release pipeline

`src/codegen/emit_llvm.{h,c}` lowers the same verified IR to deterministic
LLVM IR text (functions, globals, string literals, structs/enums,
SSE2-compatible scalar arithmetic, traps/asserts). It does not define runtime
helpers: the single shared runtime ABI v6 (`src/runtime/librt_x64.S`, with
headers `src/runtime/librt.h` and `src/runtime/librt_llvm.ll`) owns every strong
`lang_rt_*` symbol. Emitted IR declares the shared `lang_rt_*` helpers, and
string equality/ordering calls the shared `lang_rt_str_eq`/`lang_rt_str_cmp`
symbols, and the remaining internal helper (`__lang_llvm_contract_check`) uses
private `internal` linkage under `__lang_llvm_*`, so linking generated IR with
`librt_x64.S` cannot create duplicate definitions or contradictory trap/print
semantics.

The release pipeline in `src/build/llvm_pipeline.{h,c}` drives `clang` with a
deterministic environment and `-frandom-seed`: it locates
`src/runtime/librt_x64.S` (explicit `runtime_path`, `LANG_LLVM_RUNTIME`, or
repository/executable discovery), assembles it once to `<work>/librt.o`, and
links it with the generated IR. It supports LTO, PGO generate/use
(`llvm-profdata`), AutoFDO sample profiles, and BOLT (`llvm-bolt`) with
deterministic fallback/skip behavior documented in `docs/llvm-pipeline.md`. A
missing runtime source fails cleanly with an error naming `librt_x64.S` and
`LANG_LLVM_RUNTIME`. LLVM IR text emission is available through the API
(`lang_emit_llvm_file_opts` / `lang_emit_llvm_file_opts_path`, including
`--min-size`) and through `lang build --backend=llvm --emit=ir` (textual LLVM
IR; `--emit=llvm` is not a CLI spelling). `--emit=ir` without
`--backend=llvm` still emits Lang stack IR (`ir v1`). Manual users of the
emitted LLVM IR must supply `src/runtime/librt_x64.S` assembled to a
fixed-name object.

## Fast development backend, min-size, linker, and librt

- `src/backend/fast_dev.{h,c}` is a TPDE-style copy-and-patch x86-64
  development backend (693 pre-encoded template stubs, deterministic ELF
  executable) selected by `--backend=fast`.
- `src/ir/min_size.{h,c}` implements the `--min-size` IR pass (CFG dead-block and
  pure dead-expression cleanup, unused local/type compaction, fixed-point dead
  globals/strings, duplicate string merge, identical-function folding) used by
  `lang build --min-size`; `src/backend/size_pass.{h,c}` is the section-level
  GC/ICF/compact-layout pass wired into both the direct `--min-size`
  executable writer (`direct_x64_emit_executable_min_size_ex`, which
  consumes the compact layout and report) and the built-in linker's link-time
  ICF path (`lang link --icf` / `lang link --min-size`).
- `src/build/link_pipeline.{h,c}` wraps `src/backend/elf_exec.{h,c}` with the
  CLI-ready linker pipeline used by `lang link`, including executable, static
  PIE, relocatable, shared-object (`ET_DYN` with dynamic tables, PLT/GOT and
  `DT_NEEDED` shared-object inputs) and dynamic-executable (`ET_EXEC` with
  `PT_INTERP`, `DT_NEEDED`, libc-symbol PLT/GOT resolution and optional CRT
  object inputs) output. GNU as's implicit undefined
  `_GLOBAL_OFFSET_TABLE_` pseudo-symbol (emitted beside GOT relocations) is
  ignored by unresolved-symbol diagnostics because the static linker
  materializes GOT slots directly for each relocation's target symbol.
- `src/runtime/librt.h` ABI v6 provides 8/16/32/64-bit atomics (including
  fetch-and/or/xor), futex, threads, mutexes, rwlock/condvar/once, bounded
  channels with try/timeout-send/recv, bounded M:N worker-pool tasks with
  pooled guarded task stacks/TCBs, delayed tasks, timer handles, scheduler
  stats/graceful shutdown, per-thread frames, monotonic timing/timed waits,
  and cancellation-aware futex waits in `librt_x64.S` (x86-64 Linux) and
  `librt_llvm.ll` with work-stealing per-worker task queues and extended 65536-slot handle tables and tests under
  `tests/runtime/` (including a best-effort pthread/TSan protocol harness).
  The LLVM backend links this shared runtime (`librt_x64.S`) into every
  executable; the direct/fast/ARM64 backends default to inline syscall
  helpers for self-contained modules, opt into the shared runtime with
  `--runtime=shared`, and automatically select it when a module references
  shared `__lang_*`/`lang_rt_*` concurrency or Box helpers.
- `src/runtime/librt_arm64.S` is the AArch64 Linux implementation of the
  same ABI v6 surface (all 223 symbols, no undefined symbols): freestanding
  GNU-as-compatible AArch64 assembly using raw Linux syscalls, `tpidr_el0`
  thread-local TCBs, LL/SC spinlocks/atomics, the AArch64 raw `clone`
  argument order, and AAPCS64 calling convention. It mirrors the x86-64
  allocator/frame/trap/handle-table/channel/mutex/rwlock/cond/once/thread
  design, bounded M:N scheduler, delayed tasks, timers, and cooperative
  cancellation semantics. `tests/runtime/test_librt_arm64.py` plus
  `tests/runtime/selftest_arm64.S` verify symbol parity, ELF type/machine,
  and runtime behavior under `qemu-aarch64-static`/`qemu-aarch64`; the test
  skips cleanly when an AArch64 assembler/linker or QEMU is unavailable and
  is wired into `scripts/gate.sh`. The direct ARM64 backend defaults to its
  inline syscall helpers for standalone modules, selects this runtime with
  `lang build --backend=arm64 --runtime=shared`, and automatically selects it
  for modules that reference shared concurrency/Box helpers when an AArch64
  assembler (`aarch64-linux-gnu-as` or `clang`) is available; linking needs
  only the built-in AArch64 static ELF linker. The LLVM pipeline selects its
  target runtime automatically. `tests/runtime/test_shared_runtime.py` covers the
  x86-64 and AArch64 shared-runtime build modes (including a no-external-ld
  AArch64 build) and skips AArch64 execution cleanly without an AArch64
  assembler/QEMU.
- `src/backend/arm64_direct.{h,c}` is the direct AArch64 backend
  (`direct_arm64_emit_asm/object/executable` and
  `direct_arm64_analyze_module`) used by `--backend=arm64`, with Linux
  syscalls, traps, aggregate/string lowering, hardware scalar FP/SIMD `f64`
  arithmetic/comparisons/conversions (no floating-point runtime helpers),
  QEMU parity tests, deterministic
  DWARF v4 `.debug_line` in objects and debug executables, `.note.GNU-stack`
  objects, ELF section metadata for debug executables, and a hardened
  malformed-IR analyzer matching `direct_x64` (fail-closed `E0000`
  diagnostics for stack underflow/type mismatch/invalid indices or targets/
  duplicate labels/bad builtins/calls). ARM64 objects intentionally emit no
  `.rela.data`: ordinary `.data` contains only raw literal/message bytes;
  string descriptors live in `.bss` and are filled at startup, and symbol
  references are `.rela.text` entries except optional ABS64
  `__lang_bt_meta` code-pointer metadata relocations.

## Supported language subset

- Functions, parameters, recursion, direct calls; `extern "C" fn` calls.
- Scalars: `i32`, `i64`, `u32`, `u64`, `bool`, `f64`, `str` (`isize`/`usize`
  map to `i64`/`u64`; narrow `i8`/`i16` map to `i32`, `u8`/`u16` to `u32`,
  and `f32` to `f64` in IR).
- Locals, constants, scalar/array/struct/enum globals.
- Assignment, arithmetic/comparisons/logical/unary operators, short-circuit
  `&&`/`||`, `if`/`else`/`else if`, `while`, `loop`, `for v in array`,
  `for v in str`, `return`, block expressions, labeled loops (`label: while`
  / `label: loop` / `label: for` and the `'label:` alias) with labeled
  `break label;` / `continue label;`.
- `defer { ... }` cleanup executes in LIFO order on every scope exit
  (fallthrough, `return`, `break`, `continue`, including exits from nested
  scopes and labeled jumps) in the VM and all native backends; the lowering
  emits cleanup using existing IR operations so direct/ARM64/fast/LLVM share
  one implementation. `errdefer` runs in the same LIFO order on `?` error
  propagation and explicit `return` of `Err`/`None`, and is skipped on
  normal returns.
- `?`/`??` propagation lowers to existing enum tag/payload ops plus branches
  and temporary locals (no new IR opcode), so VM/direct/ARM64/fast/LLVM
  share identical success/error/default semantics; declared non-generic
  `impl From for Target { fn from(src: Source) -> Target { ... } }`
  conversions are lowered as hidden IR functions and invoked on `?` error
  paths. Local and `move`-parameter `drop Type { ... }` bodies are inlined
  after defer cleanup in reverse declaration order on every structured scope
  exit, guarded by hidden drop flags. On exits from nested scopes, all
  `defer`/`errdefer` blocks of the exited scopes run in LIFO declaration
  order first, then all remaining automatic drops run in reverse declaration
  order; VM and native backends share this ordering. Overwrite assignment
  drops the old live value before storing the replacement, including local
  aggregate fields and array elements; implicit/explicit moves and returns
  clear the source flag so moved-from values are not dropped, and discarded
  expression-statement temporaries drop at statement end. Drop bodies are
  validated by ownership (`E0302` borrow conflicts, `E0200` move/overwrite of
  `self`). Struct/enum/array aggregates containing drop-typed fields,
  payloads, or elements drop recursively (owner drop body, then fields /
  active payloads / ascending array elements). Struct/tuple fields support
  partial moves of any nesting depth with independent per-field drop flags:
  moving a field or nested field leaves the remaining fields live and they
  drop at scope exit; overwriting a field drops its old live value (or skips
  the drop if that field was previously moved out) and resets its nested
  flags; overwriting a whole field reinitializes its subtree. Fixed-array
  elements likewise carry move-aware liveness flags: `move arr[i]` and
  implicit element moves support constant and runtime indices (plus nested
  fields/arrays inside elements), overwriting an element drops the old live
  value unless moved and resets its nested flags, and array destruction
  skips moved elements while preserving ascending index order. Runtime-index
  element moves conservatively mark the owning aggregate partially moved in
  static ownership until whole reassignment, while still allowing element
  overwrites. Generic aggregate instantiations with drop-typed fields and
  `drop` declarations for concrete generic instantiations (for example
  `drop Box[i32]`) are supported. Match by value consumes a drop-containing
  scrutinee: bound payloads/fields (including tuple payloads, arrays, and
  nested aggregate bindings) drop at arm exit unless moved out, unbound
  wildcard/tag-only parts drop on arm selection, failed guards leave the
  scrutinee owned for later arms, and no-arm matches drop the scrutinee
  before failing closed. Unsupported shapes remain loud `E0200` rejections:
  recursive drop declarations, generic templates with concrete drop fields
  or payloads, generic drop declarations without concrete arguments,
  `copy` aggregates containing drop fields, drop globals/constants, partial
  moves from a type with its own `drop` body or through another intermediate
  type with its own `drop` body (including fields inside own-drop array
  elements), partial moves from temporary/non-local aggregates, partial moves
  of linear aggregates, overwrites through views/`Box`/non-local roots,
  non-`move` place arguments into drop fields/elements, iteration over drop
  elements, `?`/`??` over drop-containing values, `Box` of drop types,
  matching a drop-typed field/element by value, temporary drop values passed
  to borrowed parameters, and flag-state shapes exceeding the partial-move
  bound.
- Fixed-size arrays with literals, indexing, indexed assignment, `for`
  iteration, and runtime bounds checking.
- Structs: constructor calls `Pair(a, b)`, field reads `p.a`, field writes
  `p.a = v` including nested field lvalue chains. Structs are passed/returned
  by value (heap-represented in the direct/LLVM value model).
- Enums with payloads: unit variants `Shape::Empty`, payload constructors
  `Shape::Circle(r)` / `Shape::Rect(w, h)`, and `match` statements with
  enum-path patterns, payload-binding patterns (`Shape::Circle(r)`,
  `Option::Some(x)`, `Result::Ok(x)` / `Result::Err(e)`, nested sub-patterns
  such as `Outer::Wrap(Inner::Pair(true, s))`), wildcard `_`, binding patterns
  (`k`), integer/bool/string literal patterns with decoded string escapes, and
  guards (`if cond`). Path patterns without `(...)` match only the tag; with
  `(...)` the sub-pattern count must equal the variant payload arity (`E0201`)
  and each payload is typechecked (`E0200`). Bindings are immutable fresh
  locals scoped to the arm guard/body with linearity/ownership checks
  (`E0302`-`E0304`). String patterns lower to deterministic byte-length +
  byte-content equality. A non-exhaustive match fails closed at runtime with
  exit `1` (assertion-style runtime error).
- Strings: `str_len` (returns `usize`), `str_concat`, `str + str`
  concatenation, `s[i]` byte indexing with `R0001` bounds traps,
  `==`/`!=` equality, lexical `<`/`<=`/`>`/`>=` ordering, and `for` over
  string bytes.
- Builtins: `print_str`, `print_i32`, `print_i64`, `print_u32`, `print_u64`,
  `print_bool`, `print_nl`, `eprint_str`, `eprint_nl`, `assert`, `str_len`,
  `str_concat` (pre-registered as a prelude surface by the type checker and
  injected as declarations before IR lowering when not already declared).
- Casts: numeric/bool `expr as T` is lowered to `LIR_CAST`; integer narrowing
  and signedness casts range-check and trap `R0002` "cast out of range" on
  VM/direct/ARM64/fast/LLVM, while casts inside `unchecked "reason" { ... }`
  keep the truncating conversion. `unchecked` blocks require a non-empty
  reason string, optionally accept `requires cond` (checked as `R0004`), and
  `extern "C"` calls outside `unchecked` are rejected (`E0200`); `lang audit`
  still reports every block.
- `main` returning `void` or an integer type, with no parameters.

## Imports and module linking

Before type checking and lowering, the build pipeline loads the root file and
all transitive imports (`import std::math;` resolves to `stdlib/math.lore`;
relative imports resolve against the importing file and its `src/` directory,
`self::`/`super::` prefixes select the current/parent directory, aliases use
`import path as alias;`, wildcards use `import path::*;`, and `pub import`/
`pub use` re-exports public exports transitively). Imported modules are
flattened into one module with module-qualified internal names. Visibility is
enforced during linking: only `pub` exports (including re-exported names) are
visible across modules, private declarations/types/import aliases and
private wildcard items report `E0371`, alias/wildcard/re-export collisions
report `E0100`, cycles report `E0340`, and missing modules report `E0341`.
Duplicate builtin/extern declarations are deduplicated. The IR lowerer only
lowers functions reachable from `main`.

## Limitations (current baseline)

- `lang check` on a single file links imports and checks imported modules
  (`E0340` cycles, `E0341` missing imports, `E0371` privacy, `E0100`
  alias/wildcard collisions); import-free files keep the driver's incremental
  cache/stats. Package-directory checking keeps per-file checking without
  cross-module name rewriting; use single-file `lang check`/`run`/`build` or
  the loader for cross-module linking and privacy enforcement. The driver
  schedules module checks through the query engine
  (`docs/query-engine.md`); `lang check --jobs N` runs discovery lex/parse
  on a work-stealing `LangParPool` and module check bodies on a persistent
  work-stealing/help-on-wait `Qe` pool with deterministic diagnostics and
  exposes query (`query_hits`, `query_recomputed`, `query_early_cutoffs`,
  `query_threads`, `query_cancelled`, `query_steals`, `query_help_waits`,
  `query_help_tasks`) and parse stats in `LangDriverStats`.
  `lang build --jobs N` parallelizes imported-module parsing in the loader
  (`lang_program_load_source_jobs`/`lang_build_set_jobs`) while preserving
  exact DFS order and outputs; multi-input native builds also emit per-source
  objects in parallel and reuse the deterministic object cache. Import-graph
  lowering/codegen/emit, standalone `--emit=*`, and LLVM pipeline stages remain
  whole-program/sequential, and linking is a single ordered pass.
- Static traits/impls (methods, default method bodies, supertraits, coherence
  and generic bounds checked during template checking and monomorphization)
  compile to hidden per-impl functions shared by VM/IR/direct/ARM64/fast/LLVM;
  generic trait/impl declarations, associated-type declarations/bindings and
  generic `From` impls are specialized by mono before lowering (see
  `docs/generic-traits.md`). Associated-type projections through generic
  bounds, generic-trait default bodies, explicit method type arguments, orphan
  rules, blanket impls (with `E0100` overlap rejection), and closed-world
  `dyn Trait` trait objects with dynamic dispatch lower through the same
  shared IR path across VM/direct/fast/ARM64/LLVM. Trait objects reject
  generic-method forms (`E0200`) and support associated-type bindings and
  supertrait upcasts; blanket specialization is selected by specificity. `view`/references/pointers and
  `for` over non-array/str iterables remain deferred (in-language `test`
  declarations and `lang test` are implemented). `goto`/arbitrary statement
  labels remain deferred (`spec/05-statements.md` §05.11).
- Generic functions/structs/enums (`Option[T]`, `Result[T, E]`, user generics)
  are monomorphized on demand across IR/native backends; float literal
  patterns and nested positional struct patterns (`Point(x, 0)`) lower to
  existing IR comparisons and `struct.get` ops shared by VM/direct/ARM64/
  fast/LLVM, with arity/type mismatches rejected as `E0201`/`E0200`/`E0100`.
- Recursive aggregate types by value are rejected in the frontend with
  `E0200` across VM/native (including mutual and generic-substitution cycles).
  Explicit indirection through `Box[T]` is implemented end-to-end across
  sema/ownership/IR/VM/direct/ARM64/fast/LLVM (see `docs/box-indirection.md`);
  raw pointers and borrowed views are documented in `docs/pointers.md` and
  `docs/views.md`.
- Fixed-size array return types (#24) are supported across IR, VM, direct
  x86-64, ARM64, fast-dev and LLVM, along with array locals/parameters/copies,
  indexing, assignment and nested array/field lvalues (copy-on-write value
  semantics on native, value copies in the VM; index expressions are evaluated
  once in root-to-leaf order after the RHS, matching the VM). Arrays work
  inside generic instances, structs and enums. Fixed-size arrays, structs, and
  `str` values are valid extern-C parameters and returns across all five
  native backends (direct/fast x86-64, direct/fast AArch64, and LLVM) via the
  shared `src/backend/ext_abi.h` classifier: SysV AMD64 eightbyte INTEGER/SSE
  classification, stack/byval + `rdi` `sret` for `> 16`-byte aggregates,
  AAPCS64 HFA (`d0..d7`), 1-2 GPR composites, and caller-copy pointer + `x8`
  `sret` for `> 16`-byte non-HFA composites, with `str` marshalled as the
  two-word `{ ptr, len }` C fat-pointer struct (aggregates with enum leaves or
  exceeding classifier caps are rejected with an explicit diagnostic on the
  raw backends); unsized array views in extern signatures and `void` arrays are
  rejected with `E0200`; zero-length arrays have IR length 0 for bounds
  checks; empty structs have a placeholder field. Raw backends also accept
  multiple Lang source inputs plus extra C object/archive inputs on
  `lang build --backend=direct|fast|arm64` executable builds, emitting
  cacheable per-source objects (in parallel for `--jobs N`) and linking them
  through the built-in linker in input order. See `docs/array-returns.md`.
- Generated string concatenation allocates heap memory and does not free it.
- Build-time `lang build --min-size` uses the IR pass `src/ir/min_size.c`,
  and direct x86-64 builds (`--min-size` / `--emit=elf`) then run the
  section-level `src/backend/size_pass.c` stage in
  `direct_x64_emit_executable_min_size_ex`: it consumes the size pass's
  GC/ICF aliases and compact per-section layout, emits a stripped compact
  freestanding executable (no `.eh_frame`/debug/section table) and fills
  `DirectX64SizeStats`; if `size_pass.c` is absent it falls back to the
  normal direct emitter. Both the direct SSA emitter and the linear
  stack/vector lowering consume the shared
  `lang_ir_range_proof_compute` facts (including CFG joins, branch-refined
  loop induction-variable intervals, and threshold widening) to elide
  provably redundant array/string bounds checks, divide-by-zero and
  signed-div overflow checks, signed add/sub/mul/neg overflow checks,
  signed power-of-two multiply strength reductions, and proven-true
  `assert`/contract checks (including loop-carried assertions and
  `unchecked requires` blocks). Dynamic checks, trap diagnostics, and
  backtrace frames remain unchanged, and allocation/analysis failures fall
  back to emitted checks. The deterministic elision count is reported as
  `DirectX64SizeStats.proof_checks_elided`, and shared outlined `lang_trap_*`
  cold stubs are reported by `outlined_trap_functions` /
  `outlined_trap_bytes`. Safe SSE2 packed loop vectorization on direct x86-64 (and NEON on direct
  AArch64) for canonical array loops (with scalar fallback/tail and
  deterministic `loops_vectorized` / `vector_packed_elements` /
  `vector_tail_elements` / `vector_loop_bytes`, AVX2 dispatch
  `vector_avx2_loops` / `vector_avx2_packed_elements` /
  `vector_avx2_loop_bytes`, and integer min/max reduction
  `vector_reduction_loops` / `vector_reduction_elements` receipts) is
  documented in `docs/vectorize.md`. In the
  `--min-size` (`-Oz`) executable path the encoder also applies size-only ISel
  peepholes (zero-extended 32-bit values use `movl` encoding, sign-extended
  imm32 constants use the 7-byte `movq $imm32` form instead of 10-byte
  `movabsq`, ALU immediates fitting int8 use the `0x83` form, and count-1
  shifts use the implicit `0xD1` form), reported deterministically as
  `isel_peepholes` / `isel_peephole_saved_bytes`. Every mode additionally
  strength-reduces an integer multiply by a positive power-of-two constant
  into a shift when the range facts prove no signed overflow (`u32`/`u64`
  wrapping multiplies are always exact), keeping the `R0002` trap whenever
  signed overflow is still possible.  Direct objects are emitted with per-function
  `.text.<sanitized>` and per-constant `.rodata.<name>`/`.data.<name>`
  sections, so link-time minimization (`lang link --icf` / `lang link
  --min-size`, `ELF_LINK_FLAG_ICF_SECTIONS` / `LANG_LINK_FLAG_ICF`) folds
  individual direct functions/constants through `src/backend/elf_exec.c`
  with symbol/relocation rewriting and ELF-accurate fixed-point verification,
  while the linker's section GC handles `--gc-sections` / `--min-size` dead
  removal.  Limits: `.bss` stays a single retained section, writable data is
  never folded, relocatable output supports GC (all defined globals rooted)
and ICF, shared/dynamic output ignores GC/ICF, the linker uses the size
  pass alias/class result rather than its packed layout; direct-object DWARF
  sections carry deterministic `.rela.debug_*`/`.rela.eh_frame` relocations so
  they merge into linked output.  Object `--min-size` still relies on the IR pass plus
  per-section output and later link-time GC/ICF.
- Direct, ARM64 and LLVM binaries are deterministic for identical inputs;
  direct/fast x86-64, ARM64, and direct RISC-V 64 objects and executables
  carry `.debug_line`, `.debug_info`, `.debug_abbrev`, `.debug_str`, and
  `.eh_frame` using the attached source path (relative paths are normalized;
  absolute host directories are stripped to the source filename); objects
  carry `.rela.debug_*`/`.rela.eh_frame` relocations, executables carry
  `.eh_frame_hdr`, and the built-in linker merges the object debug/unwind
  sections into linked executable/PIE/shared/dynamic outputs (synthesizing
  `.eh_frame_hdr` for every non-relocatable output kind with final relocated
  addresses; RISC-V debug relocations use `R_RISCV_64`/`R_RISCV_32`/
  `R_RISCV_32_PCREL`); relocatable link output preserves the non-alloc
  debug/unwind sections and relocations for round-tripping while omitting
  `.eh_frame_hdr`. There is no strip-debug CLI flag currently; these
  backends retain debug sections and the linker preserves/merges them by
  default.
  Modules without an attached path fall back to `input.lore`. ARM64 objects
  also carry `.note.GNU-stack`; ARM64 executables carry section metadata only
  when debug/meta sections are present, and ARM64 objects only use
  `.rela.data` for ABS64 `__lang_bt_meta` code-pointer entries (ordinary
  `.data` stores no absolute addresses).
  LLVM builds assemble the shared runtime to a fixed-name object inside the
  build work directory so temp object names do not leak into symbol tables.
- `src/runtime/librt` ABI v6 is linked into every LLVM backend executable
  and tested standalone by `tests/runtime/`. `librt_x64.S` targets x86-64
  Linux and `librt_arm64.S` implements the same 223-symbol surface for
  AArch64 Linux. The direct, ARM64 and fast backends keep self-contained
  inline syscall helpers as the default so standalone ELF output needs no
  external runtime object; `lang build --runtime=shared` (or
  `--link-runtime`) opts into linking the shared runtime instead, and
  modules that reference shared concurrency/Box `__lang_*`/`lang_rt_*`
  entry points select it automatically. In shared
  mode print/alloc/assert/bounds/trap/checked-arithmetic/`str_len` calls are
  rewritten to the shared `lang_rt_*` ABI directly, and all 223 ABI v6
  symbols (including concurrency/tasks/threads, trap, string and
  checked-arithmetic entry points) are resolved in the final executable. The
  fixed-name adapter object provides ABI-specific descriptor-to-`LangStr`
  shims for `__lang_rt_str_concat`, `__lang_rt_str_eq` and
  `__lang_rt_str_cmp` (ARM64 also keeps `__lang_rt_init` to populate BSS
  descriptors). Both x86-64 and AArch64 shared builds assemble with GNU
  `as`/`aarch64-linux-gnu-as` or `clang` (fallback on failure) and link with
  the built-in ELF linker (the AArch64 static executable linker for AArch64),
  requiring no external `ld`/`ld.lld`. `tests/runtime/test_shared_runtime.py`
  verifies object symbol references, trap/assert parity, clang-only assembler
  fallback, an AArch64 build with only `clang` in `PATH`, and AArch64
  execution under QEMU (skipping cleanly when an assembler/QEMU is
  unavailable). Lang frontend support for the concurrency core subset
  (`#76`-`#81`) includes channels, tasks/scope, delayed spawn
  (`spawn f(...) after ns`), one-shot timer handles (`timer f(...)`,
  `timer_arm`/`timer_cancel`/`timer_destroy`), and linear
  `MutexGuard[T]`/`RwLockGuard[T]` locals with shared adapter guard wrappers
  (`__lang_mutex_guard_*`, `__lang_rwlock_*_guard`) for acquisition, access,
  explicit unlock/drop-unlock, and deterministic `R0006` traps (including
  write-through-read and self-deadlock/destroyed-handle failures); drop-unlock
  runs on fallthrough, return, break/continue, `?`, and after defers;
  recursive `Send`/`Share` checking covers generic nominal types with
  substituted type arguments, generic bounds/trait supertraits, validated
  generic/bounded-blanket marker impls, and concrete instantiation bounds
  (`E0200`/`E0201`); closures, structured timer joins, and remaining
  combinators stay tracked in `plan/10-master-checklist.md`.
- Signed shift/overflow corner cases follow checked semantics where
  implemented; floating-point fast-math is never enabled.

## Tests

```sh
# from the repository root
tests/build/run_build_tests.sh
```

The script builds `tests/unit/test_ir.c` with strict project warning flags
and again with AddressSanitizer/UBSan, then builds/runs through the direct
backend: hello, arithmetic loops, recursive fibonacci, if/else + array
indexing + for loops, void main + stderr, deterministic IR/asm dumps,
optimizer constant folding/dead-code checks at `-O1/-O2`, compile-error
cleanup, bounds trap exit `101`, struct constructors and nested field
read/write, enums with payloads and match patterns/guards, payload-binding
and string-literal patterns across `-O0..-O2`, string
concat/`+`/len/index/comparison/`for`, string bounds trap `R0001`, assert
failure runtime error, compound assignments, and `lang_run_native_file`. `tests/build/test_build_cache.py` covers the
deterministic build cache: incremental one-module edit + relink, dependency
content/interface invalidation and deleted-import failure, option-change keys,
corrupt data/metadata recovery, byte-identical `--jobs 1` vs `--jobs 4`
multi-source output, final-link reuse/corruption/external-object invalidation,
standalone `--emit=*` cache hit parity plus corruption/options/no-cache,
LLVM executable/object/assembly/IR cache hit parity and corruption recovery,
LLVM option/PGO-profile/toolchain/sysroot/linker/target invalidation, and
`--no-cache`/`LANG_BUILD_CACHE=0` behavior with no cache-directory side
effects.
Backend foundations have dedicated Python test suites under `tests/backend/`
and `tests/runtime/` (including `test_librt_arm64.py` for the AArch64 shared
runtime and `test_shared_runtime.py` for direct/fast/ARM64 shared-runtime
linking, both of which skip cleanly without an AArch64 toolchain/QEMU); in
particular `test_direct_ssa_dwarf.py` covers SSA
allocation, `.debug_line` zero-code/end clamping, richer `.debug_info`
(types, parameters, locals, declarations, lexical blocks), `.eh_frame`/
`.eh_frame_hdr` `readelf`, `llvm-readelf --unwind`, `llvm-dwarfdump --verify`
and `dwarfdump` validation, deterministic debug bytes, XMM8..XMM15 encoding
execution, malformed-IR diagnostics, runtime allocator overflow/mmap traps,
and `test_fast_dev.py` covers copy-and-patch parity plus OOM fault injection.

## Tiered fast checks

`make fast-check` runs only the tests affected by the current working-tree
changes (or pass `BASE=<ref>` to compare against another ref). It maps changed
paths to targeted test commands in `scripts/affected-tests.py`, rebuilds the
compiler/tests only when C sources or the Makefile changed, runs affected
commands in parallel, and caches passing results under `.lang-cache/` keyed by
command, triggering file hashes, and `HEAD`. Use it as the default edit loop:

```sh
make fast-check                  # changed paths vs HEAD
make fast-check BASE=origin/main
python3 scripts/affected-tests.py --paths src/ir/optimize.c --dry-run
```

Reserve `make gate` (`scripts/gate.sh`) for batch integration, release, and
nightly runs, and heavier sanitizer/fuzz/benchmark matrices for release
validation. `--no-cache` and `--force` disable cache reuse; `--json <path>`
writes the execution receipt (default `.lang-cache/fast-check-receipt.json`).
