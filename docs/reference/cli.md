# `lore` CLI reference (M5)

This page documents the command-line interface of Lore `0.6.0-m5` (M5). The
normative sources are [`spec/08-errors.md`](../../spec/08-errors.md),
[`spec/runtime.md`](../../spec/runtime.md) §12,
[`spec/contracts.md`](../../spec/contracts.md) §13,
[`spec/tooling.md`](../../spec/tooling.md) §17, and
[`spec/packages.md`](../../spec/packages.md) §15. The compiler binary is
`lore`. It was called `lang` before; builds keep `build/<config>/lang` as a
link. `lore.toml`, `lore.lock`, `lore.fmt.toml`, and `LORE_*` variables keep
their names.

## Synopsis

```text
lore run [<file.lore>] [--release] [--lto] [--backend=c|llvm|native] [--json]
          [-v] [--locked] [--offline] [--no-cache] [--features a,b] [-- args...]
lore build [<file.lore>] [-o <path>] [--emit=c|ir|header|proof|cfg|llvm|obj|asm] [-O0|-O1|-O2|-O3]
            [--release] [--trap-frames] [--no-check-elision] [--backend=c|llvm|native]
            [--lto] [--pgo-generate <dir>] [--pgo-use <dir>] [--link <input>]...
            [--json] [-v] [--locked] [--offline] [--no-cache]
            [--features a,b] [-j N]
lore check [<file.lore>] [--json] [-v] [--locked] [--offline] [--features a,b]
lore verify <file.lore> [--list] [--json] [--emit-lean] [--no-cache] [--timeout <ms>]
             [--solver <path>] [--allow-runtime] [-v]
lore fmt [files...] [--check] [--stdin] [--json] [--line-width=N]
          [--config=PATH] [--no-config]
lore lint <files...> [--json] [--fix] [--allow W####] [--deny W####]
lore fix [files...] [--rule <name>] [--check] [--json] [--write]
lore audit [paths...] [--json] [--waivers <path>]
lore doc [check|build] [--check] [--build] [--json]
lore test [paths...] [-run <regex>] [--docs] [--native] [--json]
lore lsp [--stdio]
lore bench [--check] [--compile] [--json] [--iterations N] [--out <path>]
lore add <name> --path <dir> | --git <url> [--rev r] | --registry <url> [--version v] [--features a,b] [--json]
lore remove <name> [--json]
lore update [--json] [--offline] [--locked]
lore fetch [--json] [--offline] [--locked]
lore vendor [--json] [--check] [--offline]
lore audit [--json] [--offline]
lore tree [--json] [--offline]
lore version [--json]
lore --help
```

`lore version` prints exactly `lore 0.6.0-m5\n` to stdout and exits 0 (built
from `VERSION`). `lore --help` prints the help text to stdout and exits 0.
Each subcommand accepts `-h`/`--help` and exits 0. `--version` is not a flag
(use `lore version`; unknown commands/flags are usage errors, exit 2, with
suggestions for near-miss command names).

## Global options

* `--color=auto|always|never`, `--color <mode>`, `--no-color`, and `NO_COLOR`
  control ANSI coloring of human diagnostics. `auto` colors only when stderr
  is a TTY and `NO_COLOR` is unset; `always` forces color; `never` disables.
  JSON output is never colored.
* `--max-errors <N>` / `--max-errors=<N>` requires a positive integer and is
  accepted for forward compatibility; the compiler currently emits at most one
  diagnostic per invocation.
* Global options may appear before or after the command (but after `--` for
  `lore run` they are forwarded to the program).

## `lore run`

* Input: a `.lore` file, a package directory containing `lore.toml`, or (if omitted) the package in the current directory.
  Without a manifest and with a file, single-file zero-setup mode is used.
* Without `--release`, compiles in-process (modules/prelude → lex/parse/sema →
  lower/encode/decode/verify bytecode v10) and runs in the dev VM.
* `--release` runs the default native C backend pipeline (`cc` via explicit
  argv) into a temp directory, executes it, and forwards its exit status;
  package mode uses the content-addressed executable cache and single-file
  mode uses the content-addressed object cache unless `--no-cache`. For a
  host-C-compiler-free build use `lore build --backend=native` (x86-64 or
  ARM64 Linux, direct machine code + system `ld`); `lore run --release --backend=native`
  builds/executes through the same direct backend (`--backend` requires
  `--release`, and accepts `c`/`llvm`/`native`).
* `--locked`, `--offline`, `--features <csv>`, `--no-cache` configure package
  resolution (§15).
* Tokens after the first `--` become the program arguments visible through
  `arg_count`/`arg_at` (the program's own `argv[0]` is not counted). Any other
  unknown option before `--` is exit 2; extra operands are exit 2.
* Compile diagnostics go to stderr (or versioned JSON diagnostics to stdout
  with `--json`), exit 1, no program execution. `lore run` (VM or `--release`)
  requires `main`; a mainless module reports `E0315` unless it is checked as a
  library for `check`/`build`/`lint`/LSP (§06.5). Runtime traps print the trap
  report to stderr, flush stdout, exit 101. Normal exit code is `main`'s
  returned `i32 & 0xFF`.
* `-v` writes stage timings to stderr (`lex`, `parse`, `sema`, `ir`, `lower`,
  `opt`, `verify`, `emit`, `cc`, `link`); with `--json -v`, timings JSON goes to
  stderr so stdout stays clean. Native `build`/`run --release` `-v` also prints
  deterministic `optimizer: total ...` and per-function `optimizer: fn=...`
  lines with inlined/folded/identity-elided/removed/copy/scalar/SSA
  (`const_propagated`, `dead_stores`) counters and per-check-class
  `overflow`/`div`/`bounds` `_elided` and `_retained` counts.
  With `--json -v`, native builds emit one deterministic optimizer-statistics
  JSON object (`{"schema_version":1,"optimizer":{"totals":{...},
  "functions":[...]}}`) to stderr before the timings JSON object.
* `--json` captures program stdout/stderr into one deterministic result
  envelope on stdout: `{"schema_version":1,"diagnostics":[],"exit_code":N,
  "ok":bool,"trapped":bool,"stdout":"...","stderr":"..."}` (compile errors use
  the standard diagnostics JSON object). Without `--json`, program output is
  raw. Program arguments after `--` are passed to `arg_count`/`arg_at` for
  both VM and native runs.

## `lore build`

Compiles an `.lore` file or package to a native executable through the default
deterministic C11 backend (`cc`, or `$CC`, invoked with explicit argv, no
shell), the opt-in direct verified-bytecode→LLVM IR backend (`--backend=llvm`),
or the direct machine-code backend (`--backend=native`, x86-64 or ARM64 Linux;
in-process ELF64 emission linked with system `ld` and no C compiler); package
builds with `--lto` compile dependency/root modules as separate LTO units (C
or direct LLVM IR) and link them together.

For any semantically valid mainless module (including modules with only
private declarations or no declarations at all; `lore check` accepts the same
set), `lore build` emits a relocatable library object instead of an executable:
default builds with all three backends keep every defined function in the
object and omit the `main` wrapper/symbol, no linker runs, and
`--emit=c|ir|header|proof|proof-lean|cfg|llvm|obj|asm` produce their normal
artifacts without `main` (proof certificates carry `"main_index":4294967295`).
Mainless library builds do not use the executable/object cache. `lore run`
still requires `main` (`E0315`).

Options:

| Option | Meaning |
|---|---|
| `-o <path>` | Output executable path (or relocatable library object path for a mainless library module). Default: `build/debug/<stem>` for `-O0`, otherwise `build/release/<stem>` (`<stem>` is the entry file's basename without `.lore`; pass `-o` for a fixed name). |
| `--emit=c` | Print generated C11 with `#line` directives to stdout; no `cc` invocation; cannot combine with `-o`/`--json`. |
| `--emit=ir` | Print deterministic IR disassembly (version 9 with `@line:col`) to stdout; no `cc`; cannot combine with `-o`/`--json`. `--emit <mode>` is accepted. |
| `--emit=header` | Print the deterministic generated C header declaring exported `extern "C"` functions and `@repr(c)` structs (with layout `_Static_assert`s) to stdout; no `cc`; cannot combine with `-o`/`--json`. |
| `--emit=proof` | Print a deterministic one-line JSON proof-carrying IR certificate (`"format":"lore-proof-certificate"`, `"schema_version":1`) for the verified optimized module to stdout: compiler version, IR version and encoded-module SHA-256, optimization settings (`opt_level`, `check_elision`), `"verified":true`, summary counts, and per-function per-elided-site entries (`name`, `index`, `pc`, emitted `opcode`, `checked_opcode`, `proof` class `overflow`/`div`/`bounds`, `elision` mechanism, `operand`, and `line`/`col` or `null`) in module function/instruction order. `-O0` or `--no-check-elision` yields an empty `functions` array with zero summary counts. No `cc`, toolchain, or temporary executable is required; cannot combine with `-o`/`--json`. `--emit <mode>` is accepted. |
| `--emit=proof-lean` | Print a deterministic, placeholder-free Lean 4 module (`Lore.Generated.ProofCert`) recording the verified check-elision certificate and decidable summary theorems proved by `rfl`. No `cc`, toolchain, or cache is used; cannot combine with `-o`/`--json`. `--emit proof-lean` is accepted. |
| `--check-proof <path>` | Independently verify a JSON proof certificate against the compiled, verified, and optimized module (`bc_verify` + `bc_analyze_checks` + exact canonical match). No `cc` invocation or cache write occurs; cannot combine with `--emit`, `-o`, `--lto`, or `--pgo-*`. `--check-proof=<path>` is accepted. |
| `--emit=cfg` | Print the deterministic textual CFG/SSA view (`cfg version 1 ir_version 10 ...` plus per-function blocks, dominance/reverse-postorder, predecessors/successors, natural loops, SSA entry/phi/def/use/version metadata, and the constant/copy facts) for the verified module to stdout. Every defined function's CFG/SSA is structurally verified against bytecode before printing. No `cc`, toolchain, cache, or temporary executable is used; cannot combine with `-o`/`--json`. `--emit <mode>` is accepted. |
| `--emit=llvm` | Print deterministic textual LLVM IR lowered directly from the verified optimized bytecode by the in-process C emitter (`src/codegen/llvm.c`) to stdout; emits runtime ABI declarations/calls, traps/contracts, exceptions, globals, drop, slices/pointers, concurrency, builtins, extern/export symbols, DWARF line metadata, and `--trap-frames` source locations. It never invokes `$CC`, `clang`, or `$LLVM_CC`, creates no build/output/cache files, and cannot combine with `-o`/`--json`. `--emit llvm` is accepted. |
| `--target=x86_64-linux\|aarch64-linux` | Machine-code target; the default is the host. Any host can emit either target with `--emit=obj` or `--emit=asm`. Linking for another target is an exit-1 error (`cross-target native linking is not supported; use --emit=obj or --emit=asm`): link the object with that target's toolchain and an Lore `librt.a` built for it. Unknown targets are usage errors (exit 2). |
| `--emit=obj` | Print the deterministic ELF64 relocatable object for `--target` (direct native backend, no C compiler/assembler/linker) to stdout; cannot combine with `-o`/`--json`. `--emit obj` is accepted. |
| `--emit=asm` | Print a deterministic textual native machine-code listing (`.text` hex bytes, `.symbols`, `.relocations`; in-process, no external tool) to stdout; cannot combine with `-o`/`--json`. `--emit asm` is accepted. |
| `-O0` … `-O3` | Optimization level (default `-O2`). `-O0` disables front-end passes; `-O1`/`-O2` run the verified cheap optimizer and map to `cc -O1/-O2`; `-O3` maps to `cc -O3`. |
| `--release` | Synonym for the release pipeline (level at least `-O2`). |
| `--trap-frames` | Emit native trap-frame tracking (`rt_frame_enter`/`rt_frame_leave`/`rt_set_loc`) in optimized builds and disable small-function inlining so exact call frames are preserved. Frames are enabled by default at `-O0`; optimized native builds default to fast trap reports with only the exact first line, while the VM and reference interpreter always keep frames. |
| `--no-check-elision` | Disable proof-backed identity/overflow/division/bounds check elision (folding/DCE/inlining remain active at `-O>0`). |
| `--backend=c` | Select the default deterministic C emitter with host `cc`/`$CC` (the default; also `--backend c`). |
| `--backend=llvm` | Opt-in LLVM backend tier: lower the verified optimized bytecode directly to textual LLVM IR in-process (same emitter as `--emit=llvm`), then compile/link that IR with `clang` (or `$LLVM_CC`, including `llc`/LTO toolchain support); never the default; unknown backend names are usage errors (exit 2), a missing LLVM compiler is exit 1. `$CC` is not invoked; supports `--lto`; rejects PGO flags. Also `--backend llvm`. |
| `--backend=native` | Direct verified-bytecode machine-code backend for x86-64 and ARM64 Linux: emits deterministic ELF64 and links `librt.a` with system `ld`/CRT/libc discovery; never invokes `cc`/`gcc`/`clang`/LLVM (works with `CC=/bin/false` and without a C compiler on `PATH`). Covers all accepted bytecode ops, runtime ABI, traps/contracts/frames, globals/drop, slices/pointers, floats, concurrency, builtins, and `extern`/export symbols; `-O*`/`--trap-frames` behave like the C path. Requires prebuilt `librt.a`; unsupported hosts (non-x86-64 Linux) and missing linker/runtime report exit-1 diagnostics. Rejects `--lto`/`--pgo-*` (exit 2). Also `--backend native`. |
| `--lto` | Opt-in LTO: append host `-flto` to compile and link (`--backend=c` and `--backend=llvm`). Package builds compile dependency/root modules as separate deterministic per-module compilation units (C or direct LLVM IR) and link all units with full LTO bitcode/objects, preserving multi-module symbols, globals, spawn trampolines, deterministic binaries, and cache keys. Off by default; cannot combine with any `--emit` mode or `--backend=native` (exit 2). Optional-tier artifacts omit DWARF (`-g0`) and use `-frandom-seed`/relative prefix maps for reproducible output across fresh/cached builds. |
| `--pgo-generate <dir>` | Opt-in C-backend PGO instrumentation: compile+link with `-fprofile-generate=<abs-dir>` (and a temporary-dir profile prefix path). `<dir>` must exist; running the binary writes `<dir>/gen.gcda`. `=` form accepted; cannot combine with `--pgo-use`, any `--emit`, or `--backend=llvm`/`--backend=native` (exit 2). Off by default; omits DWARF for reproducible artifacts. |
| `--pgo-use <dir>` | Opt-in C-backend profile-guided optimization: requires an existing `<dir>/gen.gcda` (from `--pgo-generate`); compile adds `-fprofile-use=<abs-dir>`, profile prefix path, and `-fprofile-correction`. `=` form accepted; same conflicts/exit-2 diagnostics as `--pgo-generate`; deterministic across fresh/cached builds. |
| `--link <input>` | Append a C object/static library path to the host link (repeatable, up to 16; used by FFI tests). |
| `--json` | Emit the versioned JSON diagnostics object on stdout on compile failure, or the empty diagnostics object on success. Cannot combine with `--emit`. Optimizer statistics with `-v` remain on stderr. |
| `-v` | Stable-order stage timings to stderr; `--json -v` emits timings JSON on stderr after the optimizer-statistics JSON object (native builds). `-v` also prints deterministic optimizer total/per-function lines with `_elided` and `_retained` overflow/division/bounds check counts. |
| `--locked`, `--offline`, `--features a,b`, `-j N` | Package resolution controls. `-j` schedules independent dependency package artifacts (default 1) and the C units of a large program (default: the number of processors, at most 16) in parallel; keys/outputs remain deterministic across `-j` values. |
| `--no-cache` | Bypass reads and writes of the package executable cache (`spec/packages.md` §15.4) and the single-file native object cache (below); the build still compiles and links normally. |

### C units of large programs

Default C builds emit only functions reachable from entry points, exports, and
initializers, dropping inlined originals and unused standard-library helpers.
A large program (from about 2000 bytecode instructions after optimization, or
80000 at `-O0`) is divided into C units of neighbouring live functions, with
functions larger than the unit target isolated and at most 64 units. Units are
compiled largest-first, several at a time (up to `-j`, default the number of
processors, at most 16). The division depends only on the program, so binaries
are identical for every `-j`. Small functions used by another unit are copied
into it, so the C compiler can still inline them. Unit objects are cached one
by one, for packages too, and an edit recompiles only units whose C text
changed. `--emit=c` always prints one unit, and `--pgo-*` builds always compile
one.

### Single-file native object cache

For non-package builds (a `.lore` input with no `lore.toml`) without `--emit`
or `--no-cache`, `lore build` and `lore run --release` use a content-addressed
object cache so repeat builds with unchanged inputs skip C code generation and
host `cc` compilation, then perform a fresh link and atomic install:

* **Location and layout:** `<cwd>/build/<config>/cache/<key>.o` (verified
  object file) and `<key>.meta` (`schema=1`, `key`, `sha256`, `size`);
  `<config>` is `debug` for `-O0` builds unless `--release` is also set, and
  `release` otherwise. `LORE_CACHE` overrides the cache directory for both
  single-file and package builds.
* **Key:** SHA-256 of a domain-separated record containing the normalized
  encoded optimized module (`bc_encode`, including instruction line/column
  spans), the source path used in `#line`/trap frames, optimization level,
  check-elision and trap-frames flags, backend name, LTO flag, PGO
  generate/use paths and `--pgo-use` profile (`gen.gcda`) SHA-256, config,
  compiler version/IR version/runtime ABI/target, the compiler executable's
  content identity (ELF GNU build-id, falling back to a SHA-256 of the
  executable), the selected compiler (`$CC` or `$LLVM_CC`/`clang`) identity
  plus `--version` output for the C/LLVM tiers (or the fixed
  `lore-native-backend-v1` identity for `--backend=native`, which never
  invokes `$CC`), all compile flags (including sanitizer
  configuration, optional `-flto`/profile flags, and the normalized
  temporary-directory prefix mappings to `lore-build`), the absolute runtime
  include directory, and the SHA-256 of `rt.h`. Output paths and `--link`
  inputs are not part of the key because linking is always performed fresh.
* **Validation and fallback:** reads use `O_NOFOLLOW`; metadata must name the
  requested key and match the object's SHA-256 and size. Corrupted, truncated,
  mismatched, symlinked, missing, or unreadable entries are deleted when
  possible and treated as misses; cache directory creation/write failures are
  non-fatal and the build falls back to fresh compilation. Writes use a unique
  temporary file in the cache directory plus `rename` (atomic), so concurrent
  builds sharing a cache observe only complete entries.
* **Output and debug semantics:** cache hits link the verified cached object
  with current runtime/link inputs to the normal `-o`/default output path via a
  temporary sibling and atomic `rename`, preserving overwrite and executable
  permission behavior. `-ffile-prefix-map` removes temporary compile paths from
  debug info, and the source path is part of the key, so cached objects keep
  valid `.lore` line mappings and trap frames. Cached and `--no-cache` builds
  produce identical binaries for identical inputs.
* **Emit modes:** `--emit=c|ir|header|proof|cfg|llvm|obj|asm` never read or
  write the cache and create no build artifacts; none invokes a C compiler
  (`c`/`ir`/`header`/`proof`/`cfg` need no toolchain, `llvm` renders the
  direct in-process LLVM IR with no clang/toolchain, and `obj`/`asm` are
  produced in-process by the native emitter with no external tool). Mainless
  library builds bypass the cache as well and support the same emit modes.

On success `lore build` prints nothing (unless `--emit`/`--json`) and exits 0.
Host `cc`/link failure prints compiler diagnostics then
`lore: error: C compiler failed`, exit 1, with no partial output installed.
Direct native builds report `lore: error: native backend: ...`, missing
linker (`lore: error: cannot execute native linker (ld)`), missing toolchain
(`lore: error: cannot locate native linker toolchain (ld, crt objects, libc)`),
or missing runtime (`lore: error: native backend requires prebuilt librt.a`)
diagnostics and exit 1 without installing partial output.

## `lore check`

Parses and typechecks (including module loading, prelude, generics, arrays,
`for`, contracts `E0333`, `extern` FFI and `spawn` Send rules, `main` check;
any semantically valid mainless module (including all-private or empty
modules; `pub`/`@test` are not required) is accepted as a library, `lore build`
emits a library object for it, and `lore run` still reports `E0315`) without
lowering, executing, or invoking `cc`. Success: exit 0, stdout/stderr
empty (except `--json` empty diagnostics object on stdout, `-v` timings on
stderr). Failure: exit 1, one diagnostic; never traps. `lore check` stops
after semantics.

## `lore verify`

Discharges contract proof obligations per
[`spec/contracts.md`](../../spec/contracts.md) §13. Options: `--list` (human
obligation table + waivers + summary), `--json` (schema version 1 report on
stdout; JSON diagnostics on compile errors), `--emit-lean` (deterministic Lean 4
module `Lore.Generated.VerifyObligations` with decidable count theorems proved
by `rfl`; cannot combine with `--json`), `--no-cache` (bypass/do not
create `build/verify/cache`), `--timeout <ms>` (positive integer, default
2000), `--solver <path>` (external SMT-LIB2 solver via explicit argv
`[path, "-smt2", "-in"]`; `builtin` or default uses the internal
linear/bool solver), `--allow-runtime` (unknown obligations become `runtime`
and do not fail; failed obligations/unjustified waivers still fail), `-v`.
Writes `build/verify/obligations.json` and `build/verify/waivers.json` relative
to cwd; obligation IDs are `V<module>.<func>.<kind>.<n>` with content hashes.
Exit 0 ok, 1 failed/unknown/unjustified waiver, 2 usage/IO/report errors.
Proof-cache entries are keyed by obligation hash + solver identity + compiler
version + axioms version + schema; corrupted/mismatched entries are re-solved
and symlinks in cache/report paths are refused (`O_NOFOLLOW`).

## `lore fmt`

Canonical formatter (`spec/style.md`), 4-space indentation, LF line endings,
default width 100 (`--line-width=N`), comment-preserving, idempotent,
parse-only. `--check` never writes and prints a unified diff for changed files
(exit 1 on drift); `--stdin` reads stdin (without `--check`, writes formatted
source to stdout; with `--check --json`, emits JSON and exits 1 on change);
`--json` emits
`{"schema_version":1,"files":[{"path":...,"changed":bool,"ok":bool,
"line_width":N}],"changed":bool,"ok":bool}`
on success/check (`line_width` is the effective per-file width; `--stdin`
uses path `"<stdin>"`). Parse/lex errors write nothing and exit 1; with
`--json` they emit the diagnostics JSON object. Unreadable files and
formatter-config errors exit 2.

### Formatter configuration (`lore.fmt.toml`)

A versioned, strict line-oriented config file (64 KiB/1023-byte line bounds,
no tables/arrays, no NUL) with required `schema = 1` and optional
`line_width` (integer `1..2147483647`, default 100):

```toml
# lore.fmt.toml
schema = 1
line_width = 100
```

Only `schema` and `line_width` are accepted; the canonical style itself is
not configurable. For each formatted file (or the current directory for
`--stdin`) the nearest ancestor `lore.fmt.toml` is used. `--config <path>` /
`--config=<path>` or `$LORE_FMT_CONFIG` selects an explicit file;
`--no-config` disables config-file loading. Precedence is defaults (100) <
config `line_width` < `$LORE_FMT_LINE_WIDTH` < `--line-width=N`. Unknown keys
(with a nearest-key suggestion), duplicate keys, wrong types, unsupported
schemas, malformed/oversized files, missing explicit paths, and symlinked or
non-regular config files print `lore: error: <message>` to stderr and exit 2
without reading or modifying sources (all inputs are preflighted). LSP
`textDocument/formatting` resolves the same config from the document path and
returns no edits if it is invalid.

## `lore lint`

Runs typed-AST lint rules on one or more files (imports/prelude resolved; no
`main` required for library files). Rules: `W0101` unused local, `W0102`
unreachable statement, `W0103` ignored `Option`/`Result`, `W0104` redundant
cast, `W0105` shadowing, `W0106` empty block, `W0199` invalid suppression.
Human output is `path:line:col: warning[W####]: message` plus source/caret
(severity `error[W####]` under `--deny`). `--allow W####` suppresses a code;
`--deny W####` reports it as error severity; unknown codes/options are exit 2;
`--fix` applies structured fixes atomically for files with fixable findings
and exits 0. `--json` emits
`{"schema_version":1,"diagnostics":[{"severity":"warning"|"error","code":
"W####","message":...,"spans":[{"file":...,"start":N,"end":N,"line":N,
"col":N,"endLine":N,"endCol":N}],"notes":[],"help":"see
docs/reference/errors.md#W####","fix":{...}?}],"count":N,"ok":bool}`
(sorted/deduplicated; `W0200` marks deprecated items and carries a structured
fix). Any unsuppressed finding exits 1.

## `lore fix`

`lore fix [files...] [--rule <name>] [--check] [--json] [--write]` applies
deterministic structured-fix rules shared with `lore lint --fix`. Rules:
`deprecated-item` (`W0200`), `redundant-cast` (`W0104`), and
`unreachable-statement` (`W0102`); `--rule`/`--rule=` may be repeated, and
unknown rules/options exit 2. All files are preflighted (load + typecheck)
before any write; parse/type errors emit the standard diagnostic (human stderr
or diagnostics JSON) and exit 1 without modifying any file. `--check` is a
non-mutating dry run (exit 1 when changes would be applied, 0 when clean);
`--write` is the explicit default form and conflicts with `--check` (exit 2).
Fixes apply sorted by `(fix_start, fix_end, code)`, skip overlapping later
fixes, write atomically via temp+rename, and are idempotent. Human output
prints `fixed <path> (<N> replacement(s))` or `would fix <path> (<N>
replacement(s))`. `--json` emits deterministic
`{"schema_version":1,"files":[{"path":"...","changed":bool,"ok":bool,
"fixes":N}],"changed":bool,"ok":bool,"diagnostics":[]}`. See
[`spec/compatibility.md`](../../spec/compatibility.md) §20.3.

## `lore audit`

`lore audit [paths...] [--json] [--waivers <path>]` scans `.lore` files or
directories recursively (deterministic sort; default path `.`) and reports
every `unchecked "annotation"` boundary site. It validates annotations
(non-empty, no decoded NUL, no non-printable control bytes) and `waiver: <id>`
references against `spec/unchecked-waivers.toml` (or `--waivers <path>`): the
registry requires schema 1 and each waiver needs a unique non-empty `id`,
non-empty `path`, and non-empty `reason`; the waiver entry must exist and its
`path` must equal the site file path (after normalizing a leading `./`) or
resolve to the same `realpath`.
Text output lines are
`<path>:<line>:<col>: unchecked [<kind>] "<annotation>"` followed by
`unchecked report: sites=N annotated=A waived=W invalid=I ok=bool`.
`--json` prints one deterministic object
`{"schema_version":1,"sites":[{"path":...,"line":N,"col":N,"kind":"annotation"|"waiver"|"missing-waiver"|"invalid","annotation":...,"waiver":<id>|null,"ok":bool}],"count":N,"annotated":A,"waived":W,"invalid":I,"ok":bool}`.
Exit 0 when all sites are annotated/approved, 1 when any site is invalid or
missing an approved waiver, 2 for usage/read/registry errors. `--help` prints
the usage line and exits 0.

## `lore doc`

`lore doc [check|build] [--check] [--build] [--json]` validates stdlib
`//` doc comments and checks/generates `docs/reference/stdlib/*.md`
(deterministic markdown; `::` maps to directories). Required tags: module doc
`@module <id>` + summary; declarations summary + `@example` with a fenced
`lore` block; `@param` for each parameter; `@returns` for non-void functions;
optional `@panics`/`@cost`. Default action is `check`; stale/missing generated
files or missing tags exit 1 with `path:line:col: doc error: ...` on stderr.
`--json` emits `{"schema_version":1,"ok":bool,"modules":N,"errors":N,
"files":[...]}` on stdout.

## `lore test`

`lore test [paths...] [-run <regex>] [--docs] [--native] [--json]` runs
self-describing `.lore` tests. Default discovery: recursive `.lore` files under
`tests/conformance`, `tests/stdlib`, `examples` (deterministic sort); explicit
file/directory paths restrict discovery. A file found in a directory is a test
if a line starts with one of the directives below or its name ends in
`_test.lore`; other files are modules or programs and are left out. Directives: `// test:`, `// expect:`,
`// expect-exit: N`, `// expect-error: E####`,
`// expect-error-span: L:C-C`, `// expect-stderr:`, `// expect-lint: W####`,
`// no_run`, `// native-only`. One space after `expect:` is a separator, the
rest of the line is output. A test file is compiled where it is, so it can
import the modules beside it, and runs in an empty temporary directory with a per-test timeout (`LORE_TEST_TIMEOUT_MS`, default 20000 ms). `--docs`
instead extracts fenced `lore` blocks from `docs/**/*.md` and `README.md`;
fragments without `main(` become skipped `no_run` unless they contain
expectations; adjacent `Expected output:` `text` blocks are converted to
`// expect:` lines. `--native` builds/runs with native backend and compares
too. Human output: `PASS/FAIL/SKIP <path>` and `N passed, M failed, K skipped`.
`--json` emits `{"schema_version":1,"tests":[{"name":...,"status":"pass"|
"fail"|"skip","reason":...}],"passed":N,"failed":M,"skipped":K,"ok":bool}`.
Exit 0 all pass/skip, 1 any failure, 2 usage/regex error. Files with `@test`
functions and no `main` run every test function in declaration order via a
generated entry; tests under a package's `tests/` directory may import package
modules by name (searched beside the test, at the package root, and in
`src/`).

## `lore lsp`

`lore lsp [--stdio]` runs a JSON-RPC 2.0 language server over stdio with
`Content-Length` framing. Supports initialize/shutdown/exit,
`textDocument/didOpen`/`didChange` (full or range)/`didSave`/`didClose`
(in-memory buffers), `publishDiagnostics` (parity with `lore check --json`
using UTF-16 positions, 0-based lines), hover, definition/declaration,
completion, documentSymbol/workspace symbol, formatting (shared formatter),
and codeAction (structured lint fixes). Malformed JSON replies `-32700`,
unknown methods `-32601`, missing/invalid params `-32602`; logs go only to
`$LORE_LSP_LOG`; stdout carries protocol frames only. `shutdown` + `exit` exits
0 (EOF without shutdown exits 1).

## `lore bench`

`lore bench [--check] [--strict] [--compile] [--json] [--iterations N] [--out <path>]`
runs `tools/bench/run_bench.py` with the invoking `lore` binary. Builds each
`benchmarks/<name>/bench.lore` at `-O2`, compiles C (`cc -O2`) and Rust
(`rustc -O`) baselines on runtime-opaque inputs, verifies expected stdout, and
times interleaved rounds (medians plus per-run standard deviations).
`--check` enforces transitional
regression ceilings from `spec/budgets.toml` and reports any remaining strict
target gaps; `--strict` enforces the production runtime targets (within 10% of
C and 15% of Rust with no absolute floor). `--compile` measures hello,
stdlib, 40-module package (cold/cache-hit/one-file edit), generic-heavy
compile budgets, and a 10-dependency package DAG cold build at `-j1`/`-j4`
from `spec/budgets.toml` (stdlib check/build, native binary size, native
startup). The runtime corpus covers arith, fib, struct, threads, vec, strings,
generics, hash, JSON-like parsing, deterministic drop/RAII, and generic Map
lookup/checksum. Writes `benchmarks/results/summary.json` and `summary.md`
(use `--out` to avoid overwriting reference results during local runs);
`--json` prints the JSON summary to stdout instead of the human table. Exit 0
pass/report, 1 failure/budget breach, 2 usage/missing tools.

## Package commands

`add`, `remove`, `update`, `tree`, `fetch`, `vendor`, `audit` operate on `lore.toml` in
the current directory and path/git/registry dependencies (see
[`spec/packages.md`](../../spec/packages.md)):

* `lore add <name> --path <dir> | --git <url> [--rev r] | --registry <url> [--version v] [--features a,b] [--json]` validates the
  target manifest, appends `[dependencies]` entry, regenerates `lore.lock`.
* `lore remove <name> [--json]` removes the dependency and regenerates lock.
* `lore update [--json] [--offline] [--locked]` regenerates `lore.lock`.
* `lore fetch [--json] [--offline] [--locked]` verifies path dependencies and
  writes/validates lock.
* `lore vendor [--json] [--check] [--offline]` copies dependency trees into
  `vendor/` (refusing symlinks), writes `vendor/checksums.txt` and lock; with
  `--check` verifies vendor tree hashes.
* `lore audit [--json] [--offline]` verifies the lockfile against resolution
  and checks vendor checksums/symlinks; success JSON is
  `{"schema_version":1,"ok":true,"checked":N,"lock":true,"vendor":bool}`.
* `lore tree [--json] [--offline]` prints the sorted dependency tree or JSON.

Errors are `E0345` (manifest) or `E0346` (resolution/lock/vendor/fetch/
checksum/signature/archive/feature/compiler constraint/artifact), exit 1 on
stderr (or versioned JSON
`{"schema_version":1,"ok":false,"errors":[{"code":...,"message":...}]}` on
stdout with `--json`). Success JSON includes `schema_version: 1` and `ok:
true`. Remote sources are fetched only through argv-only `git`/`curl` with
`https://` or local `file://` URLs, checksum/optional Ed25519 signature
verification, bounded hardened archives, and no package build scripts.

## Usage errors and exit codes

CLI usage/environment errors exit **2**, print `lore: error: <message>` and a
usage line to stderr (or a subcommand usage), and leave stdout empty. This
includes missing/unknown command or option, missing option arguments,
unexpected operands, non-`.lore` input, unreadable inputs, invalid formatter
config (unknown/duplicate keys, wrong types, bad schema, malformed/oversized
or symlinked file, missing explicit `--config`, conflicting `--config`/
`--no-config`), invalid color mode, invalid `--max-errors`, invalid lint codes,
bad regex, and `--json` with `--emit`.

| Code | Meaning |
|---|---|
| `0` | success (`check`/`build`/`verify`/tools with no findings/diffs/test failures, `version`/`--help`, `run` with `main & 0xFF == 0`) |
| `1` | compile/lint/doc/fmt-check/test failure, verify failed/unknown/unjustified waiver, audit invalid/missing-waiver site, native `cc`/link failure, package manifest/resolution error |
| `2` | CLI usage/environment error |
| `101` | runtime trap `R0000`–`R0014` |
| `0..255` | normal `lore run` completion (`main`'s `i32 & 0xFF`); distinguishable from errors by absence of diagnostic/trap stderr |

## Streams, diagnostics, and environment

* Diagnostics, trap reports, human lint findings, usage errors, and `-v`
  timings go to stderr. Program output, `--emit=ir|c|header|proof|cfg|obj|asm`, `version`/`--help`,
  successful JSON results/diagnostics, package/tool JSON, and `--json`
  outputs go to stdout.
* Human compile diagnostic format: `<path>:<line>:<col>: error[E####]:
  <message>` plus source and caret lines (1-based byte columns; source lines
  longer than 512 bytes are truncated with `...`). Trap first line is
  `runtime error[R####]: <message>`. Native builds at `-O0` and native builds
  with `--trap-frames` also emit deterministic source-located frames
  (`  at file:line:col in func`, innermost first, max 32); optimized native
  builds without `--trap-frames` omit frame lines for speed. VM and reference
  execution always emit frames.
* `--json` compile diagnostics use schema version 1:
  `{"schema_version":1,"diagnostics":[{"severity":"error","code":"E####",
  "message":"...","spans":[{"file":...,"start":N,"end":N,"line":L,"col":C,
  "endLine":EL,"endCol":EC}],"notes":[],"help":"see
  docs/reference/errors.md#E####"}]}` with deterministic field order and at
  most one diagnostic. CLI usage errors do not emit JSON.
* Internal errors print `lore: internal error[E0000]: <detail>` plus context
  (`compiler`, `input`, `command`) and exit 1.
* Environment: `CC`, `LORE_RUNTIME_DIR`, `LORE_RT_LIB`, `TMPDIR`,
  `LORE_STDLIB` (override stdlib root), `LORE_DOCS_DIR`, `LORE_LSP_LOG` /
  `LORE_LSP_LOG`, `LORE_TEST_TIMEOUT_MS`, `LORE_CACHE` (override the build
  cache directory for package executable entries and single-file objects),
  `LORE_REGISTRY_KEY` (override manifest `registry_key`), `LORE_LSP_LOG`,
  `LORE_FMT_CONFIG` (explicit formatter config path), `LORE_FMT_LINE_WIDTH`
  (formatter width override), `PYTHON`, `NO_COLOR`.

## See also

- [Normative specification: overview](../../spec/00-overview.md)
- [Tooling contracts](../../spec/tooling.md)
- [Packages](../../spec/packages.md)
- [Formatting style](../../spec/style.md)
- [Error reference](errors.md)
- [Language reference](language.md)

## M5 compatibility, JSON, and self-hosting notes

* `E0347` reports removed/changed prior-version syntax (reserved keywords used
  as identifiers) with a migration hint; `W0200` reports deprecated items.
* All `--json` outputs are deterministic and versioned (`schema_version: 1`);
  unknown commands/options suggest near matches; check modes never mutate;
  `lore fix` preflights and writes atomically. `make gate` is the single
  definition-of-done command.
* Formatter configuration (`lore.fmt.toml`, schema 1) and refreshed editor
  packages are additive: defaults remain canonical width 100 with no config
  required, and `lore fmt --json` adds per-file `line_width`.
* Self-hosting tools are separate binaries under
  `build/<config>/stage{1,2}/langc` (`langc <entry.lore> [stdlib-root]` emits
  C11 to stdout); see [`spec/bootstrap.md`](../../spec/bootstrap.md) and
  [`docs/internals/bootstrap.md`](../internals/bootstrap.md).
