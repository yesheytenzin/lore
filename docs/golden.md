# Deterministic golden snapshots

`tests/golden/` is the golden snapshot corpus and harness for compiler outputs
that must stay byte- or text-stable across runs, working directories, locales,
and checkout locations. It is enforced by `make golden-check`, `scripts/gate.sh`,
and CI.

## Commands

```sh
make golden-check
python3 tests/golden/run_golden.py --verify
python3 tests/golden/run_golden.py --update-goldens
python3 tests/golden/test_golden.py
```

- `--verify` (default) compares generated artifacts with
  `tests/golden/snapshots/`, prints readable unified diffs for text files and
  size/hash/first-differing-offset diagnostics for binary files, and exits
  nonzero on any mismatch, missing snapshot, wrong exit code, or unexpected
  output stream.
- `--update-goldens` rewrites changed or missing snapshots, prints the diff for
  review, and still fails if a compiler command fails or emits unexpected
  output. Review the emitted changes before committing.
- `--case ID` (repeatable) restricts a run to named cases. Unknown or duplicate
  case IDs and malformed manifests fail loudly.
- `--receipt PATH` selects the deterministic JSON receipt (default
  `build/golden-receipt.json`). Receipts contain sorted case/snapshot records,
  normalized content hashes, counts, and mode; they contain no timestamps,
  hostnames, or machine paths.

## Corpus layout

| Path | Contents |
| --- | --- |
| `tests/golden/cases.json` | Versioned case manifest (schema version 1): command, input fixture, expected exit code, capture stream, snapshot paths, target architecture |
| `tests/golden/fixtures/` | Source programs for diagnostics, IR, assembly, object, and ELF cases |
| `tests/golden/snapshots/diagnostics/` | Rendered diagnostics (`E0001`, `E0200`, `E0201`, `E0301`) and `lang check --json` output with codes/spans |
| `tests/golden/snapshots/ir/` | Typed IR text (`--emit=ir`, `-O0` and `-O2`) |
| `tests/golden/snapshots/ir_json/` | Typed IR JSON (`--emit=ir-json`) |
| `tests/golden/snapshots/asm/{x86_64,aarch64}/` | Direct backend assembly snapshots |
| `tests/golden/snapshots/obj/{x86_64,aarch64}/` | Exact relocatable object bytes plus deterministic ELF metadata (sections, program headers, symbols, size, SHA-256) |
| `tests/golden/snapshots/elf/x86_64/` | Exact linked ELF bytes plus deterministic ELF metadata |

The manifest uses explicit placeholders: `{source}` is the repository-relative
fixture path, `{source_abs}` is the absolute fixture path (used to exercise
path normalization), and `{output}` is a fresh temporary output path for
binary cases. Each case must declare its expected exit code; the runner fails
if the non-captured output stream is non-empty.

## Determinism and portability

- Text outputs are normalized by `normalize_text`: the checkout root, current
  working directory, temporary work directory, and ISO-like timestamps become
  `<ROOT>`, `<CWD>`, `<TMP>`, and `<TIMESTAMP>`. CRLF is normalized to LF.
- Every command runs with `LC_ALL=C`, `LANG=C`, `TZ=UTC`,
  `SOURCE_DATE_EPOCH=0`, `NO_COLOR=1`, and an isolated `LANG_STORE` directory
  per case, so a warm `.lang/store` cache cannot change `files_checked` /
  `files_cached` or leave hidden state in the source tree.
- Binary object/ELF cases use `{source}` (repository-relative) because debug
  metadata embeds the source path; snapshots are separated by target
  architecture (`x86_64`, `aarch64`). The emitted bytes are deterministic for
  the direct target emitters and are checked both as exact bytes and through
  parsed ELF metadata/hashes. Host binutils is not used.
- Self-tests (`tests/golden/test_golden.py`) cover repository verification,
  receipt determinism/no absolute paths/no hidden state, text and binary
  mismatch diffs, `--update-goldens` for changed and missing snapshots, and a
  relocated checkout (including spaces in its path) run from a different cwd.
  They fail loudly if `build/lang` is missing.

## Extending the corpus

1. Add a fixture under `tests/golden/fixtures/` and a case in
   `tests/golden/cases.json` with an explicit expected exit code and unique
   snapshot path.
2. Run `python3 tests/golden/run_golden.py --update-goldens --case <id>`.
3. Review the printed diff and commit the fixture, manifest entry, and
   snapshots together with any expected compiler change.

## Remaining scope

The current corpus is representative rather than exhaustive: diagnostics cover
four registered codes (syntax, type mismatch, arity, use-after-move) in text
and JSON forms; IR/asm cover two programs and optimization levels; object
snapshots cover x86-64 and AArch64; ELF bytes cover x86-64 only. New
diagnostics, optimizer/backend features, min-size/PIE/shared modes, and other
targets extend the same manifest and snapshot layout as they stabilize.
