#!/usr/bin/env python3
"""Compile a Lore source file or real compiler ir-json with the verified
Lean x86-64 backend (`proofs/lean/RealBackendX64.lean`).

The wrapper only coordinates the real compiler's `--emit=ir-json` frontend and
the Lean backend.  The Lean backend validates the module against the formal
extended IR contract plus its bounded x86-64 support gate and emits a static
Linux x86-64 ELF64 executable directly; no `cc`, `as`, `ld`, LLVM, libc, or
CRT is invoked for code generation or linking.  The Lean backend subprocess is
run with an empty PATH so accidental external-tool use cannot succeed.

Exit codes:
  0  executable emitted
  1  compiler/Lean rejection (malformed IR or backend failure)
  2  usage, I/O, or environment/toolchain error
  3  valid IR rejected because it uses features outside the bounded backend
     subset (reported loudly; no fallback backend is selected)

Environment:
  LANG_BIN          compiler binary (default: <repo>/build/lang)
  LANG_LEAN         explicit pinned Lean 4.10.0 executable
  LANG_PROOFS_DIR   directory containing RealBackendX64.lean (default:
                    <repo>/proofs/lean)
  LANG_LEAN_CACHE   Lean dependency `.olean` cache directory (default:
                    <repo>/build/lean-x64-cache)
"""
from __future__ import annotations

import argparse
import fcntl
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DEFAULT_LANG = ROOT / "build" / "lang"
DEFAULT_PROOFS = ROOT / "proofs" / "lean"
DEFAULT_CACHE = ROOT / "build" / "lean-x64-cache"

SUBSET_MARKERS = (
    "outside the bounded Lean x86-64 backend subset",
    "outside the extended stack-IR subset",
    "outside the extended subset",
    "unsupported or unknown builtin id",
    "unsupported CALL_BUILTIN id",
    "unknown type kind",
    "unknown instruction opcode",
    "outside the aggregate subset",
    "outside the memory subset",
)

# Dependency order is topological for the modules imported by RealBackendX64.
LEAN_DEPS = (
    "IrJson.lean",
    "SemanticsExtended.lean",
    "SafetyExtended.lean",
    "ValidateExtendedCore.lean",
    "AggregateSemantics.lean",
    "AggregateSafety.lean",
    "ValidateAggregateCore.lean",
    "MemoryIrSemantics.lean",
    "MemoryIrSafety.lean",
    "ValidateMemoryCore.lean",
    "ElfX64Core.lean",
    "RealBackendX64.lean",
)

# Bump when the cached emitted-ELF format or validation pipeline changes.
RESULT_CACHE_FORMAT = "lean-x64-result-v1"

# Independent dependency levels compiled in parallel after the previous level
# finishes; LEAN_DEPS above remains the deterministic key/hash order.
LEAN_DEP_LEVELS = (
    ("IrJson.lean", "SemanticsExtended.lean", "AggregateSemantics.lean",
     "MemoryIrSemantics.lean"),
    ("SafetyExtended.lean", "AggregateSafety.lean", "MemoryIrSafety.lean",
     "ElfX64Core.lean"),
    ("ValidateExtendedCore.lean", "ValidateAggregateCore.lean",
     "ValidateMemoryCore.lean"),
    ("RealBackendX64.lean",),
)


class BackendFailure(Exception):
    def __init__(self, code: int, message: str):
        super().__init__(message)
        self.code = code
        self.message = message


def fail(code: int, message: str) -> None:
    raise BackendFailure(code, message)


def parse_args(argv: list[str]) -> argparse.Namespace:
    ap = argparse.ArgumentParser(
        prog="lean-x64-backend",
        description="Emit a static x86-64 ELF64 executable with the verified "
                    "Lean backend from Lore source or real compiler ir-json.",
    )
    ap.add_argument("source_pos", nargs="?", metavar="SOURCE",
                    help="Lore source file (compiled to ir-json with lang)")
    ap.add_argument("--source", dest="source_opt", metavar="FILE",
                    help="Lore source file (same as positional SOURCE)")
    ap.add_argument("--ir-json", metavar="FILE",
                    help="consume an existing compiler lore-ir JSON file")
    ap.add_argument("-o", "--output", required=True, metavar="ELF",
                    help="output executable path")
    ap.add_argument("--opt", "-O", choices=("0", "1", "2", "3"), default="0",
                    help="IR optimization level when compiling source "
                         "(default: 0)")
    ap.add_argument("--lang", default=None, metavar="PATH",
                    help="Lore compiler binary (default: LANG_BIN or "
                         "<repo>/build/lang)")
    ap.add_argument("--lean", default=None, metavar="PATH",
                    help="pinned Lean 4.10.0 executable (default: LANG_LEAN, "
                         "PATH, or pinned elan toolchain)")
    ap.add_argument("--proofs-dir", default=None, metavar="DIR",
                    help="directory containing RealBackendX64.lean "
                         "(default: LANG_PROOFS_DIR or <repo>/proofs/lean)")
    ap.add_argument("--cache-dir", default=None, metavar="DIR",
                    help="Lean dependency .olean cache "
                         "(default: LANG_LEAN_CACHE or "
                         "<repo>/build/lean-x64-cache)")
    ap.add_argument("--keep-ir", metavar="FILE",
                    help="also write the consumed lore-ir JSON to FILE")
    ap.add_argument("--no-cache", action="store_true",
                    help="bypass the emitted-ELF result cache (Lean "
                         "dependency .olean cache is still content-addressed)")
    ap.add_argument("--cache-report", metavar="FILE", default=None,
                    help="write a deterministic JSON result-cache receipt")
    args = ap.parse_args(argv)
    if args.source_pos is not None and args.source_opt is not None:
        ap.error("provide SOURCE or --source, not both")
    args.source = args.source_opt or args.source_pos
    if (args.source is None) == (args.ir_json is None):
        ap.error("provide exactly one of SOURCE/--source or --ir-json FILE")
    return args


def pinned_version(proofs_dir: Path) -> str:
    toolchain = proofs_dir / "lean-toolchain"
    try:
        text = toolchain.read_text(encoding="utf-8").strip()
    except OSError as exc:
        fail(2, f"cannot read Lean toolchain pin {toolchain}: {exc}")
    match = re.search(r":v?([0-9]+\.[0-9]+\.[0-9]+)$", text)
    if not match:
        fail(2, f"cannot parse pinned Lean toolchain from {toolchain}: {text!r}")
    return match.group(1)


def lean_version_cached(exe: Path, cache_root: Path | None) -> str | None:
    if not exe.is_file() or not os.access(exe, os.X_OK):
        return None
    try:
        st = exe.stat()
    except OSError:
        return None
    identity = {
        "mtime_ns": st.st_mtime_ns,
        "ctime_ns": st.st_ctime_ns,
        "size": st.st_size,
        "ino": st.st_ino,
    }
    cache_path = cache_root / "lean-version-cache.json" if cache_root else None
    entries: dict[str, dict] = {}
    if cache_path is not None and cache_path.is_file():
        try:
            loaded = json.loads(cache_path.read_text(encoding="utf-8"))
            if isinstance(loaded, dict):
                entries = loaded
        except (OSError, ValueError):
            entries = {}
    key = str(exe.resolve())
    hit = entries.get(key)
    if isinstance(hit, dict) and all(hit.get(k) == v for k, v in identity.items()):
        version = hit.get("version")
        if isinstance(version, str):
            return version
    version = lean_version(exe)
    if version is not None and cache_path is not None:
        entries[key] = {**identity, "version": version}
        try:
            cache_path.parent.mkdir(parents=True, exist_ok=True)
            tmp = cache_path.with_name(
                f".{cache_path.name}.tmp-{os.getpid()}")
            tmp.write_text(json.dumps(entries, sort_keys=True) + "\n",
                           encoding="utf-8")
            os.replace(tmp, cache_path)
        except OSError:
            pass
    return version


def lean_version(exe: Path) -> str | None:
    if not exe.is_file() or not os.access(exe, os.X_OK):
        return None
    try:
        proc = subprocess.run([str(exe), "--version"], text=True,
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                              timeout=20)
    except (OSError, subprocess.TimeoutExpired):
        return None
    if proc.returncode != 0:
        return None
    match = re.search(r"version ([0-9]+\.[0-9]+\.[0-9]+)",
                      (proc.stdout or "") + "\n" + (proc.stderr or ""))
    return match.group(1) if match else None


def proof_audit_pinned_lean() -> Path | None:
    script = ROOT / "scripts" / "proof_audit.py"
    if not script.is_file():
        return None
    try:
        proc = subprocess.run([sys.executable, str(script), "--print-lean"],
                              text=True, stdout=subprocess.PIPE,
                              stderr=subprocess.PIPE, timeout=30)
    except (OSError, subprocess.TimeoutExpired):
        return None
    if proc.returncode != 0:
        return None
    value = proc.stdout.strip().splitlines()
    return Path(value[-1]) if value else None


def resolve_lean(args: argparse.Namespace, proofs_dir: Path,
                 cache_root: Path | None = None) -> Path:
    want = pinned_version(proofs_dir)
    explicit = args.lean or os.environ.get("LANG_LEAN") or os.environ.get("LEAN")
    if explicit:
        candidate = Path(explicit)
        got = lean_version_cached(candidate, cache_root)
        if got is None:
            fail(2, f"Lean executable '{explicit}' is missing or not "
                    f"executable (pinned toolchain requires {want})")
        if got != want:
            fail(2, f"Lean executable '{explicit}' reports version {got}, but "
                    f"{proofs_dir / 'lean-toolchain'} pins {want}; set "
                    f"LANG_LEAN or --lean to the pinned toolchain")
        return candidate

    tried: list[str] = []
    candidates: list[tuple[str, Path]] = []
    which = shutil.which("lean")
    if which:
        candidates.append(("PATH", Path(which)))
    elan_home = Path(os.environ.get("ELAN_HOME") or (Path.home() / ".elan"))
    candidates.append((
        "elan home",
        elan_home / "toolchains" / f"leanprover--lean4---v{want}" / "bin" /
        "lean",
    ))
    seen: set[str] = set()
    pinned_checked = False

    def try_candidates() -> Path | None:
        nonlocal pinned_checked
        for label, candidate in candidates:
            key = str(candidate)
            if key in seen:
                continue
            seen.add(key)
            got = lean_version_cached(candidate, cache_root)
            if got == want:
                return candidate
            tried.append(f"{label}: {candidate} ({got or 'missing/unusable'})")
        if not pinned_checked:
            pinned_checked = True
            pinned = proof_audit_pinned_lean()
            if pinned is not None and str(pinned) not in seen:
                candidates.append(("pinned toolchain", pinned))
                got = lean_version_cached(pinned, cache_root)
                if got == want:
                    return pinned
                tried.append(
                    f"pinned toolchain: {pinned} ({got or 'missing/unusable'})")
        return None

    found = try_candidates()
    if found is not None:
        return found
    fail(2, f"no pinned Lean {want} executable found; tried "
            + "; ".join(tried) + ". Set LANG_LEAN or --lean.")
    raise AssertionError("unreachable")


def prepare_oleans(lean: Path, proofs_dir: Path, cache_root: Path) -> Path:
    digest = hashlib.sha256()
    digest.update(pinned_version(proofs_dir).encode("utf-8"))
    for name in LEAN_DEPS:
        path = proofs_dir / name
        if not path.is_file():
            fail(2, f"missing Lean backend dependency: {path}")
        digest.update(name.encode("utf-8"))
        digest.update(b"\0")
        digest.update(path.read_bytes())
        digest.update(b"\0")
    key = digest.hexdigest()[:24]
    cache_root.mkdir(parents=True, exist_ok=True)
    final = cache_root / f"oleans-{key}"
    stamp = final / ".complete"
    lock_path = cache_root / ".lock"
    try:
        with open(lock_path, "a+", encoding="utf-8") as lock:
            fcntl.flock(lock.fileno(), fcntl.LOCK_EX)
            if stamp.is_file():
                return final
            tmp = cache_root / f".tmp-{os.getpid()}"
            if tmp.exists():
                shutil.rmtree(tmp)
            tmp.mkdir(parents=True)
            env = os.environ.copy()
            env["LEAN_PATH"] = str(tmp)

            def compile_one(name: str):
                out = tmp / (Path(name).stem + ".olean")
                return subprocess.run(
                    [str(lean), "-o", str(out), name],
                    cwd=str(proofs_dir), env=env, text=True,
                    stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                )

            try:
                workers = max(1, min(4, os.cpu_count() or 1))
                for level in LEAN_DEP_LEVELS:
                    with ThreadPoolExecutor(max_workers=workers) as pool:
                        futures = [(name, pool.submit(compile_one, name))
                                   for name in level]
                        for name, future in futures:
                            proc = future.result()
                            if proc.returncode != 0:
                                fail(2, f"failed to compile Lean "
                                        f"dependency {name}: "
                                        f"{(proc.stderr or proc.stdout).strip()}")
                wrapper = tmp / "lean_x64_cli.lean"
                wrapper.write_text("import RealBackendX64\n",
                                   encoding="utf-8")
                (tmp / ".complete").write_text(key + "\n", encoding="utf-8")
                if final.exists():
                    shutil.rmtree(final)
                os.replace(tmp, final)
            finally:
                if tmp.exists():
                    shutil.rmtree(tmp, ignore_errors=True)
    except OSError as exc:
        fail(2, f"cannot prepare Lean dependency cache in {cache_root}: {exc}")
    return final


def emit_ir(args: argparse.Namespace, out_ir: Path | None,
            keep_ir: Path | None) -> Path:
    if args.ir_json is not None:
        ir_path = Path(args.ir_json)
        if not ir_path.is_file():
            fail(2, f"ir-json input is missing or not a file: {ir_path}")
        if keep_ir is not None:
            try:
                if os.path.realpath(keep_ir) != os.path.realpath(ir_path):
                    keep_ir.parent.mkdir(parents=True, exist_ok=True)
                    keep_ir.write_bytes(ir_path.read_bytes())
            except OSError as exc:
                fail(2, f"cannot write --keep-ir {keep_ir}: {exc}")
        return ir_path

    source = Path(args.source)
    if not source.is_file():
        fail(2, f"source file is missing or not a file: {source}")
    lang = args.lang or os.environ.get("LANG_BIN") or str(DEFAULT_LANG)
    lang_path = shutil.which(lang) or lang
    if not lang_path or not os.path.isfile(lang_path) or \
            not os.access(lang_path, os.X_OK):
        fail(2, f"Lore compiler binary not found or not executable: {lang} "
                f"(build with `make -s all` or pass --lang/LANG_BIN)")
    if out_ir is None:
        target = keep_ir if keep_ir is not None else out_ir
        assert target is not None
        ir_path = target
    else:
        ir_path = out_ir
    try:
        ir_path.parent.mkdir(parents=True, exist_ok=True)
    except OSError as exc:
        fail(2, f"cannot create directory for {ir_path}: {exc}")
    cmd = [lang_path, "build", "--emit=ir-json", f"-O{args.opt}",
           str(source), "-o", str(ir_path)]
    try:
        proc = subprocess.run(cmd, text=True, stdout=subprocess.PIPE,
                              stderr=subprocess.PIPE)
    except OSError as exc:
        fail(2, f"cannot execute Lore compiler {lang_path}: {exc}")
    if proc.returncode != 0:
        detail = (proc.stderr or proc.stdout or "").strip()
        fail(proc.returncode if proc.returncode in (1, 2) else 1,
             "compiler ir-json emission failed: " + detail)
    if not ir_path.is_file():
        fail(1, f"compiler reported success but did not create {ir_path}")
    if keep_ir is not None and os.path.realpath(keep_ir) != \
            os.path.realpath(ir_path):
        try:
            keep_ir.parent.mkdir(parents=True, exist_ok=True)
            keep_ir.write_bytes(ir_path.read_bytes())
        except OSError as exc:
            fail(2, f"cannot write --keep-ir {keep_ir}: {exc}")
    return ir_path


def verify_elf_bytes(data: bytes) -> None:
    if len(data) < 64 or data[:4] != b"\x7fELF" or data[4] != 2 or \
            data[5] != 1:
        fail(1, "Lean backend did not emit a valid little-endian ELF64 image")
    e_type = int.from_bytes(data[16:18], "little")
    e_machine = int.from_bytes(data[18:20], "little")
    if e_type != 2 or e_machine != 62:
        fail(1, f"Lean backend emitted e_type={e_type}, e_machine={e_machine}; "
                f"expected static x86-64 ET_EXEC")


def result_cache_enabled(args: argparse.Namespace) -> bool:
    if getattr(args, "no_cache", False):
        return False
    env = os.environ.get("LANG_LEAN_BACKEND_CACHE", "").strip().lower()
    if env in ("0", "false", "off", "no", "disabled", "none"):
        return False
    return True


def result_cache_key(oleans: Path, ir_path: Path) -> str:
    digest = hashlib.sha256()
    digest.update(RESULT_CACHE_FORMAT.encode("utf-8"))
    digest.update(b"\0")
    digest.update(oleans.name.encode("utf-8"))
    digest.update(b"\0")
    digest.update(ir_path.read_bytes())
    return digest.hexdigest()


def report_cache(path: str | None, *, status: str, key: str,
                 artifact: bytes | None = None, detail: str = "") -> None:
    if path is None:
        return
    payload = {
        "schema_version": 1,
        "format": RESULT_CACHE_FORMAT,
        "status": status,
        "key": key,
        "artifact_sha256": (
            hashlib.sha256(artifact).hexdigest() if artifact is not None
            else None),
        "artifact_size": len(artifact) if artifact is not None else None,
        "detail": detail,
    }
    out = Path(path)
    out.parent.mkdir(parents=True, exist_ok=True)
    tmp = out.with_name(f".{out.name}.tmp-{os.getpid()}")
    tmp.write_text(json.dumps(payload, indent=2, sort_keys=True) + "\n",
                   encoding="utf-8")
    os.replace(tmp, out)


def install_executable(output: Path, data: bytes) -> None:
    parent = output.parent if str(output.parent) else Path(".")
    if not parent.is_dir():
        fail(2, f"output directory does not exist: {parent}")
    try:
        fd, tmp_name = tempfile.mkstemp(prefix=".lean-x64-", suffix=".elf",
                                        dir=str(parent))
        os.close(fd)
    except OSError as exc:
        fail(2, f"cannot create temporary output in {parent}: {exc}")
    tmp_out = Path(tmp_name)
    try:
        try:
            tmp_out.write_bytes(data)
            os.chmod(tmp_out, 0o755)
            os.replace(tmp_out, output)
        except OSError as exc:
            fail(2, f"cannot install executable {output}: {exc}")
    finally:
        if tmp_out.exists():
            try:
                tmp_out.unlink()
            except OSError:
                pass


def compile_lean(lean: Path, proofs_dir: Path, oleans: Path, ir_path: Path,
                 output: Path) -> bytes:
    backend = proofs_dir / "RealBackendX64.lean"
    if not backend.is_file():
        fail(2, f"missing Lean backend source: {backend}")
    parent = output.parent if str(output.parent) else Path(".")
    if not parent.is_dir():
        fail(2, f"output directory does not exist: {parent}")
    try:
        fd, tmp_name = tempfile.mkstemp(prefix=".lean-x64-", suffix=".elf",
                                        dir=str(parent))
        os.close(fd)
    except OSError as exc:
        fail(2, f"cannot create temporary output in {parent}: {exc}")
    tmp_out = Path(tmp_name)
    try:
        env = os.environ.copy()
        env["LEAN_PATH"] = str(oleans)
        # No external assembler/linker/compiler may be invoked by emission.
        env["PATH"] = "/nonexistent"
        wrapper = oleans / "lean_x64_cli.lean"
        cmd = [str(lean), "--run", str(wrapper), "--",
               "--input", str(ir_path), "--output", str(tmp_out)]
        try:
            proc = subprocess.run(cmd, cwd=str(proofs_dir), env=env, text=True,
                                  stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        except OSError as exc:
            fail(2, f"cannot execute Lean backend {lean}: {exc}")
        if proc.returncode != 0:
            detail = ((proc.stderr or "") + (proc.stdout or "")).strip()
            if any(marker in detail for marker in SUBSET_MARKERS):
                fail(3, "Lean backend rejected unsupported IR: " + detail)
            fail(1, "Lean backend failed: " + (detail or "no diagnostic"))
        try:
            data = tmp_out.read_bytes()
        except OSError as exc:
            fail(1, f"Lean backend did not write an ELF executable: {exc}")
        verify_elf_bytes(data)
        try:
            os.chmod(tmp_out, 0o755)
            os.replace(tmp_out, output)
        except OSError as exc:
            fail(2, f"cannot install executable {output}: {exc}")
        return data
    finally:
        if tmp_out.exists():
            tmp_out.unlink()


def main(argv: list[str]) -> int:
    args = parse_args(argv)
    proofs_dir = Path(args.proofs_dir or os.environ.get("LANG_PROOFS_DIR")
                      or DEFAULT_PROOFS).resolve()
    cache_root = Path(args.cache_dir or os.environ.get("LANG_LEAN_CACHE")
                      or DEFAULT_CACHE).resolve()
    output = Path(args.output)
    if output.exists() and output.is_dir():
        fail(2, f"output path is a directory: {output}")
    inputs = [raw for raw in (args.source, args.ir_json) if raw is not None]
    for raw in inputs:
        try:
            if output.exists() and \
                    os.path.realpath(output) == os.path.realpath(raw):
                fail(2, "output path must be distinct from the input path")
            if args.keep_ir is not None and raw != args.ir_json and \
                    os.path.realpath(args.keep_ir) == os.path.realpath(raw):
                fail(2, "--keep-ir path must be distinct from the source path")
        except OSError:
            pass
    if args.keep_ir is not None and \
            os.path.realpath(args.keep_ir) == os.path.realpath(output):
        fail(2, "--keep-ir path must be distinct from the output path")
    with tempfile.TemporaryDirectory(prefix="lean-x64-ir-") as td:
        tmp_ir = Path(td) / "module.ir.json" if args.source is not None else None
        keep_ir = Path(args.keep_ir) if args.keep_ir else None
        ir_path = emit_ir(args, tmp_ir, keep_ir)
        lean = resolve_lean(args, proofs_dir, cache_root)
        oleans = prepare_oleans(lean, proofs_dir, cache_root)
        key = result_cache_key(oleans, ir_path)
        if not result_cache_enabled(args):
            data = compile_lean(lean, proofs_dir, oleans, ir_path, output)
            report_cache(args.cache_report, status="bypass", key=key,
                         artifact=data,
                         detail="disabled by --no-cache or environment")
            return 0
        results_dir = cache_root / "results"
        cached = results_dir / f"{key}.elf"
        if cached.is_file():
            try:
                data = cached.read_bytes()
                verify_elf_bytes(data)
                install_executable(output, data)
                report_cache(args.cache_report, status="hit", key=key,
                             artifact=data)
                return 0
            except (OSError, BackendFailure):
                try:
                    cached.unlink()
                except OSError:
                    pass
        data = compile_lean(lean, proofs_dir, oleans, ir_path, output)
        try:
            results_dir.mkdir(parents=True, exist_ok=True)
            tmp_cached = results_dir / f".{key}.tmp-{os.getpid()}"
            tmp_cached.write_bytes(data)
            os.replace(tmp_cached, cached)
        except OSError as exc:
            fail(2, f"cannot write result cache entry in {results_dir}: {exc}")
        report_cache(args.cache_report, status="miss", key=key, artifact=data)
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main(sys.argv[1:]))
    except BackendFailure as exc:
        print(f"lean-x64-backend: error: {exc.message}", file=sys.stderr)
        raise SystemExit(exc.code)
