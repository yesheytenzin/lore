# Lang scaffold build + gates.
#
#   make                 build build/lang and all unit-test binaries
#   make unit            run all C unit tests
#   make spec-check      validate spec/grammar/features/diagnostics/budgets
#   make fast-check      run only tests affected by changed files (cached/parallel)
#   make strict-check    enforce strict-engineering static policy
#   make agent-check     enforce AI-agent JSON/determinism/exit-code contracts
#   make agent-eval      measured AI-agent ergonomics receipt (latency/proof/mistakes)
#   make golden-check    verify deterministic diagnostics/IR/asm/obj/ELF goldens
#   make bootstrap-check build/verify Lore-written bootstrap frontend self-parse fixpoint
#   make proof-audit     deterministic Lean proof lint, manifest/kernel axiom audit, graph, coverage
#   make lean-proofs     check Lean proof audit, ABI proofs and typed-IR JSON decoding
#   make lean-diff       fast verified Lean x64 backend CLI/script + curated direct differential tests
#   make lean-diff-full  nightly full-corpus direct-vs-Lean differential + supported-corpus direct differential
#   make conformance     run tests/conformance/*.lore via `lang check/run/lint`
#   make python-tests    Python self-tests (spec tree-sitter, stdlib, LSP,
#                        benchmarks, release)
#   make release-test    release tooling self-test + Python release tests
#   make build-tests     native build integration tests
#   make cli-tests       build/CLI flag, overwrite, emit -o, exec and stdout tests
#   make elf-test        freestanding ELF backend test (hello <= 4 KiB)
#   make bench-smoke     generated-corpus determinism + timed receipt smoke
#   make compile-bench   compile-speed parity harness (Lore vs pinned C/Go/Rust)
#   make runtime-bench   runtime/memory/binary-size parity harness (Lore vs pinned C/Rust/Go/Zig)
#   make lexer-bench     lexer SIMD/scalar parity + tokens/sec + compile-timing receipt
#   make perf-gate       deterministic backend/opt no-regression gate vs stored baselines
#   make parser-fuzz     deterministic ASan/UBSan parser fuzz smoke (fast)
#   make parser-fuzz-deep deep seeded parser fuzz soak (explicit, heavier)
#   make regression-gate proof-coverage/safety regression gate vs baseline
#   make gate            definition-of-done gate (runs everything via gate.sh)
#   make clean           remove build/ and scratch outputs
#   make help            list targets and descriptions

CC ?= cc
PYTHON ?= python3
# Lean is resolved only inside proof targets so normal builds never invoke it.
LEAN_EXPORT = export PATH="$$(dirname "$$($(PYTHON) scripts/proof_audit.py --print-lean 2>/dev/null)"):$$PATH";
WITH_VM ?= 0
CFLAGS ?= -std=c11
CPPFLAGS += -Isrc -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE=1 \
	-DLANG_VERSION='"$(shell cat VERSION)"'
ifeq ($(WITH_VM),1)
CPPFLAGS += -DLANG_ENABLE_VM=1
endif
THREAD_FLAGS := -pthread
PKG_CRYPTO_LIBS := -lcrypto -lz
PROJECT_CFLAGS := -Wall -Wextra -Wpedantic -Wshadow -Wconversion \
	-Wcast-qual -Wstrict-prototypes -Wmissing-prototypes -Wvla \
	-Wformat=2 -fno-common -Werror=implicit-function-declaration -Werror

OBJDIR := build
BIN := $(OBJDIR)/lang
objs = $(patsubst %.c,$(OBJDIR)/obj/%.o,$(1))

QUERY_SRCS := $(wildcard src/query/*.c)
FRONTEND_SRCS := $(wildcard src/frontend/*.c)
STORE_SRCS := $(wildcard src/store/*.c)
BACKEND_SRCS := $(wildcard src/backend/*.c)
DRIVER_SRCS := $(wildcard src/driver/*.c)
ifeq ($(WITH_VM),1)
VM_SRCS := $(wildcard src/vm/*.c)
else
VM_SRCS :=
endif
IR_SRCS := $(wildcard src/ir/*.c) $(wildcard src/codegen/*.c) \
	$(wildcard src/build/*.c)
BACKEND_SUPPORT_SRCS := $(wildcard src/backend/*.c)
VERIFY_SRCS := $(wildcard src/verify/*.c)
TOOL_SRCS := src/tools/fmt.c src/tools/lint.c src/tools/fix.c \
	src/tools/doc.c src/tools/waiver.c src/tools/audit.c
LSP_SRCS := $(wildcard src/lsp/*.c)
PKG_SRCS := $(wildcard src/pkg/*.c)
CHECK_SRCS := $(wildcard src/check/*.c)
LIB_SRCS := $(QUERY_SRCS) $(FRONTEND_SRCS) $(STORE_SRCS) $(BACKEND_SRCS) \
	$(DRIVER_SRCS) $(VM_SRCS) $(IR_SRCS) $(VERIFY_SRCS) $(TOOL_SRCS) \
	$(LSP_SRCS) $(PKG_SRCS) $(CHECK_SRCS)
ALL_SRCS := src/main.c $(LIB_SRCS)

UNIT_BIN := $(OBJDIR)/query_tests
FRONTEND_BIN := $(OBJDIR)/frontend_tests
STORE_BIN := $(OBJDIR)/store_tests
DRIVER_BIN := $(OBJDIR)/driver_tests
VM_BIN := $(OBJDIR)/vm_tests
IR_BIN := $(OBJDIR)/ir_tests
VERIFY_BIN := $(OBJDIR)/verify_tests
TOOLS_BIN := $(OBJDIR)/tools_tests
PKG_BIN := $(OBJDIR)/pkg_tests
WS_PKG_BIN := $(OBJDIR)/pkg_workspace_tests
CHECK_BIN := $(OBJDIR)/check_tests
DOCAUDIT_BIN := $(OBJDIR)/docaudit_tests

ALL_BINS := $(UNIT_BIN) $(FRONTEND_BIN) $(STORE_BIN) $(DRIVER_BIN) \
	$(IR_BIN) $(VERIFY_BIN) $(TOOLS_BIN) $(PKG_BIN) $(DOCAUDIT_BIN)
ifeq ($(WITH_VM),1)
ALL_BINS += $(VM_BIN)
endif
ifeq ($(strip $(CHECK_SRCS)),)
else
ALL_BINS += $(CHECK_BIN)
endif

DEPS := $(call objs,$(ALL_SRCS) tests/unit/test_query.c \
	tests/unit/test_frontend.c tests/unit/test_store.c \
	tests/unit/test_driver.c tests/unit/test_vm.c tests/unit/test_ir.c \
	tests/unit/test_verify.c tests/unit/test_tools.c tests/unit/test_pkg.c \
	tests/pkg/unit/test_pkg_workspace.c tests/unit/test_check.c tests/unit/test_docaudit.c)
DEPS := $(DEPS:.o=.d)

COMPILE = $(CC) $(CPPFLAGS) $(CFLAGS) $(PROJECT_CFLAGS) $(THREAD_FLAGS) -MMD -MP -c
LINK = $(CC) $(CFLAGS) $(THREAD_FLAGS) $(LDFLAGS)

.PHONY: all unit vm-tests spec-check strict-check agent-check agent-eval golden-check proof-audit lean-proofs lean-diff lean-diff-full conformance \
	python-tests release-test release-attestation-check build-tests cli-tests pkg-tests elf-test riscv64-test gate bench-smoke \
	runtime-bench compile-bench compile-scale lexer-bench bootstrap-check perf-gate parser-fuzz parser-fuzz-deep regression-gate stdlib-cache clean help

all: $(BIN) $(ALL_BINS) ## build lang and all unit-test binaries

# Configuration stamp so switching WITH_VM=0/1 rebuilds all objects with the
# matching feature macros instead of reusing stale objects.
VM_CONFIG_STAMP := $(OBJDIR)/.config-with-vm-$(WITH_VM)
$(VM_CONFIG_STAMP):
	@mkdir -p "$(OBJDIR)"
	@rm -f "$(OBJDIR)"/.config-with-vm-*
	@touch "$@"

$(OBJDIR)/obj/%.o: %.c VERSION $(VM_CONFIG_STAMP)
	@mkdir -p "$(dir $@)"
	$(COMPILE) "$<" -o "$@"

$(BIN): $(call objs,$(ALL_SRCS))
	@mkdir -p "$(dir $@)"
	$(LINK) -o "$@" $^ $(PKG_CRYPTO_LIBS)

$(UNIT_BIN): $(call objs,tests/unit/test_query.c $(QUERY_SRCS) $(STORE_SRCS) $(FRONTEND_SRCS))
	@mkdir -p "$(dir $@)"
	$(LINK) -o "$@" $^

$(FRONTEND_BIN): $(call objs,tests/unit/test_frontend.c $(FRONTEND_SRCS) $(QUERY_SRCS) $(STORE_SRCS))
	@mkdir -p "$(dir $@)"
	$(LINK) -o "$@" $^

$(STORE_BIN): $(call objs,tests/unit/test_store.c $(STORE_SRCS))
	@mkdir -p "$(dir $@)"
	$(LINK) -o "$@" $^

$(DRIVER_BIN): $(call objs,tests/unit/test_driver.c $(DRIVER_SRCS) $(CHECK_SRCS) $(FRONTEND_SRCS) $(STORE_SRCS) $(QUERY_SRCS) $(PKG_SRCS))
	@mkdir -p "$(dir $@)"
	$(LINK) -o "$@" $^ $(PKG_CRYPTO_LIBS)

$(VM_BIN): $(call objs,tests/unit/test_vm.c $(VM_SRCS) $(FRONTEND_SRCS) $(QUERY_SRCS) $(STORE_SRCS))
	@mkdir -p "$(dir $@)"
	$(LINK) -o "$@" $^

$(IR_BIN): $(call objs,tests/unit/test_ir.c $(IR_SRCS) $(BACKEND_SUPPORT_SRCS) $(FRONTEND_SRCS) $(QUERY_SRCS) $(STORE_SRCS))
	@mkdir -p "$(dir $@)"
	$(LINK) -o "$@" $^

$(VERIFY_BIN): $(call objs,tests/unit/test_verify.c $(VERIFY_SRCS) src/tools/waiver.c $(FRONTEND_SRCS) $(QUERY_SRCS) $(STORE_SRCS))
	@mkdir -p "$(dir $@)"
	$(LINK) -o "$@" $^

$(TOOLS_BIN): $(call objs,tests/unit/test_tools.c $(LIB_SRCS))
	@mkdir -p "$(dir $@)"
	$(LINK) -o "$@" $^ $(PKG_CRYPTO_LIBS)

$(PKG_BIN): $(call objs,tests/unit/test_pkg.c $(PKG_SRCS) src/store/sha256.c)
	@mkdir -p "$(dir $@)"
	$(LINK) -o "$@" $^ $(PKG_CRYPTO_LIBS)

$(WS_PKG_BIN): $(call objs,tests/pkg/unit/test_pkg_workspace.c $(PKG_SRCS) src/store/sha256.c)
	@mkdir -p "$(dir $@)"
	$(LINK) -o "$@" $^ $(PKG_CRYPTO_LIBS)

$(CHECK_BIN): $(call objs,tests/unit/test_check.c $(CHECK_SRCS) $(FRONTEND_SRCS) $(QUERY_SRCS) $(STORE_SRCS))
	@mkdir -p "$(dir $@)"
	$(LINK) -o "$@" $^

$(DOCAUDIT_BIN): $(call objs,tests/unit/test_docaudit.c $(LIB_SRCS))
	@mkdir -p "$(dir $@)"
	$(LINK) -o "$@" $^ $(PKG_CRYPTO_LIBS)

unit: $(ALL_BINS) ## run all C unit tests
	"$(UNIT_BIN)"
	"$(FRONTEND_BIN)" tests/frontend
	"$(STORE_BIN)"
	"$(DRIVER_BIN)"
ifeq ($(WITH_VM),1)
	"$(VM_BIN)"
endif
	"$(IR_BIN)"
	"$(VERIFY_BIN)" tests/verify
	"$(TOOLS_BIN)" tests/tools
	"$(PKG_BIN)"
	"$(DOCAUDIT_BIN)" tests/tools/doc
ifeq ($(strip $(CHECK_SRCS)),)
else
	"$(CHECK_BIN)" tests/ownership
endif

vm-tests: ## opt-in legacy VM unit tests (build with WITH_VM=1 all)
	$(MAKE) WITH_VM=1 all
	"$(OBJDIR)/vm_tests"

stdlib-cache: $(BIN) ## build deterministic precompiled stdlib interface cache
	"$(BIN)" stdlib-cache build --out "$(OBJDIR)/cache/stdlib-headers.lph"

spec-check: $(BIN) ## validate spec/grammar/features/diagnostics/budgets
	"$(PYTHON)" scripts/spec-check.py --root .

strict-check: ## enforce strict-engineering static policy
	"$(PYTHON)" scripts/strict-check.py

fast-check: ## run only tests affected by changed files (cached/parallel)
	"$(PYTHON)" scripts/affected-tests.py $(if $(BASE),--base $(BASE),)

agent-check: $(BIN) ## enforce AI-agent JSON/determinism/exit-code contracts
	"$(PYTHON)" scripts/agent-check.py

agent-eval: $(BIN) ## measured AI-agent ergonomics receipt (latency/proof/mistakes)
	"$(PYTHON)" scripts/agent-eval.py --json "$(OBJDIR)/agent-eval.json"

golden-check: $(BIN) ## verify deterministic diagnostics/IR/asm/obj/ELF golden snapshots
	"$(PYTHON)" tests/golden/run_golden.py --verify --receipt "$(OBJDIR)/golden-receipt.json"
	"$(PYTHON)" tests/golden/test_golden.py

bootstrap-check: $(BIN) ## build/verify Lore-written bootstrap frontend self-parse fixpoint
	"$(PYTHON)" scripts/bootstrap.py --workdir "$(OBJDIR)/bootstrap"
	"$(PYTHON)" -m py_compile scripts/bootstrap.py tests/bootstrap/test_bootstrap.py
	"$(PYTHON)" tests/bootstrap/test_bootstrap.py

proof-audit: ## deterministic Lean proof lint, manifest, kernel axiom audit, graph and coverage report
	"$(PYTHON)" scripts/proof_audit.py --report "$(OBJDIR)/proof-audit.json" \
		--cache-report "$(OBJDIR)/proof-cache-receipt.json"
	"$(PYTHON)" tests/lean/test_proof_audit.py

lean-proofs: $(BIN) proof-audit ## check Lean proof audit, proofs, semantics/safety, IR decoder, interpreter and emitters
	$(LEAN_EXPORT) bash tests/lean/test_semantics_safety.sh
	$(LEAN_EXPORT) bash tests/lean/test_semantics_extended.sh
	$(LEAN_EXPORT) bash tests/lean/test_contract_semantics.sh
	$(LEAN_EXPORT) bash tests/lean/test_memory_semantics.sh
	$(LEAN_EXPORT) bash tests/lean/test_ownership_cleanup.sh
	$(LEAN_EXPORT) bash tests/lean/test_compiler_chain.sh
	$(LEAN_EXPORT) bash tests/lean/test_aggregate_semantics.sh
	$(LEAN_EXPORT) bash tests/lean/test_concurrency_semantics.sh
	$(LEAN_EXPORT) bash tests/lean/test_runtime_abi.sh
	$(LEAN_EXPORT) bash tests/lean/test_runtime_abi_lifecycle.sh
	$(LEAN_EXPORT) bash tests/lean/test_optimizer_semantics.sh
	$(LEAN_EXPORT) bash tests/lean/test_ssa_and_validation.sh
	$(LEAN_EXPORT) bash tests/lean/test_elf_link_proofs.sh
	$(LEAN_EXPORT) bash tests/lean/test_elf_refinement.sh
	$(LEAN_EXPORT) bash tests/lean/test_a64_decode.sh
	$(LEAN_EXPORT) bash tests/lean/test_riscv_decode.sh
	$(LEAN_EXPORT) bash tests/lean/test_x64_decode.sh
	$(LEAN_EXPORT) cd proofs/lean && lean Abi.lean && lean Backend.lean && lean X64Encode.lean && \
		lean A64Encode.lean && lean -o RiscvEncode.olean RiscvEncode.lean && \
		LEAN_PATH=. lean -o RiscvDecode.olean RiscvDecode.lean && \
		LEAN_PATH=. lean RiscvElf.lean && lean -o IrJson.olean IrJson.lean && \
		lean -o Safety.olean Safety.lean && LEAN_PATH=. lean Interp.lean && \
		LEAN_PATH=. lean Validate.lean && LEAN_PATH=. lean X64Emit.lean && \
		LEAN_PATH=. lean -o ElfX64Core.olean ElfX64Core.lean && \
		LEAN_PATH=. lean ElfX64.lean && LEAN_PATH=. lean A64Emit.lean && \
		LEAN_PATH=. lean ElfA64.lean && LEAN_PATH=. lean IrJsonCli.lean
	$(LEAN_EXPORT) for source in tests/conformance/string_patterns.lore \
		tests/conformance/patterns_struct_float.lore \
		tests/conformance/contract_runtime_ok.lore; do \
		"$(BIN)" build --emit=ir-json "$$source" -o "$(OBJDIR)/lean-ir.json" || exit; \
		(cd proofs/lean && LEAN_PATH=. lean --run IrJsonCli.lean < ../../$(OBJDIR)/lean-ir.json) || exit; \
	done
	$(LEAN_EXPORT) "$(PYTHON)" tests/lean/test_lean_interp.py
	$(LEAN_EXPORT) "$(PYTHON)" tests/lean/test_lean_x64.py
	$(LEAN_EXPORT) "$(PYTHON)" tests/lean/test_lean_elf.py
	$(LEAN_EXPORT) "$(PYTHON)" tests/lean/test_lean_real_backend.py
	$(LEAN_EXPORT) "$(PYTHON)" tests/lean/test_lean_riscv_elf.py
	$(LEAN_EXPORT) "$(PYTHON)" tests/lean/test_lean_a64.py
	$(LEAN_EXPORT) "$(PYTHON)" tests/lean/test_lean_a64_elf.py
	$(LEAN_EXPORT) "$(PYTHON)" tests/lean/test_lean_validator.py

lean-diff: $(BIN) ## fast Lean x86-64 backend CLI/script and curated differential tests
	"$(PYTHON)" -m py_compile scripts/lean-x64-backend.py \
		tests/lean/test_lean_backend_cli.py tests/lean/test_lean_differential.py
	"$(PYTHON)" tests/lean/test_lean_backend_cli.py
	"$(PYTHON)" tests/lean/test_lean_differential.py
	"$(PYTHON)" tests/differential/run_diff.py --pair direct-lean-x64 --corpus lean-x64

lean-diff-full: $(BIN) ## nightly full-corpus Lean x86-64 differential receipts
	"$(PYTHON)" tests/differential/run_diff.py --pair direct-lean-x64 --corpus full \
		--allow-unsupported --min-passed 69 --json > "$(OBJDIR)/lean-x64-full-direct-diff.json"
	"$(PYTHON)" tests/differential/run_diff.py --pair direct-lean-x64 --corpus lean-x64 \
		--json > "$(OBJDIR)/lean-x64-direct-diff.json"
	"$(PYTHON)" -c 'import json; full = json.load(open("$(OBJDIR)/lean-x64-full-direct-diff.json")); direct = json.load(open("$(OBJDIR)/lean-x64-direct-diff.json")); assert full["schema_version"] == 1 and full["pair"] == "direct-lean-x64", full; assert full["failed"] == 0 and full["passed"] >= 69, full; assert direct["schema_version"] == 1 and direct["pair"] == "direct-lean-x64", direct; assert direct["failed"] == 0 and direct["skipped"] == 0, direct; assert direct["unsupported"] == 0 and direct["passed"] >= 41, direct'

conformance: $(BIN) ## run conformance fixtures via lang check/run/lint
	"$(PYTHON)" scripts/run_conformance.py --bin "$(BIN)" tests/conformance

python-tests: $(BIN) ## run Python self-tests (spec, stdlib, LSP, benchmarks, release)
	"$(PYTHON)" -m py_compile scripts/spec-check.py scripts/proof_audit.py scripts/lean-x64-backend.py \
		tests/lean/test_proof_audit.py tests/lean/test_lean_backend_cli.py \
		tests/lean/test_lean_differential.py scripts/run_conformance.py \
		scripts/strict-check.py scripts/agent-check.py scripts/agent-eval.py \
		scripts/report.py scripts/check-tree-sitter.py scripts/release.py \
		scripts/bootstrap.py tests/bootstrap/test_bootstrap.py \
		tests/build/test_build_cache.py \
		tests/build/test_stdlib_cache.py \
		benchmarks/scale/gen.py benchmarks/scale/scale_gate.py \
		benchmarks/scale/test_scale_gate.py benchmarks/harness/bbench.py benchmarks/harness/hostmeta.py \
		benchmarks/harness/bench_gate.py benchmarks/harness/test_bench_gate.py \
		benchmarks/compile/compile_bench.py benchmarks/compile/scale_corpus.py \
		benchmarks/compile/test_compile_bench.py \
		benchmarks/runtime/runtime_bench.py benchmarks/runtime/test_runtime_bench.py \
		scripts/perf-gate.py benchmarks/perf-gate/test_perf_gate.py \
		tests/stdlib/test_stdlib.py tests/lsp/test_lsp.py \
		tests/release/test_release.py tests/editors/test_tree_sitter.py \
		tests/cli/test_build_cli.py tests/cli/test_reports.py \
		tests/cli/test_cli_snapshots.py \
		tests/compat/test_compat.py \
		tests/backend/test_ffi_c.py tests/backend/test_tuples.py \
		tests/backend/test_fn_values.py \
		tests/backend/test_closures_methods.py \
		tests/backend/test_option_combinators.py \
		tests/backend/test_derive.py \
		tests/backend/test_layout_compact.py \
		tests/runtime/test_librt_arm64.py \
		tests/runtime/test_librt_riscv64.py \
		tests/runtime/test_runtime_opt.py \
		tests/runtime/bench_runtime_helpers.py \
		tests/backend/test_runtime_strings.py \
		tests/runtime/test_concurrency.py tests/runtime/test_tsan.py \
		tests/fuzz/run_fuzz.py tests/fuzz/run_properties.py \
		tests/fuzz/run_parser_fuzz.py tests/fuzz/test_fuzz.py \
		scripts/regression-gate.py tests/tools/test_regression_gate.py \
		tests/tools/test_agent_eval.py \
		tests/tools/test_proof_separation.py \
		tests/golden/run_golden.py tests/golden/test_golden.py
	"$(PYTHON)" scripts/check-tree-sitter.py --root .
	"$(PYTHON)" tests/editors/test_tree_sitter.py
	"$(PYTHON)" benchmarks/harness/bbench.py self-test
	"$(PYTHON)" benchmarks/harness/test_bench_gate.py
	"$(PYTHON)" benchmarks/scale/test_scale_gate.py
	"$(PYTHON)" benchmarks/compile/test_compile_bench.py
	"$(PYTHON)" benchmarks/runtime/test_runtime_bench.py
	"$(PYTHON)" benchmarks/perf-gate/test_perf_gate.py
	"$(PYTHON)" tests/stdlib/test_stdlib.py
	"$(PYTHON)" tests/lsp/test_lsp.py
	"$(PYTHON)" tests/compat/test_compat.py
	"$(PYTHON)" tests/release/test_release.py
	"$(PYTHON)" tests/backend/test_ffi_c.py
	"$(PYTHON)" tests/backend/test_tuples.py
	"$(PYTHON)" tests/backend/test_fn_values.py
	"$(PYTHON)" tests/backend/test_closures_methods.py
	"$(PYTHON)" tests/backend/test_option_combinators.py
	"$(PYTHON)" tests/backend/test_derive.py
	"$(PYTHON)" tests/backend/test_layout_compact.py
	"$(PYTHON)" tests/runtime/test_concurrency.py
	"$(PYTHON)" tests/runtime/test_tsan.py
	"$(PYTHON)" tests/runtime/test_runtime_opt.py
	"$(PYTHON)" tests/backend/test_runtime_strings.py
	"$(PYTHON)" tests/fuzz/run_fuzz.py --iterations 40 --seed 1 \
		--receipt build/fuzz-mutation.json
	"$(PYTHON)" tests/fuzz/run_properties.py --iterations 8 --seed 1 \
		--receipt build/fuzz-properties.json
	"$(PYTHON)" tests/fuzz/test_fuzz.py
	"$(PYTHON)" tests/tools/test_regression_gate.py
	"$(PYTHON)" scripts/agent-eval.py --self-test
	"$(PYTHON)" tests/tools/test_agent_eval.py
	"$(PYTHON)" tests/tools/test_proof_separation.py
	"$(PYTHON)" tests/golden/test_golden.py

release-test: ## release tooling self-test + Python release tests
	"$(PYTHON)" -m py_compile scripts/release.py tests/release/test_release.py
	"$(PYTHON)" scripts/release.py self-test
	"$(PYTHON)" tests/release/test_release.py

release-attestation-check: ## validate formal-artifact attestation inputs (proof audit, target matrix, bench receipts)
	"$(PYTHON)" -m py_compile scripts/release.py tests/release/test_release.py
	"$(PYTHON)" scripts/release.py verify-inputs --root .

build-tests: $(BIN) ## native build integration tests
	tests/build/run_build_tests.sh
	"$(PYTHON)" tests/build/test_build_cache.py
	"$(PYTHON)" tests/build/test_stdlib_cache.py

cli-tests: $(BIN) ## build/CLI flag, report, overwrite, emit -o, exec and stdout tests
	"$(PYTHON)" tests/cli/test_build_cli.py
	"$(PYTHON)" tests/cli/test_reports.py
	"$(PYTHON)" tests/cli/test_cli_snapshots.py

pkg-tests: $(BIN) $(PKG_BIN) $(WS_PKG_BIN) ## package manager unit, workspace, registry, and CLI tests
	"$(PKG_BIN)"
	"$(WS_PKG_BIN)"
	"$(PYTHON)" tests/pkg/test_pkg_cli.py
	"$(PYTHON)" tests/pkg/test_pkg_registry_cli.py
	"$(PYTHON)" tests/pkg/cli/test_pkg_workspace_cli.py

elf-test: ## freestanding ELF backend test (hello <= 4 KiB)
	"$(PYTHON)" tests/backend/test_elf.py

riscv64-test: $(BIN) ## direct RV64 backend + RISC-V linker/runtime tests
	"$(PYTHON)" tests/backend/test_riscv64_direct.py
	"$(PYTHON)" tests/build/test_riscv64_link.py
	"$(PYTHON)" tests/runtime/test_librt_riscv64.py

bench-smoke: $(BIN) ## generated-corpus determinism + timed receipt smoke
	rm -rf "$(OBJDIR)/scale-smoke"
	"$(PYTHON)" benchmarks/scale/gen.py --loc 20000 --packages 4 --out "$(OBJDIR)/scale-smoke/a"
	"$(PYTHON)" benchmarks/scale/gen.py --loc 20000 --packages 4 --out "$(OBJDIR)/scale-smoke/b"
	"$(PYTHON)" benchmarks/scale/gen.py --check-same "$(OBJDIR)/scale-smoke/a" "$(OBJDIR)/scale-smoke/b"
	"$(PYTHON)" benchmarks/harness/bbench.py time --runs 3 --warmups 1 \
		--json "$(OBJDIR)/scale-smoke/receipt.json" -- "$(BIN)" version --json

compile-bench: $(BIN) ## compile-speed parity harness vs pinned C/Go/Rust (quick)
	"$(PYTHON)" benchmarks/compile/compile_bench.py --quick \
		--json "$(OBJDIR)/compile-bench.json" --workdir "$(OBJDIR)/compile-bench"

compile-scale: $(BIN) ## synthetic compile-scale harness (quick smoke shape)
	"$(PYTHON)" benchmarks/compile/compile_bench.py --scale --scale-quick \
		--json "$(OBJDIR)/compile-scale.json" --workdir "$(OBJDIR)/compile-scale"

runtime-bench: $(BIN) ## runtime/memory/size parity harness vs pinned C/Rust/Go/Zig (quick)
	"$(PYTHON)" benchmarks/runtime/runtime_bench.py --quick --seed 1 \
		--json "$(OBJDIR)/runtime-bench.json" --workdir "$(OBJDIR)/runtime-bench"

lexer-bench: $(BIN) ## lexer SIMD/scalar parity + tokens/sec + compile timing
	"$(PYTHON)" benchmarks/lexer_bench.py --repeat 8 --warmup 2 \
		--compile-runs 5 --json "$(OBJDIR)/lexer-bench.json" \
		--workdir "$(OBJDIR)/lexer-bench"

perf-gate: $(BIN) ## deterministic backend/opt no-regression gate vs stored baselines
	"$(PYTHON)" scripts/perf-gate.py --workdir "$(OBJDIR)/perf-gate-work" \
		--json "$(OBJDIR)/perf-gate.json"
	"$(PYTHON)" scripts/perf-gate.py \
		--fixture benchmarks/perf-gate/fixture_loops.lore \
		--expected-stdout-file benchmarks/perf-gate/fixture_loops.expected \
		--baseline benchmarks/perf-gate/loops-baselines.json \
		--workdir "$(OBJDIR)/perf-gate-loops-work" \
		--json "$(OBJDIR)/perf-gate-loops.json"

parser-fuzz: $(BIN) ## deterministic ASan/UBSan parser fuzz smoke (fast)
	"$(PYTHON)" tests/fuzz/run_parser_fuzz.py --iterations 4 \
		--seed $(if $(SEED),$(SEED),1) \
		--receipt "$(OBJDIR)/parser-fuzz-smoke.json" \
		--failure-dir "$(OBJDIR)/parser-fuzz-failures"

parser-fuzz-deep: $(BIN) ## deep seeded ASan/UBSan parser fuzz soak (explicit, heavier)
	"$(PYTHON)" tests/fuzz/run_parser_fuzz.py --iterations 100 \
		--seed $(if $(SEED),$(SEED),1) \
		--receipt "$(OBJDIR)/parser-fuzz-deep.json" \
		--failure-dir "$(OBJDIR)/parser-fuzz-failures"

regression-gate: $(BIN) ## proof-coverage/safety regression gate vs baseline
	"$(PYTHON)" scripts/proof_audit.py --report "$(OBJDIR)/proof-audit.json" --quiet
	"$(BIN)" audit --json --inventory spec/safety-inventory.json stdlib \
		> "$(OBJDIR)/safety-audit.json"
	"$(PYTHON)" scripts/regression-gate.py --root . \
		--baseline spec/regression-baseline.json \
		--proof-audit "$(OBJDIR)/proof-audit.json" \
		--safety-audit "$(OBJDIR)/safety-audit.json"
	"$(PYTHON)" tests/tools/test_regression_gate.py

gate: all ## definition-of-done gate (runs everything via gate.sh)
	scripts/gate.sh

clean: ## remove build/ and scratch outputs
	rm -rf "$(OBJDIR)" .lang

help: ## list targets and descriptions
	@awk 'BEGIN { FS = ":.*## " } /^[a-zA-Z0-9_-]+:.*## / { printf "  %-14s %s\n", $$1, $$2 }' Makefile

-include $(DEPS)
