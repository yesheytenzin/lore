# Parser Fuzzing and Regression Gates

Lore has deterministic, seeded fuzzing for the compiler frontend and the
parser/metadata surfaces around IR, codegen, linking, runtime and packaging.
The suite is split into a fast sanitizer smoke (`make parser-fuzz`), an
explicit deep soak (`make parser-fuzz-deep`), and the existing frontend
mutation/property harnesses (`tests/fuzz/run_fuzz.py`,
`tests/fuzz/run_properties.py`).

## Commands and wiring

```sh
make -s parser-fuzz        # fast deterministic ASan/UBSan parser smoke
make -s parser-fuzz-deep   # 100 mutated cases per target (SEED=1 by default)
python3 tests/fuzz/run_parser_fuzz.py --iterations 4 --seed 1 \
  --receipt build/parser-fuzz-smoke.json --failure-dir build/parser-fuzz-failures
python3 tests/fuzz/run_parser_fuzz.py --iterations 100 --seed 2 --targets json,ir-json
make -s regression-gate    # proof-coverage/safety baseline gate
```

- `scripts/gate.sh` runs the fast parser smoke (ASan/UBSan) in its fuzz step
  and runs `scripts/regression-gate.py` plus its self-tests after the CLI
  safety audit.
- `scripts/affected-tests.py` maps frontend, ownership, IR-profile, JSON, ELF,
  linker-script, DWARF/backtrace, package, fuzz, and regression-gate files to
  the targeted parser-fuzz/regression-gate commands.
- `.github/workflows/nightly.yml` runs the parser soak with seeds 1 and 2 in
  addition to the existing mutation/property soaks.
- Receipts are deterministic schema-version-1 JSON with no timestamps or
  temporary paths. Failure artifacts are written under `--failure-dir` as
  `<target>-<sha256>.bin`.

## Targets and APIs

`tests/fuzz/run_parser_fuzz.py` drives every target with the same bounded
input limit (mutations are capped at 32 KiB; harness reads reject >1 MiB) and
a per-case timeout (default 5 s, 10 s minimum for Lean). C targets are compiled
into `tests/fuzz/parser_fuzz_harness.c` and `tests/fuzz/bt_meta_harness.c`:

| Target | Entry point | Expected clean result |
| --- | --- | --- |
| `lexer` | `lang_lex_all` | accept or registered `E0001` rejection |
| `parser` | `lang_parse_source` | accept or registered `E0001`/`E0002` rejection |
| `frontend` | `lang_check_source` | accept or registered `E####` rejection |
| `ownership` | `lang_own_check_source` | accept or registered `E####` rejection |
| `ir-profile` | `lang_ir_profile_parse_file` | accept or `E0372` rejection |
| `json` | `json_parse` + `json_write_value` | accept or clean `-1` rejection |
| `link-elf` | `lang_link_objects` (relocatable) | accept or stable `LANG_LINK_ERR_*` name |
| `link-script` | `lang_link_objects` with `linker_script_path` | accept or stable link error name |
| `dwarf-eh` | `dwarf_eh_frame_hdr_build` | accept or clean malformed rejection |
| `dwarf-line` | `dwarf_line_collect_relocs` | accept or clean malformed rejection |
| `dwarf-path` | `dwarf_line_normalize_path` + `add_file` | accept or clean path rejection |
| `bt-meta` | runtime `LBT1` header/entry/CFI/symbolization reader | accept or clean malformed rejection |
| `pkg-manifest` | `lang_manifest_load` | accept or rejection (`E0345` for forbidden keys) |
| `pkg-lock` | `pkg_lock_lookup_git` + `pkg_lock_lookup_registry` | match or clean no-match rejection |
| `pkg-path` | `pkg_normalize_rel` + `pkg_normalize_member_pattern` | accept or clean path rejection |
| `stdlib-json` | bounded Lore `std::json` driver (parse/validate/serialize/stream) | driver exit 0 with bounded output |
| `stdlib-toml` | bounded Lore `std::toml` driver (validate/AST/serialize/query) | driver exit 0 with bounded output |
| `ir-json` | pinned Lean `proofs/lean/IrJsonCli.lean` decoder/validator | accept or explicit Lean rejection message |
| `cli` | `build/lang` argument vectors with isolated store keys | exit 0/1/2, no signal, timeout, output cap or `E0000` |

The runner checks that every `E####`/`R####`/`W####` returned by a harness is
registered in `spec/diagnostics.md` and that malformed frontend/profile
rejections actually carry a registered diagnostic. APIs with no diagnostic
channel (for example `json_parse`) must fail cleanly instead of crashing.

## Corpus, mutation, and properties

`tests/fuzz/corpus_parser/<target>/` is the tracked seed and minimized
regression corpus. `tests/fuzz/corpus_parser_expect.json` records the
expected `accept`/`reject`/`ok` result for every case; the runner fails if a
tracked file is missing an expectation or an expectation has no file.

Mutation uses a per-target RNG derived from `(seed, target)` with byte flips,
slices, deletions, insertions (ASCII and arbitrary bytes), duplication,
truncation, NUL insertion, and splices from other corpus seeds. CLI vectors in
`corpus_parser/cli/args.json` use token-level mutations. The mutation
sequence is deterministic for a fixed `(seed, iterations, target)` pair.

Deterministic property generators also run in the same receipt:

- generated valid JSON is accepted by the C JSON parser and (for
  `stdlib-json`) the bounded stdlib driver; appending garbage is rejected;
- generated valid IR profiles are accepted and a version bump is rejected;
- generated valid package manifests are accepted;
- CLI fuzz vectors are replayed and must produce identical exit/status pairs.

## Sanitizers and fail-loud tools

By default the harness build requires an ASan/UBSan compiler:

- explicit `--cc` or `CC` is probed and fails loudly if it cannot build and
  run an ASan/UBSan binary;
- without an explicit compiler, candidates (`clang`, `gcc`, `cc`, then common
  `/usr/bin` paths) are probed in order and the first working sanitizer
  compiler is used; if none works, the runner exits 2 listing every probe
  failure instead of silently running unsanitized;
- `--no-sanitize` is an explicit opt-out, recorded as `sanitized: false` in
  the receipt;
- Lean resolves through `--lean`, `LANG_LEAN`, or the pinned toolchain from
  `scripts/proof_audit.py --print-lean`; missing/mismatched Lean fails loudly
  for the `ir-json` target rather than skipping it.

Each harness process runs with `ASAN_OPTIONS=detect_leaks=1:abort_on_error=1`
and `UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1`, including leak
detection on parser error paths. The corpus run found and fixed a leak in the
IR profile parser's error path (`src/ir/profile.c`).

## Proof-coverage and safety regression gate

`scripts/regression-gate.py` compares `build/proof-audit.json` and
`build/safety-audit.json` with `spec/regression-baseline.json` (derived from
`proofs/lean/proof-manifest.json` and `spec/safety-inventory.json`). It fails
closed on:

- non-ok proof/safety artifacts, forbidden proof tokens, unexecuted kernel
  axiom audit, disallowed/mismatched axioms, or a stale proof-source digest;
- fewer proof modules/theorems than the baseline;
- removed coverage entries, weakened coverage status, removed coverage
  modules/theorems/artifacts, or changed coverage limits;
- any non-zero `unchecked`, `extern`, `raw_ptr`, `inline_asm`, `ffi`, or
  waiver count in the stdlib safety audit;
- weakened safety audit policy (`require_justifications` false,
  `allow_unproved_unchecked` true, or a reduced waiver budget);
- removed API coverage or removed/changed inventory entries compared with the
  baseline.

`python3 scripts/regression-gate.py --write-baseline spec/regression-baseline.json`
regenerates the baseline only as an explicit reviewed change when proofs or
safety inventory legitimately improve. `tests/tools/test_regression_gate.py`
covers positive and negative cases; `make regression-gate` runs the auditor,
generates a fresh safety audit, verifies the baseline, and runs those tests.

## Limits

- This is deterministic seeded mutation/property testing, not coverage-guided
  libFuzzer/AFL and not a proof of parser correctness or absence of all
  malformed-input bugs.
- Budgets are bounded: smoke runs 4 mutated cases per target, deep runs 100,
  corpus/regression cases always run in full; inputs and outputs are bounded
  and time-outs fail the run. Exhaustive depth/size frontiers remain outside
  the smoke budget.
- The stdlib JSON/TOML drivers are compiled Lore programs executed as native
  processes; the C compiler/VM sanitizer does not instrument generated native
  code. The C parsers, package/linker/ELF/DWARF harnesses and runtime metadata
  reader are sanitizer-instrumented.
- The runtime backtrace metadata harness parses LBT1 header/table/CFI data
  with the declared table size checked against the supplied buffer and bounds
  symbol string reads with a buffer sentinel; the emitted metadata and real
  stack unwinding are covered by the native backtrace/DWARF test suites, not
  by arbitrary-stack fault injection here.
- The Lean IR-JSON target exercises the structural decoder/validator
  (`IrJson.lean`); the deeper typed bridges in `Validate*.lean` remain covered
  by `tests/lean/test_lean_validator.py` rather than the mutation soak.
