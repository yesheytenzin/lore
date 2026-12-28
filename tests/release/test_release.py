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

    def test_self_test_entrypoint(self):
        proc = subprocess.run(
            [str(RELEASE_SH), "self-test"],
            capture_output=True, text=True, check=False,
        )
        self.assertEqual(proc.returncode, 0, proc.stderr + proc.stdout)
        self.assertIn("release self-test: OK", proc.stdout)


if __name__ == "__main__":
    unittest.main(verbosity=2)
