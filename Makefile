# Lang scaffold build + gates.
#
#   make                 build build/lang and all unit-test binaries
#   make unit            run all C unit tests
#   make spec-check      validate spec/grammar/features/diagnostics/budgets
#   make conformance     run tests/conformance/*.lore via `lang check/run/lint`
#   make python-tests    Python self-tests (spec tree-sitter, stdlib, LSP,
#                        benchmarks, release)
#   make release-test    release tooling self-test + Python release tests
#   make build-tests     native build integration tests
#   make cli-tests       build/CLI flag, overwrite, emit -o, exec and stdout tests
#   make elf-test        freestanding ELF backend test (hello <= 4 KiB)
#   make bench-smoke     generated-corpus determinism + timed receipt smoke
#   make gate            definition-of-done gate (runs everything via gate.sh)
#   make clean           remove build/ and scratch outputs
#   make help            list targets and descriptions

CC ?= cc
PYTHON ?= python3
CFLAGS ?= -std=c11
CPPFLAGS += -Isrc -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE=1 \
	-DLANG_VERSION='"$(shell cat VERSION)"'
THREAD_FLAGS := -pthread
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
VM_SRCS := $(wildcard src/vm/*.c)
IR_SRCS := $(wildcard src/ir/*.c) $(wildcard src/codegen/*.c) \
	$(wildcard src/build/*.c)
BACKEND_SUPPORT_SRCS := $(wildcard src/backend/*.c)
VERIFY_SRCS := $(wildcard src/verify/*.c)
TOOL_SRCS := src/tools/fmt.c src/tools/lint.c src/tools/fix.c \
	src/tools/doc.c src/tools/audit.c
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
CHECK_BIN := $(OBJDIR)/check_tests
DOCAUDIT_BIN := $(OBJDIR)/docaudit_tests

ALL_BINS := $(UNIT_BIN) $(FRONTEND_BIN) $(STORE_BIN) $(DRIVER_BIN) $(VM_BIN) \
	$(IR_BIN) $(VERIFY_BIN) $(TOOLS_BIN) $(PKG_BIN) $(DOCAUDIT_BIN)
ifeq ($(strip $(CHECK_SRCS)),)
else
ALL_BINS += $(CHECK_BIN)
endif

DEPS := $(call objs,$(ALL_SRCS) tests/unit/test_query.c \
	tests/unit/test_frontend.c tests/unit/test_store.c \
	tests/unit/test_driver.c tests/unit/test_vm.c tests/unit/test_ir.c \
	tests/unit/test_verify.c tests/unit/test_tools.c tests/unit/test_pkg.c \
	tests/unit/test_check.c tests/unit/test_docaudit.c)
DEPS := $(DEPS:.o=.d)

COMPILE = $(CC) $(CPPFLAGS) $(CFLAGS) $(PROJECT_CFLAGS) $(THREAD_FLAGS) -MMD -MP -c
LINK = $(CC) $(CFLAGS) $(THREAD_FLAGS) $(LDFLAGS)

.PHONY: all unit spec-check conformance python-tests release-test \
	build-tests cli-tests elf-test gate bench-smoke clean help

all: $(BIN) $(ALL_BINS) ## build lang and all unit-test binaries

$(OBJDIR)/obj/%.o: %.c VERSION
	@mkdir -p "$(dir $@)"
	$(COMPILE) "$<" -o "$@"

$(BIN): $(call objs,$(ALL_SRCS))
	@mkdir -p "$(dir $@)"
	$(LINK) -o "$@" $^

$(UNIT_BIN): $(call objs,tests/unit/test_query.c $(QUERY_SRCS))
	@mkdir -p "$(dir $@)"
	$(LINK) -o "$@" $^

$(FRONTEND_BIN): $(call objs,tests/unit/test_frontend.c $(FRONTEND_SRCS))
	@mkdir -p "$(dir $@)"
	$(LINK) -o "$@" $^

$(STORE_BIN): $(call objs,tests/unit/test_store.c $(STORE_SRCS))
	@mkdir -p "$(dir $@)"
	$(LINK) -o "$@" $^

$(DRIVER_BIN): $(call objs,tests/unit/test_driver.c $(DRIVER_SRCS) $(CHECK_SRCS) $(FRONTEND_SRCS) $(STORE_SRCS))
	@mkdir -p "$(dir $@)"
	$(LINK) -o "$@" $^

$(VM_BIN): $(call objs,tests/unit/test_vm.c $(VM_SRCS) $(FRONTEND_SRCS))
	@mkdir -p "$(dir $@)"
	$(LINK) -o "$@" $^

$(IR_BIN): $(call objs,tests/unit/test_ir.c $(IR_SRCS) $(BACKEND_SUPPORT_SRCS) $(FRONTEND_SRCS))
	@mkdir -p "$(dir $@)"
	$(LINK) -o "$@" $^

$(VERIFY_BIN): $(call objs,tests/unit/test_verify.c $(VERIFY_SRCS) $(FRONTEND_SRCS))
	@mkdir -p "$(dir $@)"
	$(LINK) -o "$@" $^

$(TOOLS_BIN): $(call objs,tests/unit/test_tools.c $(TOOL_SRCS) src/vm/vm.c $(FRONTEND_SRCS))
	@mkdir -p "$(dir $@)"
	$(LINK) -o "$@" $^

$(PKG_BIN): $(call objs,tests/unit/test_pkg.c $(PKG_SRCS) src/store/sha256.c)
	@mkdir -p "$(dir $@)"
	$(LINK) -o "$@" $^

$(CHECK_BIN): $(call objs,tests/unit/test_check.c $(CHECK_SRCS) $(FRONTEND_SRCS))
	@mkdir -p "$(dir $@)"
	$(LINK) -o "$@" $^

$(DOCAUDIT_BIN): $(call objs,tests/unit/test_docaudit.c src/tools/doc.c src/tools/audit.c src/vm/vm.c $(FRONTEND_SRCS))
	@mkdir -p "$(dir $@)"
	$(LINK) -o "$@" $^

unit: $(ALL_BINS) ## run all C unit tests
	"$(UNIT_BIN)"
	"$(FRONTEND_BIN)" tests/frontend
	"$(STORE_BIN)"
	"$(DRIVER_BIN)"
	"$(VM_BIN)"
	"$(IR_BIN)"
	"$(VERIFY_BIN)" tests/verify
	"$(TOOLS_BIN)" tests/tools
	"$(PKG_BIN)"
	"$(DOCAUDIT_BIN)" tests/tools/doc
ifeq ($(strip $(CHECK_SRCS)),)
else
	"$(CHECK_BIN)" tests/ownership
endif

spec-check: $(BIN) ## validate spec/grammar/features/diagnostics/budgets
	"$(PYTHON)" scripts/spec-check.py --root .

conformance: $(BIN) ## run conformance fixtures via lang check/run/lint
	"$(PYTHON)" scripts/run_conformance.py --bin "$(BIN)" tests/conformance

python-tests: ## run Python self-tests (spec, stdlib, LSP, benchmarks, release)
	"$(PYTHON)" -m py_compile scripts/spec-check.py scripts/run_conformance.py \
		scripts/check-tree-sitter.py scripts/release.py \
		benchmarks/scale/gen.py benchmarks/scale/scale_gate.py \
		benchmarks/scale/test_scale_gate.py benchmarks/harness/bbench.py \
		benchmarks/harness/bench_gate.py benchmarks/harness/test_bench_gate.py \
		tests/stdlib/test_stdlib.py tests/lsp/test_lsp.py \
		tests/release/test_release.py tests/editors/test_tree_sitter.py \
		tests/cli/test_build_cli.py tests/runtime/test_librt_arm64.py \
		tests/runtime/test_concurrency.py
	"$(PYTHON)" scripts/check-tree-sitter.py --root .
	"$(PYTHON)" tests/editors/test_tree_sitter.py
	"$(PYTHON)" benchmarks/harness/bbench.py self-test
	"$(PYTHON)" benchmarks/harness/test_bench_gate.py
	"$(PYTHON)" benchmarks/scale/test_scale_gate.py
	"$(PYTHON)" tests/stdlib/test_stdlib.py
	"$(PYTHON)" tests/lsp/test_lsp.py
	"$(PYTHON)" tests/release/test_release.py
	"$(PYTHON)" tests/runtime/test_concurrency.py

release-test: ## release tooling self-test + Python release tests
	"$(PYTHON)" -m py_compile scripts/release.py tests/release/test_release.py
	"$(PYTHON)" scripts/release.py self-test
	"$(PYTHON)" tests/release/test_release.py

build-tests: $(BIN) ## native build integration tests
	tests/build/run_build_tests.sh

cli-tests: $(BIN) ## build/CLI flag, overwrite, emit -o, exec and stdout tests
	"$(PYTHON)" tests/cli/test_build_cli.py

elf-test: ## freestanding ELF backend test (hello <= 4 KiB)
	"$(PYTHON)" tests/backend/test_elf.py

bench-smoke: $(BIN) ## generated-corpus determinism + timed receipt smoke
	rm -rf "$(OBJDIR)/scale-smoke"
	"$(PYTHON)" benchmarks/scale/gen.py --loc 20000 --packages 4 --out "$(OBJDIR)/scale-smoke/a"
	"$(PYTHON)" benchmarks/scale/gen.py --loc 20000 --packages 4 --out "$(OBJDIR)/scale-smoke/b"
	"$(PYTHON)" benchmarks/scale/gen.py --check-same "$(OBJDIR)/scale-smoke/a" "$(OBJDIR)/scale-smoke/b"
	"$(PYTHON)" benchmarks/harness/bbench.py time --runs 3 --warmups 1 \
		--json "$(OBJDIR)/scale-smoke/receipt.json" -- "$(BIN)" version --json

gate: all ## definition-of-done gate (runs everything via gate.sh)
	scripts/gate.sh

clean: ## remove build/ and scratch outputs
	rm -rf "$(OBJDIR)" .lang

help: ## list targets and descriptions
	@awk 'BEGIN { FS = ":.*## " } /^[a-zA-Z0-9_-]+:.*## / { printf "  %-14s %s\n", $$1, $$2 }' Makefile

-include $(DEPS)
