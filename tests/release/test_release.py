#!/usr/bin/env python3
"""Offline unit tests for scripts/release.py / scripts/release.sh.

Standard library only; no network, no compiler build required (the fixture
uses a tiny fake executable as the compiler binary).
"""
from __future__ import annotations

import hashlib
import importlib.util
import json
import os
import subprocess
import sys
import tarfile
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
RELEASE_PY = ROOT / "scripts" / "release.py"
RELEASE_SH = ROOT / "scripts" / "release.sh"


def _load_release_module():
    spec = importlib.util.spec_from_file_location("lang_release", RELEASE_PY)
    assert spec is not None and spec.loader is not None
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def _write_fixture(root: Path) -> None:
    (root / "src").mkdir(parents=True)
    (root / "stdlib").mkdir()
    (root / "docs").mkdir(parents=True)
    (root / "build").mkdir()
    (root / "VERSION").write_text("1.2.3-test\n", encoding="utf-8")
    (root / "LICENSE").write_text("MIT License\n", encoding="utf-8")
    (root / "README.md").write_text("# fixture\n", encoding="utf-8")
    (root / "CHANGELOG.md").write_text("## [1.2.3-test]\n", encoding="utf-8")
    (root / "SECURITY.md").write_text("# security\n", encoding="utf-8")
    (root / "docs" / "releases.md").write_text("# releases\n", encoding="utf-8")
    (root / "src" / "main.c").write_text("int main(void) { return 0; }\n",
                                         encoding="utf-8")
    (root / "stdlib" / "core.lore").write_text("fn id(x: i32) -> i32 { x }\n",
                                               encoding="utf-8")
    (root / "scripts").mkdir()
    (root / "scripts" / "helper.sh").write_text("#!/bin/sh\nexit 0\n",
                                                encoding="utf-8")
    (root / "scripts" / "helper.sh").chmod(0o755)
    binary = root / "build" / "lang"
    binary.write_bytes(b"#!/bin/sh\necho lang-fixture\n")
    binary.chmod(0o755)
    _write_formal_artifacts(root)


def _proof_tree_sha256(root: Path) -> str:
    proofs_dir = root / "proofs" / "lean"
    lines = []
    for path in sorted(
        p for p in proofs_dir.rglob("*")
        if p.is_file() and (
            p.suffix == ".lean"
            or p.name in {"proof-manifest.json", "lean-toolchain"}
        )
    ):
        rel = path.relative_to(root).as_posix()
        lines.append(f"{rel}:{_sha256(path)}")
    return hashlib.sha256("\n".join(lines).encode("utf-8")).hexdigest()


def _write_formal_artifacts(root: Path) -> None:
    proofs_dir = root / "proofs" / "lean"
    proofs_dir.mkdir(parents=True)
    (proofs_dir / "Abi.lean").write_text(
        "theorem fixture_true : True := trivial\n", encoding="utf-8"
    )
    pin = "leanprover/lean4:v4.10.0"
    (proofs_dir / "lean-toolchain").write_text(pin + "\n", encoding="utf-8")
    (proofs_dir / "proof-manifest.json").write_text(
        '{"schema_version": 1, "theorems": []}\n', encoding="utf-8"
    )
    report = {
        "schema_version": 1,
        "kind": "proof-audit-report",
        "ok": True,
        "errors": [],
        "proof_source_sha256": _proof_tree_sha256(root),
        "lean_toolchain": {
            "pinned": pin,
            "version": "Lean (version 4.10.0, x86_64-linux)",
        },
        "modules": {
            "count": 1,
            "graph": [{"module": "Abi", "imports": []}],
            "compile_order": ["Abi"],
        },
        "forbidden_token_scan": {
            "files": ["Abi.lean"],
            "tokens": [
                "sorry", "admit", "axiom", "unsafe", "native_decide",
                "implemented_by",
            ],
            "violations": [],
        },
        "manifest": {
            "path": "proofs/lean/proof-manifest.json",
            "theorem_count": 2,
            "verified": 2,
            "violations": [],
        },
        "kernel_axiom_audit": {
            "executed": True,
            "allowed_axioms": ["Classical.choice", "Quot.sound", "propext"],
            "theorems": 2,
            "results": [
                {"theorem": "fixture_one", "module": "Abi",
                 "axioms": ["propext"], "ok": True},
                {"theorem": "fixture_two", "module": "Abi",
                 "axioms": [], "ok": True},
            ],
            "violations": [],
        },
        "theorem_graph": {
            "node_count": 2, "edge_count": 1, "nodes": [], "edges": [],
        },
        "coverage_matrix": {
            "entries": [{"task": "VER-TEST", "status": "infrastructure"}],
            "status_counts": {"infrastructure": 1},
        },
    }
    (root / "build" / "proof-audit.json").write_text(
        json.dumps(report, indent=2, sort_keys=True) + "\n", encoding="utf-8"
    )
    matrix = {
        "schema_version": 1,
        "kind": "release-target-matrix",
        "supported_targets": [
            {
                "id": "x86_64-linux-gnu", "os": "linux", "arch": "x86_64",
                "abi": "gnu", "object_format": "elf64",
                "status": "supported", "safety_claim": True,
            },
            {
                "id": "aarch64-linux-gnu", "os": "linux", "arch": "aarch64",
                "abi": "gnu", "object_format": "elf64",
                "status": "supported", "safety_claim": True,
            },
        ],
        "excluded_targets": [
            {
                "id": "x86_64-apple-darwin", "os": "darwin", "arch": "x86_64",
                "object_format": "macho", "status": "excluded",
                "safety_claim": False,
                "reason": "Mach-O/Darwin targets are excluded from claims.",
            },
            {
                "id": "x86_64-pc-windows-msvc", "os": "windows",
                "arch": "x86_64", "object_format": "pe",
                "status": "excluded", "safety_claim": False,
                "reason": "PE/Windows targets are excluded from claims.",
            },
        ],
    }
    matrix_path = root / "spec" / "target-matrix.json"
    matrix_path.parent.mkdir(parents=True)
    matrix_path.write_text(
        json.dumps(matrix, indent=2, sort_keys=True) + "\n", encoding="utf-8"
    )
    receipts = {
        "benchmarks/compile/results/quick-seed1.json": {
            "schema_version": 1, "kind": "compile-bench", "ok": True,
            "mode": "quick", "seed": 1,
            "status": {
                "schema_version": 1, "kind": "compile-bench-status",
                "ok": True, "all_tools_available": True,
                "all_versions_pinned": True, "parity_ok": True,
                "scaling_ok": True,
                "scenarios_ok": {"single_clean": True},
            },
        },
        "benchmarks/runtime/results/quick-seed1.json": {
            "schema_version": 1, "kind": "runtime-bench", "ok": True,
            "mode": "quick", "seed": 1,
            "gate": {"requested": False, "ok": False},
            "status": {
                "schema_version": 1, "kind": "runtime-bench-status",
                "ok": True, "all_tools_available": True,
                "all_versions_pinned": True, "parity_ok": True,
                "allocation_probe_ok": True,
                "workloads_ok": {"hello": True},
            },
        },
        "build/perf-gate.json": {
            "schema_version": 1, "kind": "perf-gate", "mode": "check",
            "ok": True, "timing_gating": False,
            "comparison": {"ok": True, "rows": [], "failures": []},
        },
    }
    for rel, payload in receipts.items():
        path = root / rel
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(
            json.dumps(payload, indent=2, sort_keys=True) + "\n",
            encoding="utf-8",
        )


def _sha256(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def _run_release(root: Path, out: Path, *extra: str,
                 env: dict[str, str] | None = None,
                 ) -> subprocess.CompletedProcess:
    cmd = [
        str(RELEASE_SH),
        "--root", str(root),
        "--binary", str(root / "build" / "lang"),
        "--out-dir", str(out),
        "--source-date-epoch", "0",
        *extra,
    ]
    return subprocess.run(cmd, capture_output=True, text=True, check=False,
                          env=env)


class ReleaseTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.mod = _load_release_module()

    def test_version_validation(self):
        self.assertEqual(self.mod.validate_version("0.0.1-scaffold"),
                         "0.0.1-scaffold")
        self.assertEqual(self.mod.validate_version("1.2.3+build.4"),
                         "1.2.3+build.4")
        for bad in ("", "../1.2.3", "1.2", "v1.2.3", "1.2.3/evil", "abc"):
            with self.assertRaises(self.mod.ReleaseError):
                self.mod.validate_version(bad)

    def test_deterministic_bundle_sbom_and_provenance(self):
        with tempfile.TemporaryDirectory(prefix="lang-release-test-") as tmp:
            base = Path(tmp)
            root = base / "repo"
            _write_fixture(root)
            out_a = base / "a"
            out_b = base / "b"
            proc = _run_release(root, out_a, "--sign", "none")
            self.assertEqual(proc.returncode, 0, proc.stderr + proc.stdout)
            proc = _run_release(root, out_b, "--sign", "none")
            self.assertEqual(proc.returncode, 0, proc.stderr + proc.stdout)

            version = "1.2.3-test"
            names = [
                f"lang-{version}-source.tar.gz",
                f"lang-{version}-{sys.platform}-{os.uname().machine}.tar.gz",
                f"lang-{version}.spdx.json",
                f"lang-{version}.cdx.json",
                f"lang-{version}.provenance.json",
                f"lang-{version}.attestation.json",
                f"lang-{version}.attestation.txt",
                "SHA256SUMS",
            ]
            for name in names:
                self.assertTrue((out_a / name).is_file(), name)
                self.assertEqual((out_a / name).read_bytes(),
                                 (out_b / name).read_bytes(),
                                 f"not deterministic: {name}")

            # Deterministic metadata + required contents in tarballs.
            source_tar = out_a / names[0]
            binary_tar = out_a / names[1]
            with tarfile.open(source_tar, "r:gz") as tar:
                members = tar.getmembers()
                member_names = [m.name for m in members]
                self.assertEqual(member_names, sorted(member_names))
                for m in members:
                    self.assertEqual((m.uid, m.gid, m.uname, m.gname),
                                     (0, 0, "", ""))
                    self.assertEqual(m.mtime, 0)
                self.assertIn(f"lang-{version}/VERSION", member_names)
                self.assertIn(f"lang-{version}/src/main.c", member_names)
                self.assertIn(f"lang-{version}/stdlib/core.lore", member_names)
                self.assertIn(f"lang-{version}/LICENSE", member_names)
                self.assertIn(f"lang-{version}/README.md", member_names)
                self.assertIn(f"lang-{version}/CHANGELOG.md", member_names)
                self.assertNotIn(f"lang-{version}/build/lang", member_names)
                version_raw = tar.extractfile(
                    tar.getmember(f"lang-{version}/VERSION")
                )
                self.assertEqual(version_raw.read().decode().strip(), version)
            with tarfile.open(binary_tar, "r:gz") as tar:
                member_names = [m.name for m in tar.getmembers()]
                self.assertIn(f"lang-{version}/bin/lang", member_names)
                self.assertIn(f"lang-{version}/stdlib/core.lore", member_names)

            # SHA256SUMS verifies; every manifest artifact is covered.
            sums = {}
            for line in (out_a / "SHA256SUMS").read_text().splitlines():
                digest, name = line.split("  ", 1)
                sums[name] = digest
                self.assertEqual(_sha256(out_a / name), digest)
            for name in names[:-1]:
                self.assertIn(name, sums)

            # SPDX SBOM hashes match real files, including tarballs.
            spdx = json.loads((out_a / names[2]).read_text())
            self.assertEqual(spdx["spdxVersion"], "SPDX-2.3")
            spdx_files = {f["fileName"]: f for f in spdx["files"]}
            self.assertIn(f"lang-{version}/src/main.c", spdx_files)
            main_hash = hashlib.sha256(
                (root / "src" / "main.c").read_bytes()
            ).hexdigest()
            self.assertEqual(
                spdx_files[f"lang-{version}/src/main.c"]["checksums"][0],
                {"algorithm": "SHA256", "checksumValue": main_hash},
            )
            self.assertIn("packages", spdx)

            # CycloneDX SBOM has artifact and file SHA-256 hashes.
            cdx = json.loads((out_a / names[3]).read_text())
            self.assertEqual(cdx["bomFormat"], "CycloneDX")
            cdx_hashes = {}
            for comp in cdx["components"]:
                sha = [h["content"] for h in comp["hashes"] if h["alg"] == "SHA-256"]
                self.assertEqual(len(sha), 1, comp["name"])
                cdx_hashes[comp["name"]] = sha[0]
            self.assertEqual(cdx_hashes[names[0]], _sha256(source_tar))
            self.assertEqual(cdx_hashes[names[1]], _sha256(binary_tar))
            self.assertEqual(cdx_hashes[f"lang-{version}/src/main.c"], main_hash)

            # Provenance binds tarballs and SBOMs by SHA-256.
            prov = json.loads((out_a / names[4]).read_text())
            self.assertEqual(prov["schema_version"], 1)
            self.assertEqual(prov["version"], version)
            self.assertEqual(prov["source_date_epoch"], 0)
            subjects = {s["name"]: s["digest"]["sha256"]
                        for s in prov["subject"]}
            self.assertEqual(subjects[names[0]], _sha256(source_tar))
            self.assertEqual(subjects[names[1]], _sha256(binary_tar))
            self.assertEqual(prov["signing"]["method"], "none")

            # check mode accepts the bundle.
            proc = subprocess.run(
                [str(RELEASE_SH), "check", str(out_a)],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(proc.returncode, 0, proc.stderr)

    def test_optional_minisign_signing_and_tamper_check(self):
        with tempfile.TemporaryDirectory(prefix="lang-release-sign-") as tmp:
            base = Path(tmp)
            root = base / "repo"
            _write_fixture(root)
            bin_dir = base / "bin"
            bin_dir.mkdir()
            stub = bin_dir / "minisign"
            stub.write_text(
                "#!/bin/sh\n"
                "target=\"\"\n"
                "while [ \"$#\" -gt 0 ]; do\n"
                "  case \"$1\" in\n"
                "    -s) shift 2 ;;\n"
                "    -Sm) target=\"$2\"; shift 2 ;;\n"
                "    *) target=\"$1\"; shift ;;\n"
                "  esac\n"
                "done\n"
                "test -n \"$target\" || exit 2\n"
                "printf 'untrusted comment: test\\nRWQtest\\n' > \"$target.minisig\"\n",
                encoding="utf-8",
            )
            stub.chmod(0o755)
            env = dict(os.environ)
            env["PATH"] = str(bin_dir) + os.pathsep + env.get("PATH", "")
            out = base / "out"
            proc = _run_release(
                root, out, "--sign", "minisign",
                "--minisign-key", "test-key", env=env,
            )
            self.assertEqual(proc.returncode, 0, proc.stderr + proc.stdout)
            version = "1.2.3-test"
            for name in (
                f"lang-{version}-source.tar.gz.minisig",
                f"lang-{version}.provenance.json.minisig",
                "SHA256SUMS.minisig",
            ):
                self.assertTrue((out / name).is_file(), name)
                self.assertGreater((out / name).stat().st_size, 0)
            prov = json.loads(
                (out / f"lang-{version}.provenance.json").read_text()
            )
            self.assertEqual(prov["signing"]["method"], "minisign")
            proc = subprocess.run(
                [str(RELEASE_SH), "check", str(out)],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(proc.returncode, 0, proc.stderr)

            # Tampering with an artifact is rejected by check.
            source_tar = out / f"lang-{version}-source.tar.gz"
            source_tar.write_bytes(source_tar.read_bytes() + b"x")
            proc = subprocess.run(
                [str(RELEASE_SH), "check", str(out)],
                capture_output=True, text=True, check=False,
            )
            self.assertNotEqual(proc.returncode, 0)

    def _check(self, *args: str) -> subprocess.CompletedProcess:
        return subprocess.run(
            [str(RELEASE_SH), "check", *args],
            capture_output=True, text=True, check=False,
        )

    def test_attestation_contents_and_recompute(self):
        with tempfile.TemporaryDirectory(prefix="lang-release-attest-") as tmp:
            base = Path(tmp)
            root = base / "repo"
            _write_fixture(root)
            out = base / "out"
            proc = _run_release(root, out, "--sign", "none")
            self.assertEqual(proc.returncode, 0, proc.stderr + proc.stdout)
            version = "1.2.3-test"
            att_path = out / f"lang-{version}.attestation.json"
            att_text_path = out / f"lang-{version}.attestation.txt"
            self.assertTrue(att_path.is_file())
            self.assertTrue(att_text_path.is_file())
            att = json.loads(att_path.read_text(encoding="utf-8"))
            self.assertEqual(att["schema_version"], 1)
            self.assertEqual(att["kind"], "formal-release-attestation")
            self.assertEqual(att["version"], version)
            self.assertEqual(att["proofs"]["commit"], att["commit"])
            self.assertEqual(att["proofs"]["source_sha256"],
                             _proof_tree_sha256(root))
            self.assertEqual(att["proofs"]["toolchain"]["pinned"],
                             "leanprover/lean4:v4.10.0")
            self.assertEqual(att["proofs"]["toolchain"]["version"], "4.10.0")
            audit = att["proofs"]["audit"]
            self.assertTrue(audit["ok"])
            self.assertEqual(audit["modules"], 1)
            self.assertEqual(audit["theorems_total"], 2)
            self.assertEqual(audit["theorems_verified"], 2)
            self.assertEqual(audit["forbidden_token_violations"], 0)
            self.assertTrue(audit["kernel_axiom_audit"]["executed"])
            self.assertEqual(audit["kernel_axiom_audit"]["violations"], 0)
            matrix = att["target_matrix"]
            self.assertEqual(
                [t["id"] for t in matrix["supported_targets"]],
                ["aarch64-linux-gnu", "x86_64-linux-gnu"],
            )
            self.assertEqual(
                [t["id"] for t in matrix["excluded_targets"]],
                ["x86_64-apple-darwin", "x86_64-pc-windows-msvc"],
            )
            self.assertEqual(
                [b["id"] for b in att["benchmarks"]],
                ["compile-bench", "perf-gate", "runtime-bench"],
            )
            for bench in att["benchmarks"]:
                self.assertTrue(bench["status"]["ok"])
                self.assertRegex(bench["sha256"], r"^[0-9a-f]{64}$")
            release = att["release"]
            compiler = release["compiler"]
            self.assertEqual(compiler["archive_path"],
                             f"lang-{version}/bin/lang")
            self.assertEqual(
                compiler["binary_sha256"],
                hashlib.sha256(
                    (root / "build" / "lang").read_bytes()
                ).hexdigest(),
            )
            self.assertEqual(
                release["sbom"]["spdx"]["sha256"],
                _sha256(out / f"lang-{version}.spdx.json"),
            )
            sums = {}
            for line in (out / "SHA256SUMS").read_text().splitlines():
                digest, name = line.split("  ", 1)
                sums[name] = digest
            self.assertEqual(release["checksums"]["covers"],
                             sorted(sums.keys()))
            self.assertIn(att_path.name, sums)
            self.assertIn(att_text_path.name, sums)
            # Explicitly no timestamp/host keys in the attestation.
            def walk(value):
                if isinstance(value, dict):
                    for key, item in value.items():
                        self.assertNotIn(
                            key,
                            {"created", "timestamp", "time", "built_at",
                             "host", "hostname", "username"},
                        )
                        walk(item)
                elif isinstance(value, list):
                    for item in value:
                        walk(item)
            walk(att)
            text = att_text_path.read_text(encoding="utf-8")
            self.assertIn("lang formal-artifact release attestation v1", text)
            self.assertIn("proof-modules: 1", text)
            self.assertIn("attestation-json-sha256:", text)
            # Recompute verification against the fixture inputs passes.
            proc = self._check("--recompute", "--root", str(root), str(out))
            self.assertEqual(proc.returncode, 0, proc.stderr + proc.stdout)
            self.assertIn("with attestation recompute", proc.stdout)

    def test_attestation_failure_paths(self):
        with tempfile.TemporaryDirectory(prefix="lang-release-attfail-") as tmp:
            base = Path(tmp)
            root = base / "repo"
            _write_fixture(root)
            out = base / "out"
            proc = _run_release(root, out, "--sign", "none")
            self.assertEqual(proc.returncode, 0, proc.stderr + proc.stdout)
            version = "1.2.3-test"

            # Missing proof audit input fails the build.
            missing = base / "missing-proof"
            import shutil
            shutil.copytree(root, missing)
            (missing / "build" / "proof-audit.json").unlink()
            proc = _run_release(
                missing, base / "out-missing", "--sign", "none",
            )
            self.assertNotEqual(proc.returncode, 0)
            self.assertIn("missing required proof audit", proc.stderr)

            # Malformed proof audit (violations) fails the build.
            malformed = base / "malformed-proof"
            shutil.copytree(root, malformed)
            report_path = malformed / "build" / "proof-audit.json"
            report = json.loads(report_path.read_text(encoding="utf-8"))
            report["forbidden_token_scan"]["violations"] = [
                {"file": "Abi.lean", "line": 1, "token": "sorry"}
            ]
            report_path.write_text(
                json.dumps(report, indent=2, sort_keys=True) + "\n",
                encoding="utf-8",
            )
            proc = _run_release(
                malformed, base / "out-malformed", "--sign", "none",
            )
            self.assertNotEqual(proc.returncode, 0)

            # Stale proof audit after proof source edit fails the build.
            stale = base / "stale-proof"
            shutil.copytree(root, stale)
            (stale / "proofs" / "lean" / "Abi.lean").write_text(
                "theorem fixture_true : True := trivial\n-- changed\n",
                encoding="utf-8",
            )
            proc = _run_release(stale, base / "out-stale", "--sign", "none")
            self.assertNotEqual(proc.returncode, 0)
            self.assertIn("stale proof audit", proc.stderr)

            # Mismatched target matrix fails recompute verification.
            matrix_root = base / "matrix-root"
            shutil.copytree(root, matrix_root)
            matrix_path = matrix_root / "spec" / "target-matrix.json"
            matrix = json.loads(matrix_path.read_text(encoding="utf-8"))
            matrix["excluded_targets"][0]["reason"] = "changed"
            matrix_path.write_text(
                json.dumps(matrix, indent=2, sort_keys=True) + "\n",
                encoding="utf-8",
            )
            proc = self._check(
                "--recompute", "--root", str(matrix_root), str(out)
            )
            self.assertNotEqual(proc.returncode, 0)
            self.assertIn("target_matrix", proc.stderr)

            # Stale benchmark receipt digest fails recompute verification.
            digest_root = base / "digest-root"
            shutil.copytree(root, digest_root)
            receipt_path = (
                digest_root / "benchmarks" / "runtime" / "results"
                / "quick-seed1.json"
            )
            receipt = json.loads(receipt_path.read_text(encoding="utf-8"))
            receipt["seed"] = 42
            receipt_path.write_text(
                json.dumps(receipt, indent=2, sort_keys=True) + "\n",
                encoding="utf-8",
            )
            proc = self._check(
                "--recompute", "--root", str(digest_root), str(out)
            )
            self.assertNotEqual(proc.returncode, 0)
            self.assertIn("attestation recompute", proc.stderr)

            # Tampered attestation with refreshed checksums still fails.
            tampered = base / "tampered-attestation"
            shutil.copytree(out, tampered)
            att_path = tampered / f"lang-{version}.attestation.json"
            att = json.loads(att_path.read_text(encoding="utf-8"))
            att["proofs"]["audit"]["theorems_verified"] = 999
            att_path.write_text(
                json.dumps(att, indent=2, sort_keys=True) + "\n",
                encoding="utf-8",
            )
            lines = []
            for line in (tampered / "SHA256SUMS").read_text().splitlines():
                _digest, name = line.split("  ", 1)
                lines.append(f"{_sha256(tampered / name)}  {name}")
            (tampered / "SHA256SUMS").write_text(
                "\n".join(sorted(lines)) + "\n", encoding="utf-8"
            )
            proc = self._check(str(tampered))
            self.assertNotEqual(proc.returncode, 0)

            # Tampered artifact is rejected by checksums.
            tampered_art = base / "tampered-artifact"
            shutil.copytree(out, tampered_art)
            tarball = tampered_art / f"lang-{version}-source.tar.gz"
            tarball.write_bytes(tarball.read_bytes() + b"x")
            proc = self._check(str(tampered_art))
            self.assertNotEqual(proc.returncode, 0)

    def test_self_test_entrypoint(self):
        proc = subprocess.run(
            [str(RELEASE_SH), "self-test"],
            capture_output=True, text=True, check=False,
        )
        self.assertEqual(proc.returncode, 0, proc.stderr + proc.stdout)
        self.assertIn("release self-test: OK", proc.stdout)


if __name__ == "__main__":
    unittest.main(verbosity=2)
