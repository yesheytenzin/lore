#!/usr/bin/env python3
"""Run only the tests affected by changed files (fast inner-loop gate).

Maps changed paths to targeted test commands, prepares build artifacts when C
sources changed, runs commands in parallel, and caches passing results by the
content hash of their triggering paths. Use `make fast-check` for incremental
work; reserve `make gate` for batch/release/nightly verification.
"""
from __future__ import annotations

import argparse
import concurrent.futures
import hashlib
import json
import os
import re
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
CACHE_PATH = ROOT / ".lang-cache" / "fast-check-cache.json"
RECEIPT_DEFAULT = ROOT / ".lang-cache" / "fast-check-receipt.json"

# Commands are argv lists executed from the repo root. `prepare` commands run
# once, sequentially, before the parallel test commands.
COMMANDS: dict[str, list[str]] = {
    "prepare_all": ["make", "-s", "all"],
    "strict": ["python3", "scripts/strict-check.py"],
    "diff": ["git", "diff", "--check"],
    "spec": ["python3", "scripts/spec-check.py", "--root", "."],
    "unit": ["make", "-s", "unit"],
    "frontend": ["./build/frontend_tests", "tests/frontend"],
    "check": ["./build/check_tests", "tests/ownership"],
    "driver": ["./build/driver_tests"],
    "query": ["./build/query_tests"],
    "store": ["./build/store_tests"],
    "verify": ["./build/verify_tests", "tests/verify"],
    "tools": ["./build/tools_tests", "tests/tools"],
    "pkg": ["make", "-s", "pkg-tests"],
    "conformance": ["python3", "scripts/run_conformance.py", "--bin", "build/lang", "tests/conformance"],
    "lsp": ["python3", "tests/lsp/test_lsp.py"],
    "stdlib": ["python3", "tests/stdlib/test_stdlib.py"],
    "direct": ["python3", "tests/backend/test_direct.py"],
    "direct_ssa": ["python3", "tests/backend/test_direct_ssa_dwarf.py"],
    "arm64": ["python3", "tests/backend/test_arm64.py"],
    "arm64_direct": ["python3", "tests/backend/test_arm64_direct.py"],
    "riscv64_direct": ["python3", "tests/backend/test_riscv64_direct.py"],
    "riscv64_link": ["python3", "tests/build/test_riscv64_link.py"],
    "fast_dev": ["python3", "tests/backend/test_fast_dev.py"],
    "fast_arm64": ["python3", "tests/backend/test_fast_arm64.py"],
    "min_size": ["python3", "tests/backend/test_min_size.py"],
    "size_pass": ["python3", "tests/backend/test_size_pass.py"],
    "vectorize": ["python3", "tests/backend/test_vectorize.py"],
    "optimizer_backends": ["python3", "tests/backend/test_optimizer_backends.py"],
    "reproducibility": ["python3", "tests/backend/test_reproducibility.py"],
    "array_returns": ["python3", "tests/backend/test_array_returns.py"],
    "ffi_c": ["python3", "tests/backend/test_ffi_c.py"],
    "tuples": ["python3", "tests/backend/test_tuples.py"],
    "fn_values": ["python3", "tests/backend/test_fn_values.py"],
    "derive": ["python3", "tests/backend/test_derive.py"],
    "layout_compact": ["python3", "tests/backend/test_layout_compact.py"],
    "elf": ["python3", "tests/backend/test_elf.py"],
    "dwarf_line": ["python3", "tests/backend/test_dwarf_line.py"],
    "dwarf_info": ["python3", "tests/backend/test_dwarf_info.py"],
    "backtrace": ["python3", "tests/backend/test_backtrace_native.py"],
    "llvm_emit": ["python3", "tests/unit/test_llvm_emit.py"],
    "llvm_pipeline": ["python3", "tests/build/test_llvm_pipeline.py"],
    "link_pipeline": ["python3", "tests/build/test_link_pipeline.py"],
    "linker_gaps": ["python3", "tests/build/test_linker_gaps.py"],
    "tls_runtime": ["python3", "tests/build/test_tls_runtime.py"],
    "arm64_link": ["python3", "tests/build/test_arm64_link.py"],
    "shared_link": ["python3", "tests/build/test_shared_link.py"],
    "dynamic_link": ["python3", "tests/build/test_dynamic_link.py"],
    "build_cache": ["python3", "tests/build/test_build_cache.py"],
    "stdlib_cache": ["python3", "tests/build/test_stdlib_cache.py"],
    "build_cli": ["python3", "tests/cli/test_build_cli.py"],
    "reports": ["python3", "tests/cli/test_reports.py"],
    "librt": ["python3", "tests/runtime/test_librt.py"],
    "librt_arm64": ["python3", "tests/runtime/test_librt_arm64.py"],
    "concurrency": ["python3", "tests/runtime/test_concurrency.py"],
    "shared_runtime": ["python3", "tests/runtime/test_shared_runtime.py"],
    "tsan": ["python3", "tests/runtime/test_tsan.py"],
    "fuzz": ["python3", "tests/fuzz/test_fuzz.py"],
    "parser_fuzz": ["python3", "tests/fuzz/run_parser_fuzz.py",
                    "--iterations", "4", "--seed", "1",
                    "--receipt", "build/parser-fuzz-smoke.json",
                    "--failure-dir", "build/parser-fuzz-failures"],
    "regression_gate": ["make", "-s", "regression-gate"],
    "golden": ["make", "-s", "golden-check"],
    "bootstrap": ["make", "-s", "bootstrap-check"],
    "proof_audit": ["make", "-s", "proof-audit"],
    "lean_diff": ["make", "-s", "lean-diff"],
    "compile_bench": ["python3", "benchmarks/compile/test_compile_bench.py"],
    "runtime_bench": ["python3", "benchmarks/runtime/test_runtime_bench.py"],
    "perf_gate": ["python3", "benchmarks/perf-gate/test_perf_gate.py"],
    "tree_sitter": ["python3", "tests/editors/test_tree_sitter.py"],
    "agent": ["python3", "scripts/agent-check.py"],
    "strict_tests": ["python3", "tests/tools/test_agent_eval.py"],
    "fast_check": ["python3", "tests/cli/test_affected_tests.py"],
}

# Ordered (path regex, command keys). First matching rules are unioned.
RULES: list[tuple[str, list[str]]] = [
    (r"^(spec/|grammar/)", ["spec"]),
    (r"^grammar/|^tests/editors/", ["tree_sitter"]),
    (r"^src/frontend/(precompiled|ast_codec)\.(c|h)$", ["stdlib_cache", "build_cache"]),
    (r"^src/frontend/(iface|hash|loader)\.(c|h)$", ["stdlib_cache", "build_cache"]),
    (r"^src/frontend/", ["unit", "tuples", "fn_values", "derive", "parser_fuzz"]),
    (r"^src/check/", ["unit", "parser_fuzz"]),
    (r"^src/ir/layout\.c$", ["unit", "tuples", "fn_values", "layout_compact"]),
    (r"^src/ir/ir\.(c|h)$", ["unit", "layout_compact", "derive"]),
    (r"^src/ir/(optimize|ssa)\.c$", ["unit", "optimizer_backends", "vectorize", "reproducibility"]),
    (r"^src/ir/profile\.c$", ["unit", "parser_fuzz"]),
    (r"^src/ir/(ir|verify|min_size)\.c$", ["unit", "direct", "reproducibility", "derive", "parser_fuzz"]),
    (r"^src/vm/", ["unit", "concurrency", "derive"]),
    (r"^src/backend/direct_x64\.c$", ["unit", "direct", "direct_ssa", "layout_compact", "min_size", "vectorize", "optimizer_backends", "reproducibility", "backtrace", "tls_runtime"]),
    (r"^src/backend/direct_x64\.h$", ["unit", "direct", "direct_ssa"]),
    (r"^src/backend/x86_64\.c$", ["direct"]),
    (r"^src/backend/arm64_direct\.c$", ["arm64_direct", "layout_compact", "linker_gaps", "backtrace", "tls_runtime"]),
    (r"^src/backend/riscv64(_direct)?\.(c|h)$", ["riscv64_direct", "riscv64_link"]),
    (r"^src/backend/arm64\.c$", ["arm64", "arm64_direct"]),
    (r"^src/backend/fast_dev\.c$", ["fast_dev", "layout_compact", "optimizer_backends", "backtrace", "tls_runtime"]),
    (r"^src/backend/fast_arm64\.c$", ["fast_arm64", "layout_compact", "backtrace", "tls_runtime"]),
    (r"^src/backend/(size_pass|elf_x64)\.", ["size_pass", "min_size", "elf", "reproducibility"]),
    (r"^src/backend/ext_abi\.h$", ["array_returns", "ffi_c"]),
    (r"^src/backend/elf_exec\.|^src/build/link_pipeline\.", ["link_pipeline", "linker_gaps", "tls_runtime", "arm64_link", "riscv64_link", "shared_link", "dynamic_link", "parser_fuzz"]),
    (r"^src/backend/(dwarf_line|dwarf_info)\.", ["dwarf_line", "dwarf_info", "layout_compact", "direct_ssa", "backtrace", "parser_fuzz"]),
    (r"^src/codegen/emit_llvm\.", ["llvm_emit", "llvm_pipeline", "layout_compact"]),
    (r"^src/build/llvm_pipeline\.", ["llvm_pipeline"]),
    (r"^src/build/c_header\.", ["ffi_c", "build_cli"]),
    (r"^src/build/(build|build_cache|build\.h)", ["build_cli", "build_cache", "min_size", "reproducibility"]),
    (r"^src/driver/", ["driver", "build_cli"]),
    (r"^src/query/", ["query", "driver"]),
    (r"^src/store/", ["store"]),
    (r"^src/verify/", ["verify"]),
    (r"^src/lsp/", ["lsp", "parser_fuzz"]),
    (r"^src/tools/(lint|fix)\.", ["tools", "lsp"]),
    (r"^src/tools/(fmt|doc|audit)\.", ["tools"]),
    (r"^src/runtime/", ["librt", "librt_arm64", "shared_runtime", "concurrency", "parser_fuzz"]),
    (r"^src/pkg/", ["pkg", "parser_fuzz"]),
    (r"^src/main\.c$", ["build_cli", "build_cache", "reports", "agent", "parser_fuzz"]),
    (r"^scripts/report\.py$", ["reports"]),
    (r"^tests/cli/test_reports\.py$", ["reports"]),
    (r"^tests/cli/(fixtures|golden)/", ["reports"]),
    (r"^stdlib/", ["stdlib"]),
    (r"^tests/unit/test_frontend\.c$", ["frontend"]),
    (r"^tests/unit/test_check\.c$", ["check"]),
    (r"^tests/unit/test_driver\.c$", ["driver"]),
    (r"^tests/unit/test_query\.c$", ["query"]),
    (r"^tests/unit/test_store\.c$", ["store"]),
    (r"^tests/unit/test_verify\.c$", ["verify"]),
    (r"^tests/unit/test_tools\.c$", ["tools"]),
    (r"^tests/unit/test_pkg\.c$", ["pkg"]),
    (r"^tests/unit/test_vm\.c$", ["unit"]),
    (r"^tests/unit/test_ir\.c$", ["unit"]),
    (r"^tests/unit/test_llvm_emit\.py$", ["llvm_emit"]),
    (r"^tests/backend/test_direct\.py$", ["direct"]),
    (r"^tests/backend/test_direct_ssa_dwarf\.py$", ["direct_ssa"]),
    (r"^tests/backend/test_arm64\.py$", ["arm64"]),
    (r"^tests/backend/test_arm64_direct\.py$", ["arm64_direct"]),
    (r"^tests/backend/test_riscv64_direct\.py$", ["riscv64_direct"]),
    (r"^tests/build/test_riscv64_link\.py$", ["riscv64_link"]),
    (r"^tests/backend/test_fast_dev\.py$", ["fast_dev"]),
    (r"^tests/backend/test_fast_arm64\.py$", ["fast_arm64"]),
    (r"^tests/backend/test_min_size\.py$", ["min_size"]),
    (r"^tests/backend/test_size_pass\.py$", ["size_pass"]),
    (r"^tests/backend/test_vectorize\.py$", ["vectorize"]),
    (r"^tests/backend/test_optimizer_backends\.py$", ["optimizer_backends"]),
    (r"^tests/backend/test_reproducibility\.py$", ["reproducibility"]),
    (r"^tests/backend/test_array_returns\.py$", ["array_returns"]),
    (r"^tests/backend/test_ffi_c\.py$", ["ffi_c"]),
    (r"^tests/backend/test_tuples\.py$", ["tuples"]),
    (r"^tests/backend/test_fn_values\.py$", ["fn_values"]),
    (r"^tests/backend/test_derive\.py$", ["derive"]),
    (r"^tests/backend/test_layout_compact\.py$", ["layout_compact"]),
    (r"^tests/backend/test_elf\.py$", ["elf"]),
    (r"^tests/backend/test_dwarf_(line|info)\.py$", ["dwarf_line", "dwarf_info"]),
    (r"^tests/backend/test_backtrace_native\.py$", ["backtrace"]),
    (r"^tests/build/test_tls_runtime\.py$", ["tls_runtime"]),
    (r"^tests/conformance/", ["conformance"]),
    (r"^tests/ownership/", ["check"]),
    (r"^tests/verify/", ["verify"]),
    (r"^tests/pkg/", ["pkg"]),
    (r"^tests/runtime/test_(librt|librt_arm64|shared_runtime|concurrency|tsan)\.py$", ["librt", "librt_arm64", "concurrency", "shared_runtime"]),
    (r"^tests/runtime/test_tsan\.py$", ["tsan"]),
    (r"^tests/runtime/test_concurrency\.py$", ["concurrency"]),
    (r"^tests/runtime/test_librt\.py$", ["librt"]),
    (r"^tests/runtime/test_librt_arm64\.py$", ["librt_arm64"]),
    (r"^tests/runtime/test_shared_runtime\.py$", ["shared_runtime"]),
    (r"^tests/lsp/", ["lsp"]),
    (r"^tests/stdlib/", ["stdlib"]),
    (r"^tests/cli/", ["build_cli"]),
    (r"^tests/fuzz/", ["fuzz", "parser_fuzz"]),
    (r"^scripts/regression-gate\.py$|^tests/tools/test_regression_gate\.py$|^spec/(regression-baseline|safety-inventory)\.json$", ["regression_gate"]),
    (r"^tests/tools/test_agent_eval\.py$", ["strict_tests"]),
    (r"^tests/tools/|^tests/frontend/", ["tools"]),
    (r"^tests/golden/", ["golden"]),
    (r"^(bootstrap/|tests/bootstrap/|scripts/bootstrap\.py$)", ["bootstrap"]),
    (r"^tests/build/test_(link_pipeline|linker_gaps|arm64_link|shared_link|dynamic_link|llvm_pipeline)\.py$", ["link_pipeline", "linker_gaps", "arm64_link", "shared_link", "dynamic_link", "llvm_pipeline"]),
    (r"^tests/build/test_build_cache\.py$", ["build_cache"]),
    (r"^tests/build/test_stdlib_cache\.py$", ["stdlib_cache"]),
    (r"^tests/lean/|^proofs/lean/|^scripts/proof_audit\.py$", ["proof_audit"]),
    (r"^scripts/lean-x64-backend\.py$|^tests/lean/(test_lean_backend_cli|test_lean_differential)\.py$|^tests/lean/x64_corpus/|^tests/differential/run_diff\.py$|^proofs/lean/(RealBackendX64|IrJson|ValidateExtendedCore|ValidateAggregateCore|ValidateMemoryCore|ElfX64Core|SemanticsExtended|SafetyExtended|AggregateSemantics|AggregateSafety|MemoryIrSemantics|MemoryIrSafety)\.lean$", ["lean_diff"]),
    (r"^benchmarks/compile/", ["compile_bench"]),
    (r"^benchmarks/runtime/", ["runtime_bench"]),
    (r"^scripts/perf-gate\.py$|^benchmarks/perf-gate/", ["perf_gate"]),
    (r"^scripts/agent-(check|eval)\.py$|^tests/tools/test_agent_eval\.py$", ["agent", "strict_tests"]),
    (r"^scripts/affected-tests\.py$|^tests/cli/test_affected_tests\.py$", ["fast_check"]),
    (r"^scripts/", ["strict"]),
    (r"^Makefile$|^scripts/gate\.sh$", ["strict"]),
]

ALWAYS = ["diff", "strict"]
C_EXT = {".c", ".h", ".S", ".s"}
PREPARE_PATHS = re.compile(r"^(src/|tests/unit/|Makefile$)")


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def path_hash(path: str) -> str:
    p = ROOT / path
    if not p.exists() or not p.is_file():
        return sha256_bytes(path.encode())
    return sha256_bytes(p.read_bytes())


def changed_paths(base: str | None) -> list[str]:
    paths: set[str] = set()
    def git(args: list[str]) -> list[str]:
        r = subprocess.run(["git", *args], cwd=str(ROOT), text=True,
                           stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
        return r.stdout.splitlines() if r.returncode == 0 else []
    if base:
        paths.update(git(["diff", "--name-only", base]))
    else:
        paths.update(git(["diff", "--name-only", "HEAD"]))
        paths.update(git(["diff", "--cached", "--name-only"]))
    paths.update(git(["ls-files", "--others", "--exclude-standard"]))
    return sorted(p for p in paths if p and not p.startswith("build/"))


def commands_for(paths: list[str]) -> tuple[list[str], list[str]]:
    selected: list[str] = []
    deps: dict[str, list[str]] = {}

    def add(cmd: str, trigger: str) -> None:
        if cmd not in COMMANDS:
            return
        if cmd not in selected:
            selected.append(cmd)
        deps.setdefault(cmd, [])
        if trigger not in deps[cmd]:
            deps[cmd].append(trigger)

    for path in paths:
        for pat, cmds in RULES:
            if re.search(pat, path):
                for cmd in cmds:
                    add(cmd, path)
    for cmd in ALWAYS:
        add(cmd, "always")

    # Build/test binaries are required before running C-backed tests.
    c_changed = any(PREPARE_PATHS.search(p) and Path(p).suffix in C_EXT or p == "Makefile" for p in paths)
    needs_bins = any(c in selected for c in ("unit", "frontend", "check", "driver", "query", "store", "verify", "tools", "pkg"))
    if (selected and not (ROOT / "build" / "lang").exists()) or c_changed or needs_bins:
        prepare = ["prepare_all"]
    else:
        prepare = []
    # De-duplicate, keeping deterministic order.
    selected = sorted(dict.fromkeys(selected))
    return prepare, selected


def load_cache() -> dict:
    try:
        return json.loads(CACHE_PATH.read_text(encoding="utf-8"))
    except Exception:
        return {}


def save_cache(cache: dict) -> None:
    CACHE_PATH.parent.mkdir(parents=True, exist_ok=True)
    CACHE_PATH.write_text(json.dumps(cache, indent=2, sort_keys=True) + "\n",
                          encoding="utf-8")


def head_sha() -> str:
    r = subprocess.run(["git", "rev-parse", "HEAD"], cwd=str(ROOT), text=True,
                       stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
    return r.stdout.strip() if r.returncode == 0 else "no-git-head"


def command_key(cmd: str, deps: list[str], all_paths: list[str]) -> str:
    payload = {
        "cmd": COMMANDS[cmd],
        "deps": sorted((p, path_hash(p)) for p in (deps or all_paths)),
        "head": head_sha(),
        "version": 1,
    }
    return sha256_bytes(json.dumps(payload, sort_keys=True).encode())


def run_cmd(cmd: str, timeout: int) -> tuple[int, str, str, float]:
    start = time.monotonic()
    try:
        r = subprocess.run(COMMANDS[cmd], cwd=str(ROOT), text=True,
                           stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                           timeout=timeout)
        return r.returncode, r.stdout, r.stderr, time.monotonic() - start
    except subprocess.TimeoutExpired as exc:
        return 124, (exc.stdout or ""), f"timeout after {timeout}s", time.monotonic() - start
    except OSError as exc:
        return 127, "", str(exc), time.monotonic() - start


def main() -> int:
    ap = argparse.ArgumentParser(description="Run affected tests for changed files")
    ap.add_argument("--base", help="git base ref (default: HEAD + worktree/cached/untracked)")
    ap.add_argument("--paths", nargs="*", help="explicit changed paths instead of git diff")
    ap.add_argument("--jobs", type=int, default=min(8, os.cpu_count() or 1))
    ap.add_argument("--timeout", type=int, default=300)
    ap.add_argument("--no-cache", action="store_true")
    ap.add_argument("--force", action="store_true", help="ignore cache hits")
    ap.add_argument("--dry-run", action="store_true")
    ap.add_argument("--json", dest="json_path", default=str(RECEIPT_DEFAULT))
    args = ap.parse_args()

    paths = sorted(args.paths) if args.paths else changed_paths(args.base)
    prepare, selected = commands_for(paths)
    all_cmds = prepare + selected
    if args.dry_run:
        print("affected:", " ".join(paths) if paths else "(none)")
        for c in all_cmds:
            print("run:", " ".join(COMMANDS[c]))
        return 0

    cache = {} if args.no_cache else load_cache()
    results = []
    failed = False
    t0 = time.monotonic()

    # Sequential prepare step (build binaries if needed).
    for c in prepare:
        key = command_key(c, ["Makefile", "src/"] + [p for p in paths if p.startswith("src/")], paths)
        if not args.force and cache.get(key, {}).get("ok") is True:
            results.append({"command": c, "argv": COMMANDS[c], "status": "cached",
                            "ok": True, "seconds": 0.0})
            continue
        rc, out, err, secs = run_cmd(c, args.timeout)
        ok = rc == 0
        results.append({"command": c, "argv": COMMANDS[c], "status": "pass" if ok else "fail",
                        "ok": ok, "seconds": round(secs, 3), "rc": rc,
                        "stdout_tail": out[-2000:], "stderr_tail": err[-2000:]})
        if ok:
            cache[key] = {"ok": True, "command": " ".join(COMMANDS[c])}
        else:
            failed = True
            print(f"FAIL {c}: rc={rc}\n{out[-2000:]}\n{err[-2000:]}", file=sys.stderr)
            break
    if not args.no_cache:
        save_cache(cache)

    if not failed:
        jobs = max(1, args.jobs)
        with concurrent.futures.ThreadPoolExecutor(max_workers=jobs) as ex:
            futs = {}
            for c in selected:
                deps = []
                for pat, cmds in RULES:
                    if c in cmds:
                        deps.extend(p for p in paths if re.search(pat, p))
                if c in ALWAYS:
                    deps = list(paths) if paths else ["(clean)"]
                if c == "prepare_all":
                    deps = [p for p in paths if p.startswith("src/") or p == "Makefile"]
                key = command_key(c, sorted(set(deps)), paths)
                if not args.force and not args.no_cache and cache.get(key, {}).get("ok") is True:
                    results.append({"command": c, "argv": COMMANDS[c], "status": "cached",
                                    "ok": True, "seconds": 0.0})
                    continue
                futs[ex.submit(run_cmd, c, args.timeout)] = (c, key)
            for fut in concurrent.futures.as_completed(futs):
                c, key = futs[fut]
                rc, out, err, secs = fut.result()
                ok = rc == 0
                results.append({"command": c, "argv": COMMANDS[c],
                                "status": "pass" if ok else "fail", "ok": ok,
                                "seconds": round(secs, 3), "rc": rc,
                                "stdout_tail": out[-2000:], "stderr_tail": err[-2000:]})
                if ok:
                    cache[key] = {"ok": True, "command": " ".join(COMMANDS[c])}
                else:
                    failed = True
        if not args.no_cache:
            save_cache(cache)

    results.sort(key=lambda r: r["command"])
    elapsed = round(time.monotonic() - t0, 3)
    receipt = {
        "schema_version": 1,
        "base": args.base or "HEAD+worktree",
        "paths": paths,
        "commands": results,
        "ok": not failed,
        "elapsed_seconds": elapsed,
        "cached": sum(1 for r in results if r["status"] == "cached"),
    }
    jp = Path(args.json_path)
    if not jp.is_absolute():
        jp = ROOT / jp
    jp.parent.mkdir(parents=True, exist_ok=True)
    jp.write_text(json.dumps(receipt, indent=2, sort_keys=True) + "\n", encoding="utf-8")

    for r in results:
        mark = "cached" if r["status"] == "cached" else (f"pass {r['seconds']:.2f}s" if r["ok"] else "FAIL")
        print(f"fast-check: {r['command']:18s} {mark}")
    if failed:
        bad = [r for r in results if not r["ok"]]
        for r in bad:
            print(f"\n--- {r['command']} rc={r.get('rc')} ---\n{r.get('stdout_tail','')}{r.get('stderr_tail','')}", file=sys.stderr)
        print(f"fast-check: FAILED ({len(paths)} changed paths, {elapsed:.2f}s)", file=sys.stderr)
        return 1
    print(f"fast-check: OK ({len(paths)} changed paths, {len(results)} commands, {cache and sum(1 for r in results if r['status']=='cached')} cached, {elapsed:.2f}s)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
