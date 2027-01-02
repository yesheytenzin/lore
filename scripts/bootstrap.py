#!/usr/bin/env python3
"""Build and verify the Lore-written bootstrap frontend (stage 0).

The host compiler builds bootstrap/src/stage0.lore with pinned flags from
bootstrap/stage0.lock.json.  Stage 0 then validates, parses, name-resolves and
typechecks its own source and the supported-subset corpus, emitting canonical
AST JSON, canonical token-layout source, checked/typed AST JSON and lowered
bootstrap IR JSON.  Stage 1/2/3 outputs must be byte-identical (artifact
fixpoint), native direct builds and the default native `lang run` CLI must
match, and a deterministic receipt is written with no timestamps or absolute
paths.

It also builds bootstrap/src/backend_x64.lore, a Lore-written x86-64 ELF64
static backend that consumes the documented bootstrap IR JSON and emits
deterministic static ELF bytes directly (no cc/as/ld).  The ELF corpus is
compiled across the canonical IR chain and executed by an independent Python
x86-64 structural validator/emulator, not by the host compiler or system
loader.  This is still a bounded bootstrap backend, not a full self-hosted
compiler yet.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import shutil
import subprocess
import sys
from pathlib import Path

import bootstrap_elf_emulator as elf_emulator

ROOT = Path(__file__).resolve().parents[1]
LOCK_PATH = ROOT / "bootstrap" / "stage0.lock.json"
SUBSET_PATH = ROOT / "bootstrap" / "subset.json"
VERSION_PATH = ROOT / "VERSION"
HOST_BIN = ROOT / "build" / "lang"
STAGE0_SOURCE = "bootstrap/src/stage0.lore"
BACKEND_SOURCE = "bootstrap/src/backend_x64.lore"
MODES = ("ast", "canon", "check", "typed", "ir")
ELF_CORPUS = {
    "bootstrap/corpus/ir_scalar.lore": (b"ok\n", 0),
    "bootstrap/corpus/contracts.lore": (b"ok\n", 0),
    "bootstrap/corpus/elf_program.lore": (
        b"hello world\nstr-ok\nmath-ok\nloop-ok\n", 0),
    "bootstrap/corpus/elf_aggregates.lore": (b"agg-ok\n", 0),
    "bootstrap/corpus/valid_subset.lore": (b"", 46),
    "bootstrap/corpus/bitwise.lore": (b"bit-ok\n", 0),
}
STAGE1_DRIVER_SOURCES = (
    "bootstrap/src/stage1_driver.lore",
    "bootstrap/src/stage1_elf_driver.lore",
)
STAGE1_COMPILER_SOURCES = (STAGE0_SOURCE, BACKEND_SOURCE)
STDLIB_BOOTSTRAP_SOURCE = "bootstrap/stdlib/encoding.lore"
STDLIB_PROBE_SOURCE = "bootstrap/probe/stdlib_encoding_main.lore"
STDLIB_BUNDLE_NAME = "stdlib_encoding_bundle.lore"
STDLIB_BUNDLE_REL = "stage0_extra/" + STDLIB_BUNDLE_NAME
STAGE1_MAX_STEPS = 20000000
REGISTERED_BOOTSTRAP_CODES = {
    "E0001", "E0002", "E0100", "E0200", "E0201",
    "E0301", "E0302", "E0303", "E0304", "E0305",
}


def validate_stage1_ast(data: bytes) -> bytes:
    if not data.startswith(b'{"schema_version":1,"items":['):
        raise RuntimeError("stage1 ast artifact prefix mismatch")
    if not data.endswith(b"]}\n"):
        raise RuntimeError("stage1 ast artifact suffix mismatch")
    doc = json.loads(data)
    canonical = (json.dumps(doc, separators=(",", ":")) + "\n").encode("utf-8")
    if canonical != data:
        raise RuntimeError("stage1 ast artifact is not canonical JSON")
    if doc.get("schema_version") != 1 or not isinstance(doc.get("items"), list):
        raise RuntimeError("stage1 ast artifact schema mismatch")
    return f"ast-ok bytes={len(data)}\n".encode("utf-8")


def validate_stage1_ir(data: bytes) -> bytes:
    if not data.startswith(
            b'{"schema_version":1,"kind":"bootstrap-ir","items":['):
        raise RuntimeError("stage1 ir artifact prefix mismatch")
    if not data.endswith(b"]}\n"):
        raise RuntimeError("stage1 ir artifact suffix mismatch")
    doc = json.loads(data)
    canonical = (json.dumps(doc, separators=(",", ":")) + "\n").encode("utf-8")
    if canonical != data:
        raise RuntimeError("stage1 ir artifact is not canonical JSON")
    if doc.get("schema_version") != 1 or doc.get("kind") != "bootstrap-ir" or \
            not isinstance(doc.get("items"), list):
        raise RuntimeError("stage1 ir artifact schema mismatch")
    return f"ir-ok bytes={len(data)}\n".encode("utf-8")


def validate_stage1_elf(data: bytes) -> bytes:
    info = elf_emulator.parse_elf(data)
    phdrs = info["phdrs"]
    if len(phdrs) != 2:
        raise RuntimeError("stage1 elf artifact must have two PT_LOAD segments")
    rx, rw = phdrs
    if rx["flags"] != 5 or rw["flags"] != 6:
        raise RuntimeError("stage1 elf segments must be RX then RW (W^X)")
    if rx["align"] != 4096 or rw["align"] != 4096:
        raise RuntimeError("stage1 elf p_align must be 4096")
    if rx["paddr"] != rx["vaddr"] or rw["paddr"] != rw["vaddr"]:
        raise RuntimeError("stage1 elf p_paddr differs from p_vaddr")
    if rx["memsz"] != rx["filesz"] or rw["memsz"] <= rw["filesz"]:
        raise RuntimeError("stage1 elf segment sizes are not canonical")
    if rx["vaddr"] + rx["memsz"] > rw["vaddr"] or \
            rx["offset"] + rx["filesz"] > rw["offset"]:
        raise RuntimeError("stage1 elf segments overlap/out of order")
    entry = info["entry"]
    if not (rx["vaddr"] <= entry < rx["vaddr"] + rx["filesz"]):
        raise RuntimeError("stage1 elf entry is not inside the RX segment")
    if entry != 0x4000B0:
        raise RuntimeError(f"unexpected stage1 ELF entry {entry:#x}")
    return (f"elf-ok bytes={len(data)} entry={entry} rx={rx['filesz']} "
            f"rw={rw['filesz']} rwmem={rw['memsz']}\n").encode("utf-8")


def stage1_expected_fixpoint(kind: str, data: bytes) -> bytes:
    return f"fixpoint-ok kind={kind} bytes={len(data)}\n".encode("utf-8")


def run_stage1_driver(elf_bytes: bytes, argv: list[str],
                      files: dict[str, bytes]) -> dict:
    try:
        result = elf_emulator.run_elf(
            elf_bytes, argv=argv, files=files,
            max_steps=STAGE1_MAX_STEPS)
    except elf_emulator.ElfError as exc:
        raise RuntimeError(f"stage1 driver ELF validation failed: {exc}")
    except elf_emulator.ElfRunError as exc:
        raise RuntimeError(f"stage1 driver emulation failed: {exc}")
    return result


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def sha256_file(path: Path) -> str:
    return sha256_bytes(path.read_bytes())


def sorted_files(base: Path, pattern: str) -> list[Path]:
    if not base.exists():
        return []
    return sorted(p for p in base.glob(pattern) if p.is_file())


def tree_digest(paths: list[Path]) -> str:
    h = hashlib.sha256()
    for p in sorted(paths, key=lambda x: x.relative_to(ROOT).as_posix()):
        rel = p.relative_to(ROOT).as_posix()
        h.update(rel.encode("utf-8"))
        h.update(b"\0")
        h.update(hashlib.sha256(p.read_bytes()).digest())
        h.update(b"\0")
    return h.hexdigest()


def host_source_files() -> list[Path]:
    files = sorted_files(ROOT / "src", "**/*")
    return [p for p in files if p.is_file()] + [VERSION_PATH]


def stdlib_files() -> list[Path]:
    return sorted_files(ROOT / "stdlib", "*.lore")


def source_files() -> list[str]:
    out: list[Path] = []
    out.extend(sorted_files(ROOT / "bootstrap" / "src", "**/*.lore"))
    out.extend(sorted_files(ROOT / "bootstrap" / "corpus", "**/*.lore"))
    out.extend(sorted_files(ROOT / "bootstrap" / "stdlib", "**/*.lore"))
    return sorted(p.relative_to(ROOT).as_posix() for p in out)


def compute_lock(version: str) -> dict:
    return {
        "schema_version": 1,
        "kind": "bootstrap-stage0-lock",
        "host_compiler": "lang",
        "host_version": version,
        "version_file": "VERSION",
        "version_sha256": sha256_file(VERSION_PATH),
        "host_source_tree_sha256": tree_digest(host_source_files()),
        "stdlib_digest_sha256": tree_digest(stdlib_files()),
        "subset_manifest": "bootstrap/subset.json",
        "subset_manifest_sha256": sha256_file(SUBSET_PATH),
        "stage0_source": STAGE0_SOURCE,
        "build_backend": "direct",
        "build_flags": ["-O2", "--backend=direct", "--no-cache"],
        "network": False,
    }


def fail(message: str) -> int:
    print(f"bootstrap: error: {message}", file=sys.stderr)
    return 1


def run_capture(cmd: list[str], *, cwd: Path | None = None,
                timeout: int = 600) -> subprocess.CompletedProcess:
    env = dict(os.environ)
    env["LC_ALL"] = "C"
    env["LANG"] = "C"
    env["TZ"] = "UTC"
    env["SOURCE_DATE_EPOCH"] = "0"
    return subprocess.run(cmd, cwd=str(cwd if cwd is not None else ROOT),
                          env=env, stdout=subprocess.PIPE,
                          stderr=subprocess.PIPE, timeout=timeout)


def run(cmd: list[str], *, expect: int = 0, cwd: Path | None = None) -> bytes:
    res = run_capture(cmd, cwd=cwd)
    if res.returncode != expect:
        rendered = " ".join(cmd)
        sys.stderr.write(f"bootstrap: command failed ({res.returncode}): {rendered}\n")
        if res.stdout:
            sys.stderr.write(res.stdout.decode("utf-8", "replace"))
        if res.stderr:
            sys.stderr.write(res.stderr.decode("utf-8", "replace"))
        raise RuntimeError(f"command failed: {rendered}")
    return res.stdout


def write_bytes(path: Path, data: bytes) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(data)


def verify_lock(lock: dict, version: str) -> list[str]:
    errors: list[str] = []
    expected = compute_lock(version)
    keys = (
        "schema_version", "kind", "host_compiler", "host_version",
        "version_file", "version_sha256", "host_source_tree_sha256",
        "stdlib_digest_sha256", "subset_manifest", "subset_manifest_sha256",
        "stage0_source", "build_backend", "build_flags", "network",
    )
    for key in keys:
        if lock.get(key) != expected.get(key):
            errors.append(
                f"lock mismatch for {key}: locked={lock.get(key)!r} "
                f"actual={expected.get(key)!r}"
            )
    return errors


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--workdir", default="build/bootstrap",
                        help="output directory (default: build/bootstrap)")
    parser.add_argument("--update-lock", action="store_true",
                        help="rewrite bootstrap/stage0.lock.json from current pins and exit")
    args = parser.parse_args()

    version_data = json.loads(run([str(HOST_BIN), "version", "--json"]))
    if version_data.get("schema_version") != 1 or version_data.get("name") != "lang":
        return fail("unexpected host compiler version JSON")
    version = version_data.get("version", "")
    version_file = VERSION_PATH.read_text(encoding="utf-8").strip()
    if version != version_file:
        return fail(f"host compiler version {version!r} does not match VERSION {version_file!r}")

    if args.update_lock:
        lock = compute_lock(version)
        LOCK_PATH.write_text(json.dumps(lock, sort_keys=True, indent=2) + "\n",
                             encoding="utf-8")
        print(f"bootstrap: wrote {LOCK_PATH.relative_to(ROOT).as_posix()}")
        return 0

    if not LOCK_PATH.is_file():
        return fail("missing bootstrap/stage0.lock.json; run with --update-lock explicitly")
    lock = json.loads(LOCK_PATH.read_text(encoding="utf-8"))
    errors = verify_lock(lock, version)
    if errors:
        for err in errors:
            print(f"bootstrap: error: {err}", file=sys.stderr)
        print("bootstrap: update the pin deliberately with --update-lock after reviewing the toolchain change",
              file=sys.stderr)
        return 1

    workdir = Path(args.workdir)
    if not workdir.is_absolute():
        workdir = ROOT / workdir
    if workdir.exists():
        shutil.rmtree(workdir)
    workdir.mkdir(parents=True)

    sources = source_files()
    if not sources or STAGE0_SOURCE not in sources:
        return fail("missing bootstrap sources")
    flags = list(lock["build_flags"])
    stage0_a = workdir / "stage0" / "stage0"
    stage0_b = workdir / "stage0" / "stage0.rebuild"
    stage0_a.parent.mkdir(parents=True, exist_ok=True)
    run([str(HOST_BIN), "build", *flags, STAGE0_SOURCE, "-o", str(stage0_a)])
    run([str(HOST_BIN), "build", *flags, STAGE0_SOURCE, "-o", str(stage0_b)])
    bin_a = stage0_a.read_bytes()
    bin_b = stage0_b.read_bytes()
    reproducible_build = bin_a == bin_b
    if not reproducible_build:
        return fail("stage0 host rebuild is not byte-identical")

    backend_a = workdir / "backend_x64" / "backend_x64"
    backend_b = workdir / "backend_x64" / "backend_x64.rebuild"
    backend_a.parent.mkdir(parents=True, exist_ok=True)
    run([str(HOST_BIN), "build", *flags, BACKEND_SOURCE, "-o", str(backend_a)])
    run([str(HOST_BIN), "build", *flags, BACKEND_SOURCE, "-o", str(backend_b)])
    backend_bin_a = backend_a.read_bytes()
    backend_bin_b = backend_b.read_bytes()
    backend_reproducible = backend_bin_a == backend_bin_b
    if not backend_reproducible:
        return fail("backend_x64 host rebuild is not byte-identical")

    output_rel = {
        "check": "stage0_check",
        "ast0": "stage0_ast",
        "canon1": "stage1_src",
        "ast1": "stage1_ast",
        "canon2": "stage2_src",
        "ast2": "stage2_ast",
        "canon3": "stage3_src",
        "typed0": "stage0_typed",
        "typed1": "stage1_typed",
        "typed2": "stage2_typed",
        "ir0": "stage0_ir",
        "ir1": "stage1_ir",
        "ir2": "stage2_ir",
    }
    records = {}
    native_checks = 0
    for rel in sources:
        rec = {"path": rel, "sha256": sha256_file(ROOT / rel)}
        check_bytes = run([str(stage0_a), "check", rel])
        check_doc = json.loads(check_bytes)
        if not check_doc.get("ok") or check_doc.get("schema_version") != 1:
            return fail(f"stage0 check failed for {rel}: {check_bytes!r}")
        write_bytes(workdir / output_rel["check"] / rel, check_bytes)
        rec["check_sha256"] = sha256_bytes(check_bytes)

        ast0 = run([str(stage0_a), "ast", rel])
        write_bytes(workdir / output_rel["ast0"] / rel, ast0)
        json.loads(ast0)
        canon1 = run([str(stage0_a), "canon", rel])
        write_bytes(workdir / output_rel["canon1"] / rel, canon1)
        rec["stage0_ast_sha256"] = sha256_bytes(ast0)
        rec["stage1_canon_sha256"] = sha256_bytes(canon1)

        in1 = str(workdir / output_rel["canon1"] / rel)
        ast1 = run([str(stage0_a), "ast", in1])
        write_bytes(workdir / output_rel["ast1"] / rel, ast1)
        rec["stage1_ast_sha256"] = sha256_bytes(ast1)
        canon2 = run([str(stage0_a), "canon", in1])
        write_bytes(workdir / output_rel["canon2"] / rel, canon2)
        rec["stage2_canon_sha256"] = sha256_bytes(canon2)

        in2 = str(workdir / output_rel["canon2"] / rel)
        ast2 = run([str(stage0_a), "ast", in2])
        write_bytes(workdir / output_rel["ast2"] / rel, ast2)
        rec["stage2_ast_sha256"] = sha256_bytes(ast2)
        canon3 = run([str(stage0_a), "canon", in2])
        write_bytes(workdir / output_rel["canon3"] / rel, canon3)
        rec["stage3_canon_sha256"] = sha256_bytes(canon3)

        if not (ast0 == ast1 == ast2):
            return fail(f"AST fixpoint mismatch for {rel}")
        if not (canon1 == canon2 == canon3):
            return fail(f"canonical source fixpoint mismatch for {rel}")

        typed0 = run([str(stage0_a), "typed", rel])
        write_bytes(workdir / output_rel["typed0"] / rel, typed0)
        typed_doc = json.loads(typed0)
        if (typed_doc.get("schema_version") != 1 or
                typed_doc.get("kind") != "bootstrap-checked-ast"):
            return fail(f"invalid typed AST output for {rel}")
        rec["stage0_typed_sha256"] = sha256_bytes(typed0)
        typed1 = run([str(stage0_a), "typed", in1])
        write_bytes(workdir / output_rel["typed1"] / rel, typed1)
        rec["stage1_typed_sha256"] = sha256_bytes(typed1)
        typed2 = run([str(stage0_a), "typed", in2])
        write_bytes(workdir / output_rel["typed2"] / rel, typed2)
        rec["stage2_typed_sha256"] = sha256_bytes(typed2)
        if not (typed0 == typed1 == typed2):
            return fail(f"typed AST fixpoint mismatch for {rel}")

        ir0 = run([str(stage0_a), "ir", rel])
        write_bytes(workdir / output_rel["ir0"] / rel, ir0)
        ir_doc = json.loads(ir0)
        if (ir_doc.get("schema_version") != 1 or
                ir_doc.get("kind") != "bootstrap-ir"):
            return fail(f"invalid IR output for {rel}")
        rec["stage0_ir_sha256"] = sha256_bytes(ir0)
        ir1 = run([str(stage0_a), "ir", in1])
        write_bytes(workdir / output_rel["ir1"] / rel, ir1)
        rec["stage1_ir_sha256"] = sha256_bytes(ir1)
        ir2 = run([str(stage0_a), "ir", in2])
        write_bytes(workdir / output_rel["ir2"] / rel, ir2)
        rec["stage2_ir_sha256"] = sha256_bytes(ir2)
        if not (ir0 == ir1 == ir2):
            return fail(f"IR fixpoint mismatch for {rel}")

        native_outputs = {"check": check_bytes, "ast": ast0, "canon": canon1,
                          "typed": typed0, "ir": ir0}
        parity_modes = MODES if rel != STAGE0_SOURCE else ("check",)
        for mode in parity_modes:
            cli_out = run([str(HOST_BIN), "run", STAGE0_SOURCE, mode, rel])
            if cli_out != native_outputs[mode]:
                return fail(f"native parity mismatch for {rel} mode {mode}")
            native_checks += 1
        records[rel] = rec

    # ---- Dual stdlib compilation ---------------------------------------
    # Bootstrap-visible stdlib subset: a documented subset of stdlib/encoding
    # compiled both by the pinned host compiler and by the Lore stage0
    # pipeline (including an ELF self-test bundle executed by the independent
    # emulator).  Full stdlib files that use constructs outside the subset
    # must fail closed with deterministic registered diagnostics.
    extra_dir = workdir / "stage0_extra"
    extra_dir.mkdir(parents=True, exist_ok=True)
    bootstrap_stdlib_path = ROOT / STDLIB_BOOTSTRAP_SOURCE
    probe_path = ROOT / STDLIB_PROBE_SOURCE
    if not bootstrap_stdlib_path.is_file() or not probe_path.is_file():
        return fail("missing bootstrap-visible stdlib subset files")
    run([str(HOST_BIN), "check", STDLIB_BOOTSTRAP_SOURCE, "--json"])
    bundle_bytes = (bootstrap_stdlib_path.read_bytes() + b"\n" +
                    probe_path.read_bytes() + b"\n")
    bundle_path = workdir / STDLIB_BUNDLE_REL
    write_bytes(bundle_path, bundle_bytes)
    run([str(HOST_BIN), "check", str(bundle_path), "--json"])
    bundle_artifacts: dict[str, bytes] = {}
    for mode in MODES:
        bundle_artifacts[mode] = run(
            [str(stage0_a), mode, STDLIB_BUNDLE_NAME], cwd=extra_dir)
    bundle_check = json.loads(bundle_artifacts["check"])
    if not bundle_check.get("ok") or bundle_check.get("schema_version") != 1:
        return fail("stage0 stdlib bundle check failed")
    if (json.loads(bundle_artifacts["typed"]).get("kind") !=
            "bootstrap-checked-ast" or
            json.loads(bundle_artifacts["ir"]).get("kind") != "bootstrap-ir"):
        return fail("stage0 stdlib bundle artifact schema mismatch")
    bundle_canon1 = run(
        [str(stage0_a), "canon", str(extra_dir / STDLIB_BUNDLE_NAME)])
    bundle_canon_file = extra_dir / "stdlib_encoding_bundle.canon.lore"
    write_bytes(bundle_canon_file, bundle_canon1)
    for mode in ("check", "typed", "ir"):
        again = run([str(stage0_a), mode, STDLIB_BUNDLE_NAME], cwd=extra_dir)
        if again != bundle_artifacts[mode]:
            return fail(f"stage0 stdlib bundle {mode} fixpoint mismatch")
    bundle_ir_path = extra_dir / "stdlib_encoding_bundle.ir.json"
    write_bytes(bundle_ir_path, bundle_artifacts["ir"])
    bundle_elf = run([str(backend_a), str(bundle_ir_path)])
    if not bundle_elf.startswith(b"\x7fELF"):
        return fail("backend_x64 did not emit ELF for stdlib bundle")
    again = run([str(backend_a), str(bundle_ir_path)])
    if again != bundle_elf:
        return fail("stdlib bundle ELF is not deterministic")
    try:
        info = elf_emulator.parse_elf(bundle_elf)
        bundle_result = elf_emulator.run_elf(bundle_elf)
    except elf_emulator.ElfError as exc:
        return fail(f"stdlib bundle ELF structural validation failed: {exc}")
    except elf_emulator.ElfRunError as exc:
        return fail(f"stdlib bundle ELF emulation failed: {exc}")
    if (bundle_result["stdout"] != b"stdlib-ok\n" or
            bundle_result["exit"] != 0 or bundle_result["stderr"] != b"" or
            bundle_result["trap"] is not None):
        return fail(
            f"stdlib bundle ELF execution mismatch: stdout="
            f"{bundle_result['stdout']!r} stderr={bundle_result['stderr']!r} "
            f"exit={bundle_result['exit']} trap={bundle_result['trap']!r}")
    bundle_elf_path = extra_dir / "stdlib_encoding_bundle.elf"
    write_bytes(bundle_elf_path, bundle_elf)
    os.chmod(bundle_elf_path, 0o755)
    native_bundle = run_capture([str(bundle_elf_path)], cwd=extra_dir)
    if (native_bundle.returncode != 0 or
            native_bundle.stdout != b"stdlib-ok\n" or
            native_bundle.stderr != b""):
        return fail("stdlib bundle ELF native execution mismatch")
    full_stdlib_records = []
    for p in stdlib_files():
        rel = p.relative_to(ROOT).as_posix()
        first = run_capture([str(stage0_a), "check", rel])
        second = run_capture([str(stage0_a), "check", rel])
        if (first.returncode != 1 or first.stderr != b"" or
                second.returncode != 1 or second.stderr != b"" or
                first.stdout != second.stdout):
            return fail(f"full stdlib fail-closed diagnostic mismatch for {rel}")
        try:
            doc = json.loads(first.stdout)
        except json.JSONDecodeError as exc:
            return fail(f"full stdlib diagnostic is not JSON for {rel}: {exc}")
        diags = doc.get("diagnostics") or []
        if (doc.get("schema_version") != 1 or doc.get("ok") is not False or
                not diags):
            return fail(f"full stdlib diagnostic envelope mismatch for {rel}")
        diag = diags[0]
        if diag.get("code") not in REGISTERED_BOOTSTRAP_CODES:
            return fail(f"full stdlib diagnostic has unregistered code for {rel}")
        full_stdlib_records.append({
            "path": rel,
            "sha256": sha256_file(p),
            "status": "fail-closed",
            "exit": first.returncode,
            "code": diag.get("code"),
            "line": diag.get("line"),
            "column": diag.get("column"),
            "message": diag.get("message"),
            "diagnostic_sha256": sha256_bytes(first.stdout),
            "deterministic": True,
        })

    elf_records = []
    elf_chains: dict[str, list[bytes]] = {}
    for rel, (want_stdout, want_exit) in sorted(ELF_CORPUS.items()):
        if rel not in records:
            return fail(f"ELF corpus source not in bootstrap sources: {rel}")
        elf_chain = []
        for ir_root in ("ir0", "ir1", "ir2"):
            ir_file = workdir / output_rel[ir_root] / rel
            elf_bytes = run([str(backend_a), str(ir_file)])
            if not elf_bytes.startswith(b"\x7fELF"):
                return fail(f"backend_x64 did not emit ELF for {rel}")
            elf_chain.append(elf_bytes)
        if not (elf_chain[0] == elf_chain[1] == elf_chain[2]):
            return fail(f"ELF fixpoint mismatch across canonical chain for {rel}")
        elf_bytes = elf_chain[0]
        again = run([str(backend_a), str(workdir / output_rel["ir0"] / rel)])
        if again != elf_bytes:
            return fail(f"backend_x64 output is not deterministic for {rel}")
        try:
            info = elf_emulator.parse_elf(elf_bytes)
            result = elf_emulator.run_elf(elf_bytes)
        except elf_emulator.ElfError as exc:
            return fail(f"ELF structural validation failed for {rel}: {exc}")
        except elf_emulator.ElfRunError as exc:
            return fail(f"ELF emulation failed for {rel}: {exc}")
        if info["entry"] != 0x4000B0:
            return fail(f"unexpected ELF entry for {rel}")
        if result["stdout"] != want_stdout or result["exit"] != want_exit or \
                result["stderr"] != b"" or result["trap"] is not None:
            return fail(
                f"ELF execution mismatch for {rel}: stdout={result['stdout']!r} "
                f"stderr={result['stderr']!r} exit={result['exit']} "
                f"trap={result['trap']!r}")
        write_bytes(workdir / "elf" / rel, elf_bytes)
        elf_chains[rel] = list(elf_chain)
        elf_records.append({
            "path": rel,
            "source_sha256": records[rel]["sha256"],
            "ir_sha256": records[rel]["stage0_ir_sha256"],
            "elf_sha256": sha256_bytes(elf_bytes),
            "elf_size": len(elf_bytes),
            "stdout_sha256": sha256_bytes(result["stdout"]),
            "exit": result["exit"],
            "trap": result["trap"],
            "emulator_steps": result["steps"],
            "structural_validation": True,
        })

    # ---- Lore-written stage1 artifact drivers ---------------------------
    # Both drivers are compiled from Lore source through the Lore-written
    # stage0 frontend/lowerer and backend_x64, then executed by the independent
    # Python x86-64 emulator with an offline virtual file table.
    stage1_elfs: dict[str, bytes] = {}
    driver_records = []
    for drv in STAGE1_DRIVER_SOURCES:
        if drv not in records:
            return fail(f"stage1 driver source not in bootstrap sources: {drv}")
        chain = []
        for ir_root in ("ir0", "ir1", "ir2"):
            ir_file = workdir / output_rel[ir_root] / drv
            elf_bytes = run([str(backend_a), str(ir_file)])
            if not elf_bytes.startswith(b"\x7fELF"):
                return fail(f"backend_x64 did not emit ELF for stage1 driver {drv}")
            chain.append(elf_bytes)
        if not (chain[0] == chain[1] == chain[2]):
            return fail(f"stage1 driver ELF fixpoint mismatch for {drv}")
        again = run([str(backend_a),
                     str(workdir / output_rel["ir0"] / drv)])
        if again != chain[0]:
            return fail(f"stage1 driver ELF is not deterministic for {drv}")
        try:
            validate_stage1_elf(chain[0])
        except RuntimeError as exc:
            return fail(f"stage1 driver ELF validation failed for {drv}: {exc}")
        out_rel = f"stage1/{Path(drv).stem}.elf"
        write_bytes(workdir / out_rel, chain[0])
        stage1_elfs[drv] = chain[0]
        driver_records.append({
            "source": drv,
            "elf_path": out_rel,
            "ir_sha256": records[drv]["stage0_ir_sha256"],
            "elf_sha256": sha256_bytes(chain[0]),
            "elf_size": len(chain[0]),
            "deterministic": True,
        })

    ast_driver = stage1_elfs["bootstrap/src/stage1_driver.lore"]
    elf_driver = stage1_elfs["bootstrap/src/stage1_elf_driver.lore"]
    stage1_targets = sorted(set(ELF_CORPUS) | set(STAGE1_DRIVER_SOURCES))
    artifact_checks = []
    fixpoint_checks = []
    elf_checks = []
    for rel in stage1_targets:
        ast_variants = [
            (workdir / output_rel[k] / rel).read_bytes()
            for k in ("ast0", "ast1", "ast2")
        ]
        ir_variants = [
            (workdir / output_rel[k] / rel).read_bytes()
            for k in ("ir0", "ir1", "ir2")
        ]
        try:
            ast_expected = validate_stage1_ast(ast_variants[0])
            ir_expected = validate_stage1_ir(ir_variants[0])
        except RuntimeError as exc:
            return fail(f"stage1 independent validation failed for {rel}: {exc}")
        for kind, variants, expected, cmd in (
                ("ast", ast_variants, ast_expected, "ast"),
                ("ir", ir_variants, ir_expected, "ir")):
            vpath = f"/artifact/{Path(rel).name}.{kind}.json"
            result = run_stage1_driver(
                ast_driver, ["stage1_driver", cmd, vpath],
                {vpath: variants[0]})
            if result["exit"] != 0 or result["stderr"] != b"" or \
                    result["trap"] is not None or result["stdout"] != expected:
                return fail(
                    f"stage1 driver {cmd} check mismatch for {rel}: "
                    f"stdout={result['stdout']!r} stderr={result['stderr']!r} "
                    f"exit={result['exit']} trap={result['trap']!r}")
            artifact_checks.append({
                "path": rel,
                "kind": kind,
                "driver": "bootstrap/src/stage1_driver.lore",
                "stdout": result["stdout"].decode("utf-8"),
                "stdout_sha256": sha256_bytes(result["stdout"]),
                "exit": result["exit"],
                "trap": result["trap"],
                "emulator_steps": result["steps"],
            })
            # Byte-identical fixpoint check through the Lore-written driver
            # on both adjacent canonical chain links.
            for a_idx, b_idx in ((0, 1), (1, 2)):
                if variants[a_idx] != variants[b_idx]:
                    return fail(f"{kind} chain mismatch for {rel}")
                exp_fix = stage1_expected_fixpoint(kind, variants[a_idx])
                res_fix = run_stage1_driver(
                    ast_driver,
                    ["stage1_driver", "fixpoint", kind, "/a", "/b"],
                    {"/a": variants[a_idx], "/b": variants[b_idx]})
                if res_fix["exit"] != 0 or res_fix["stderr"] != b"" or \
                        res_fix["trap"] is not None or \
                        res_fix["stdout"] != exp_fix:
                    return fail(
                        f"stage1 driver {kind} fixpoint mismatch for {rel}: "
                        f"stdout={res_fix['stdout']!r} "
                        f"stderr={res_fix['stderr']!r} "
                        f"exit={res_fix['exit']} trap={res_fix['trap']!r}")
                fixpoint_checks.append({
                    "path": rel,
                    "kind": kind,
                    "link": f"{a_idx}-{b_idx}",
                    "stdout_sha256": sha256_bytes(res_fix["stdout"]),
                    "exit": res_fix["exit"],
                    "trap": res_fix["trap"],
                    "emulator_steps": res_fix["steps"],
                })

    elf_inputs: dict[str, bytes] = {}
    for rel in sorted(ELF_CORPUS):
        elf_inputs[rel] = (workdir / "elf" / rel).read_bytes()
    for drv in STAGE1_DRIVER_SOURCES:
        elf_inputs[f"stage1/{Path(drv).stem}.elf"] = stage1_elfs[drv]
    for name in sorted(elf_inputs):
        data = elf_inputs[name]
        try:
            elf_expected = validate_stage1_elf(data)
        except RuntimeError as exc:
            return fail(f"stage1 independent ELF validation failed for {name}: {exc}")
        vpath = f"/artifact/{Path(name).name}"
        result = run_stage1_driver(
            elf_driver, ["stage1_elf_driver", "elf", vpath], {vpath: data})
        if result["exit"] != 0 or result["stderr"] != b"" or \
                result["trap"] is not None or result["stdout"] != elf_expected:
            return fail(
                f"stage1 ELF driver check mismatch for {name}: "
                f"stdout={result['stdout']!r} stderr={result['stderr']!r} "
                f"exit={result['exit']} trap={result['trap']!r}")
        elf_checks.append({
            "path": name,
            "driver": "bootstrap/src/stage1_elf_driver.lore",
            "stdout": result["stdout"].decode("utf-8"),
            "stdout_sha256": sha256_bytes(result["stdout"]),
            "exit": result["exit"],
            "trap": result["trap"],
            "emulator_steps": result["steps"],
        })
    for rel in sorted(ELF_CORPUS):
        chain = elf_chains[rel]
        for a_idx, b_idx in ((0, 1), (1, 2)):
            exp_fix = stage1_expected_fixpoint("elf", chain[a_idx])
            res_fix = run_stage1_driver(
                elf_driver,
                ["stage1_elf_driver", "fixpoint", "elf", "/a", "/b"],
                {"/a": chain[a_idx], "/b": chain[b_idx]})
            if res_fix["exit"] != 0 or res_fix["stderr"] != b"" or \
                    res_fix["trap"] is not None or \
                    res_fix["stdout"] != exp_fix:
                return fail(
                    f"stage1 ELF driver fixpoint mismatch for {rel}: "
                    f"stdout={res_fix['stdout']!r} "
                    f"stderr={res_fix['stderr']!r} "
                    f"exit={res_fix['exit']} trap={res_fix['trap']!r}")
            fixpoint_checks.append({
                "path": rel,
                "kind": "elf",
                "link": f"{a_idx}-{b_idx}",
                "stdout_sha256": sha256_bytes(res_fix["stdout"]),
                "exit": res_fix["exit"],
                "trap": res_fix["trap"],
                "emulator_steps": res_fix["steps"],
            })

    # ---- Stage1 compiler artifacts and self-host fixpoint --------------
    # The Lore-written stage0 frontend and backend_x64 each compile their own
    # full source through the Lore pipeline into static ELF64 binaries.  The
    # emitted stage1 compiler binaries are executed natively to compile the
    # full self-sources again; stage1_stage0 outputs must be byte-identical to
    # the pinned host stage0, and stage1_backend(stage1_stage0_ir(source))
    # must reproduce the stage1 compiler ELF byte-for-byte (stage2 == stage1).
    stage1_compiler_elfs: dict[str, bytes] = {}
    stage1_compiler_records = []
    for rel in STAGE1_COMPILER_SOURCES:
        chain = []
        for ir_root in ("ir0", "ir1", "ir2"):
            ir_file = workdir / output_rel[ir_root] / rel
            elf_bytes = run([str(backend_a), str(ir_file)])
            if not elf_bytes.startswith(b"\x7fELF"):
                return fail(f"backend_x64 did not emit stage1 compiler ELF for {rel}")
            chain.append(elf_bytes)
        if not (chain[0] == chain[1] == chain[2]):
            return fail(f"stage1 compiler ELF fixpoint mismatch for {rel}")
        again = run([str(backend_a),
                     str(workdir / output_rel["ir0"] / rel)])
        if again != chain[0]:
            return fail(f"stage1 compiler ELF is not deterministic for {rel}")
        try:
            validate_stage1_elf(chain[0])
        except RuntimeError as exc:
            return fail(f"stage1 compiler ELF validation failed for {rel}: {exc}")
        stem = "stage1_stage0" if rel == STAGE0_SOURCE else "stage1_backend"
        out_rel = f"stage1_compiler/{stem}.elf"
        out_path = workdir / out_rel
        write_bytes(out_path, chain[0])
        os.chmod(out_path, 0o755)
        stage1_compiler_elfs[rel] = chain[0]
        stage1_compiler_records.append({
            "role": stem,
            "source": rel,
            "elf_path": out_rel,
            "ir_sha256": records[rel]["stage0_ir_sha256"],
            "elf_sha256": sha256_bytes(chain[0]),
            "elf_size": len(chain[0]),
            "deterministic": True,
            "structural_validation": True,
        })

    stage1_stage0_bin = workdir / "stage1_compiler" / "stage1_stage0.elf"
    stage1_backend_bin = workdir / "stage1_compiler" / "stage1_backend.elf"
    native_output_map = {
        "check": "stage0_check", "ast": "stage0_ast", "canon": "stage1_src",
        "typed": "stage0_typed", "ir": "stage0_ir",
    }
    self_host_checks = []
    stage1_mode_runs = 0
    for rel in sources:
        modes_rec = []
        for mode in MODES:
            expected_out = (workdir / native_output_map[mode] / rel).read_bytes()
            result = run_capture([str(stage1_stage0_bin), mode, rel])
            if (result.returncode != 0 or result.stderr != b""):
                return fail(f"stage1 compiler native {mode} failed for {rel}")
            if result.stdout != expected_out:
                return fail(f"stage1 compiler native {mode} mismatch for {rel}")
            modes_rec.append({
                "mode": mode,
                "bytes": len(result.stdout),
                "sha256": sha256_bytes(result.stdout),
                "equal_to_host_stage0": True,
            })
            stage1_mode_runs += 1
        self_host_checks.append({
            "source": rel,
            "modes": modes_rec,
            "all_equal": True,
        })

    # Stage1 compiler also emits exact IR for the stdlib bundle and the
    # emitted ELF is reproduced by stage1_backend (self-host stdlib fixpoint).
    bundle_s1_ir = run([str(stage1_stage0_bin), "ir", STDLIB_BUNDLE_NAME],
                       cwd=extra_dir)
    if bundle_s1_ir != bundle_artifacts["ir"]:
        return fail("stage1 compiler stdlib bundle IR mismatch")
    bundle_stage1_line = {
        "bundle_sha256": sha256_bytes(bundle_bytes),
        "module_sha256": sha256_file(bootstrap_stdlib_path),
        "probe_sha256": sha256_file(probe_path),
        "host_check": True,
        "stage0_check": True,
        "stage0_ir_sha256": sha256_bytes(bundle_artifacts["ir"]),
        "stage1_ir_sha256": sha256_bytes(bundle_s1_ir),
        "stage1_ir_equal": True,
        "elf_sha256": sha256_bytes(bundle_elf),
        "elf_size": len(bundle_elf),
        "stdout": bundle_result["stdout"].decode("utf-8"),
        "exit": bundle_result["exit"],
        "emulator_steps": bundle_result["steps"],
        "native_exit": native_bundle.returncode,
        "structural_validation": True,
    }

    # Fail-closed parity: the compiled stage1 compiler produces identical
    # diagnostics to the host-built stage0 on every full stdlib file.
    full_stdlib_stage1_parity = 0
    for rec in full_stdlib_records:
        rel = rec["path"]
        host_res = run_capture([str(stage0_a), "check", rel])
        s1_res = run_capture([str(stage1_stage0_bin), "check", rel])
        if (s1_res.returncode != 1 or s1_res.stderr != b"" or
                s1_res.stdout != host_res.stdout):
            return fail(f"stage1 full stdlib diagnostic parity failed for {rel}")
        full_stdlib_stage1_parity += 1

    stage1_fixpoints = []
    for rel in STAGE1_COMPILER_SOURCES:
        ir_out = workdir / output_rel["ir0"] / rel
        stage1_ir_bytes = run([str(stage1_stage0_bin), "ir", rel])
        if stage1_ir_bytes != ir_out.read_bytes():
            return fail(f"stage1 compiler IR mismatch during fixpoint for {rel}")
        self_ir_path = workdir / "stage1_compiler" / (
            ("stage1_stage0" if rel == STAGE0_SOURCE else "stage1_backend") +
            ".self.ir.json")
        write_bytes(self_ir_path, stage1_ir_bytes)
        stage2_elf = run([str(stage1_backend_bin), str(self_ir_path)])
        if stage2_elf != stage1_compiler_elfs[rel]:
            return fail(f"stage1/stage2 compiler ELF fixpoint mismatch for {rel}")
        stage1_fixpoints.append({
            "source": rel,
            "ir_sha256": sha256_bytes(stage1_ir_bytes),
            "stage1_elf_sha256": sha256_bytes(stage1_compiler_elfs[rel]),
            "stage2_elf_sha256": sha256_bytes(stage2_elf),
            "equal": True,
        })
    bundle_stage2_elf = run([str(stage1_backend_bin),
                             str(bundle_ir_path)])
    if bundle_stage2_elf != bundle_elf:
        return fail("stage1/stage2 stdlib bundle ELF fixpoint mismatch")
    bundle_stage1_line["stage2_elf_sha256"] = sha256_bytes(bundle_stage2_elf)
    bundle_stage1_line["stage2_equal"] = True

    # Independent emulator validation of the real stage1 compiler binary on a
    # tiny source (virtual file table only, no host file access).
    tiny_source = b"fn main() -> i32 { return 0; }\n"
    tiny_path = extra_dir / "tiny.lore"
    write_bytes(tiny_path, tiny_source)
    tiny_expected = run([str(stage0_a), "check", "tiny.lore"], cwd=extra_dir)
    try:
        tiny_res = elf_emulator.run_elf(
            stage1_compiler_elfs[STAGE0_SOURCE],
            argv=["stage1_stage0", "check", "tiny.lore"],
            files={"tiny.lore": tiny_source},
            max_steps=STAGE1_MAX_STEPS)
    except elf_emulator.ElfError as exc:
        return fail(f"stage1 compiler emulator validation failed: {exc}")
    except elf_emulator.ElfRunError as exc:
        return fail(f"stage1 compiler emulation failed: {exc}")
    if (tiny_res["exit"] != 0 or tiny_res["stderr"] != b"" or
            tiny_res["trap"] is not None or
            tiny_res["stdout"] != tiny_expected):
        return fail("stage1 compiler emulator check mismatch")
    stage1_emulator_checks = [{
        "driver": "stage1_compiler/stage1_stage0.elf",
        "mode": "check",
        "source_sha256": sha256_bytes(tiny_source),
        "stdout_sha256": sha256_bytes(tiny_res["stdout"]),
        "exit": tiny_res["exit"],
        "trap": tiny_res["trap"],
        "emulator_steps": tiny_res["steps"],
        "matches_host_stage0": True,
    }]

    receipt = {
        "schema_version": 1,
        "kind": "bootstrap-frontend-receipt",
        "ok": True,
        "offline": True,
        "network": False,
        "stage": "stage1-self-hosting-compilers-and-dual-stdlib",
        "scope": {
            "implemented": [
                "lexer", "parser", "canonical AST JSON", "canonical token source",
                "name resolution", "type checker", "checked/typed AST JSON",
                "bootstrap IR lowering JSON", "deterministic diagnostics",
                "ownership/borrow/cleanup checker (move/linear/view/defer)",
                "bounded contract checker (requires/ensures/assert) with IR contract_check lowering",
                "Lore-written x86-64 ELF64 static backend for scalar/string/aggregate/view/call/contract IR subset",
                "ELF structural validation and independent Python x86-64 emulation",
                "os_args/os_file/os_file_read/encoding::byte_to_str ELF backend builtins with offline emulator virtual file table",
                "Lore-written stage1 artifact drivers compiled by Lore stage0+backend_x64 and emulated",
                "stage1 Lore-compiled stage0/backend ELF compiler binaries with native self-source parity and byte-identical stage1/stage2 fixpoint",
                "independent structural/emulator validation of stage1 compiler output",
                "bootstrap-visible stdlib subset compiled by host, stage0 and stage1 with ELF execution",
                "full stdlib fail-closed registered diagnostics with stage1 parity",
                "self-parse", "artifact fixpoint",
            ],
            "missing": [
                "errdefer/error-path and drop-declaration checking",
                "loop/refinement contracts, invariant/decreases, and impure or generic contracts",
                "generics/traits, runtime dangling-view R0007 descriptors, and heap reclamation",
                "full stdlib compilation inside the closed subset (outside construct diagnostics are fail-closed)",
                "full stage1/2/3 support for the complete production compiler outside the bootstrap subset",
            ],
        },
        "host_toolchain": {
            "name": version_data["name"],
            "version": version_data["version"],
            "stage": version_data.get("stage", ""),
            "binary_sha256": sha256_file(HOST_BIN),
            "source_tree_sha256": lock["host_source_tree_sha256"],
        },
        "pinned": {
            "lock": "bootstrap/stage0.lock.json",
            "lock_sha256": sha256_file(LOCK_PATH),
            "subset_manifest": "bootstrap/subset.json",
            "subset_manifest_sha256": lock["subset_manifest_sha256"],
            "version_file": "VERSION",
            "version_sha256": lock["version_sha256"],
        },
        "stdlib": {
            "digest_sha256": lock["stdlib_digest_sha256"],
            "files": [
                {"path": p.relative_to(ROOT).as_posix(), "sha256": sha256_file(p)}
                for p in stdlib_files()
            ],
            "bootstrap_visible": bundle_stage1_line,
            "full_corpus": full_stdlib_records,
            "full_corpus_stage1_diagnostic_parity": full_stdlib_stage1_parity,
        },
        "stage0_build": {
            "source": STAGE0_SOURCE,
            "flags": flags,
            "binary_sha256": sha256_bytes(bin_a),
            "rebuild_sha256": sha256_bytes(bin_b),
            "reproducible": reproducible_build,
        },
        "elf_backend": {
            "source": BACKEND_SOURCE,
            "flags": flags,
            "binary_sha256": sha256_bytes(backend_bin_a),
            "rebuild_sha256": sha256_bytes(backend_bin_b),
            "reproducible": backend_reproducible,
            "target": "x86_64-linux-elf64",
            "no_external_tools": True,
            "corpus": elf_records,
        },
        "stage1_drivers": {
            "sources": list(STAGE1_DRIVER_SOURCES),
            "binaries": driver_records,
            "targets": stage1_targets,
            "artifact_checks": artifact_checks,
            "elf_checks": elf_checks,
            "fixpoint_checks": fixpoint_checks,
            "all_ok": True,
        },
        "stage1_compiler": {
            "sources": list(STAGE1_COMPILER_SOURCES),
            "binaries": stage1_compiler_records,
            "self_host_checks": self_host_checks,
            "mode_runs": stage1_mode_runs,
            "fixpoint": stage1_fixpoints,
            "emulator_checks": stage1_emulator_checks,
            "all_ok": True,
        },
        "sources": [records[rel] for rel in sources],
        "fixpoint": {
            "ast_stage0_eq_stage1": all(
                r["stage0_ast_sha256"] == r["stage1_ast_sha256"]
                for r in records.values()),
            "ast_stage1_eq_stage2": all(
                r["stage1_ast_sha256"] == r["stage2_ast_sha256"]
                for r in records.values()),
            "canon_stage1_eq_stage2": all(
                r["stage1_canon_sha256"] == r["stage2_canon_sha256"]
                for r in records.values()),
            "canon_stage2_eq_stage3": all(
                r["stage2_canon_sha256"] == r["stage3_canon_sha256"]
                for r in records.values()),
            "typed_stage0_eq_stage1": all(
                r["stage0_typed_sha256"] == r["stage1_typed_sha256"]
                for r in records.values()),
            "typed_stage1_eq_stage2": all(
                r["stage1_typed_sha256"] == r["stage2_typed_sha256"]
                for r in records.values()),
            "ir_stage0_eq_stage1": all(
                r["stage0_ir_sha256"] == r["stage1_ir_sha256"]
                for r in records.values()),
            "ir_stage1_eq_stage2": all(
                r["stage1_ir_sha256"] == r["stage2_ir_sha256"]
                for r in records.values()),
        },
        "native_parity": {
            "equal": True,
            "engine": "native-direct",
            "modes": list(MODES),
            "corpus_files": [rel for rel in sources if rel != STAGE0_SOURCE],
            "stage0_self_modes": ["check"],
            "comparisons": native_checks,
        },
    }
    receipt_path = workdir / "receipt.json"
    receipt_path.write_text(json.dumps(receipt, sort_keys=True, indent=2) + "\n",
                            encoding="utf-8")
    print(f"bootstrap: ok sources={len(sources)} fixpoint=true "
          f"native_parity=true elf_corpus={len(elf_records)} "
          f"stage1_drivers={len(driver_records)} "
          f"stage1_compilers={len(stage1_compiler_records)} "
          f"stage1_fixpoint=true stdlib_bootstrap=1 "
          f"stdlib_full_fail_closed={len(full_stdlib_records)} "
          f"receipt={receipt_path}")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except RuntimeError as exc:
        print(f"bootstrap: error: {exc}", file=sys.stderr)
        raise SystemExit(1)
