#!/usr/bin/env python3
"""Deterministic seeded parser fuzzing for IR/codegen/linker/runtime inputs.

Builds ASan/UBSan-instrumented C harnesses for the internal frontend, IR
profile, JSON, ELF/linker/script, DWARF/backtrace-metadata and package
parsers; runs the Lean IR-JSON decoder/validator, the bounded stdlib JSON/TOML
drivers, and CLI flag/manifest/lockfile entry points over a tracked seed and
minimized-regression corpus plus seeded mutations.  Every malformed input must
return a clean rejection with a registered diagnostic/stable error (or a clean
no-diagnostic rejection where an API has no diagnostic channel), never crash,
hang, or trip sanitizers.  Deterministic properties generate valid JSON,
IR-profile, and manifest documents and assert acceptance.

Usage:
  run_parser_fuzz.py [--bin build/lang] [--cc CC] [--iterations N]
                     [--seed S] [--timeout SECONDS] [--receipt PATH]
                     [--failure-dir DIR] [--targets a,b,...] [--no-sanitize]
                     [--harness PATH] [--bt-harness PATH] [--lean LEAN]
"""
from __future__ import annotations

import argparse
import glob
import hashlib
import json
import os
import random
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
FUZZ_DIR = ROOT / "tests" / "fuzz"
CORPUS_DIR = FUZZ_DIR / "corpus_parser"
EXPECT_PATH = FUZZ_DIR / "corpus_parser_expect.json"
DIAG_RE = re.compile(r"^[ERW]\d{4}$")
DIAG_ROW_RE = re.compile(r"^\|\s*`([ERW]\d{4})`\s*\|\s*`?([A-Za-z0-9_]+)`?\s*\|")
ALPHABET = (
    b"(){}[]<>:=;,+-*/%!&|^~?.@#\"'\\\n\t "
    b"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_"
)
MAX_MUTATED = 32768
MAX_INPUT = 1024 * 1024

ALL_TARGETS = [
    "lexer", "parser", "frontend", "ownership", "ir-profile", "json",
    "link-elf", "link-script", "dwarf-eh", "dwarf-line", "dwarf-path",
    "bt-meta", "pkg-manifest", "pkg-lock", "pkg-path",
    "stdlib-json", "stdlib-toml", "ir-json", "cli",
]
C_HARNESS_TARGETS = {
    "lexer", "parser", "frontend", "ownership", "ir-profile", "json",
    "link-elf", "link-script", "dwarf-eh", "dwarf-line", "dwarf-path",
    "pkg-manifest", "pkg-lock", "pkg-path",
}
BT_TARGETS = {"bt-meta"}
STDLIB_TARGETS = {"stdlib-json", "stdlib-toml"}
LEAN_TARGETS = {"ir-json"}
CLI_TARGETS = {"cli"}
LINK_CODES = {
    "ok", "invalid", "nomem", "too_large", "bad_elf", "unsupported",
    "undefined", "duplicate", "reloc", "range", "io", "unavailable", "unknown",
}
STDLIB_OK = "ok"

C_HARNESS_SOURCES = (
    ["tests/fuzz/parser_fuzz_harness.c"]
    + sorted(glob.glob("src/frontend/*.c"))
    + sorted(glob.glob("src/query/*.c"))
    + sorted(glob.glob("src/store/*.c"))
    + sorted(glob.glob("src/ir/*.c"))
    + ["src/lsp/json.c"]
    + sorted(glob.glob("src/pkg/*.c"))
    + ["src/store/sha256.c", "src/check/ownership.c",
       "src/build/link_pipeline.c", "src/backend/elf_exec.c",
       "src/backend/size_pass.c", "src/backend/dwarf_info.c",
       "src/backend/dwarf_line.c"]
)
BT_HARNESS_SOURCES = ["tests/fuzz/bt_meta_harness.c"]

COMMON_FLAGS = [
    "-std=c11", "-Isrc", "-D_POSIX_C_SOURCE=200809L",
    "-D_DEFAULT_SOURCE=1", "-DLANG_VERSION=\"0.0.1-scaffold\"",
    "-Wall", "-Wextra", "-Wpedantic", "-Wshadow", "-Wconversion",
    "-Wcast-qual", "-Wstrict-prototypes", "-Wmissing-prototypes", "-Wvla",
    "-Wformat=2", "-fno-common", "-Werror=implicit-function-declaration",
    "-Werror",
]


class ToolError(Exception):
    pass


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def sha256_file(path: Path) -> str:
    return sha256_bytes(path.read_bytes())


def registry_codes() -> set[str]:
    text = (ROOT / "spec" / "diagnostics.md").read_text(encoding="utf-8")
    return {m.group(1) for line in text.splitlines()
            if (m := DIAG_ROW_RE.match(line.strip()))}


def compiler_candidates(cc_arg: str | None) -> tuple[list[str], bool]:
    explicit = cc_arg or os.environ.get("CC")
    if explicit:
        if shutil.which(explicit) is None and not os.path.isfile(explicit):
            raise ToolError(f"compiler not found: {explicit}")
        return [explicit], True
    candidates: list[str] = []
    for name in ("clang", "gcc", "cc"):
        found = shutil.which(name)
        if found and found not in candidates:
            candidates.append(found)
    for path in ("/usr/bin/clang", "/usr/bin/gcc", "/usr/bin/cc"):
        if os.path.isfile(path) and path not in candidates:
            candidates.append(path)
    if not candidates:
        raise ToolError("no C compiler found (tried clang, gcc, cc)")
    return candidates, False


def compiler_version(cc: str) -> str:
    try:
        proc = subprocess.run([cc, "--version"], text=True,
                              stdout=subprocess.PIPE,
                              stderr=subprocess.STDOUT, timeout=20)
    except (OSError, subprocess.TimeoutExpired) as exc:
        raise ToolError(f"cannot run compiler {cc}: {exc}") from exc
    if proc.returncode != 0:
        raise ToolError(f"compiler {cc} --version failed: {proc.stdout}")
    return proc.stdout.splitlines()[0] if proc.stdout else ""


def probe_sanitizer(cc: str, build_dir: Path, sanitize: bool) -> None:
    if not sanitize:
        return
    build_dir.mkdir(parents=True, exist_ok=True)
    probe_c = build_dir / "sanitizer_probe.c"
    probe_bin = build_dir / "sanitizer_probe"
    probe_c.write_text("int main(void) { return 0; }\n", encoding="utf-8")
    cmd = [cc, "-std=c11", "-O0", "-fsanitize=address,undefined",
           "-fno-omit-frame-pointer", str(probe_c), "-o", str(probe_bin)]
    proc = subprocess.run(cmd, text=True, stdout=subprocess.PIPE,
                          stderr=subprocess.PIPE, timeout=60)
    if proc.returncode != 0:
        raise ToolError(
            f"compiler {cc} cannot build an ASan/UBSan binary; install the "
            f"sanitizer runtime or pass --no-sanitize explicitly:\n"
            f"{proc.stderr.strip()}")
    env = os.environ.copy()
    env["ASAN_OPTIONS"] = "detect_leaks=1:abort_on_error=1"
    env["UBSAN_OPTIONS"] = "halt_on_error=1:print_stacktrace=1"
    run = subprocess.run([str(probe_bin)], stdout=subprocess.PIPE,
                         stderr=subprocess.PIPE, env=env, timeout=30)
    if run.returncode != 0:
        raise ToolError(
            f"ASan/UBSan probe binary failed to run (rc={run.returncode}): "
            f"{run.stderr.decode('utf-8', 'replace').strip()}")


def build_c_harness(cc: str, build_dir: Path, sanitize: bool, name: str,
                    sources: list[str], libs: list[str]) -> Path:
    source_hashes = []
    for rel in sources:
        p = ROOT / rel
        if not p.is_file():
            raise ToolError(f"missing harness source: {rel}")
        source_hashes.append(rel + ":" + sha256_file(p))
    flags = list(COMMON_FLAGS)
    if "clang" in Path(cc).name:
        flags += ["-Wno-error=sign-conversion",
                  "-Wno-error=missing-format-attribute",
                  "-Wno-error=format-nonliteral"]
    if sanitize:
        flags += ["-O0", "-g", "-fsanitize=address,undefined",
                  "-fno-omit-frame-pointer"]
    else:
        flags += ["-O0"]
    digest = sha256_bytes(
        ("\n".join(source_hashes) + "\n" + " ".join(flags) + "\n" +
         compiler_version(cc) + "\n" + " ".join(libs)).encode("utf-8")
    )[:20]
    out = build_dir / f"{name}-{digest}"
    if out.is_file() and os.access(out, os.X_OK):
        return out
    build_dir.mkdir(parents=True, exist_ok=True)
    tmp = out.with_name(out.name + f".tmp.{os.getpid()}")
    cmd = [cc, *flags, *sources, *libs, "-o", str(tmp)]
    proc = subprocess.run(cmd, cwd=str(ROOT), text=True,
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                          timeout=300)
    if proc.returncode != 0:
        if tmp.exists():
            tmp.unlink()
        raise ToolError(
            "harness compilation failed (" + name + "):\n" +
            proc.stdout + proc.stderr)
    tmp.replace(out)
    return out


def build_stdlib_driver(lang: Path, out_dir: Path) -> Path:
    src = FUZZ_DIR / "stdlib_parser_driver.lore"
    if not src.is_file():
        raise ToolError(f"missing stdlib fuzz driver: {src}")
    if not lang.is_file():
        raise ToolError(f"compiler binary not found: {lang}")
    digest = sha256_bytes(
        (sha256_file(src) + sha256_file(lang) + "".join(
            sha256_file(p) for p in sorted((ROOT / "stdlib").glob("*.lore"))
        )).encode("utf-8")
    )[:16]
    out = out_dir / f"stdlib_parser_driver-{digest}"
    if out.is_file() and os.access(out, os.X_OK):
        return out
    out_dir.mkdir(parents=True, exist_ok=True)
    tmp = out.with_name(out.name + f".tmp.{os.getpid()}")
    proc = subprocess.run([str(lang), "build", str(src), "-o", str(tmp)],
                          cwd=str(ROOT), text=True, stdout=subprocess.PIPE,
                          stderr=subprocess.PIPE, timeout=120)
    if proc.returncode != 0:
        if tmp.exists():
            tmp.unlink()
        raise ToolError(
            "stdlib fuzz driver build failed:\n" + proc.stdout + proc.stderr)
    tmp.replace(out)
    return out


def resolve_lean(lean_arg: str | None) -> str:
    if lean_arg:
        if shutil.which(lean_arg) is None and not os.path.isfile(lean_arg):
            raise ToolError(f"Lean binary not found: {lean_arg}")
        return lean_arg
    if os.environ.get("LANG_LEAN"):
        lean = os.environ["LANG_LEAN"]
        if shutil.which(lean) is None and not os.path.isfile(lean):
            raise ToolError(f"LANG_LEAN binary not found: {lean}")
        return lean
    proc = subprocess.run(
        [sys.executable, str(ROOT / "scripts" / "proof_audit.py"),
         "--print-lean"],
        cwd=str(ROOT), text=True, stdout=subprocess.PIPE,
        stderr=subprocess.PIPE, timeout=30)
    if proc.returncode != 0 or not proc.stdout.strip():
        raise ToolError(
            "pinned Lean toolchain unavailable for ir-json decoder fuzzing "
            "(run make proof-audit / install proofs/lean/lean-toolchain, or "
            "pass --lean): " + proc.stderr.strip())
    return proc.stdout.strip()


def prepare_lean_runner(lean: str, build_dir: Path, env: dict[str, str]) -> dict:
    run_dir = build_dir / "lean-run"
    run_dir.mkdir(parents=True, exist_ok=True)
    src_ir = ROOT / "proofs" / "lean" / "IrJson.lean"
    src_cli = ROOT / "proofs" / "lean" / "IrJsonCli.lean"
    dst_ir = run_dir / "IrJson.lean"
    dst_cli = run_dir / "IrJsonCli.lean"
    dst_olean = run_dir / "IrJson.olean"
    ir_bytes = src_ir.read_bytes()
    cli_bytes = src_cli.read_bytes()
    if not dst_ir.is_file() or dst_ir.read_bytes() != ir_bytes:
        dst_ir.write_bytes(ir_bytes)
    if not dst_cli.is_file() or dst_cli.read_bytes() != cli_bytes:
        dst_cli.write_bytes(cli_bytes)
    if (not dst_olean.is_file() or
            dst_olean.stat().st_mtime < dst_ir.stat().st_mtime):
        proc = subprocess.run(
            [lean, "-o", dst_olean.name, dst_ir.name],
            cwd=str(run_dir), text=True, stdout=subprocess.PIPE,
            stderr=subprocess.PIPE, timeout=180,
            env={**env, "LEAN_PATH": "."})
        if proc.returncode != 0:
            raise ToolError(
                "failed to compile IrJson.lean with pinned Lean:\n" +
                proc.stdout + proc.stderr)
    return {
        "dir": str(run_dir),
        "cmd": [lean, "--run", dst_cli.name],
        "env": {**env, "LEAN_PATH": "."},
    }


def read_expectations() -> dict:
    if not EXPECT_PATH.is_file():
        raise ToolError(f"missing corpus expectation manifest: {EXPECT_PATH}")
    doc = json.loads(EXPECT_PATH.read_text(encoding="utf-8"))
    if doc.get("schema_version") != 1 or not isinstance(doc.get("cases"), dict):
        raise ToolError(f"invalid corpus expectation manifest: {EXPECT_PATH}")
    return doc["cases"]


def corpus_files(target: str) -> list[Path]:
    d = CORPUS_DIR / target
    if not d.is_dir():
        raise ToolError(f"missing corpus directory for target {target}: {d}")
    files = sorted(p for p in d.iterdir()
                   if p.is_file() and not p.name.startswith("."))
    if not files:
        raise ToolError(f"empty corpus directory for target {target}: {d}")
    return files


def load_specials() -> dict[str, list[bytes]]:
    """Seeds for binary/structured targets that are generated from tracked
    inputs (object files and metadata sections) plus tracked corpus seeds."""
    seeds: dict[str, list[bytes]] = {}
    for target in ALL_TARGETS:
        if target in CLI_TARGETS:
            continue
        if target == "link-script":
            object_seed = CORPUS_DIR / "link-elf" / "hello.o"
            if not object_seed.is_file():
                raise ToolError(
                    f"missing link-script aux object seed: {object_seed}")
            continue
        d = CORPUS_DIR / target
        if d.is_dir():
            seeds[target] = [p.read_bytes() for p in corpus_files(target)]
    return seeds


def mutate_bytes(data: bytes, rng: random.Random,
                 seed_pool: list[bytes]) -> bytes:
    out = bytearray(data[:MAX_MUTATED])
    ops = rng.randint(1, 8)
    for _ in range(ops):
        op = rng.randrange(8)
        if op == 0 and out:
            i = rng.randrange(len(out))
            out[i] ^= 1 << rng.randrange(8)
        elif op == 1 and out:
            i = rng.randrange(len(out))
            del out[i:i + rng.randint(1, 16)]
        elif op == 2:
            i = rng.randrange(len(out) + 1)
            chunk = bytes(rng.choice(ALPHABET)
                          for _ in range(rng.randint(1, 16)))
            out[i:i] = chunk
        elif op == 3:
            i = rng.randrange(len(out) + 1)
            chunk = bytes(rng.randrange(256)
                          for _ in range(rng.randint(1, 8)))
            out[i:i] = chunk
        elif op == 4 and out:
            i = rng.randrange(len(out))
            j = min(len(out), i + rng.randint(1, 64))
            out[i:i] = out[i:j]
        elif op == 5 and out:
            out = out[:rng.randrange(len(out))]
        elif op == 6 and out:
            i = rng.randrange(len(out))
            out[i] = 0
        elif op == 7 and seed_pool:
            other = seed_pool[rng.randrange(len(seed_pool))]
            if other:
                i = rng.randrange(len(out) + 1) if out else 0
                a = rng.randrange(len(other))
                b = min(len(other), a + rng.randint(1, 64))
                out[i:i] = other[a:b]
        if len(out) > MAX_MUTATED:
            out = out[:MAX_MUTATED]
    return bytes(out)


def mutate_args(args: list[str], rng: random.Random,
                pool: list[list[str]]) -> list[str]:
    out = list(args)
    tokens = ["--json", "--bogus", "--help", "--check", "--emit=ir",
              "--emit=obj", "--target=aarch64-linux-gnu", "--layout=compact",
              "--no-cache", "-T", "-o", "", "x.lore", "tests"]
    for _ in range(rng.randint(1, 4)):
        op = rng.randrange(6)
        if op == 0 and out:
            del out[rng.randrange(len(out))]
        elif op == 1 and out:
            i = rng.randrange(len(out))
            s = out[i]
            if s:
                k = rng.randrange(len(s))
                out[i] = s[:k] + chr(rng.randint(32, 126)) + s[k + 1:]
            else:
                out[i] = rng.choice(tokens)
        elif op == 2:
            i = rng.randrange(len(out) + 1)
            out.insert(i, rng.choice(tokens))
        elif op == 3 and out:
            out.insert(rng.randrange(len(out)), out[rng.randrange(len(out))])
        elif op == 4 and out:
            i = rng.randrange(len(out))
            out[i] = rng.choice(tokens)
        elif op == 5 and pool:
            other = pool[rng.randrange(len(pool))]
            if other and rng.random() < 0.5:
                out = list(other)
                if out:
                    del out[rng.randrange(len(out))]
        if len(out) > 64:
            out = out[:64]
    return [s[:128] for s in out]


def run_harness_case(harness: Path, target: str, input_path: Path,
                     tmpdir: Path, aux: Path | None, timeout: float,
                     env: dict[str, str]) -> tuple[str, str]:
    cmd = [str(harness), "--target", target, "--input", str(input_path),
           "--tmpdir", str(tmpdir)]
    if aux is not None:
        cmd += ["--aux", str(aux)]
    try:
        proc = subprocess.run(cmd, text=True, stdout=subprocess.PIPE,
                              stderr=subprocess.PIPE, timeout=timeout,
                              env=env)
    except subprocess.TimeoutExpired:
        return "failure", "timeout"
    if proc.returncode != 0:
        return "failure", (f"harness rc={proc.returncode}: "
                           f"{proc.stderr.strip()[:200]}")
    lines = [ln for ln in proc.stdout.splitlines() if ln.strip()]
    if len(lines) != 1:
        return "failure", f"harness stdout not single line: {proc.stdout!r}"
    m = re.fullmatch(r"status=(accept|reject) code=(\S+)", lines[0])
    if not m:
        return "failure", f"malformed harness status line: {lines[0]!r}"
    return m.group(1), m.group(2)


def run_bt_case(harness: Path, input_path: Path, timeout: float,
                env: dict[str, str]) -> tuple[str, str]:
    cmd = [str(harness), "--input", str(input_path)]
    try:
        proc = subprocess.run(cmd, text=True, stdout=subprocess.PIPE,
                              stderr=subprocess.PIPE, timeout=timeout,
                              env=env)
    except subprocess.TimeoutExpired:
        return "failure", "timeout"
    if proc.returncode != 0:
        return "failure", (f"bt harness rc={proc.returncode}: "
                           f"{proc.stderr.strip()[:200]}")
    lines = [ln for ln in proc.stdout.splitlines() if ln.strip()]
    if len(lines) != 1:
        return "failure", f"bt harness stdout not single line: {proc.stdout!r}"
    m = re.fullmatch(r"status=(accept|reject) code=(\S+)", lines[0])
    if not m:
        return "failure", f"malformed bt harness status line: {lines[0]!r}"
    return m.group(1), m.group(2)


def run_lean_case(lean_runner: dict, data: bytes, timeout: float,
                  base_env: dict[str, str]) -> tuple[str, str]:
    try:
        proc = subprocess.run(lean_runner["cmd"], input=data,
                              cwd=lean_runner["dir"],
                              env={**base_env, **lean_runner["env"]},
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                              timeout=max(timeout, 10.0))
    except subprocess.TimeoutExpired:
        return "failure", "timeout"
    if proc.returncode == 0:
        return "accept", "none"
    if proc.returncode == 1:
        err = proc.stderr.decode("utf-8", "replace").strip()
        if not err:
            return "failure", "lean rejected without an error message"
        return "reject", "none:" + err.splitlines()[0][:120]
    return "failure", (f"lean rc={proc.returncode}: "
                       f"{proc.stderr.decode('utf-8', 'replace')[:200]}")


def run_stdlib_case(driver: Path, input_path: Path, timeout: float,
                    base_env: dict[str, str]) -> tuple[str, str]:
    try:
        proc = subprocess.run(
            [str(driver), str(input_path)], text=True,
            stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            timeout=timeout, env=base_env)
    except subprocess.TimeoutExpired:
        return "failure", "timeout"
    if proc.returncode != 0:
        return "failure", (f"stdlib driver rc={proc.returncode}: "
                           f"{proc.stderr.strip()[:200]}")
    if len(proc.stdout) > MAX_INPUT:
        return "failure", "stdlib driver output too large"
    return "accept", "none"


CLI_FIXTURE_PATHS = [
    "tests/conformance/hello.lore",
    "tests/vm/hello.lore",
    "tests/tools/formatted.lore",
    "tests/tools/doc/audit_justified.lore",
    "tests/cli/fixtures/reports/proof-audit.json",
    "tests/verify/proved.lore",
    "stdlib/math.lore",
    "tests/pkg/fixtures/basic",
]


def prepare_cli_workdir(dest: Path) -> None:
    for rel in CLI_FIXTURE_PATHS:
        src = ROOT / rel
        target = dest / rel
        target.parent.mkdir(parents=True, exist_ok=True)
        if src.is_dir():
            shutil.copytree(src, target,
                            symlinks=True, dirs_exist_ok=True)
        else:
            shutil.copy2(src, target)


def run_cli_case(lang: Path, args: list[str], timeout: float,
                 tmp_root: Path, env_base: dict[str, str]) -> tuple[str, str]:
    with tempfile.TemporaryDirectory(prefix="cli-", dir=tmp_root) as td:
        work = Path(td) / "work"
        work.mkdir()
        prepare_cli_workdir(work)
        env = {
            **env_base,
            "LANG_STORE": os.path.join(td, "store"),
            "LANG_TEST_CACHE": os.path.join(td, "test-cache"),
        }
        try:
            proc = subprocess.run(
                [str(lang), *args], cwd=str(work), text=True,
                stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                timeout=timeout, env=env)
        except subprocess.TimeoutExpired:
            return "failure", "timeout"
    if proc.returncode < 0:
        return "failure", f"signal {-proc.returncode}"
    if proc.returncode not in (0, 1, 2):
        return "failure", f"unexpected exit code {proc.returncode}"
    if len(proc.stdout) > MAX_INPUT or len(proc.stderr) > MAX_INPUT:
        return "failure", "cli output too large"
    if "E0000" in proc.stdout or "E0000" in proc.stderr:
        return "failure", "internal error E0000"
    return "accept", "none"


def validate_code(target: str, status: str, code: str,
                  registered: set[str]) -> str | None:
    if code.startswith("none:"):
        code = "none"
    if status == "failure":
        return code
    if code == "none":
        if status == "reject" and target in {
                "lexer", "parser", "frontend", "ownership", "ir-profile"}:
            return f"{target} rejected without a registered diagnostic"
        return None
    if DIAG_RE.match(code):
        if code == "E0000":
            return "malformed input triggered internal error E0000"
        if code not in registered:
            return f"unregistered diagnostic code {code}"
        return None
    if target in {"link-elf", "link-script"} and code in LINK_CODES:
        return None
    return f"unexpected status code {code!r} for target {target}"


def deterministic_rng(seed: int, key: str) -> random.Random:
    h = int(hashlib.sha256(key.encode("utf-8")).hexdigest()[:16], 16)
    return random.Random(((seed & 0xffffffff) << 64) ^ h)


def make_json_value(rng: random.Random, depth: int = 0):
    if depth >= 4:
        kind = rng.randrange(3)
    else:
        kind = rng.randrange(6)
    if kind == 0:
        return rng.randint(-1000, 1000)
    if kind == 1:
        return rng.choice([True, False, None])
    if kind == 2:
        return "".join(rng.choice("abcXYZ019 _-") for _ in range(rng.randint(0, 12)))
    if kind == 3:
        return [make_json_value(rng, depth + 1)
                for _ in range(rng.randint(0, 4))]
    if kind == 4:
        return {f"k{i}": make_json_value(rng, depth + 1)
                for i in range(rng.randint(0, 4))}
    return float(rng.randint(-100, 100)) / 4.0


class Runner:
    def __init__(self, args):
        self.args = args
        self.bin = Path(args.bin)
        if not self.bin.is_absolute():
            self.bin = ROOT / self.bin
        self.build_dir = Path(args.build_dir)
        if not self.build_dir.is_absolute():
            self.build_dir = ROOT / self.build_dir
        self.registered = registry_codes()
        self.expect = read_expectations()
        self.tmp_root = Path(tempfile.mkdtemp(prefix="lore-parser-fuzz-"))
        self.env = os.environ.copy()
        self.env["ASAN_OPTIONS"] = (
            "detect_leaks=1:abort_on_error=1:detect_stack_use_after_return=1")
        self.env["UBSAN_OPTIONS"] = "halt_on_error=1:print_stacktrace=1"
        self.failures: list[dict] = []
        self.runs = 0
        self.targets = self.select_targets()
        self.c_harness: Path | None = None
        self.bt_harness: Path | None = None
        self.stdlib_driver: Path | None = None
        self.lean_runner: dict | None = None
        self.property_receipts: list[dict] = []
        self.cc: str | None = None

    def select_targets(self) -> list[str]:
        if not self.args.targets:
            return list(ALL_TARGETS)
        wanted = [t.strip() for t in self.args.targets.split(",") if t.strip()]
        for t in wanted:
            if t not in ALL_TARGETS:
                raise ToolError(f"unknown target: {t}")
        return wanted

    def close(self) -> None:
        shutil.rmtree(self.tmp_root, ignore_errors=True)

    def ensure_compiler(self) -> str:
        if self.cc is not None:
            return self.cc
        candidates, explicit = compiler_candidates(self.args.cc)
        failures = []
        sanitize = not self.args.no_sanitize
        for cc in candidates:
            try:
                probe_sanitizer(cc, self.build_dir, sanitize)
                self.cc = cc
                return cc
            except ToolError as exc:
                failures.append(str(exc))
                if explicit:
                    break
        raise ToolError(
            "no usable C compiler found for parser fuzzing:\n" +
            "\n".join(failures))

    def ensure_c_harness(self) -> Path:
        if self.args.harness:
            p = Path(self.args.harness)
            if not p.is_absolute():
                p = ROOT / p
            if not p.is_file() or not os.access(p, os.X_OK):
                raise ToolError(f"harness binary not found/executable: {p}")
            return p
        if self.c_harness is None:
            cc = self.ensure_compiler()
            self.c_harness = build_c_harness(
                cc, self.build_dir, not self.args.no_sanitize,
                "parser_fuzz_harness", C_HARNESS_SOURCES,
                ["-lcrypto", "-lz", "-pthread"])
        return self.c_harness

    def ensure_bt_harness(self) -> Path:
        if self.args.bt_harness:
            p = Path(self.args.bt_harness)
            if not p.is_absolute():
                p = ROOT / p
            if not p.is_file() or not os.access(p, os.X_OK):
                raise ToolError(f"bt harness binary not found/executable: {p}")
            return p
        if self.bt_harness is None:
            cc = self.ensure_compiler()
            self.bt_harness = build_c_harness(
                cc, self.build_dir, not self.args.no_sanitize,
                "bt_meta_harness", BT_HARNESS_SOURCES, [])
        return self.bt_harness

    def ensure_stdlib_driver(self) -> Path:
        if self.stdlib_driver is None:
            self.stdlib_driver = build_stdlib_driver(
                self.bin, self.build_dir / "stdlib-driver")
        return self.stdlib_driver

    def ensure_lean_runner(self) -> dict:
        if self.lean_runner is None:
            lean = resolve_lean(self.args.lean)
            self.lean_runner = prepare_lean_runner(
                lean, self.build_dir, self.env)
        return self.lean_runner

    def record_failure(self, target: str, phase: str, data: bytes | None,
                       reason: str, detail: str, iteration: int | None = None,
                       name: str | None = None) -> None:
        digest = sha256_bytes(data) if data is not None else (
            sha256_bytes(reason.encode("utf-8")))
        entry = {
            "target": target,
            "phase": phase,
            "reason": reason,
            "detail": detail.replace(str(self.tmp_root), "<tmp>")[:400],
        }
        if iteration is not None:
            entry["iteration"] = iteration
        if name is not None:
            entry["case"] = name
        if data is not None:
            entry["sha256"] = digest
            if self.args.failure_dir:
                fdir = Path(self.args.failure_dir)
                if not fdir.is_absolute():
                    fdir = ROOT / fdir
                fdir.mkdir(parents=True, exist_ok=True)
                (fdir / f"{target}-{digest}.bin").write_bytes(data)
        self.failures.append(entry)
        print(f"parser-fuzz: FAIL {target} {phase} {reason} "
              f"{detail[:160]}", file=sys.stderr)

    def check_result(self, target: str, status: str, code: str) -> bool:
        if status == "failure":
            return False
        problem = validate_code(target, status, code, self.registered)
        if problem is not None:
            return False
        return True

    def run_one(self, target: str, input_path: Path, data: bytes | None,
                phase: str, iteration: int | None = None,
                name: str | None = None) -> tuple[str, str]:
        if target in C_HARNESS_TARGETS:
            harness = self.ensure_c_harness()
            with tempfile.TemporaryDirectory(
                    prefix="case-", dir=self.tmp_root) as td:
                aux = None
                if target == "link-script":
                    aux = CORPUS_DIR / "link-elf" / "hello.o"
                status, code = run_harness_case(
                    harness, target, input_path, Path(td), aux,
                    self.args.timeout, self.env)
        elif target in BT_TARGETS:
            harness = self.ensure_bt_harness()
            status, code = run_bt_case(
                harness, input_path, self.args.timeout, self.env)
        elif target in STDLIB_TARGETS:
            driver = self.ensure_stdlib_driver()
            status, code = run_stdlib_case(
                driver, input_path, self.args.timeout, self.env)
        elif target in LEAN_TARGETS:
            if data is None:
                data = input_path.read_bytes()
            lean_runner = self.ensure_lean_runner()
            status, code = run_lean_case(
                lean_runner, data, self.args.timeout, self.env)
        else:
            raise ToolError(f"unhandled target: {target}")
        self.runs += 1
        if status == "failure":
            self.record_failure(target, phase, data, "crash_or_timeout",
                                code, iteration, name)
            return status, code
        problem = validate_code(target, status, code, self.registered)
        if problem is not None:
            self.record_failure(target, phase, data, "invalid_diagnostic",
                                problem, iteration, name)
        return status, code

    def regression(self) -> None:
        for target in self.targets:
            if target in CLI_TARGETS:
                self.regression_cli()
                continue
            files = corpus_files(target)
            expected = self.expect.get(target)
            if not isinstance(expected, dict):
                raise ToolError(
                    f"expectation manifest missing target {target}")
            for path in files:
                if path.name not in expected:
                    raise ToolError(
                        f"corpus case {target}/{path.name} missing from "
                        f"{EXPECT_PATH.name}")
                want = expected[path.name]
                data = path.read_bytes()
                if want == STDLIB_OK:
                    status, code = self.run_one(
                        target, path, data, "regression", name=path.name)
                    if status != "accept":
                        self.record_failure(
                            target, "regression", data, "unexpected_reject",
                            f"{path.name}: status={status} code={code}",
                            name=path.name)
                    continue
                status, code = self.run_one(
                    target, path, data, "regression", name=path.name)
                if status != want:
                    self.record_failure(
                        target, "regression", data, "wrong_expectation",
                        f"{path.name}: want {want}, got {status}", name=path.name)

    def regression_cli(self) -> None:
        args_doc = CORPUS_DIR / "cli" / "args.json"
        if not args_doc.is_file():
            raise ToolError(f"missing CLI seed vector file: {args_doc}")
        seeds = json.loads(args_doc.read_text(encoding="utf-8"))
        if not isinstance(seeds, list) or not seeds:
            raise ToolError(f"invalid CLI seed vector file: {args_doc}")
        for idx, args in enumerate(seeds):
            if not isinstance(args, list) or not all(
                    isinstance(x, str) for x in args):
                raise ToolError(f"invalid CLI seed vector at index {idx}")
            status, code = run_cli_case(
                self.bin, args, self.args.timeout, self.tmp_root, self.env)
            self.runs += 1
            if status != "accept":
                self.record_failure(
                    "cli", "regression", None, "cli_failure",
                    f"seed {idx} {args!r}: {code}", name=f"seed-{idx}")

    def fuzz(self) -> None:
        seed_pool = load_specials()
        for ti, target in enumerate(self.targets):
            if target in CLI_TARGETS:
                self.fuzz_cli()
                continue
            pool = seed_pool.get(target)
            if pool is None:
                pool = [p.read_bytes() for p in corpus_files(target)]
            rng = deterministic_rng(self.args.seed, target)
            for i in range(self.args.iterations):
                base = pool[rng.randrange(len(pool))]
                data = mutate_bytes(base, rng, pool)
                with tempfile.TemporaryDirectory(
                        prefix="mut-", dir=self.tmp_root) as td:
                    path = Path(td) / "case.bin"
                    path.write_bytes(data)
                    phase = f"fuzz-{self.args.seed}-{i}"
                    status, code = self.run_one(
                        target, path, data, phase, iteration=i)
                    if status == "reject" and target in {
                            "lexer", "parser", "frontend", "ownership",
                            "ir-profile"} and code == "none":
                        self.record_failure(
                            target, phase, data, "unregistered_rejection",
                            "rejected without registered diagnostic", i)

    def fuzz_cli(self) -> None:
        args_doc = CORPUS_DIR / "cli" / "args.json"
        seeds = json.loads(args_doc.read_text(encoding="utf-8"))
        rng = deterministic_rng(self.args.seed, "cli")
        for i in range(self.args.iterations):
            base = seeds[rng.randrange(len(seeds))]
            argv = mutate_args(base, rng, seeds)
            status, code = run_cli_case(
                self.bin, argv, self.args.timeout, self.tmp_root, self.env)
            self.runs += 1
            if status != "accept":
                self.record_failure(
                    "cli", f"fuzz-{self.args.seed}-{i}", None, "cli_failure",
                    f"{argv!r}: {code}")
            # Re-run determinism property for a subset of fuzz vectors.
            if i < max(1, self.args.iterations // 2):
                status2, code2 = run_cli_case(
                    self.bin, argv, self.args.timeout, self.tmp_root,
                    self.env)
                if (status, code) != (status2, code2):
                    self.record_failure(
                        "cli", f"fuzz-{self.args.seed}-{i}", None,
                        "nondeterministic_cli",
                        f"{argv!r}: {status}/{code} vs {status2}/{code2}")

    def properties(self) -> None:
        # Generated valid JSON must be accepted by the C JSON parser and the
        # bounded stdlib driver; appending garbage must be rejected by C.
        if "json" in self.targets:
            rng = deterministic_rng(self.args.seed, "property-json")
            digest = hashlib.sha256()
            count = max(1, self.args.iterations)
            for i in range(count):
                value = make_json_value(rng)
                text = json.dumps(value, separators=(",", ":")).encode(
                    "utf-8")
                digest.update(text)
                with tempfile.TemporaryDirectory(
                        prefix="prop-json-", dir=self.tmp_root) as td:
                    path = Path(td) / "valid.json"
                    path.write_bytes(text)
                    status, code = self.run_one(
                        "json", path, text, "property-json-valid", i)
                    if status != "accept":
                        self.record_failure(
                            "json", f"property-{self.args.seed}-{i}", text,
                            "property_valid_rejected",
                            f"valid generated JSON rejected: {status} {code}",
                            i)
                    bad = text + b" x"
                    path.write_bytes(bad)
                    status, code = self.run_one(
                        "json", path, bad, "property-json-trailing", i)
                    if status != "reject":
                        self.record_failure(
                            "json", f"property-{self.args.seed}-{i}", bad,
                            "property_malformed_accepted",
                            f"trailing-garbage JSON accepted: {status} {code}",
                            i)
            self.property_receipts.append({
                "kind": "generated-valid-json", "seed": self.args.seed,
                "cases": count, "corpus_sha256": digest.hexdigest(),
            })
        if "stdlib-json" in self.targets:
            rng = deterministic_rng(self.args.seed, "property-stdlib-json")
            digest = hashlib.sha256()
            count = max(1, self.args.iterations)
            driver = self.ensure_stdlib_driver()
            for i in range(count):
                text = json.dumps(
                    make_json_value(rng), separators=(",", ":")).encode(
                        "utf-8")
                digest.update(text)
                with tempfile.TemporaryDirectory(
                        prefix="prop-sjson-", dir=self.tmp_root) as td:
                    path = Path(td) / "valid.json"
                    path.write_bytes(text)
                    status, code = run_stdlib_case(
                        driver, path, self.args.timeout, self.env)
                    self.runs += 1
                    if status != "accept":
                        self.record_failure(
                            "stdlib-json",
                            f"property-{self.args.seed}-{i}", text,
                            "property_stdlib_json_failure", code, i)
            self.property_receipts.append({
                "kind": "stdlib-json-valid", "seed": self.args.seed,
                "cases": count, "corpus_sha256": digest.hexdigest(),
            })
        if "ir-profile" in self.targets:
            rng = deterministic_rng(self.args.seed, "property-ir-profile")
            digest = hashlib.sha256()
            count = max(1, self.args.iterations)
            for i in range(count):
                fn = f"f{rng.randrange(1000)}"
                labels = sorted(set(rng.randint(0, 50)
                                    for _ in range(rng.randint(1, 4))))
                lines = ["lore-ir-profile v1", f"function {fn}",
                         f"entry {rng.randint(0, 1000)}"]
                for lab in labels:
                    lines.append(f"block {lab} {rng.randint(0, 1000)}")
                lines.append("end")
                text = ("\n".join(lines) + "\n").encode("utf-8")
                digest.update(text)
                with tempfile.TemporaryDirectory(
                        prefix="prop-prof-", dir=self.tmp_root) as td:
                    path = Path(td) / "valid.prof"
                    path.write_bytes(text)
                    status, code = self.run_one(
                        "ir-profile", path, text, "property-profile-valid", i)
                    if status != "accept":
                        self.record_failure(
                            "ir-profile", f"property-{self.args.seed}-{i}",
                            text, "property_valid_rejected",
                            f"valid generated profile rejected: {status} {code}",
                            i)
                    bad = text.replace(b"lore-ir-profile v1",
                                       b"lore-ir-profile v2")
                    path.write_bytes(bad)
                    status, code = self.run_one(
                        "ir-profile", path, bad, "property-profile-version", i)
                    if status != "reject":
                        self.record_failure(
                            "ir-profile", f"property-{self.args.seed}-{i}",
                            bad, "property_malformed_accepted",
                            f"bad profile version accepted: {status} {code}", i)
            self.property_receipts.append({
                "kind": "generated-ir-profile", "seed": self.args.seed,
                "cases": count, "corpus_sha256": digest.hexdigest(),
            })
        if "pkg-manifest" in self.targets:
            rng = deterministic_rng(self.args.seed, "property-pkg-manifest")
            digest = hashlib.sha256()
            count = max(1, self.args.iterations)
            for i in range(count):
                name = f"pkg{rng.randrange(10000)}"
                ver = f"{rng.randint(0, 9)}.{rng.randint(0, 20)}.{rng.randint(0, 99)}"
                text = (f'schema_version = 1\nname = "{name}"\n'
                        f'version = "{ver}"\n'
                        f'features = ["a", "b"]\n').encode("utf-8")
                digest.update(text)
                with tempfile.TemporaryDirectory(
                        prefix="prop-man-", dir=self.tmp_root) as td:
                    path = Path(td) / "lang.toml"
                    path.write_bytes(text)
                    status, code = self.run_one(
                        "pkg-manifest", path, text, "property-manifest-valid",
                        i)
                    if status != "accept":
                        self.record_failure(
                            "pkg-manifest", f"property-{self.args.seed}-{i}",
                            text, "property_valid_rejected",
                            f"valid generated manifest rejected: {status} {code}",
                            i)
            self.property_receipts.append({
                "kind": "generated-pkg-manifest", "seed": self.args.seed,
                "cases": count, "corpus_sha256": digest.hexdigest(),
            })

    def write_receipt(self) -> dict:
        ok = not self.failures
        doc = {
            "schema_version": 1,
            "kind": "parser-fuzz",
            "seed": self.args.seed,
            "iterations": self.args.iterations,
            "targets": self.targets,
            "runs": self.runs,
            "sanitized": not self.args.no_sanitize,
            "properties": self.property_receipts,
            "failures": self.failures,
            "ok": ok,
        }
        if self.args.receipt:
            path = Path(self.args.receipt)
            if not path.is_absolute():
                path = ROOT / path
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(
                json.dumps(doc, indent=2, sort_keys=True) + "\n",
                encoding="utf-8")
        return doc


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--bin", default="build/lang")
    ap.add_argument("--cc", default=None)
    ap.add_argument("--iterations", type=int, default=4)
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--timeout", type=float, default=5.0)
    ap.add_argument("--receipt", default="")
    ap.add_argument("--failure-dir", default="")
    ap.add_argument("--targets", default="")
    ap.add_argument("--no-sanitize", action="store_true")
    ap.add_argument("--harness", default="")
    ap.add_argument("--bt-harness", default="")
    ap.add_argument("--lean", default="")
    ap.add_argument("--build-dir", default="build/parser-fuzz")
    args = ap.parse_args(argv)
    if args.iterations < 0:
        print("parser-fuzz: --iterations must be >= 0", file=sys.stderr)
        return 2
    if args.timeout <= 0:
        print("parser-fuzz: --timeout must be > 0", file=sys.stderr)
        return 2
    try:
        runner = Runner(args)
    except ToolError as exc:
        print(f"parser-fuzz: {exc}", file=sys.stderr)
        return 2
    try:
        runner.regression()
        runner.fuzz()
        runner.properties()
        doc = runner.write_receipt()
    except ToolError as exc:
        print(f"parser-fuzz: {exc}", file=sys.stderr)
        return 2
    finally:
        runner.close()
    print(f"parser-fuzz: {'OK' if doc['ok'] else 'FAILED'} "
          f"(runs={doc['runs']} failures={len(doc['failures'])} "
          f"seed={args.seed} iterations={args.iterations} "
          f"targets={len(doc['targets'])} sanitized={doc['sanitized']})")
    return 0 if doc["ok"] else 1


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
