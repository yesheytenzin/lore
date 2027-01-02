#!/usr/bin/env python3
"""Differential harness for Lang execution engines.

By default every executable fixture is built twice -- once with the direct
x86-64 backend (`lang build --backend=direct`) and once with the LLVM backend
(`lang build --backend=llvm`) -- then both native executables are run and
their stdout, exit status and runtime trap codes (R####) are compared.

Compile-error fixtures are not executed.  A fixture is treated as a
compile-error fixture when it declares `// expect-error: ...` or when the
frontend rejects it with a registered `E####` diagnostic.  Both engines must
agree on rejection; one engine accepting/rejecting while the other does not is
reported as a failure.  A build failure that is *not* a registered compile
diagnostic (for example a missing/broken clang toolchain for the LLVM backend)
is also a failure, never a silent skip.

Corpus selection (`--corpus`, repeatable or comma-separated):
  full, default, all, gate   tests/vm + tests/differential/corpus + tests/conformance
  vm                         tests/vm
  differential, corpus       tests/differential/corpus
  conformance                tests/conformance (executable fixtures; errors skipped)
  lean-x64                   explicit supported corpus for the verified Lean x86-64 backend
  lean-x64-fast              fast representative subset of lean-x64
  prelude                    tests/stdlib/driver_prelude.lore
  <path>                     any directory (recursive *.lore) or single file

Positional paths are still accepted.  If neither `--corpus` nor paths are
given, the full corpus is used.  Named corpora resolve relative to the
repository root, so the harness also works when invoked from another cwd.

Engine pairs (`--pair` / `--engines` / `--engine-pair`, default direct-llvm):
  direct-llvm   native direct x86-64 vs native LLVM (default; checklist #15)
  vm-direct     opt-in legacy VM (`lang run --vm`; needs make WITH_VM=1) vs
                native direct x86-64
  vm-llvm       opt-in legacy VM vs native LLVM
  direct-lean-x64  direct x86-64 vs verified Lean x86-64 backend
  vm-lean-x64      opt-in legacy VM vs verified Lean x86-64 backend
The separator may be `-`, `,`, `:` or `/`; engines are vm, direct, llvm,
lean-x64. `vm` always passes explicit `--vm`, so a compiler built without the
legacy VM fails closed instead of silently running the native engine.  The Lean x86-64 engine invokes scripts/lean-x64-backend.py, consumes
real compiler ir-json, and requires the pinned Lean toolchain.  Valid IR using
constructs outside the bounded Lean subset is reported as an explicit
`unsupported` result only when `--allow-unsupported` is requested; otherwise it
is a failure.  No backend fallback is ever used.

Examples (gate-ready):
  python3 tests/differential/run_diff.py --pair direct-llvm --corpus full
  python3 tests/differential/run_diff.py --json --corpus full
  # opt-in legacy VM (requires make WITH_VM=1):
  python3 tests/differential/run_diff.py --pair vm-direct --corpus vm

LLVM builds require clang (the `CLANG` environment variable overrides the
binary).  A missing toolchain is reported as a build failure.
"""
from __future__ import annotations

import argparse
import glob
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
from dataclasses import dataclass, field

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
DEFAULT_BIN = os.path.join(ROOT, "build", "lang")

ENGINES = ("vm", "direct", "llvm", "lean-x64")
DEFAULT_PAIR = "direct-llvm"

# Registered compile-time diagnostic codes (E0001, E0200, E0341, ...).
DIAG_RE = re.compile(r"\bE\d{4}\b")
TRAP_RE = re.compile(r"\bR\d{4}\b")
DIRECTIVE_RE = re.compile(r"^\s*//\s*([a-z][a-z0-9-]*)\s*:\s*(.*?)\s*$")

# Named corpus presets.  Paths are relative to the repository root.
FULL_CORPUS = ["tests/vm", "tests/differential/corpus", "tests/conformance"]
# Every fixture here compiles to real ir-json inside the bounded verified Lean
# x86-64 backend subset and is compared by executable behavior against direct
# and VM.  Unsupported fixtures remain in the full corpus for nightly runs.
LEAN_X64_CORPUS = [
    "tests/lean/x64_corpus",
    "tests/vm/divzero.lore",
    "tests/vm/exit7.lore",
    "tests/vm/fib.lore",
    "tests/vm/hello.lore",
    "tests/vm/overflow.lore",
    "tests/differential/corpus/optimizer_affine_derived_symbolic.lore",
    "tests/differential/corpus/optimizer_affine_peeled.lore",
    "tests/differential/corpus/optimizer_affine_peeled_trap.lore",
    "tests/differential/corpus/optimizer_affine_trap.lore",
    "tests/differential/corpus/optimizer_cse_global_comm.lore",
    "tests/differential/corpus/optimizer_multiply_derived.lore",
    "tests/differential/corpus/optimizer_mutual_tail.lore",
    "tests/differential/corpus/optimizer_pipeline.lore",
    "tests/differential/corpus/optimizer_profile_layout.lore",
    "tests/differential/corpus/optimizer_tail_cse.lore",
    "tests/differential/corpus/optimizer_tail_trap.lore",
    "tests/differential/corpus/optimizer_unroll_trap.lore",
    "tests/conformance/compound_assignment.lore",
    "tests/conformance/contract_runtime_ok.lore",
    "tests/conformance/hello.lore",
    "tests/conformance/trap_contract_ensures.lore",
    "tests/conformance/trap_contract_requires.lore",
    "tests/conformance/trap_divide_by_zero.lore",
    "tests/conformance/trap_overflow.lore",
    "tests/conformance/trap_unchecked_requires.lore",
    "tests/conformance/unchecked_requires_ok.lore",
]
LEAN_X64_FAST = [
    "tests/lean/x64_corpus/arith.lore",
    "tests/lean/x64_corpus/strings.lore",
    "tests/lean/x64_corpus/assert_ok.lore",
    "tests/vm/divzero.lore",
    "tests/vm/exit7.lore",
    "tests/vm/fib.lore",
    "tests/vm/hello.lore",
    "tests/vm/overflow.lore",
    "tests/differential/corpus/optimizer_pipeline.lore",
    "tests/differential/corpus/optimizer_tail_trap.lore",
    "tests/conformance/contract_runtime_ok.lore",
    "tests/conformance/trap_overflow.lore",
]
CORPUS_PRESETS: dict[str, list[str]] = {
    "full": FULL_CORPUS,
    "default": FULL_CORPUS,
    "all": FULL_CORPUS,
    "gate": FULL_CORPUS,
    "vm": ["tests/vm"],
    "differential": ["tests/differential/corpus"],
    "corpus": ["tests/differential/corpus"],
    "conformance": ["tests/conformance"],
    "lean-x64": LEAN_X64_CORPUS,
    "lean": LEAN_X64_CORPUS,
    "lean-x64-fast": LEAN_X64_FAST,
    "prelude": ["tests/stdlib/driver_prelude.lore"],
}


def run_cmd(cmd: list[str], timeout: float = 20.0) -> subprocess.CompletedProcess[str]:
    return subprocess.run(cmd, text=True, stdout=subprocess.PIPE,
                          stderr=subprocess.PIPE, timeout=timeout)


def parse_pair(value: str) -> tuple[str, str]:
    text = value.strip().lower()
    if "->" in text:
        parts = text.split("->")
        if len(parts) != 2:
            parts = []
    else:
        parts = []
        for first in ENGINES:
            for second in ENGINES:
                if first == second:
                    continue
                for sep in (",", ":", "/", "-"):
                    if text == f"{first}{sep}{second}":
                        return first, second
    if len(parts) != 2:
        raise ValueError(
            f"invalid engine pair {value!r}: expected A-B with engines "
            f"{', '.join(ENGINES)} (for example direct-llvm)"
        )
    first_engine, second_engine = (p.strip() for p in parts)
    if first_engine not in ENGINES or second_engine not in ENGINES:
        raise ValueError(
            f"invalid engine pair {value!r}: engines must be one of "
            f"{', '.join(ENGINES)}"
        )
    if first_engine == second_engine:
        raise ValueError(f"invalid engine pair {value!r}: engines must differ")
    return first_engine, second_engine


def resolve_corpus_paths(names: list[str]) -> list[str]:
    paths: list[str] = []
    for raw in names:
        for token in raw.split(","):
            name = token.strip()
            if not name:
                continue
            preset = CORPUS_PRESETS.get(name.lower())
            if preset is not None:
                for p in preset:
                    full = p if os.path.isabs(p) else os.path.join(ROOT, p)
                    if os.path.exists(full):
                        paths.append(full)
            elif os.path.exists(name):
                paths.append(name)
            elif os.path.exists(os.path.join(ROOT, name)):
                paths.append(os.path.join(ROOT, name))
            else:
                raise ValueError(f"unknown corpus {name!r}")
    return paths


def collect_files(paths: list[str]) -> list[str]:
    files: list[str] = []
    seen: set[str] = set()
    for path in paths:
        if os.path.isdir(path):
            matches = sorted(glob.glob(os.path.join(path, "**", "*.lore"),
                                       recursive=True))
        elif os.path.isfile(path):
            matches = [path]
        elif "://" in path:
            matches = [path]
        else:
            raise ValueError(f"path not found: {path}")
        for item in matches:
            key = os.path.realpath(item)
            if key not in seen:
                seen.add(key)
                files.append(item)
    return files


def parse_directives(source: str) -> dict[str, list[str]]:
    """Read conformance `// key: value` directives from the leading comment block."""
    directives: dict[str, list[str]] = {}
    with open(source, "r", encoding="utf-8", errors="replace") as fh:
        for line in fh:
            stripped = line.strip()
            if stripped == "":
                continue
            if not stripped.startswith("//"):
                break
            match = DIRECTIVE_RE.match(line)
            if match:
                key = match.group(1).lower()
                value = match.group(2).strip()
                directives.setdefault(key, []).append(value)
    return directives


@dataclass
class Prepared:
    """Result of preparing one engine for a source file."""

    kind: str  # "built", "ran", "compile-error", "unsupported", "error"
    detail: str = ""
    codes: list[str] = field(default_factory=list)
    exe: str | None = None
    result: subprocess.CompletedProcess[str] | None = None


def classify_build_failure(engine: str,
                           proc: subprocess.CompletedProcess[str]) -> Prepared:
    output = (proc.stderr or "") + "\n" + (proc.stdout or "")
    codes = sorted(set(DIAG_RE.findall(output)))
    if proc.returncode in (1, 2) and codes:
        return Prepared(
            kind="compile-error",
            detail=f"{engine} rejected source [{','.join(codes)}]",
            codes=codes,
        )
    message = (proc.stderr or proc.stdout or "").strip()
    if not message:
        message = "no diagnostics"
    return Prepared(
        kind="error",
        detail=f"{engine} build failed rc={proc.returncode}: {message}",
    )


def prepare_engine(binary: str, engine: str, source: str, workdir: str,
                   opt: int, timeout: float) -> Prepared:
    if engine == "vm":
        try:
            proc = run_cmd([binary, "run", "--vm", source], timeout=timeout)
        except subprocess.TimeoutExpired:
            return Prepared(kind="error", detail="vm execution timed out")
        codes = sorted(set(DIAG_RE.findall(proc.stderr or "")))
        if proc.returncode in (1, 2) and codes:
            return Prepared(
                kind="compile-error",
                detail=f"vm rejected source [{','.join(codes)}]",
                codes=codes,
            )
        if proc.returncode == 2 and "lang: error:" in (proc.stderr or ""):
            return Prepared(
                kind="error",
                detail=f"vm execution failed rc={proc.returncode}: "
                       f"{(proc.stderr or proc.stdout or '').strip()}",
            )
        return Prepared(kind="ran", detail="ok", result=proc)

    if engine == "lean-x64":
        script = os.environ.get("LANG_LEAN_BACKEND_SCRIPT") or os.path.join(
            ROOT, "scripts", "lean-x64-backend.py")
        if not os.path.isfile(script):
            return Prepared(kind="error",
                            detail=f"lean-x64 backend script missing: {script}")
        exe = os.path.join(workdir, "lean-x64.bin")
        cmd = [sys.executable, script, "--source", source, "-o", exe,
               "--opt", str(opt), "--lang", binary]
        try:
            proc = run_cmd(cmd, timeout=max(timeout, 300.0))
        except subprocess.TimeoutExpired:
            return Prepared(kind="error", detail="lean-x64 build timed out")
        if proc.returncode == 0:
            if not os.path.exists(exe):
                return Prepared(
                    kind="error",
                    detail=f"lean-x64 reported success but did not create {exe}",
                )
            return Prepared(kind="built", detail="ok", exe=exe)
        message = (proc.stderr or proc.stdout or "").strip()
        if proc.returncode == 3:
            return Prepared(kind="unsupported",
                            detail=f"lean-x64 subset: {message}")
        if proc.returncode == 2:
            return Prepared(
                kind="error",
                detail=f"lean-x64 environment/usage error: {message}")
        return classify_build_failure("lean-x64", proc)

    if engine not in ("direct", "llvm"):
        return Prepared(kind="error", detail=f"unknown engine {engine!r}")

    exe = os.path.join(workdir, f"{engine}.bin")
    cmd = [binary, "build", f"--backend={engine}", f"-O{opt}", source,
           "-o", exe]
    try:
        proc = run_cmd(cmd, timeout=timeout)
    except subprocess.TimeoutExpired:
        return Prepared(kind="error",
                        detail=f"{engine} build timed out")
    if proc.returncode == 0:
        if not os.path.exists(exe):
            return Prepared(
                kind="error",
                detail=f"{engine} build reported success but did not create {exe}",
            )
        return Prepared(kind="built", detail="ok", exe=exe)
    return classify_build_failure(engine, proc)


def execute_prepared(engine: str, prep: Prepared,
                     timeout: float) -> tuple[Prepared, str | None]:
    if prep.kind == "ran":
        return prep, None
    if prep.kind != "built" or prep.exe is None:
        return prep, f"{engine} was not executed ({prep.kind})"
    try:
        result = run_cmd([prep.exe], timeout=timeout)
    except subprocess.TimeoutExpired:
        return prep, f"{engine} execution timed out"
    except OSError as exc:
        return prep, f"{engine} execution failed: {exc}"
    return Prepared(kind="ran", detail="ok", result=result), None


def compare_results(first_engine: str, first: Prepared,
                    second_engine: str, second: Prepared) -> tuple[str, str]:
    a = first.result
    b = second.result
    assert a is not None and b is not None
    if a.stdout != b.stdout:
        return "fail", (
            f"stdout mismatch: {first_engine}={a.stdout!r} "
            f"{second_engine}={b.stdout!r}"
        )
    if a.returncode != b.returncode:
        return "fail", (
            f"exit mismatch: {first_engine}={a.returncode} "
            f"{second_engine}={b.returncode}"
        )
    traps_a = TRAP_RE.findall(a.stderr)
    traps_b = TRAP_RE.findall(b.stderr)
    if traps_a != traps_b:
        return "fail", (
            f"trap mismatch: {first_engine}={traps_a} "
            f"{second_engine}={traps_b}"
        )
    return "pass", "ok"


def compare_source(binary: str, source: str, workdir: str,
                   engines: tuple[str, str] = ("direct", "llvm"),
                   opt: int = 0, timeout: float = 20.0,
                   allow_unsupported: bool = False) -> tuple[str, str]:
    """Compare two engines on one source file.

    Returns (status, detail) with status in {"pass", "skip", "unsupported",
    "fail"}.
    """
    first_engine, second_engine = engines
    try:
        directives = parse_directives(source)
    except OSError as exc:
        return "fail", f"cannot read source: {exc}"
    expect_errors = directives.get("expect-error", [])
    if expect_errors:
        # Compile-error fixtures are frontend/conformance tests, not
        # executable differential inputs; never build or execute them.
        expected = ",".join(expect_errors)
        return "skip", (
            f"skip(compile-error-directive): expect-error {expected}"
        )

    first = prepare_engine(binary, first_engine, source, workdir, opt, timeout)
    second = prepare_engine(binary, second_engine, source, workdir, opt, timeout)

    both_rejected = (first.kind == "compile-error" and
                     second.kind == "compile-error")
    any_rejected = (first.kind == "compile-error" or
                    second.kind == "compile-error")

    if both_rejected:
        return "skip", (
            f"skip(compile-error): {first.detail}; {second.detail}"
        )
    if first.kind == "error" or second.kind == "error":
        detail = first.detail if first.kind == "error" else second.detail
        return "fail", detail
    if first.kind == "unsupported" or second.kind == "unsupported":
        rejected = first if first.kind == "unsupported" else second
        other = second if first.kind == "unsupported" else first
        other_engine = second_engine if first.kind == "unsupported" else first_engine
        detail = (f"{rejected.detail} (other engine {other_engine} "
                  f"{other.kind})")
        if allow_unsupported and other.kind in ("built", "ran"):
            return "unsupported", detail
        return "fail", detail
    if any_rejected:
        rejected = first if first.kind == "compile-error" else second
        built = second if first.kind == "compile-error" else first
        built_name = second_engine if first.kind == "compile-error" else first_engine
        return "fail", (
            f"compile mismatch: {rejected.detail} but "
            f"{built_name} {built.kind}"
        )
    first, err = execute_prepared(first_engine, first, timeout)
    if err is not None:
        return "fail", err
    second, err = execute_prepared(second_engine, second, timeout)
    if err is not None:
        return "fail", err
    return compare_results(first_engine, first, second_engine, second)


def compare_one(binary: str, source: str, workdir: str,
                engines: tuple[str, str] = ("direct", "llvm"),
                opt: int = 0, timeout: float = 20.0) -> tuple[bool, str]:
    """Backwards-compatible wrapper returning (ok, detail)."""
    status, detail = compare_source(binary, source, workdir, engines, opt,
                                    timeout)
    return status != "fail", detail


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(
        description="Differential harness comparing Lang execution engines.",
        usage="%(prog)s [options] [paths...]",
    )
    ap.add_argument("--bin", default=DEFAULT_BIN,
                    help=f"lang compiler binary (default: {DEFAULT_BIN})")
    ap.add_argument("--pair", "--engines", "--engine-pair", dest="pair",
                    default=DEFAULT_PAIR, metavar="A-B",
                    help="engine pair to compare: direct-llvm (default), "
                         "vm-direct, vm-llvm (separator - , : or /)")
    ap.add_argument("--corpus", action="append", default=[], metavar="NAME",
                    help="corpus preset or path; repeatable or comma-separated "
                         "(full, vm, differential, conformance, prelude)")
    ap.add_argument("--opt", "-O", type=int, choices=(0, 1, 2, 3), default=0,
                    help="optimization level passed to native builds (default: 0)")
    ap.add_argument("--timeout", type=float, default=20.0,
                    help="per-command timeout in seconds (default: 20)")
    ap.add_argument("--json", action="store_true",
                    help="print a machine-readable JSON summary on stdout")
    ap.add_argument("--list", action="store_true",
                    help="list selected fixture files and exit")
    ap.add_argument("--verbose", "-v", action="store_true",
                    help="print skip reasons and per-file details")
    ap.add_argument("--gate", action="store_true",
                    help="gate profile: full corpus, direct vs LLVM "
                         "(same as the defaults)")
    ap.add_argument("--allow-unsupported", action="store_true",
                    help="report fixtures validly rejected by the bounded "
                         "lean-x64 subset as explicit `unsupported` results "
                         "instead of failures (never grants a pass)")
    ap.add_argument("--min-passed", type=int, default=0, metavar="N",
                    help="fail when fewer than N fixtures pass (guards "
                         "full-corpus runs against an empty effective corpus)")
    ap.add_argument("paths", nargs="*", help="source files or directories")
    args = ap.parse_args(argv)

    if args.gate and not args.corpus and not args.paths:
        args.corpus = ["full"]
    try:
        engines = parse_pair(args.pair)
    except ValueError as exc:
        ap.error(str(exc))
        return 2
    if args.allow_unsupported and "lean-x64" not in engines:
        ap.error("--allow-unsupported is only valid for a pair including lean-x64")
    if args.min_passed < 0:
        ap.error("--min-passed must be non-negative")

    try:
        if args.corpus:
            selected_paths = resolve_corpus_paths(args.corpus)
            selected_paths.extend(args.paths)
        elif args.paths:
            selected_paths = list(args.paths)
        else:
            selected_paths = resolve_corpus_paths(["full"])
        files = collect_files(selected_paths)
    except ValueError as exc:
        print(f"differential: error: {exc}", file=sys.stderr)
        return 2

    if not files:
        print("differential: no input files", file=sys.stderr)
        return 1

    if args.list:
        for path in files:
            print(path)
        return 0

    if not (os.path.exists(args.bin) or shutil.which(args.bin)):
        print(f"differential: error: compiler binary not found: {args.bin}",
              file=sys.stderr)
        return 2

    passed = failed = skipped = unsupported = 0
    results: list[dict[str, str]] = []
    with tempfile.TemporaryDirectory(prefix="lang-diff-") as tmp:
        for i, path in enumerate(files):
            sub = os.path.join(tmp, str(i))
            os.makedirs(sub, exist_ok=True)
            try:
                status, detail = compare_source(
                    args.bin, path, sub, engines, args.opt, args.timeout,
                    args.allow_unsupported)
            except Exception as exc:  # pragma: no cover - harness safety
                status, detail = "fail", f"harness error: {exc}"
            if status == "skip":
                skipped += 1
                if args.verbose:
                    print(f"differential: SKIP {path}: {detail}",
                          file=sys.stderr)
            elif status == "unsupported":
                unsupported += 1
                if args.verbose:
                    print(f"differential: UNSUPPORTED {path}: {detail}",
                          file=sys.stderr)
            elif status == "pass":
                passed += 1
                if args.verbose:
                    print(f"differential: PASS {path}", file=sys.stderr)
            else:
                failed += 1
                print(f"differential: FAIL {path}: {detail}", file=sys.stderr)
            results.append({"file": path, "status": status, "detail": detail})

    if args.min_passed > 0 and passed < args.min_passed:
        failed += 1
        print(f"differential: FAIL --min-passed {args.min_passed} not met "
              f"(passed={passed})", file=sys.stderr)

    if args.json:
        payload = {
            "schema_version": 1,
            "pair": f"{engines[0]}-{engines[1]}",
            "opt": args.opt,
            "allow_unsupported": args.allow_unsupported,
            "min_passed": args.min_passed,
            "passed": passed,
            "skipped": skipped,
            "unsupported": unsupported,
            "failed": failed,
            "results": results,
        }
        print(json.dumps(payload, indent=2, sort_keys=True))
    else:
        counts = f"passed={passed} skipped={skipped} failed={failed}"
        if unsupported:
            counts += f" unsupported={unsupported}"
        print(f"differential: {'OK' if failed == 0 else 'FAILED'} "
              f"({counts})")
    return 0 if failed == 0 else 1


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
