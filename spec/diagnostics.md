# Diagnostics Registry (skeleton)

Stable diagnostic codes. Every code MUST be exercised by at least one test
declared in `spec/features.toml` carrying a matching `// expect-error: E####`,
`// expect-trap: R####`, or `// expect-lint: W####` directive.
Source-triggerable compiler diagnostics use fixtures under `tests/conformance/`;
internal-only (`E0000`) and package-manifest tool diagnostics (`E0345`) are
exercised by unit tests under `tests/unit/` (which carry the same directive
comment), since neither is reachable from a single `.lore` source file. Message
wording is normative and tested by goldsmith/golden fixtures.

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
| `E0340` | `import_cycle` | Cyclic module/import graph (self-import or cycle). |
| `E0341` | `missing_module` | Imported module or package dependency not found. |
| `E0345` | `forbidden_package_key` | Package manifest (`lang.toml`) has forbidden `build`/`scripts`/`hooks` keys or tables. Tool diagnostic emitted by `lang pkg` commands with exit `1` and an `E0345:` prefix; exercised by `tests/unit/test_pkg.c`. |
| `E0370` | `effect_undeclared` | Call to a function whose `needs` clause requires an effect not present in the caller's `needs`/`provide` clauses. |
| `E0371` | `module_privacy` | Cross-module reference to a module-private declaration/type/import, or a public interface/field exposing a module-private type. |

(Reserved for later phases: refinement, FFI, module layout conflicts.)

## Runtime traps (`R####`)

| Code | Name | Meaning |
|---|---|---|
| `R0001` | `bounds_error` | Index out of bounds of array/slice. |
| `R0002` | `overflow` | Checked arithmetic overflow/underflow and out-of-range integer/float-to-int casts. |
| `R0003` | `divide_by_zero` | Division or remainder by zero. |
| `R0004` | `contract_violation` | Runtime contract check failed (`requires`/`ensures`/`invariant`/`decreases`, including `unchecked requires`). |
| `R0005` | `null_pointer` | Null `ptr[T]` dereference or null pointer arithmetic. |

(Reserved for later phases: unwrap error, invalid cast, allocation failure,
unreachable, concurrency boundary.)

## Lint warnings (`W####`)

| Code | Name | Meaning |
|---|---|---|
| `W0101` | `unused_value` | Expression result ignored where `void` not expected. |

(Suppression: `W0199`. Deprecation warning: `W0200`.)
