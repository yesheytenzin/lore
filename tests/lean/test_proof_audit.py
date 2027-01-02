#!/usr/bin/env python3
"""Regression tests for the deterministic Lean proof audit (VER-20/21).

Covers the checked-in manifest/lint/coverage, rejection of forbidden proof
tokens, missing and weakened manifest theorems, disallowed axiom handling,
non-compiling modules, and deterministic report output.

Only Python's standard library is used.
"""

from __future__ import annotations

import hashlib
import importlib.util
import json
import os
import re
import shlex
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]
SCRIPT = REPO_ROOT / "scripts" / "proof_audit.py"
MANIFEST = REPO_ROOT / "proofs" / "lean" / "proof-manifest.json"


def load_auditor():
    spec = importlib.util.spec_from_file_location("proof_audit", SCRIPT)
    assert spec is not None and spec.loader is not None
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


AUDIT = load_auditor()


CACHE_ENV_KEYS = (
    "LANG_PROOF_CACHE",
    "LANG_PROOF_CACHE_DIR",
    "LANG_PROOF_CACHE_REPORT",
)


def clean_env(extra: dict[str, str] | None = None) -> dict[str, str]:
    env = os.environ.copy()
    for key in CACHE_ENV_KEYS:
        env.pop(key, None)
    if extra:
        env.update(extra)
    return env


def run_audit_cli(
    root: Path, report: Path | None = None, lean: str | None = None,
    extra_args: list[str] | None = None,
    env: dict[str, str] | None = None,
    timeout: int = 180,
):
    cmd = [sys.executable, str(SCRIPT), "--root", str(root), "--quiet"]
    if report is not None:
        cmd += ["--report", str(report)]
    if lean is not None:
        cmd += ["--lean", lean]
    if extra_args:
        cmd += extra_args
    proc = subprocess.run(
        cmd,
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        env=clean_env(env),
        timeout=timeout,
    )
    return proc


def write_lean_wrapper(path: Path, real_lean: str) -> None:
    path.write_text(
        "#!/bin/sh\n"
        'printf "%s\\n" "$*" >> "$FAKE_LEAN_LOG"\n'
        'if [ "$1" = "--version" ] && [ -n "${FAKE_LEAN_SUFFIX:-}" ]; then\n'
        f'  {shlex.quote(real_lean)} "$@" | '
        'sed "s/$/ ${FAKE_LEAN_SUFFIX}/"\n'
        "  exit 0\n"
        "fi\n"
        f"exec {shlex.quote(real_lean)} \"$@\"\n",
        encoding="utf-8",
    )
    path.chmod(0o755)


def read_log(path: Path) -> list[str]:
    if not path.is_file():
        return []
    return path.read_text(encoding="utf-8").splitlines()


def load_receipt(path: Path) -> dict:
    assert path.is_file(), f"missing cache receipt {path}"
    data = json.loads(path.read_text(encoding="utf-8"))
    assert data["schema_version"] == 1
    assert data["kind"] == "proof-cache-receipt"
    return data


def copy_repo_sources(dst: Path):
    """Copy proofs/lean plus files referenced by manifest coverage artifacts."""
    shutil.copytree(REPO_ROOT / "proofs" / "lean", dst / "proofs" / "lean")
    manifest = json.loads(MANIFEST.read_text(encoding="utf-8"))
    artifacts = set()
    for entry in manifest.get("coverage", []):
        for rel in entry.get("artifacts", []):
            artifacts.add(rel)
    for rel in sorted(artifacts):
        src = REPO_ROOT / rel
        if src.is_file():
            target = dst / rel
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(src, target)


def test_repo_static_clean():
    result = AUDIT.static_audit(REPO_ROOT)
    report = result["report"]
    assert report["ok"], report["errors"]
    assert report["proof_source_sha256"] == AUDIT.proof_source_sha256(REPO_ROOT)
    assert report["modules"]["count"] == len(report["modules"]["compile_order"])
    assert report["forbidden_token_scan"]["violations"] == []
    assert report["manifest"]["verified"] == report["manifest"]["theorem_count"]
    assert report["manifest"]["theorem_count"] >= 100
    assert report["theorem_graph"]["node_count"] >= 1000
    assert report["theorem_graph"]["edge_count"] > 0
    tasks = {e["task"] for e in report["coverage_matrix"]["entries"]}
    for required in ("VER-1", "VER-2", "VER-7", "VER-8", "VER-9", "VER-11",
                     "VER-12", "VER-14", "VER-15", "VER-16", "VER-20",
                     "VER-21", "VER-22"):
        assert required in tasks, required


def test_forbidden_tokens_rejected():
    for token in ("sorry", "admit", "axiom", "unsafe", "native_decide",
                  "implemented_by"):
        with tempfile.TemporaryDirectory(prefix="lore-proof-audit-neg-") as td:
            root = Path(td)
            copy_repo_sources(root)
            target = root / "proofs" / "lean" / "Abi.lean"
            target.write_text(
                target.read_text(encoding="utf-8")
                + f"\n-- mutation for regression test\ntheorem injected_{token} : True := by\n  {token}\n",
                encoding="utf-8",
            )
            report_path = root / "report.json"
            proc = run_audit_cli(root, report_path)
            assert proc.returncode == 1, (token, proc.returncode, proc.stderr)
            report = json.loads(report_path.read_text(encoding="utf-8"))
            assert report["ok"] is False
            assert any(
                token == v["token"] and v["file"] == "proofs/lean/Abi.lean"
                for v in report["forbidden_token_scan"]["violations"]
            ), report["forbidden_token_scan"]["violations"]


def test_missing_and_weakened_manifest_theorems_rejected():
    with tempfile.TemporaryDirectory(prefix="lore-proof-audit-neg-") as td:
        root = Path(td)
        copy_repo_sources(root)
        abi = root / "proofs" / "lean" / "Abi.lean"
        text = abi.read_text(encoding="utf-8")
        assert "theorem checkedAdd_result_bounded" in text
        abi.write_text(
            text.replace(
                "theorem checkedAdd_result_bounded",
                "theorem checkedAdd_result_bounded_removed",
                1,
            ),
            encoding="utf-8",
        )
        report_path = root / "report.json"
        proc = run_audit_cli(root, report_path)
        assert proc.returncode == 1
        report = json.loads(report_path.read_text(encoding="utf-8"))
        assert any(
            "manifest theorem missing: Lore.Backend.Abi.checkedAdd_result_bounded"
            in err
            for err in report["errors"]
        ), report["errors"]
        assert any(
            v["kind"] == "missing"
            for v in report["manifest"]["violations"]
        )
    with tempfile.TemporaryDirectory(prefix="lore-proof-audit-neg-") as td:
        root = Path(td)
        copy_repo_sources(root)
        elf = root / "proofs" / "lean" / "ElfLinkProofs.lean"
        text = elf.read_text(encoding="utf-8")
        old = "theorem rx_flags_wx_safe : rxFlags.wxSafe = true"
        assert old in text
        elf.write_text(
            text.replace(
                old,
                "theorem rx_flags_wx_safe : rxFlags.wxSafe = false",
                1,
            ),
            encoding="utf-8",
        )
        report_path = root / "report.json"
        proc = run_audit_cli(root, report_path)
        assert proc.returncode == 1
        report = json.loads(report_path.read_text(encoding="utf-8"))
        assert any(
            "manifest theorem signature mismatch: Lore.ElfLink.rx_flags_wx_safe"
            in err
            for err in report["errors"]
        ), report["errors"]
        assert any(
            v["kind"] == "weakened-signature"
            for v in report["manifest"]["violations"]
        )


def test_manifest_cannot_add_axioms_or_drop_required_tokens():
    with tempfile.TemporaryDirectory(prefix="lore-proof-audit-neg-") as td:
        root = Path(td)
        copy_repo_sources(root)
        manifest_path = root / "proofs" / "lean" / "proof-manifest.json"
        manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
        manifest["allowed_axioms"].append("customAx")
        manifest_path.write_text(json.dumps(manifest), encoding="utf-8")
        report_path = root / "report.json"
        proc = run_audit_cli(root, report_path)
        assert proc.returncode == 2
        report = json.loads(report_path.read_text(encoding="utf-8"))
        assert any("may not add nonstandard axioms" in e for e in report["errors"])

        manifest = json.loads(MANIFEST.read_text(encoding="utf-8"))
        manifest["forbidden_tokens"].remove("sorry")
        manifest_path.write_text(json.dumps(manifest), encoding="utf-8")
        proc = run_audit_cli(root, report_path)
        assert proc.returncode == 2
        report = json.loads(report_path.read_text(encoding="utf-8"))
        assert any("missing required tokens" in e for e in report["errors"])


def write_tiny_root(root: Path, body: str):
    lean_dir = root / "proofs" / "lean"
    lean_dir.mkdir(parents=True, exist_ok=True)
    pin = (REPO_ROOT / "proofs" / "lean" / "lean-toolchain").read_text(
        encoding="utf-8"
    ).strip()
    (lean_dir / "lean-toolchain").write_text(pin + "\n", encoding="utf-8")
    (lean_dir / "Tiny.lean").write_text(body, encoding="utf-8")
    manifest = {
        "schema_version": 1,
        "lean_toolchain": pin,
        "forbidden_tokens": list(AUDIT.REQUIRED_FORBIDDEN_TOKENS),
        "allowed_axioms": ["Classical.choice", "Quot.sound", "propext"],
        "modules": ["Tiny"],
        "theorems": [
            {
                "module": "Tiny",
                "name": "tiny_true",
                "full_name": "tiny_true",
                "signature": "theorem tiny_true : True",
            }
        ],
        "coverage": [
            {
                "task": "VER-TEST",
                "feature": "tiny-test",
                "status": "infrastructure",
                "modules": ["Tiny"],
                "theorems": ["tiny_true"],
                "artifacts": [],
                "limits": "synthetic audit self-test module",
            }
        ],
    }
    (lean_dir / "proof-manifest.json").write_text(
        json.dumps(manifest, indent=2) + "\n", encoding="utf-8"
    )


def test_pinned_lean_success_determinism_and_compile_failure():
    tiny_body = "-- no forbidden tokens in this comment: sorry axiom admit\n"
    tiny_body += "theorem tiny_true : True := trivial\n"
    with tempfile.TemporaryDirectory(prefix="lore-proof-audit-ok-") as td:
        root = Path(td)
        write_tiny_root(root, tiny_body)
        report_one = root / "report-one.json"
        proc = run_audit_cli(root, report_one)
        assert proc.returncode == 0, (proc.returncode, proc.stderr)
        first = report_one.read_bytes()
        report = json.loads(first.decode("utf-8"))
        assert report["ok"] is True
        assert report["kernel_axiom_audit"]["executed"] is True
        assert report["kernel_axiom_audit"]["results"] == [
            {
                "axioms": [],
                "module": "Tiny",
                "ok": True,
                "theorem": "tiny_true",
            }
        ]
        report_two = root / "report-two.json"
        proc = run_audit_cli(root, report_two)
        assert proc.returncode == 0
        assert report_one.read_bytes() == report_two.read_bytes()

        (root / "proofs" / "lean" / "Tiny.lean").write_text(
            "theorem tiny_true : True := by\n  exact missingName\n",
            encoding="utf-8",
        )
        report_bad = root / "report-bad.json"
        proc = run_audit_cli(root, report_bad)
        assert proc.returncode == 1, (proc.returncode, proc.stderr)
        bad = json.loads(report_bad.read_text(encoding="utf-8"))
        assert bad["ok"] is False
        assert bad["kernel_axiom_audit"]["executed"] is False
        assert any(
            "Lean compile failed for Tiny.lean" in e for e in bad["errors"]
        ), bad["errors"]


def test_proof_cache_hit_miss_receipts_and_determinism():
    tiny_body = "theorem tiny_true : True := trivial\n"
    real_lean, _, _ = AUDIT.resolve_lean(REPO_ROOT, None)
    with tempfile.TemporaryDirectory(prefix="lore-proof-cache-hit-") as td:
        root = Path(td)
        write_tiny_root(root, tiny_body)
        wrapper = root / "lean-wrapper"
        log = root / "lean.log"
        write_lean_wrapper(wrapper, real_lean)
        cache = root / "cache"
        env = {"FAKE_LEAN_LOG": str(log), "FAKE_LEAN_SUFFIX": "build-a"}

        receipt1 = root / "receipt-1.json"
        report1 = root / "report-1.json"
        t0 = time.monotonic()
        proc = run_audit_cli(
            root, report1, str(wrapper),
            ["--cache-dir", str(cache), "--cache-report", str(receipt1)],
            env,
        )
        miss_elapsed = time.monotonic() - t0
        assert proc.returncode == 0, (proc.returncode, proc.stderr, proc.stdout)
        report1_bytes = report1.read_bytes()
        report1_data = json.loads(report1_bytes)
        assert report1_data["ok"] is True
        rec1 = load_receipt(receipt1)
        assert rec1["status"] == "miss"
        assert rec1["read_status"] == "missing"
        assert rec1["rebuild_reason"] == "missing"
        assert rec1["rebuilt"] is True
        assert rec1["enabled"] is True
        assert rec1["elaborated"] is True
        assert rec1["lean_invocations"] > 0
        assert rec1["key_inputs"]["toolchain_version"].endswith("build-a")
        assert rec1["key_inputs"]["lean_flags"] == []
        assert rec1["key_inputs"]["module_dependency_closure"] == [
            {
                "module": "Tiny",
                "sha256": hashlib.sha256(
                    (root / "proofs" / "lean" / "Tiny.lean").read_bytes()
                ).hexdigest(),
                "imports": [],
            }
        ]
        first_log = read_log(log)
        assert len(first_log) == rec1["lean_invocations"] + 1, (
            first_log, rec1["lean_invocations"]
        )
        assert first_log[0] == "--version"
        assert all(line != "--version" for line in first_log[1:])

        artifact = cache / f"{rec1['key']}.json"
        assert artifact.is_file()
        artifact_bytes = artifact.read_bytes()
        assert hashlib.sha256(artifact_bytes).hexdigest() == rec1["artifact_sha256"]
        assert rec1["artifact"] == artifact.relative_to(root).as_posix()
        assert (cache / ".lock").is_file()
        assert not list(cache.glob("*.tmp"))
        assert str(root).encode() not in artifact_bytes
        entry = json.loads(artifact_bytes.decode("utf-8"))
        assert entry["kind"] == "proof-check-cache-entry"
        assert entry["key"] == rec1["key"]
        assert entry["payload_sha256"]

        receipt2 = root / "receipt-2.json"
        report2 = root / "report-2.json"
        t0 = time.monotonic()
        proc = run_audit_cli(
            root, report2, str(wrapper),
            ["--cache-dir", str(cache), "--cache-report", str(receipt2)],
            env,
        )
        hit_elapsed = time.monotonic() - t0
        assert proc.returncode == 0, (proc.returncode, proc.stderr, proc.stdout)
        rec2 = load_receipt(receipt2)
        assert rec2["status"] == "hit"
        assert rec2["read_status"] == "hit"
        assert rec2["rebuild_reason"] is None
        assert rec2["rebuilt"] is False
        assert rec2["elaborated"] is False
        assert rec2["lean_invocations"] == 0
        assert rec2["artifact_sha256"] == rec1["artifact_sha256"]
        assert report2.read_bytes() == report1_bytes
        assert hit_elapsed < 5.0, f"cache hit took {hit_elapsed:.3f}s"
        delta = read_log(log)[len(first_log):]
        assert delta == ["--version"], delta
        assert artifact.read_bytes() == artifact_bytes

        receipt3 = root / "receipt-3.json"
        report3 = root / "report-3.json"
        proc = run_audit_cli(
            root, report3, str(wrapper),
            ["--cache-dir", str(cache), "--cache-report", str(receipt3)],
            env,
        )
        assert proc.returncode == 0, (proc.returncode, proc.stderr)
        assert receipt3.read_bytes() == receipt2.read_bytes()
        assert report3.read_bytes() == report1_bytes

        # A fresh cache directory rebuilds the identical deterministic artifact
        # and report.
        cache_fresh = root / "cache-fresh"
        receipt_fresh = root / "receipt-fresh.json"
        report_fresh = root / "report-fresh.json"
        proc = run_audit_cli(
            root, report_fresh, str(wrapper),
            ["--cache-dir", str(cache_fresh),
             "--cache-report", str(receipt_fresh)],
            env,
        )
        assert proc.returncode == 0, (proc.returncode, proc.stderr)
        rec_fresh = load_receipt(receipt_fresh)
        artifact_fresh = cache_fresh / f"{rec_fresh['key']}.json"
        assert artifact_fresh.read_bytes() == artifact_bytes
        assert report_fresh.read_bytes() == report1_bytes
        assert miss_elapsed > 0


def test_proof_cache_source_toolchain_and_corruption_invalidation():
    real_lean, pin, _ = AUDIT.resolve_lean(REPO_ROOT, None)
    with tempfile.TemporaryDirectory(prefix="lore-proof-cache-inv-") as td:
        root = Path(td)
        write_tiny_root(root, "theorem tiny_true : True := trivial\n")
        wrapper = root / "lean-wrapper"
        log = root / "lean.log"
        write_lean_wrapper(wrapper, real_lean)
        cache = root / "cache"
        env_a = {"FAKE_LEAN_LOG": str(log), "FAKE_LEAN_SUFFIX": "build-a"}

        def run(label: str, env: dict[str, str], extra: list[str] | None = None):
            receipt = root / f"receipt-{label}.json"
            report = root / f"report-{label}.json"
            args = [
                "--cache-dir", str(cache),
                "--cache-report", str(receipt),
            ]
            if extra:
                args += extra
            proc = run_audit_cli(root, report, str(wrapper), args, env)
            return proc, report, receipt

        proc, report_a1, receipt_a1 = run("a1", env_a)
        assert proc.returncode == 0, (proc.returncode, proc.stderr)
        rec = load_receipt(receipt_a1)
        assert rec["status"] == "miss"
        assert rec["key_inputs"]["toolchain_pin"] == pin
        key_a = rec["key"]
        report_a1_bytes = report_a1.read_bytes()

        # Source change invalidates the key and forces elaboration.
        tiny = root / "proofs" / "lean" / "Tiny.lean"
        original = tiny.read_text(encoding="utf-8")
        tiny.write_text(
            original + "-- cache invalidation comment\n", encoding="utf-8"
        )
        before_log = len(read_log(log))
        proc, report_src, receipt_src = run("src", env_a)
        assert proc.returncode == 0, (proc.returncode, proc.stderr)
        rec_src = load_receipt(receipt_src)
        assert rec_src["status"] == "miss"
        assert rec_src["read_status"] == "missing"
        assert rec_src["rebuilt"] is True
        assert rec_src["lean_invocations"] > 0
        assert rec_src["key"] != key_a
        assert rec_src["key_inputs"]["lean_sources_sha256"] != rec[
            "key_inputs"
        ]["lean_sources_sha256"]
        assert report_src.read_bytes() != report_a1_bytes
        delta = read_log(log)[before_log:]
        assert any(line != "--version" for line in delta), delta
        key_src = rec_src["key"]

        # Toolchain identity change invalidates even though the pin matches.
        env_b = dict(
            env_a,
            FAKE_LEAN_SUFFIX=re.sub("build-a", "build-b", env_a["FAKE_LEAN_SUFFIX"]),
        )
        before_log = len(read_log(log))
        proc, report_b1, receipt_b1 = run("b1", env_b)
        assert proc.returncode == 0, (proc.returncode, proc.stderr)
        rec_b = load_receipt(receipt_b1)
        assert rec_b["status"] == "miss"
        assert rec_b["lean_invocations"] > 0
        assert rec_b["key"] != key_src
        assert rec_b["key_inputs"]["toolchain_version"].endswith("build-b")
        assert rec_b["key_inputs"]["toolchain_pin"] == pin
        assert any(
            line != "--version" for line in read_log(log)[before_log:]
        )
        report_b1_bytes = report_b1.read_bytes()

        # A matching toolchain version hits.
        before_log = len(read_log(log))
        proc, _, receipt_b2 = run("b2", env_b)
        assert proc.returncode == 0
        rec_b2 = load_receipt(receipt_b2)
        assert rec_b2["status"] == "hit"
        assert rec_b2["lean_invocations"] == 0
        assert read_log(log)[before_log:] == ["--version"]

        # Truncated/corrupt JSON is detected and rebuilt.
        artifact = cache / f"{rec_b['key']}.json"
        artifact.write_text("{broken", encoding="utf-8")
        before_log = len(read_log(log))
        proc, report_corr, receipt_corr = run("corrupt", env_b)
        assert proc.returncode == 0, (proc.returncode, proc.stderr)
        rec_corr = load_receipt(receipt_corr)
        assert rec_corr["status"] == "miss"
        assert rec_corr["read_status"] == "corrupt"
        assert rec_corr["rebuild_reason"] == "corrupt"
        assert rec_corr["rebuilt"] is True
        assert rec_corr["lean_invocations"] > 0
        assert report_corr.read_bytes() == report_b1_bytes
        assert any(line != "--version" for line in read_log(log)[before_log:])
        assert json.loads(artifact.read_text(encoding="utf-8"))["key"] == rec_b["key"]

        # A tampered payload with a stale checksum is rejected and rebuilt.
        entry = json.loads(artifact.read_text(encoding="utf-8"))
        entry["result"]["kernel_axiom_audit"]["results"][0]["axioms"] = [
            "propext"
        ]
        artifact.write_text(
            json.dumps(entry, indent=2, sort_keys=True) + "\n",
            encoding="utf-8",
        )
        proc, report_checksum, receipt_checksum = run("checksum", env_b)
        assert proc.returncode == 0, (proc.returncode, proc.stderr)
        rec_checksum = load_receipt(receipt_checksum)
        assert rec_checksum["status"] == "miss"
        assert rec_checksum["read_status"] == "checksum-mismatch"
        assert rec_checksum["rebuilt"] is True
        assert rec_checksum["lean_invocations"] > 0
        assert report_checksum.read_bytes() == report_b1_bytes

        # Rebuilt artifact validates and hits again.
        proc, _, receipt_repaired = run("repaired", env_b)
        assert proc.returncode == 0
        assert load_receipt(receipt_repaired)["status"] == "hit"


def test_proof_cache_bypass_missing_lean_and_invalid_config():
    real_lean, _, _ = AUDIT.resolve_lean(REPO_ROOT, None)
    with tempfile.TemporaryDirectory(prefix="lore-proof-cache-opt-") as td:
        root = Path(td)
        write_tiny_root(root, "theorem tiny_true : True := trivial\n")
        wrapper = root / "lean-wrapper"
        log = root / "lean.log"
        write_lean_wrapper(wrapper, real_lean)
        cache = root / "cache-never"
        env = {"FAKE_LEAN_LOG": str(log), "FAKE_LEAN_SUFFIX": ""}

        receipt_bypass = root / "receipt-bypass.json"
        proc = run_audit_cli(
            root, root / "report-bypass.json", str(wrapper),
            ["--no-cache", "--cache-dir", str(cache),
             "--cache-report", str(receipt_bypass)],
            env,
        )
        assert proc.returncode == 0, (proc.returncode, proc.stderr)
        rec = load_receipt(receipt_bypass)
        assert rec["status"] == "bypass"
        assert rec["read_status"] == "disabled"
        assert rec["enabled"] is False
        assert rec["rebuilt"] is False
        assert rec["artifact"] is None
        assert rec["lean_invocations"] > 0
        assert not cache.exists()

        receipt_env_off = root / "receipt-env-off.json"
        proc = run_audit_cli(
            root, root / "report-env-off.json", str(wrapper),
            ["--cache-dir", str(cache),
             "--cache-report", str(receipt_env_off)],
            dict(env, LANG_PROOF_CACHE="0"),
        )
        assert proc.returncode == 0, (proc.returncode, proc.stderr)
        assert load_receipt(receipt_env_off)["status"] == "bypass"
        assert not cache.exists()

        proc = run_audit_cli(
            root, root / "report-bad-env.json", str(wrapper),
            ["--cache-dir", str(cache)],
            dict(env, LANG_PROOF_CACHE="maybe"),
        )
        assert proc.returncode == 2
        assert "invalid LANG_PROOF_CACHE" in proc.stderr

        proc = run_audit_cli(
            root, root / "report-conflict.json", str(wrapper),
            ["--cache", "--no-cache"],
            env,
        )
        assert proc.returncode == 2

        # Environment cache directory and report paths are honored.
        env_cache = root / "cache-env"
        receipt_env = root / "receipt-env.json"
        proc = run_audit_cli(
            root, root / "report-env.json", str(wrapper),
            [],
            dict(
                env,
                LANG_PROOF_CACHE="1",
                LANG_PROOF_CACHE_DIR=str(env_cache),
                LANG_PROOF_CACHE_REPORT=str(receipt_env),
            ),
        )
        assert proc.returncode == 0, (proc.returncode, proc.stderr)
        rec_env = load_receipt(receipt_env)
        assert rec_env["status"] == "miss"
        assert (env_cache / f"{rec_env['key']}.json").is_file()

        # A warm cache cannot hide a missing pinned Lean toolchain.
        proc = run_audit_cli(
            root, root / "report-hit.json", str(wrapper),
            ["--cache-dir", str(cache), "--cache-report", str(root / "r-hit.json")],
            env,
        )
        assert proc.returncode == 0, (proc.returncode, proc.stderr)
        empty_elan = root / "empty-elan"
        missing_env = dict(
            env,
            PATH="/nonexistent",
            ELAN_HOME=str(empty_elan),
            LEAN="",
            LEAN_BIN="",
        )
        report_missing = root / "report-missing-lean.json"
        proc = run_audit_cli(
            root, report_missing, "/nonexistent/lean",
            ["--cache-dir", str(cache)],
            missing_env,
        )
        assert proc.returncode == 2
        assert "pinned Lean toolchain" in proc.stderr, proc.stderr
        missing = json.loads(report_missing.read_text(encoding="utf-8"))
        assert missing["ok"] is False
        assert any("pinned Lean toolchain" in e for e in missing["errors"])
        assert missing["kernel_axiom_audit"]["executed"] is False


def test_cache_key_components_and_payload_validation():
    with tempfile.TemporaryDirectory(prefix="lore-proof-cache-key-") as td:
        root = Path(td)
        write_tiny_root(root, "theorem tiny_true : True := trivial\n")
        static = AUDIT.static_audit(root)
        pin = (root / "proofs" / "lean" / "lean-toolchain").read_text(
            encoding="utf-8"
        ).strip()
        version_a = "Lean (version 4.10.0, build-a)"
        version_b = "Lean (version 4.10.0, build-b)"
        inputs_a = AUDIT.proof_cache_key_inputs(root, static, pin, version_a)
        inputs_b = AUDIT.proof_cache_key_inputs(root, static, pin, version_b)
        assert AUDIT.proof_cache_key(inputs_a) != AUDIT.proof_cache_key(inputs_b)
        assert inputs_a["manifest_sha256"] == hashlib.sha256(
            (root / "proofs" / "lean" / "proof-manifest.json").read_bytes()
        ).hexdigest()
        assert inputs_a["audit_script_sha256"] == hashlib.sha256(
            SCRIPT.read_bytes()
        ).hexdigest()
        assert inputs_a["lean_sources_sha256"] == inputs_b["lean_sources_sha256"]

        manifest_path = root / "proofs" / "lean" / "proof-manifest.json"
        manifest_path.write_text(
            manifest_path.read_text(encoding="utf-8") + "\n", encoding="utf-8"
        )
        static_manifest = AUDIT.static_audit(root)
        inputs_manifest = AUDIT.proof_cache_key_inputs(
            root, static_manifest, pin, version_a
        )
        assert inputs_manifest["manifest_sha256"] != inputs_a["manifest_sha256"]
        assert AUDIT.proof_cache_key(inputs_manifest) != AUDIT.proof_cache_key(
            inputs_a
        )

        tiny = root / "proofs" / "lean" / "Tiny.lean"
        tiny.write_text(
            tiny.read_text(encoding="utf-8") + "-- changed\n", encoding="utf-8"
        )
        static_source = AUDIT.static_audit(root)
        inputs_source = AUDIT.proof_cache_key_inputs(
            root, static_source, pin, version_a
        )
        assert inputs_source["lean_sources_sha256"] != inputs_a["lean_sources_sha256"]
        assert AUDIT.proof_cache_key(inputs_source) != AUDIT.proof_cache_key(
            inputs_a
        )

        manifest = static_source["manifest"]
        expected = static_source["expected_by_name"]
        valid = {
            "executed": True,
            "allowed_axioms": sorted(manifest["allowed_axioms"]),
            "theorems": 1,
            "results": [
                {
                    "theorem": "tiny_true",
                    "module": "Tiny",
                    "axioms": [],
                    "ok": True,
                }
            ],
            "violations": [],
        }
        assert AUDIT.validate_cached_audit(valid, manifest, expected) is None
        variants = []
        bad = json.loads(json.dumps(valid))
        bad["executed"] = False
        variants.append(bad)
        bad = json.loads(json.dumps(valid))
        bad["violations"] = [{"theorem": "tiny_true", "kind": "x"}]
        variants.append(bad)
        bad = json.loads(json.dumps(valid))
        bad["results"][0]["ok"] = False
        variants.append(bad)
        bad = json.loads(json.dumps(valid))
        bad["results"][0]["axioms"] = ["sorryAx"]
        variants.append(bad)
        bad = json.loads(json.dumps(valid))
        bad["theorems"] = 2
        variants.append(bad)
        bad = json.loads(json.dumps(valid))
        bad["results"] = []
        variants.append(bad)
        bad = json.loads(json.dumps(valid))
        bad["results"][0]["module"] = "Other"
        variants.append(bad)
        bad = json.loads(json.dumps(valid))
        bad["extra"] = True
        variants.append(bad)
        for candidate in variants:
            assert AUDIT.validate_cached_audit(
                candidate, manifest, expected
            ) == "invalid-payload", candidate


def test_axiom_output_parser_detects_disallowed_axioms():
    axioms, err = AUDIT.parse_axiom_output(
        "Foo.bar", "'Foo.bar' depends on axioms: [propext, sorryAx]"
    )
    assert err is None
    assert axioms == ["propext", "sorryAx"]
    assert not set(axioms) <= set(AUDIT.ALLOWED_STANDARD_AXIOMS)
    axioms, err = AUDIT.parse_axiom_output(
        "Foo.baz", "'Foo.baz' does not depend on any axioms"
    )
    assert err is None and axioms == []
    _, err = AUDIT.parse_axiom_output("Foo.missing", "unexpected output")
    assert err is not None


def main() -> int:
    tests = [
        test_repo_static_clean,
        test_forbidden_tokens_rejected,
        test_missing_and_weakened_manifest_theorems_rejected,
        test_manifest_cannot_add_axioms_or_drop_required_tokens,
        test_pinned_lean_success_determinism_and_compile_failure,
        test_proof_cache_hit_miss_receipts_and_determinism,
        test_proof_cache_source_toolchain_and_corruption_invalidation,
        test_proof_cache_bypass_missing_lean_and_invalid_config,
        test_cache_key_components_and_payload_validation,
        test_axiom_output_parser_detects_disallowed_axioms,
    ]
    for test in tests:
        test()
        print(f"ok {test.__name__}")
    print(f"proof audit regression tests passed ({len(tests)} tests)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
