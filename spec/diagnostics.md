# Diagnostics Registry

Stable diagnostic codes. Every code MUST be exercised by at least one test
declared in `spec/features.toml` and `spec/rule-matrix.toml` carrying a
matching `// expect-error: E####`, `// expect-trap: R####`, or
`// expect-lint: W####` directive. Source-triggerable compiler diagnostics use
fixtures under `tests/conformance/` or `tests/ownership/`; internal-only
(`E0000`) and tool/package/verify/profile/doc diagnostics (`E0345`, `E0346`,
`E0350`–`E0354`, `E0372`) are exercised by unit/CLI tests under `tests/unit/`
or `tests/cli/` (which carry the same directive comment), since they are not
reachable from a single `.lore` source file. Message wording is normative and
tested by goldsmith/golden fixtures.

Exit codes: `0` success, `1` compile/verify/build failure or trap (`101` for
runtime traps), `2` usage error.

## Compile errors (`E####`)

| Code | Name | Meaning |
|---|---|---|
| `E0000` | `internal_error` | Compiler invariant violation (bug); includes phase context. Internal-only (not source-triggerable); exercised by `tests/unit/test_ir.c` (verifier/optimizer rejection of corrupted IR). |
| `E0001` | `syntax_error` | Generic syntax error at a source span. |
| `E0002` | `unexpected_token` | Token not valid in this grammar position. |
| `E0100` | `undefined_name` | Name not found in scope or imports. |
| `E0200` | `type_mismatch` | Operand/return/initializer type mismatch. |
| `E0201` | `arity_mismatch` | Wrong number of arguments/parameters. |
| `E0207` | `unsafe_pointer_operation` | Raw pointer dereference, address-taking into `ptr[T]`, or pointer arithmetic outside `unchecked`. |
| `E0301` | `use_after_move` | Use of a value after it was moved (including possibly-moved paths). |
| `E0302` | `borrow_conflict` | Mutation or conflicting borrow while a view/loan is live; mutation through read view. |
| `E0303` | `linear_unconsumed` | Linear value not consumed on some exit path (normal, return, break, continue, overwrite). |
| `E0304` | `linear_double_consume` | Linear value consumed more than once (including loop/conditional paths). |
| `E0305` | `view_escape` | View escapes its origin's scope (returned/stored view of a local or temporary). |
| `E0306` | `uninitialized_value` | Use of a possibly-uninitialized value. |
| `E0307` | `linear_escape` | Linear guard value copied, moved/discarded, reassigned, or escaped outside its local guard operations. |
| `E0340` | `import_cycle` | Cyclic module/import graph (self-import or cycle). |
| `E0341` | `missing_module` | Imported module or package dependency not found. |
| `E0346` | `waiver_registry_error` | Invalid, duplicate, blanket/wildcard, unknown/stale, or unbound waiver/obligation/inventory entry in `lang audit`/`lang verify` (JSON diagnostics carry `E0346`; audit also reports policy-violation rules). Exercised by `tests/unit/test_docaudit.c` and `tests/unit/test_verify.c`. |
| `E0345` | `forbidden_package_key` | Package manifest (`lang.toml`) has forbidden `build`/`scripts`/`hooks` keys or tables. Tool diagnostic emitted by `lang pkg` commands with exit `1` and an `E0345:` prefix; exercised by `tests/unit/test_pkg.c`. |
| `E0350` | `report_artifact_missing` | `lang report` source artifact is missing or unreadable (exit `2`, or `E0350` diagnostic in `--json` error output). Tool diagnostic exercised by `tests/cli/test_reports.py`. |
| `E0351` | `report_artifact_malformed` | `lang report` source artifact is malformed, has an unsupported schema version/kind, or is missing required fields (exit `2`, or `E0351` diagnostic in `--json` error output). Tool diagnostic exercised by `tests/cli/test_reports.py`. |
| `E0352` | `doc_reference_invalid` | `lang doc --check <docs-tree>` freshness failure: stale Markdown link, unindexed docs page, unknown diagnostic code, IR opcode, CLI flag, lang command, or Make target/script reference. Tool diagnostic exercised by `tests/unit/test_docaudit.c` and `tests/cli/test_cli_snapshots.py`. |
| `E0354` | `doc_anchor_invalid` | `lang doc --check <docs-tree>` Markdown `#heading` fragment does not match any GitHub-style heading anchor (with duplicate `-N` suffixes and percent-decoded fragment) in the same document or linked Markdown file. Tool diagnostic exercised by `tests/unit/test_docaudit.c`. |
| `E0353` | `verify_formula_error` | Malformed or unsupported contract/refinement predicate formula in `lang verify`: unparsable refinement predicate, unsupported expression form (for example a call/index/field/cast/string), or a predicate containing constant division/modulo by zero, constant overflow, or out-of-range constant shift. The matching obligation is emitted as `unproved` with `solver=formula-rejected` and never proved; JSON reports carry the `E0353` diagnostic and exit `1`. Exercised by `tests/unit/test_verify.c`. |
| `E0370` | `effect_undeclared` | Call to a function or service operation whose `needs` clause requires an effect not present in the caller's `needs`/`provide` clauses. |
| `E0371` | `module_privacy` | Cross-module reference to a module-private declaration/type/import, or a public interface/field exposing a module-private type. |
| `E0372` | `profile_error` | Invalid, malformed, unsupported-version, duplicate, unknown-directive/function/block/edge/call, non-CFG-edge, or unreadable deterministic IR execution profile passed to `lang build --ir-profile`/the optimizer profile API, invalid profile output/instrumentation inputs, or profile merge malformed/duplicate/counter-overflow/unreadable inputs passed to `lang profile merge`/the merge API. Exercised by `tests/unit/test_ir.c`, `tests/backend/test_optimizer_backends.py`, and `tests/cli/test_build_cli.py`. |
| `E0373` | `effect_provider` | Service provider error: duplicate/conflicting provider binding in a `provide` clause, missing provider binding for a service operation call, provider target that is not a service, or a provider declaration that omits/extra-defines/mismatches a service operation or declares generic/effectful provider operations. Exercised by `tests/conformance/err_effect_*.lore` and `tests/unit/test_frontend.c`. |

(Reserved for later phases: refinement, FFI, module layout conflicts.)

Reserved identifiers (not registered diagnostic codes): `E0343` (bounded collection size, planned), `W0199` (lint suppression directive name).

## Runtime traps (`R####`)

| Code | Name | Meaning |
|---|---|---|
| `R0001` | `bounds_error` | Index out of bounds of array/slice. |
| `R0002` | `overflow` | Checked arithmetic overflow/underflow and out-of-range integer/float-to-int casts. |
| `R0003` | `divide_by_zero` | Division or remainder by zero. |
| `R0004` | `contract_violation` | Runtime contract check failed (`requires`/`ensures`/`invariant`/`decreases`, including `unchecked requires`). |
| `R0005` | `null_pointer` | Null `ptr[T]` dereference or null pointer arithmetic. |
| `R0006` | `concurrency_error` | Negative delay for delayed spawn or timer arm, task/timer handle allocation failure, or linear guard acquisition/access/unlock failure (including write through a read guard) in the shared runtime guard wrappers. |
| `R0007` | `dangling_view` | Invalid view handle, view whose owning frame/binding is dead, or view into a freed `Box`. |
| `R0008` | `read_only_view` | Write or mutable reborrow through a read-only view. |

(Reserved for later phases: unwrap error, invalid cast, allocation failure,
unreachable.)

## Lint warnings (`W####`)

| Code | Name | Meaning |
|---|---|---|
| `W0101` | `unused_value` | Expression result ignored where `void` not expected. |
| `W0102` | `unused_local` | Local binding (local declaration, loop variable, or pattern binding) never referenced; `_`-prefixed names are exempt. |
| `W0103` | `unused_parameter` | Function or test parameter never referenced in the body/contracts; `_`-prefixed names are exempt. |
| `W0104` | `unreachable_code` | Statement following a guaranteed-terminating statement in the same block. |
| `W0105` | `unused_import` | Unused explicit `as` alias or wildcard import declaration; plain module imports and `pub` re-exports are exempt. |
| `W0106` | `redundant_cast` | Explicit cast (`as T`) whose semantically resolved operand type and target type are identical; carries a suffix-removal structured fix. |
| `W0107` | `self_assignment` | Expression statement of the form `x = x;` assigning a binding to itself; carries a whole-statement removal structured fix (`lang fix --rule self-assignment` or `lint`). |
| `W0200` | `deprecated` | Reference to a declaration annotated `@deprecated` (or `@deprecated(NAME)`). |

(Suppression: `W0199` directives naming one or more `W####` codes, `*`, or
`all`; a directive on line L suppresses matching warnings on lines L and L+1.
`@deprecated` is a declaration attribute defined in `06-declarations.md`
§06.16.)
