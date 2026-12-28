# Changelog

All notable changes to the Lang compiler and standard library are recorded in
this file. The project follows semantic versioning once it leaves the
`0.0.1-scaffold` stage; until then, entries are grouped under the current
scaffold version and date.

## [0.0.1-scaffold] — 2026-12-29

### Added

- Initial compiler scaffold: lexer, parser, diagnostics (human + JSON), module
  loader/linker, and `lang check` with persistent incremental cache.
- Ownership/origin/linearity checker (`lang own`, E0301–E0306).
- Stack-machine IR, verifier, optimizer, C11 backend, and native VM
  (`lang run`, `lang build`) with traps R0001–R0003.
- Freestanding ELF64 x86-64 emitter for minimal hello-world binaries.
- Contract/refinement verifier with obligation reporting and waiver files.
- Tooling: formatter, linter (W0101), fixer, doc generator/checker, audit
  scanner, language server, and package manager (path dependencies only).
- In-language standard library modules and conformance fixtures.
- Deterministic scale corpus generator, benchmark harness, and definition-of-
  done gate (`scripts/gate.sh`).
- Query engine and content-addressed persistent store foundations.
- 35 reserved keywords; primitive type names moved to prelude type identifiers;
  contextual `needs` effect clause; `as` casts and `unchecked` blocks.
- CI workflow running the full gate and Python tooling suites.
- Tree-sitter grammar and editor integrations under `editors/tree-sitter-lang/`
  (highlights/locals/outline queries, Neovim/VSCode highlighting files) with a
  keyword-coverage validator wired into `make gate` and `make python-tests`.
- Parallel implementation batch: compound assignments (`+= -= *= /= %=`);
  `impl Trait for Type` keyword fix; VM `const`/global loading; struct
  constructor and builtin prelude type checking; single-file `lang check`
  import linking; formatter config/width/indent/import organization; audit
  policy config and raw-pointer heuristics; doc reference-tree generation and
  doc-tests; LSP incremental sync, lint warnings, and workspace indexing;
  deterministic release tooling (tarballs, SBOM, provenance, signing) and
  security policy; grammar/builtin/prelude budget validation in `spec-check`;
  VM-vs-native differential harness; deterministic frontend fuzz harness;
  nightly CI workflow; master checklist status file.
