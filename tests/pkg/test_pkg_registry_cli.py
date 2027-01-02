#!/usr/bin/env python3
"""Registry resolution, signed metadata, and network-refusal CLI tests (#102).

Uses local `file://` registries and Ed25519 signatures generated with the
OpenSSL CLI. No external network access is used.

Run from the repository root after `make -s build/lang`:

    python3 tests/pkg/test_pkg_registry_cli.py
"""
from __future__ import annotations

import hashlib
import http.server
import io
import json
import os
import shutil
import subprocess
import sys
import tarfile
import tempfile
import threading
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
LANG = ROOT / "build" / "lang"
OPENSSL = shutil.which("openssl")


def check(cond: bool, message: str) -> None:
    if not cond:
        raise AssertionError(message)


def run(args: list[object], cwd: Path | None = None,
        timeout: int = 60) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        [str(a) for a in args],
        cwd=str(cwd or ROOT),
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        timeout=timeout,
    )


def write(path: Path, text: str) -> Path:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text, encoding="utf-8")
    return path


def tree_sha256(root: Path) -> str:
    files: list[tuple[str, Path]] = []
    for dirpath, dirnames, filenames in os.walk(root):
        dirnames[:] = sorted(d for d in dirnames
                             if d not in {".git", ".lang", "build"})
        for name in sorted(filenames):
            p = Path(dirpath) / name
            files.append((p.relative_to(root).as_posix(), p))
    files.sort()
    h = hashlib.sha256()
    h.update(b"lang-tree-v1\n")
    for rel, p in files:
        fh = hashlib.sha256(p.read_bytes()).hexdigest()
        h.update(rel.encode("utf-8"))
        h.update(b"\0")
        h.update(fh.encode("ascii"))
        h.update(b"\n")
    return h.hexdigest()


def add_registry_package(reg: Path, name: str, version: str,
                         body: str = "pub fn value() -> i64 { return 1; }\n",
                         deps: str = "") -> tuple[str, str]:
    rel = f"packages/{name}/{version}"
    pkg = reg / rel
    write(pkg / "lang.toml",
          f'name = "{name}"\nversion = "{version}"\n'
          + (f"[dependencies]\n{deps}" if deps else ""))
    write(pkg / "src/lib.lore", body)
    return rel, tree_sha256(pkg)


def write_registry_index(reg: Path,
                         entries: list[tuple[str, str, str, str, bool]]) -> None:
    lines = ["index_version = 1", "schema_version = 1"]
    for name, version, rel, sha, yanked in entries:
        lines += [
            f"\n[[package.{name}]]",
            f'version = "{version}"',
            f'path = "{rel}"',
            f'tree_sha256 = "{sha}"',
        ]
        if yanked:
            lines.append("yanked = true")
    write(reg / "index.toml", "\n".join(lines) + "\n")


def make_app(app: Path, deps: str) -> None:
    write(app / "lang.toml",
          'name = "app"\nversion = "0.1.0"\n'
          f"[dependencies]\n{deps}")
    write(app / "src/mod_00.lore", "fn main() -> i32 { return 0; }\n")


def write_registry_config(app: Path, url: str,
                          public_key: str | None = None) -> None:
    text = (
        "registry_version = 1\n"
        "schema_version = 1\n"
        "[registry.default]\n"
        f'url = "{url}"\n'
    )
    if public_key is not None:
        text += f'public_key = "{public_key}"\n'
    write(app / ".lang/registries.toml", text)


def generate_ed25519(tmp: Path) -> tuple[Path, str]:
    check(OPENSSL is not None, "openssl CLI is required for signing tests")
    key = tmp / "signing-key.pem"
    proc = run([OPENSSL, "genpkey", "-algorithm", "ED25519", "-out", key])
    check(proc.returncode == 0, f"openssl keygen failed: {proc.stderr}")
    der = subprocess.run(
        [str(OPENSSL), "pkey", "-in", str(key), "-pubout", "-outform", "DER"],
        stdout=subprocess.PIPE, stderr=subprocess.PIPE, check=True).stdout
    check(len(der) >= 32, "unexpected Ed25519 public key encoding")
    return key, der[-32:].hex()


def sign_index(tmp: Path, key: Path, reg: Path) -> None:
    sig = tmp / "index.sig.bin"
    proc = run([OPENSSL, "pkeyutl", "-sign", "-inkey", key, "-rawin",
                "-in", reg / "index.toml", "-out", sig])
    check(proc.returncode == 0, f"openssl sign failed: {proc.stderr}")
    write(reg / "index.toml.sig", sig.read_bytes().hex() + "\n")


def test_registry_resolution_lock_fetch_vendor() -> None:
    with tempfile.TemporaryDirectory(prefix="lang-pkg-reg-") as td:
        tmp = Path(td)
        reg = tmp / "registry"
        app = tmp / "app"
        u12 = add_registry_package(reg, "util", "1.2.0")
        u13 = add_registry_package(reg, "util", "1.3.0")
        u20 = add_registry_package(reg, "util", "2.0.0")
        greet = add_registry_package(
            reg, "greet", "1.0.0",
            'pub fn greet() -> i64 { return 7; }\n',
            'util = { version = "^1.2.0", registry = "default" }\n')
        entries = [
            ("util", "1.2.0", u12[0], u12[1], False),
            ("util", "1.3.0", u13[0], u13[1], False),
            ("util", "2.0.0", u20[0], u20[1], False),
            ("greet", "1.0.0", greet[0], greet[1], False),
        ]
        write_registry_index(reg, entries)
        write_registry_config(app, f"file://{reg}")
        make_app(app, 'util = { version = "^1.0.0", registry = "default" }\n'
                      'greet = { version = "^1.0", registry = "default" }\n')

        r = run([LANG, "pkg", "tree", app, "--json"])
        check(r.returncode == 0, f"registry tree failed: {r.stderr}")
        tree = json.loads(r.stdout)
        by_name = {p["name"]: p for p in tree["packages"]}
        check(set(by_name) == {"util", "greet"}, f"packages wrong: {by_name}")
        check(by_name["util"]["version"] == "1.3.0" and
              by_name["util"]["source"] == "registry" and
              by_name["util"]["registry"] == "default" and
              by_name["util"]["tree_sha256"] == u13[1],
              f"highest compatible registry version not selected: {by_name}")
        check(by_name["greet"]["dependencies"] == ["util"],
              f"transitive registry edge missing: {by_name['greet']}")
        check(tree["lock"]["status"] == "missing",
              f"lock should be missing: {tree['lock']}")

        r = run([LANG, "pkg", "lock", app])
        check(r.returncode == 0, f"registry lock failed: {r.stderr}")
        lock_path = app / "lang.lock"
        lock1 = lock_path.read_bytes()
        text = lock1.decode("utf-8")
        check('source = "registry"' in text and
              'registry = "default"' in text and
              'version = "1.3.0"' in text and
              f'tree_sha256 = "{u13[1]}"' in text and
              'dependencies = ["util"]' in text,
              f"registry lock entry wrong:\n{text}")
        r = run([LANG, "pkg", "lock", app])
        check(r.returncode == 0 and lock_path.read_bytes() == lock1,
              "registry lock is not deterministic")
        r = run([LANG, "pkg", "lock", app, "--check"])
        check(r.returncode == 0 and "up to date" in r.stdout,
              f"registry lock check failed: {r.stdout}{r.stderr}")

        r = run([LANG, "pkg", "fetch", app, "--offline", "--locked"])
        check(r.returncode == 1 and "needs fetch" in r.stderr and
              "offline" in r.stderr,
              f"offline fetch without cache should fail: {r.stdout}{r.stderr}")

        r = run([LANG, "pkg", "fetch", app, "--locked", "--json"])
        check(r.returncode == 0, f"registry fetch failed: {r.stderr}")
        rec = json.loads(r.stdout)
        check(rec["ok"] is True and rec["fetched"] == 2 and
              rec["packages"][0]["source"] == "registry",
              f"bad registry fetch receipt: {rec}")
        fm = (app / ".lang/pkg/fetch.toml").read_text(encoding="utf-8")
        check('source = "registry"' in fm and
              'registry = "default"' in fm,
              f"fetch manifest missing registry metadata:\n{fm}")
        check((app / ".lang/pkg/util/lang.toml").is_file(),
              "registry package not cached")

        r = run([LANG, "pkg", "fetch", app, "--offline", "--locked", "--json"])
        check(r.returncode == 0, f"offline locked fetch failed: {r.stderr}")
        off = json.loads(r.stdout)
        check(off["offline"] is True and off["fetched"] == 0 and
              all(p["cached"] for p in off["packages"]),
              f"bad offline receipt: {off}")

        out1 = tmp / "vendor-a"
        out2 = tmp / "vendor-b"
        check(run([LANG, "pkg", "vendor", app, "--out", out1]).returncode == 0,
              "registry vendor 1 failed")
        check(run([LANG, "pkg", "vendor", app, "--out", out2]).returncode == 0,
              "registry vendor 2 failed")
        vm1 = (out1 / "vendor/lang-vendor.toml").read_bytes()
        vm2 = (out2 / "vendor/lang-vendor.toml").read_bytes()
        check(vm1 == vm2, "registry vendor manifest is not deterministic")
        vmt = vm1.decode("utf-8")
        check('source = "registry"' in vmt and
              'registry = "default"' in vmt and
              f'tree_sha256 = "{u13[1]}"' in vmt,
              f"vendor manifest missing registry fields:\n{vmt}")
        check(tree_sha256(out1 / "vendor/util") == u13[1],
              "vendored registry package tree hash mismatch")

        shutil.copytree(out1 / "vendor", app / "vendor")
        shutil.rmtree(app / ".lang")
        r = run([LANG, "pkg", "fetch", app, "--offline", "--locked", "--json"])
        check(r.returncode == 0, f"vendor-only offline fetch failed: {r.stderr}")
        write(app / "vendor/util/src/lib.lore",
              "pub fn value() -> i64 { return 999; }\n")
        r = run([LANG, "pkg", "fetch", app, "--offline", "--locked"])
        check(r.returncode == 1 and "vendor integrity error" in r.stderr,
              f"tampered registry vendor should fail: {r.stdout}{r.stderr}")
        shutil.rmtree(app / "vendor")
        write_registry_config(app, f"file://{reg}")

        # repair cache via explicit fetch
        r = run([LANG, "pkg", "fetch", app, "--locked"])
        check(r.returncode == 0, f"registry fetch after .lang removal failed: "
                                 f"{r.stderr}")

        # advancing the registry index never changes the locked graph
        u14 = add_registry_package(reg, "util", "1.4.0")
        entries.insert(3, ("util", "1.4.0", u14[0], u14[1], False))
        write_registry_index(reg, entries)
        r = run([LANG, "pkg", "tree", app, "--json"])
        check(r.returncode == 0, f"locked registry tree failed: {r.stderr}")
        pinned = {p["name"]: p for p in json.loads(r.stdout)["packages"]}
        check(pinned["util"]["version"] == "1.3.0",
              "moving registry index changed locked version")
        r = run([LANG, "pkg", "lock", app, "--check"])
        check(r.returncode == 0, f"locked registry check failed: {r.stderr}")

        r = run([LANG, "pkg", "update", app, "--json"])
        check(r.returncode == 0, f"registry update failed: {r.stderr}")
        rec = json.loads(r.stdout)
        check(rec["changed"] is True, f"update should change lock: {rec}")
        check('version = "1.4.0"' in lock_path.read_text(encoding="utf-8"),
              "update did not select newer registry version")

        # yanked versions are skipped by update; already-locked stays usable
        entries = [e for e in entries if not (e[0] == "util" and
                                              e[1] == "1.4.0")]
        entries.append(("util", "1.4.0", u14[0], u14[1], True))
        write_registry_index(reg, entries)
        r = run([LANG, "pkg", "lock", app, "--check"])
        check(r.returncode == 0,
              "locked yanked version must remain reproducible offline")
        r = run([LANG, "pkg", "update", app])
        check(r.returncode == 0, f"update past yanked failed: {r.stderr}")
        check('version = "1.3.0"' in lock_path.read_text(encoding="utf-8"),
              "update selected yanked version")


def test_signed_registry_metadata() -> None:
    with tempfile.TemporaryDirectory(prefix="lang-pkg-sig-") as td:
        tmp = Path(td)
        reg = tmp / "registry"
        app = tmp / "app"
        rel, sha = add_registry_package(reg, "util", "1.2.0")
        write_registry_index(reg, [("util", "1.2.0", rel, sha, False)])
        key, public_key = generate_ed25519(tmp)
        sign_index(tmp, key, reg)
        write_registry_config(app, f"file://{reg}", public_key)
        make_app(app, 'util = { version = "^1.2", registry = "default" }\n')

        r = run([LANG, "pkg", "lock", app])
        check(r.returncode == 0, f"signed registry lock failed: {r.stderr}")

        # tampered signed metadata fails verification
        orig = (reg / "index.toml").read_text(encoding="utf-8")
        write(reg / "index.toml", orig + "# tampered metadata\n")
        r = run([LANG, "pkg", "lock", app, "--check"])
        check(r.returncode == 1 and "signature verification failed" in r.stderr,
              f"tampered metadata must fail signature: {r.stdout}{r.stderr}")
        r = run([LANG, "pkg", "update", app])
        check(r.returncode == 1 and "signature" in r.stderr,
              f"update must reject tampered metadata: {r.stdout}{r.stderr}")
        write(reg / "index.toml", orig)

        # missing signature fails
        sig_text = (reg / "index.toml.sig").read_text(encoding="utf-8")
        (reg / "index.toml.sig").unlink()
        r = run([LANG, "pkg", "lock", app, "--check"])
        check(r.returncode == 1 and "missing index.toml.sig" in r.stderr,
              f"missing signature must fail: {r.stdout}{r.stderr}")

        # malformed signature fails
        write(reg / "index.toml.sig", "00" * 64 + "\n")
        r = run([LANG, "pkg", "lock", app, "--check"])
        check(r.returncode == 1 and "signature verification failed" in r.stderr,
              f"bad signature must fail: {r.stdout}{r.stderr}")
        write(reg / "index.toml.sig", sig_text)

        # signature present without configured public key fails closed
        write_registry_config(app, f"file://{reg}")
        r = run([LANG, "pkg", "lock", app, "--check"])
        check(r.returncode == 1 and "no public_key is configured" in r.stderr,
              f"unverified signature must fail closed: {r.stdout}{r.stderr}")
        write_registry_config(app, f"file://{reg}", public_key)

        # valid metadata signature still cannot hide a bad package hash
        write(reg / f"{rel}/src/lib.lore",
              "pub fn value() -> i64 { return 999; }\n")
        r = run([LANG, "pkg", "fetch", app, "--locked"])
        check(r.returncode == 1 and "registry integrity error" in r.stderr and
              "tree hash mismatch" in r.stderr,
              f"tampered package content must fail hash check: "
              f"{r.stdout}{r.stderr}")


def test_registry_failure_paths_and_network_refusal() -> None:
    with tempfile.TemporaryDirectory(prefix="lang-pkg-regfail-") as td:
        tmp = Path(td)
        reg = tmp / "registry"
        rel, sha = add_registry_package(reg, "util", "1.2.0")
        write_registry_index(reg, [("util", "1.2.0", rel, sha, False)])

        # bad index hash
        app = tmp / "app-bad-hash"
        write_registry_config(app, f"file://{reg}")
        make_app(app, 'util = { version = "^1.2", registry = "default" }\n')
        write_registry_index(reg, [("util", "1.2.0", rel, "0" * 64, False)])
        r = run([LANG, "pkg", "lock", app])
        check(r.returncode == 1 and "registry integrity error" in r.stderr and
              "tree hash mismatch" in r.stderr,
              f"bad registry hash must fail: {r.stdout}{r.stderr}")
        check(not (app / "lang.lock").exists(),
              "failed registry lock must not write lockfile")
        write_registry_index(reg, [("util", "1.2.0", rel, sha, False)])

        # missing registry config
        no_cfg = tmp / "app-no-config"
        make_app(no_cfg, 'util = { version = "^1.2" }\n')
        r = run([LANG, "pkg", "lock", no_cfg])
        check(r.returncode == 1 and "registries.toml" in r.stderr,
              f"missing registry config must fail: {r.stdout}{r.stderr}")

        # unsatisfiable and yanked-only constraints
        unsat = tmp / "app-unsat"
        write_registry_config(unsat, f"file://{reg}")
        make_app(unsat, 'util = { version = "^2.0.0" }\n')
        r = run([LANG, "pkg", "lock", unsat])
        check(r.returncode == 1 and "no version of 'util'" in r.stderr and
              "^2.0.0" in r.stderr,
              f"unsatisfiable constraint must fail: {r.stdout}{r.stderr}")

        write_registry_index(reg, [("util", "1.2.0", rel, sha, True)])
        r = run([LANG, "pkg", "lock", app])
        check(r.returncode == 1 and "no non-yanked version" in r.stderr,
              f"yanked-only selection must fail: {r.stdout}{r.stderr}")
        write_registry_index(reg, [("util", "1.2.0", rel, sha, False)])

        # conflicting transitive registry version requirements fail closed
        u20 = add_registry_package(reg, "util", "2.0.0")
        a_pkg = add_registry_package(
            reg, "depa", "1.0.0", "pub fn a() -> i64 { return 1; }\n",
            'util = { version = "^1.2.0" }\n')
        b_pkg = add_registry_package(
            reg, "depb", "1.0.0", "pub fn b() -> i64 { return 2; }\n",
            'util = { version = "^2.0.0" }\n')
        write_registry_index(reg, [
            ("util", "1.2.0", rel, sha, False),
            ("util", "2.0.0", u20[0], u20[1], False),
            ("depa", "1.0.0", a_pkg[0], a_pkg[1], False),
            ("depb", "1.0.0", b_pkg[0], b_pkg[1], False),
        ])
        conflict = tmp / "app-conflict"
        write_registry_config(conflict, f"file://{reg}")
        make_app(conflict, 'depa = { version = "^1.0" }\n'
                           'depb = { version = "^1.0" }\n')
        r = run([LANG, "pkg", "lock", conflict])
        check(r.returncode == 1 and "incompatible registry versions" in r.stderr
              and "'util'" in r.stderr,
              f"conflicting registry versions must fail: {r.stdout}{r.stderr}")

        # locked graph is stale when manifest constraint no longer matches
        r = run([LANG, "pkg", "lock", app])
        check(r.returncode == 0, f"baseline lock failed: {r.stderr}")
        write(app / "lang.toml",
              'name = "app"\nversion = "0.1.0"\n[dependencies]\n'
              'util = { version = "^2.0.0", registry = "default" }\n')
        r = run([LANG, "pkg", "tree", app])
        check(r.returncode == 1 and "does not satisfy" in r.stderr and
              "lang pkg update" in r.stderr,
              f"stale registry lock must fail loudly: {r.stdout}{r.stderr}")
        make_app(app, 'util = { version = "^1.2", registry = "default" }\n')

        # missing offline cache/vendor for locked registry dependency
        r = run([LANG, "pkg", "fetch", app, "--offline", "--locked"])
        check(r.returncode == 1 and "needs fetch" in r.stderr and
              "offline" in r.stderr,
              f"missing offline registry cache must fail: "
              f"{r.stdout}{r.stderr}")

        # build/check/test fail loudly and never touch the network
        src = app / "src/mod_00.lore"
        for cmd in (
            [LANG, "check", app],
            [LANG, "check", src],
            [LANG, "build", src, "-o", tmp / "out-bin"],
            [LANG, "test", src],
        ):
            r = run(cmd)
            check(r.returncode == 1 and "needs fetch" in r.stderr and
                  "never access the network" in r.stderr,
                  f"offline command must fail loudly for {cmd}: "
                  f"{r.stdout}{r.stderr}")

        # remote registry metadata is refused in non-network commands and
        # unsupported by the explicit fetch transport
        remote = tmp / "app-remote"
        write_registry_config(remote, "https://invalid.example/registry")
        make_app(remote, 'util = { version = "^1.2" }\n')
        r = run([LANG, "pkg", "lock", remote], timeout=30)
        check(r.returncode == 1 and "requires explicit network fetch" in r.stderr,
              f"remote registry lock must refuse network: {r.stderr}")
        check(not (remote / "lang.lock").exists(),
              "failed remote registry lock must not write lockfile")
        r = run([LANG, "pkg", "fetch", remote], timeout=30)
        check(r.returncode == 1 and
              "HTTPS registry transport is not supported" in r.stderr,
              f"HTTPS registry fetch must fail explicitly: {r.stderr}")

        # remote git dependencies likewise fail loudly in build/check/test
        git_app = tmp / "app-remote-git"
        make_app(git_app, 'glib = { git = "https://invalid.example/r.git", '
                          'branch = "main" }\n')
        gsrc = git_app / "src/mod_00.lore"
        for cmd in (
            [LANG, "check", git_app],
            [LANG, "check", gsrc],
            [LANG, "build", gsrc, "-o", tmp / "out-git"],
            [LANG, "test", gsrc],
        ):
            r = run(cmd, timeout=30)
            check(r.returncode == 1 and "needs fetch" in r.stderr and
                  "never access the network" in r.stderr,
                  f"remote git command must fail loudly for {cmd}: "
                  f"{r.stdout}{r.stderr}")


def add_registry_package_at(reg: Path, rel: str, name: str, version: str,
                            body: str = "pub fn value() -> i64 { return 1; }\n",
                            deps: str = "") -> str:
    pkg = reg / rel
    write(pkg / "lang.toml",
          f'name = "{name}"\nversion = "{version}"\n'
          + (f"[dependencies]\n{deps}" if deps else ""))
    write(pkg / "src/lib.lore", body)
    return tree_sha256(pkg)


def test_registry_add_manifest_lock_and_rollback() -> None:
    with tempfile.TemporaryDirectory(prefix="lang-pkg-addreg-") as td:
        tmp = Path(td)
        reg = tmp / "registry"
        u12 = add_registry_package(reg, "util", "1.2.0")
        u13 = add_registry_package(reg, "util", "1.3.0")
        u20 = add_registry_package(reg, "util", "2.0.0")
        greet = add_registry_package(reg, "greet", "1.0.0")
        entries = [
            ("util", "1.2.0", u12[0], u12[1], False),
            ("util", "1.3.0", u13[0], u13[1], False),
            ("util", "2.0.0", u20[0], u20[1], False),
            ("greet", "1.0.0", greet[0], greet[1], False),
        ]
        write_registry_index(reg, entries)
        app = tmp / "app"
        make_app(app, "")
        write_registry_config(app, "../registry")

        r = run([LANG, "pkg", "add", app, "util@^1.2", "--registry",
                 "default", "--json"])
        check(r.returncode == 0, f"pkg add registry failed: {r.stderr}")
        rec = json.loads(r.stdout)
        check(rec["command"] == "pkg add" and rec["ok"] is True and
              rec["changed"] is True and
              rec["dependency"]["source"] == "registry" and
              rec["dependency"]["registry"] == "default" and
              rec["dependency"]["version"] == "^1.2",
              f"bad registry add receipt: {rec}")
        manifest = (app / "lang.toml").read_text(encoding="utf-8")
        check('util = { version = "^1.2", registry = "default" }' in manifest,
              f"registry add manifest wrong:\n{manifest}")
        lock = (app / "lang.lock").read_text(encoding="utf-8")
        check('source = "registry"' in lock and
              'registry = "default"' in lock and
              'version = "1.3.0"' in lock and
              f'tree_sha256 = "{u13[1]}"' in lock,
              f"registry add lock wrong:\n{lock}")
        before_manifest = (app / "lang.toml").read_bytes()
        before_lock = (app / "lang.lock").read_bytes()

        r = run([LANG, "pkg", "add", app, "util@^1.2", "--json"])
        check(r.returncode == 1 and "already exists" in r.stderr,
              f"duplicate registry add must fail: {r.stdout}{r.stderr}")
        check((app / "lang.toml").read_bytes() == before_manifest and
              (app / "lang.lock").read_bytes() == before_lock,
              "duplicate registry add changed manifest or lock")

        r = run([LANG, "pkg", "remove", app, "util"])
        check(r.returncode == 0, f"remove registry dep failed: {r.stderr}")
        r = run([LANG, "pkg", "add", app, "util", "--version", "^1.2",
                 "--registry", "default", "--json"])
        check(r.returncode == 0, f"pkg add --version failed: {r.stderr}")
        check('util = { version = "^1.2", registry = "default" }' in
              (app / "lang.toml").read_text(encoding="utf-8"),
              "pkg add --version manifest wrong")
        r = run([LANG, "pkg", "add", app, "greet@^1.0", "--json"])
        check(r.returncode == 0, f"pkg add default registry failed: {r.stderr}")
        rec = json.loads(r.stdout)
        check(rec["dependency"]["registry"] == "default" and
              rec["dependency"]["version"] == "^1.0",
              f"default registry receipt wrong: {rec}")
        lock2 = (app / "lang.lock").read_text(encoding="utf-8")
        check("[package.greet]" in lock2 and "[package.util]" in lock2,
              f"second add lock wrong:\n{lock2}")

        # invalid CLI forms are usage errors and leave files untouched
        before = (app / "lang.toml").read_bytes()
        for argv in (
            ["pkg", "add", app, "util@^1.0", "--path", "../x"],
            ["pkg", "add", app, "util@^1.0", "--version", "^1.0"],
            ["pkg", "add", app, "util", "--version", "^1.0", "--git",
             f"file://{reg}"],
            ["pkg", "add", app, "util@"],
            ["pkg", "add", app, "@1.0"],
        ):
            r = run([LANG, *argv])
            check(r.returncode == 2, f"expected usage error for {argv}: "
                                     f"{r.stdout}{r.stderr}")
        check((app / "lang.toml").read_bytes() == before,
              "invalid add form changed manifest")

        # invalid version and registry fail before editing manifest
        for argv in (
            ["pkg", "add", app, "other", "--version", "not-a-version"],
            ["pkg", "add", app, "other@^1.2", "--registry", "Bad"],
            ["pkg", "add", app, "BadName@^1.2"],
        ):
            r = run([LANG, *argv])
            check(r.returncode == 1, f"expected failure for {argv}: "
                                     f"{r.stdout}{r.stderr}")
            check((app / "lang.toml").read_bytes() == before,
                  f"failed add changed manifest for {argv}")

        # missing registry config rolls back manifest and leaves no lock
        bad = tmp / "app-no-config"
        make_app(bad, "")
        before_bad = (bad / "lang.toml").read_bytes()
        r = run([LANG, "pkg", "add", bad, "util@^1.2"])
        check(r.returncode == 1 and "registries.toml" in r.stderr,
              f"missing registry config must fail: {r.stdout}{r.stderr}")
        check((bad / "lang.toml").read_bytes() == before_bad,
              "failed registry add did not restore manifest")
        check(not (bad / "lang.lock").exists(),
              "failed registry add left a lockfile")

        # unsatisfiable constraint rolls back too
        bad2 = tmp / "app-unsat"
        make_app(bad2, "")
        write_registry_config(bad2, f"file://{reg}")
        before_bad2 = (bad2 / "lang.toml").read_bytes()
        r = run([LANG, "pkg", "add", bad2, "util@^9.0"])
        check(r.returncode == 1 and "no version of 'util'" in r.stderr,
              f"unsatisfiable add must fail: {r.stdout}{r.stderr}")
        check((bad2 / "lang.toml").read_bytes() == before_bad2,
              "unsatisfiable add did not restore manifest")
        check(not (bad2 / "lang.lock").exists(),
              "unsatisfiable add left a lockfile")

        # conflicting transitive registry versions roll back manifest/lock
        depa = add_registry_package(
            reg, "depa", "1.0.0", "pub fn a() -> i64 { return 1; }\n",
            'util = { version = "^1.2.0" }\n')
        depb = add_registry_package(
            reg, "depb", "1.0.0", "pub fn b() -> i64 { return 2; }\n",
            'util = { version = "^2.0.0" }\n')
        entries.extend([
            ("depa", "1.0.0", depa[0], depa[1], False),
            ("depb", "1.0.0", depb[0], depb[1], False),
        ])
        write_registry_index(reg, entries)
        conflict = tmp / "app-conflict-add"
        make_app(conflict, 'depa = { version = "^1.0" }\n')
        write_registry_config(conflict, f"file://{reg}")
        r = run([LANG, "pkg", "lock", conflict])
        check(r.returncode == 0, f"baseline conflict lock failed: {r.stderr}")
        before_m = (conflict / "lang.toml").read_bytes()
        before_l = (conflict / "lang.lock").read_bytes()
        r = run([LANG, "pkg", "add", conflict, "depb@^1.0"])
        check(r.returncode == 1 and
              "incompatible registry versions" in r.stderr and
              "multiple versions" in r.stderr,
              f"conflicting registry add must fail: {r.stdout}{r.stderr}")
        check((conflict / "lang.toml").read_bytes() == before_m and
              (conflict / "lang.lock").read_bytes() == before_l,
              "conflicting add changed manifest or lock")

        # workspace member add updates member manifest and root lock
        ws = tmp / "ws"
        write(ws / "lang.toml",
              'schema_version = 1\n[workspace]\nmembers = ["apps/*"]\n')
        write_registry_config(ws, f"file://{reg}")
        member = ws / "apps/app"
        make_app(member, "")
        r = run([LANG, "pkg", "add", member, "greet@^1.0", "--json"])
        check(r.returncode == 0, f"workspace add registry failed: {r.stderr}")
        rec = json.loads(r.stdout)
        check(rec["workspace"] is True and
              rec["dependency"]["source"] == "registry",
              f"workspace registry add receipt wrong: {rec}")
        check('greet = { version = "^1.0", registry = "default" }' in
              (member / "lang.toml").read_text(encoding="utf-8"),
              "workspace member manifest not updated")
        wlock = (ws / "lang.lock").read_text(encoding="utf-8")
        check("[package.greet]" in wlock and
              not (member / "lang.lock").exists(),
              "workspace member add must write root lock only")


def test_registry_encoded_relative_paths_and_subpaths() -> None:
    with tempfile.TemporaryDirectory(prefix="lang-pkg-enc-") as td:
        tmp = Path(td)
        reg = tmp / "reg space"
        rel = "deep/nested/util/1.2.0"
        sha = add_registry_package_at(reg, rel, "util", "1.2.0",
                                      'pub fn v() -> i64 { return 9; }\n')
        write(reg / "index.toml",
              "index_version = 1\nschema_version = 1\n"
              f"[[package.util]]\nversion = \"1.2.0\"\npath = \"{rel}\"\n"
              f"tree_sha256 = \"{sha}\"\n")

        # percent-encoded file:// path with a space
        enc_app = tmp / "enc-app"
        make_app(enc_app, 'util = { version = "^1.2" }\n')
        encoded = f"file://{str(reg).replace(' ', '%20')}"
        write_registry_config(enc_app, encoded)
        r = run([LANG, "pkg", "lock", enc_app])
        check(r.returncode == 0, f"encoded file registry failed: {r.stderr}")
        r = run([LANG, "pkg", "fetch", enc_app, "--locked"])
        check(r.returncode == 0, f"encoded fetch failed: {r.stderr}")
        check((enc_app / ".lang/pkg/util/src/lib.lore").is_file(),
              "encoded registry package not cached")

        # relative local path registry
        rel_app = tmp / "rel-app"
        make_app(rel_app, 'util = { version = "^1.2" }\n')
        write_registry_config(rel_app, "../reg space")
        r = run([LANG, "pkg", "lock", rel_app])
        check(r.returncode == 0, f"relative registry failed: {r.stderr}")
        check('version = "1.2.0"' in
              (rel_app / "lang.lock").read_text(encoding="utf-8"),
              "relative registry lock version wrong")

        # malformed percent escape fails closed
        bad = tmp / "bad-url"
        make_app(bad, 'util = { version = "^1.2" }\n')
        write_registry_config(bad, "file:///tmp/%ZZ")
        r = run([LANG, "pkg", "lock", bad])
        check(r.returncode == 1 and "malformed percent escape" in r.stderr,
              f"malformed percent escape must fail: {r.stdout}{r.stderr}")

        # escaping index package path is rejected
        write(reg / "index.toml",
              "index_version = 1\nschema_version = 1\n"
              "[[package.util]]\nversion = \"1.2.0\"\npath = \"../escape\"\n"
              f"tree_sha256 = \"{sha}\"\n")
        r = run([LANG, "pkg", "lock", rel_app])
        check(r.returncode == 1 and "invalid or duplicate package path" in
              r.stderr,
              f"escaping registry path must fail: {r.stdout}{r.stderr}")


def test_pkg_publish_local_signed_and_failures() -> None:
    with tempfile.TemporaryDirectory(prefix="lang-pkg-pub-") as td:
        tmp = Path(td)
        reg = tmp / "registry"
        key, public_key = generate_ed25519(tmp)
        wrong_dir = tmp / "wrong-key-dir"
        wrong_dir.mkdir()
        wrong_key, _ = generate_ed25519(wrong_dir)
        ws = tmp / "ws"
        write(ws / "lang.toml",
              'schema_version = 1\n[workspace]\nmembers = ["pkgs/*"]\n')
        write_registry_config(ws, f"file://{reg}", public_key)

        util = ws / "pkgs/util"
        write(util / "lang.toml",
              'name = "util"\nversion = "1.2.0"\n'
              '[dependencies]\n')
        write(util / "src/lib.lore", "pub fn value() -> i64 { return 7; }\n")
        alpha = ws / "pkgs/alpha"
        write(alpha / "lang.toml", 'name = "alpha"\nversion = "0.1.0"\n')
        write(alpha / "src/lib.lore", "pub fn a() -> i64 { return 1; }\n")

        r = run([LANG, "pkg", "publish", util, "--registry", "default",
                 "--key", key, "--json"])
        check(r.returncode == 0, f"publish util failed: {r.stderr}")
        rec = json.loads(r.stdout)
        check(rec["command"] == "pkg publish" and rec["ok"] is True and
              rec["package"] == "util" and rec["version"] == "1.2.0" and
              rec["registry"] == "default" and rec["signed"] is True and
              rec["changed"] is True and rec["workspace"] is True and
              rec["path"] == "packages/util/1.2.0",
              f"bad publish receipt: {rec}")
        check((reg / "packages/util/1.2.0/src/lib.lore").is_file(),
              "published package files missing")
        check((reg / "index.toml").is_file() and
              (reg / "index.toml.sig").is_file(),
              "published index/signature missing")
        check(tree_sha256(reg / "packages/util/1.2.0") ==
              rec["tree_sha256"], "published tree hash mismatch")

        r = run([LANG, "pkg", "publish", alpha, "--key", key, "--json"])
        check(r.returncode == 0, f"publish alpha failed: {r.stderr}")
        idx = (reg / "index.toml").read_text(encoding="utf-8")
        check(idx.index("[[package.alpha]]") <
              idx.index("[[package.util]]"),
              f"index entries not sorted deterministically:\n{idx}")

        # idempotent republish does not change the index
        before_idx = (reg / "index.toml").read_bytes()
        r = run([LANG, "pkg", "publish", util, "--key", key, "--json"])
        check(r.returncode == 0, f"republish failed: {r.stderr}")
        rec = json.loads(r.stdout)
        check(rec["changed"] is False,
              f"idempotent publish should report changed=false: {rec}")
        check((reg / "index.toml").read_bytes() == before_idx,
              "idempotent publish changed index")

        # app consumes the signed local registry with verification
        app = tmp / "app"
        make_app(app, 'util = { version = "^1.2" }\n')
        write_registry_config(app, f"file://{reg}", public_key)
        r = run([LANG, "pkg", "lock", app])
        check(r.returncode == 0, f"consuming published registry failed: "
                                 f"{r.stderr}")
        r = run([LANG, "pkg", "fetch", app, "--locked"])
        check(r.returncode == 0, f"fetching published registry failed: "
                                 f"{r.stderr}")
        check(tree_sha256(app / ".lang/pkg/util") ==
              rec["tree_sha256"], "fetched published tree hash mismatch")

        # immutable: changed content at same version fails without index change
        write(util / "src/lib.lore",
              "pub fn value() -> i64 { return 999; }\n")
        before_idx = (reg / "index.toml").read_bytes()
        before_sig = (reg / "index.toml.sig").read_bytes()
        r = run([LANG, "pkg", "publish", util, "--key", key])
        check(r.returncode == 1 and "immutable" in r.stderr,
              f"republish changed content must fail: {r.stdout}{r.stderr}")
        check((reg / "index.toml").read_bytes() == before_idx and
              (reg / "index.toml.sig").read_bytes() == before_sig,
              "failed immutable publish changed registry metadata")

        # signed registry requires --key; wrong key fails; both leave unchanged
        write(util / "src/lib.lore", "pub fn value() -> i64 { return 7; }\n")
        other = ws / "pkgs/other"
        write(other / "lang.toml", 'name = "other"\nversion = "1.0.0"\n')
        write(other / "src/lib.lore", "pub fn o() -> i64 { return 2; }\n")
        r = run([LANG, "pkg", "publish", other])
        check(r.returncode == 1 and "requires --key" in r.stderr,
              f"unsigned publish to signed registry must fail: "
              f"{r.stdout}{r.stderr}")
        r = run([LANG, "pkg", "publish", other, "--key", wrong_key])
        check(r.returncode == 1 and "does not match" in r.stderr,
              f"wrong signing key must fail: {r.stdout}{r.stderr}")
        check((reg / "index.toml").read_bytes() == before_idx and
              (reg / "index.toml.sig").read_bytes() == before_sig and
              not (reg / "packages/other").exists(),
              "failed publishes changed registry state")

        # remote registries cannot be published to
        remote = tmp / "remote-ws"
        write(remote / "lang.toml",
              'schema_version = 1\n[workspace]\nmembers = ["pkgs/*"]\n')
        write_registry_config(remote, "https://invalid.example/registry")
        rpkg = remote / "pkgs/util"
        write(rpkg / "lang.toml", 'name = "util"\nversion = "1.0.0"\n')
        write(rpkg / "src/lib.lore", "pub fn v() -> i64 { return 1; }\n")
        r = run([LANG, "pkg", "publish", rpkg])
        check(r.returncode == 1 and "only local/file://" in r.stderr,
              f"remote publish must fail: {r.stdout}{r.stderr}")

        # malformed existing index fails loudly
        badreg = tmp / "badreg"
        write(badreg / "index.toml", "index_version = 1\n")
        badws = tmp / "badws"
        write(badws / "lang.toml",
              'schema_version = 1\n[workspace]\nmembers = ["pkgs/*"]\n')
        write_registry_config(badws, f"file://{badreg}")
        bpkg = badws / "pkgs/util"
        write(bpkg / "lang.toml", 'name = "util"\nversion = "1.0.0"\n')
        write(bpkg / "src/lib.lore", "pub fn v() -> i64 { return 1; }\n")
        r = run([LANG, "pkg", "publish", bpkg])
        check(r.returncode == 1 and "index" in r.stderr,
              f"malformed registry index must fail publish: "
              f"{r.stdout}{r.stderr}")

        # unsigned local registry publish works without --key
        ureg = tmp / "unsigned-reg"
        uws = tmp / "unsigned-ws"
        write(uws / "lang.toml",
              'schema_version = 1\n[workspace]\nmembers = ["pkgs/*"]\n')
        write_registry_config(uws, f"file://{ureg}")
        upkg = uws / "pkgs/util"
        write(upkg / "lang.toml", 'name = "util"\nversion = "1.0.0"\n')
        write(upkg / "src/lib.lore", "pub fn v() -> i64 { return 3; }\n")
        r = run([LANG, "pkg", "publish", upkg, "--json"])
        check(r.returncode == 0, f"unsigned publish failed: {r.stderr}")
        rec = json.loads(r.stdout)
        check(rec["signed"] is False, f"unsigned publish signed flag wrong: {rec}")
        check(not (ureg / "index.toml.sig").exists(),
              "unsigned publish must not create signature file")


def test_workspace_registry_vendor_integrity() -> None:
    with tempfile.TemporaryDirectory(prefix="lang-pkg-wsreg-") as td:
        tmp = Path(td)
        reg = tmp / "registry"
        rel, sha = add_registry_package(reg, "util", "1.2.0")
        write_registry_index(reg, [("util", "1.2.0", rel, sha, False)])
        ws = tmp / "ws"
        write(ws / "lang.toml",
              'schema_version = 1\n[workspace]\nmembers = ["apps/*"]\n')
        write(ws / ".lang/registries.toml",
              "registry_version = 1\nschema_version = 1\n"
              f'[registry.default]\nurl = "file://{reg}"\n')
        app = ws / "apps/app"
        make_app(app, 'util = { version = "^1.2" }\n')
        r = run([LANG, "pkg", "lock", ws])
        check(r.returncode == 0, f"workspace registry lock failed: {r.stderr}")
        r = run([LANG, "pkg", "fetch", ws])
        check(r.returncode == 0, f"workspace registry fetch failed: {r.stderr}")
        check((ws / ".lang/pkg/util/lang.toml").is_file(),
              "workspace registry cache missing util")
        check(not (ws / ".lang/pkg/app").exists() and
              not (ws / ".lang/pkg/registry").exists(),
              "workspace cache must not contain members")
        out = tmp / "ws-vendor"
        r = run([LANG, "pkg", "vendor", app, "--out", out])
        check(r.returncode == 0, f"workspace registry vendor failed: {r.stderr}")
        check((out / "vendor/util/lang.toml").is_file() and
              not (out / "vendor/app").exists(),
              "workspace vendor must contain only external registry deps")
        shutil.copytree(out / "vendor", ws / "vendor")
        shutil.rmtree(ws / ".lang")
        verify = run([LANG, "pkg", "fetch", ws, "--offline", "--locked"],
                     timeout=30)
        check(verify.returncode == 0,
              f"workspace vendor-only offline fetch failed: {verify.stderr}")
        write(ws / "vendor/util/src/lib.lore",
              "pub fn value() -> i64 { return 5; }\n")
        verify = run([LANG, "pkg", "fetch", ws, "--offline", "--locked"],
                     timeout=30)
        check(verify.returncode == 1 and "vendor integrity error" in
              verify.stderr,
              f"workspace tampered vendor must fail: "
              f"{verify.stdout}{verify.stderr}")


class _RouteServer:
    """In-process HTTP server for local registry transport tests."""

    def __init__(self, routes: dict[str, tuple[int, dict[str, str], bytes]]):
        outer = self

        class Handler(http.server.BaseHTTPRequestHandler):
            protocol_version = "HTTP/1.1"

            def log_message(self, fmt: str, *args: object) -> None:
                del fmt, args

            def do_GET(self) -> None:
                outer.requests.append(self.path)
                route = outer.routes.get(self.path)
                if route is None:
                    body = b"not found\n"
                    self.send_response(404)
                    self.send_header("Content-Length", str(len(body)))
                    self.send_header("Connection", "close")
                    self.end_headers()
                    self.wfile.write(body)
                    return
                status, headers, body = route
                if callable(body):
                    body = body()
                self.send_response(status)
                for key, value in headers.items():
                    self.send_header(key, value)
                if ("Content-Length" not in headers and
                        "Transfer-Encoding" not in headers):
                    self.send_header("Content-Length", str(len(body)))
                self.send_header("Connection", "close")
                self.end_headers()
                try:
                    self.wfile.write(body)
                except (BrokenPipeError, ConnectionResetError):
                    pass

        self.routes = routes
        self.requests: list[str] = []
        self.server = http.server.ThreadingHTTPServer(("127.0.0.1", 0),
                                                      Handler)
        self.server.daemon_threads = True
        self.thread = threading.Thread(target=self.server.serve_forever,
                                       daemon=True)
        self.thread.start()

    @property
    def url(self) -> str:
        host, port = self.server.server_address[:2]
        return f"http://{host}:{port}"

    def close(self) -> None:
        self.server.shutdown()
        self.server.server_close()
        self.thread.join(timeout=5)


def registry_routes(reg: Path) -> dict[str, tuple[int, dict[str, str], bytes]]:
    routes: dict[str, tuple[int, dict[str, str], bytes]] = {}
    for p in sorted(reg.rglob("*")):
        if p.is_file():
            rel = p.relative_to(reg).as_posix()
            routes["/" + rel] = (200, {}, p.read_bytes())
    return routes


def archive_package_bytes(pkg: Path, prefix: str = "") -> bytes:
    buf = io.BytesIO()
    with tarfile.open(fileobj=buf, mode="w:gz", format=tarfile.PAX_FORMAT) as tf:
        files = sorted(p for p in pkg.rglob("*") if p.is_file())
        for p in files:
            rel = p.relative_to(pkg).as_posix()
            arc = f"{prefix}/{rel}" if prefix else rel
            info = tarfile.TarInfo(arc)
            data = p.read_bytes()
            info.size = len(data)
            info.mode = 0o644
            info.mtime = 0
            tf.addfile(info, io.BytesIO(data))
    return buf.getvalue()


def test_http_registry_transport_success() -> None:
    with tempfile.TemporaryDirectory(prefix="lang-pkg-http-ok-") as td:
        tmp = Path(td)
        reg = tmp / "registry"
        key, public_key = generate_ed25519(tmp)
        ws = tmp / "ws"
        write(ws / "lang.toml",
              'schema_version = 1\n[workspace]\nmembers = ["pkgs/*"]\n')
        write_registry_config(ws, f"file://{reg}", public_key)
        pkg = ws / "pkgs/util"
        write(pkg / "lang.toml",
              'name = "util"\nversion = "1.2.0"\nentry = "src/lib.lore"\n')
        write(pkg / "src/lib.lore", "pub fn value() -> i64 { return 7; }\n")
        r = run([LANG, "pkg", "publish", pkg, "--key", key])
        check(r.returncode == 0, f"publish for http fixture failed: {r.stderr}")
        check((reg / "packages/util/1.2.0.tar.gz").is_file(),
              "publish must emit a deterministic package archive")
        archive1 = (reg / "packages/util/1.2.0.tar.gz").read_bytes()
        r = run([LANG, "pkg", "publish", pkg, "--key", key])
        check(r.returncode == 0 and
              (reg / "packages/util/1.2.0.tar.gz").read_bytes() == archive1,
              "published package archive must be reproducible")

        routes = registry_routes(reg)
        # same-origin redirect for index.toml must be followed
        routes["/index.toml"] = (
            302, {"Location": "/real/index.toml"}, b"")
        routes["/real/index.toml"] = (
            200, {}, (reg / "index.toml").read_bytes())
        srv = _RouteServer(routes)
        try:
            app = tmp / "app"
            write(app / "lang.toml",
                  'name = "app"\nversion = "0.1.0"\n'
                  '[dependencies]\n'
                  'util = { version = "^1.2", registry = "default" }\n')
            write(app / "src/mod_00.lore",
                  'fn main() -> i32 { print_str("ok"); print_nl(); return 0; }\n')
            write_registry_config(app, srv.url, public_key)

            r = run([LANG, "pkg", "lock", app], timeout=30)
            check(r.returncode == 1 and
                  "requires explicit network fetch" in r.stderr,
                  f"HTTP lock must stay network-free: {r.stdout}{r.stderr}")
            check(srv.requests == [], f"HTTP lock contacted server: "
                                      f"{srv.requests}")

            r = run([LANG, "pkg", "update", app, "--json"], timeout=30)
            check(r.returncode == 0, f"HTTP update failed: {r.stdout}{r.stderr}")
            rec = json.loads(r.stdout)
            check(rec["changed"] is True, f"HTTP update receipt: {rec}")
            lock = (app / "lang.lock").read_text(encoding="utf-8")
            check('source = "registry"' in lock and
                  'version = "1.2.0"' in lock,
                  f"HTTP remote lock wrong:\n{lock}")
            after_update = len(srv.requests)
            check(after_update >= 2, f"HTTP update did not fetch: {srv.requests}")

            r = run([LANG, "pkg", "fetch", app, "--locked", "--json"],
                    timeout=30)
            check(r.returncode == 0, f"HTTP fetch failed: {r.stdout}{r.stderr}")
            rec = json.loads(r.stdout)
            check(rec["ok"] is True and rec["fetched"] == 1 and
                  rec["offline"] is False and rec["packages"][0]["cached"],
                  f"HTTP fetch receipt wrong: {rec}")
            cached = app / ".lang/pkg/util/src/lib.lore"
            check(cached.is_file() and "return 7" in cached.read_text(
                encoding="utf-8"), "HTTP package not cached")
            check(len(srv.requests) > after_update,
                  "HTTP onboarding fetch should contact server")
            net_count = len(srv.requests)

            # Read-only / offline / VM / native commands never touch network.
            r = run([LANG, "pkg", "tree", app, "--json"], timeout=30)
            check(r.returncode == 0, f"HTTP tree failed: {r.stdout}{r.stderr}")
            r = run([LANG, "pkg", "audit", app, "--json"], timeout=30)
            check(r.returncode == 0, f"HTTP audit failed: {r.stdout}{r.stderr}")
            r = run([LANG, "pkg", "lock", app, "--check"], timeout=30)
            check(r.returncode == 0, f"HTTP lock check failed: {r.stdout}{r.stderr}")
            r = run([LANG, "pkg", "vendor", app, "--out", tmp / "vendor-a"],
                    timeout=30)
            check(r.returncode == 0, f"HTTP vendor failed: {r.stdout}{r.stderr}")
            r = run([LANG, "pkg", "fetch", app, "--offline", "--locked",
                     "--json"], timeout=30)
            check(r.returncode == 0, f"offline fetch failed: {r.stdout}{r.stderr}")
            offrec = json.loads(r.stdout)
            check(offrec["offline"] is True and offrec["network"] is False and
                  offrec["fetched"] == 0 and
                  all(p["cached"] for p in offrec["packages"]),
                  f"offline no-network receipt wrong: {offrec}")
            r = run([LANG, "check", app], timeout=30)
            check(r.returncode == 0, f"HTTP check failed: {r.stdout}{r.stderr}")
            r = run([LANG, "run", app / "src/mod_00.lore"], timeout=30)
            check(r.returncode == 0 and r.stdout == "ok\n",
                  f"HTTP VM run failed: {r.stdout}{r.stderr}")
            native = tmp / "http-native"
            r = run([LANG, "build", app / "src/mod_00.lore", "-o", native],
                    timeout=30)
            check(r.returncode == 0, f"HTTP native build failed: "
                                     f"{r.stdout}{r.stderr}")
            nr = run([native], timeout=30)
            check(nr.returncode == 0 and nr.stdout == "ok\n",
                  f"HTTP native run failed: {nr.stdout}{nr.stderr}")
            check(len(srv.requests) == net_count,
                  f"offline/read commands contacted HTTP registry: "
                  f"{srv.requests[net_count:]}")
        finally:
            srv.close()

        r = run([LANG, "pkg", "fetch", app, "--offline", "--locked", "--json"])
        check(r.returncode == 0 and
              json.loads(r.stdout)["offline"] is True,
              f"offline fetch after HTTP cache failed: {r.stderr}")
        out = tmp / "vendor"
        r = run([LANG, "pkg", "vendor", app, "--out", out])
        check(r.returncode == 0, f"vendor failed: {r.stdout}{r.stderr}")
        # verify vendor tree hash against the published source tree
        check(tree_sha256(out / "vendor/util") == tree_sha256(pkg),
              "vendored HTTP package hash mismatch")
        r = run([LANG, "check", app])
        check(r.returncode == 0, f"offline check after HTTP fetch failed: "
                                 f"{r.stdout}{r.stderr}")


def _http_remote_app(tmp: Path, routes: dict,
                     public_key: str | None = None) -> tuple[Path, _RouteServer]:
    srv = _RouteServer(routes)
    app = tmp / "app"
    make_app(app, 'util = { version = "^1.2", registry = "default" }\n')
    write_registry_config(app, srv.url, public_key)
    return app, srv


def test_http_registry_failures() -> None:
    with tempfile.TemporaryDirectory(prefix="lang-pkg-http-err-") as td:
        tmp = Path(td)
        pkg = tmp / "pkg"
        write(pkg / "lang.toml", 'name = "util"\nversion = "1.2.0"\n')
        write(pkg / "src/lib.lore", "pub fn value() -> i64 { return 1; }\n")
        sha = tree_sha256(pkg)
        archive = archive_package_bytes(pkg)
        index_ok = (
            "index_version = 1\nschema_version = 1\n"
            "[[package.util]]\nversion = \"1.2.0\"\n"
            "path = \"packages/util/1.2.0\"\n"
            f"tree_sha256 = \"{sha}\"\n").encode()
        base_routes = {
            "/index.toml": (200, {}, index_ok),
            "/packages/util/1.2.0.tar.gz": (200, {}, archive),
        }

        # index 404 and 500
        for code in (404, 500):
            routes = dict(base_routes)
            routes["/index.toml"] = (code, {}, b"error\n")
            app, srv = _http_remote_app(tmp / f"idx{code}", routes)
            try:
                r = run([LANG, "pkg", "fetch", app], timeout=30)
                check(r.returncode == 1 and f"HTTP {code}" in r.stderr,
                      f"HTTP {code} index must fail: {r.stdout}{r.stderr}")
                check(not (app / "lang.lock").exists(),
                      f"HTTP {code} must not write lock")
            finally:
                srv.close()

        # package archive 404/500
        for code in (404, 500):
            routes = dict(base_routes)
            routes["/packages/util/1.2.0.tar.gz"] = (code, {}, b"error\n")
            routes["/packages/util/1.2.0.tar"] = (code, {}, b"error\n")
            app, srv = _http_remote_app(tmp / f"arc{code}", routes)
            try:
                r = run([LANG, "pkg", "fetch", app], timeout=30)
                check(r.returncode == 1 and
                      (f"HTTP {code}" in r.stderr or
                       "package archive not found" in r.stderr),
                      f"HTTP {code} archive must fail: {r.stdout}{r.stderr}")
            finally:
                srv.close()

        # oversized response (declared Content-Length over the limit)
        routes = dict(base_routes)
        routes["/index.toml"] = (
            200, {"Content-Length": str(4 * 1024 * 1024 + 1)}, b"")
        app, srv = _http_remote_app(tmp / "big", routes)
        try:
            r = run([LANG, "pkg", "fetch", app], timeout=30)
            check(r.returncode == 1 and "response too large" in r.stderr,
                  f"oversized response must fail: {r.stdout}{r.stderr}")
        finally:
            srv.close()

        # timeout (server sleeps beyond configured client timeout)
        def slow() -> bytes:
            time.sleep(2.0)
            return index_ok

        routes = dict(base_routes)
        routes["/index.toml"] = (200, {}, slow)
        app, srv = _http_remote_app(tmp / "slow", routes)
        try:
            env = dict(os.environ)
            env["LANG_PKG_HTTP_TIMEOUT_MS"] = "250"
            r = subprocess.run(
                [str(LANG), "pkg", "fetch", str(app)],
                cwd=str(ROOT), text=True, stdout=subprocess.PIPE,
                stderr=subprocess.PIPE, timeout=15, env=env)
            check(r.returncode == 1 and "timed out" in r.stderr,
                  f"timeout must fail: {r.stdout}{r.stderr}")
        finally:
            srv.close()

        # hash mismatch in package archive against index tree_sha256
        routes = dict(base_routes)
        bad_index = index_ok.replace(sha.encode(), b"0" * 64)
        routes["/index.toml"] = (200, {}, bad_index)
        app, srv = _http_remote_app(tmp / "hash", routes)
        try:
            r = run([LANG, "pkg", "fetch", app], timeout=30)
            check(r.returncode == 1 and "tree hash mismatch" in r.stderr,
                  f"hash mismatch must fail: {r.stdout}{r.stderr}")
        finally:
            srv.close()

        # archive path traversal is rejected
        evil_buf = io.BytesIO()
        with tarfile.open(fileobj=evil_buf, mode="w:gz") as tf:
            info = tarfile.TarInfo("../escape.lore")
            data = b"bad"
            info.size = len(data)
            tf.addfile(info, io.BytesIO(data))
        routes = dict(base_routes)
        routes["/packages/util/1.2.0.tar.gz"] = (200, {},
                                                 evil_buf.getvalue())
        app, srv = _http_remote_app(tmp / "evil", routes)
        try:
            r = run([LANG, "pkg", "fetch", app], timeout=30)
            check(r.returncode == 1 and "traversal rejected" in r.stderr,
                  f"archive traversal must fail: {r.stdout}{r.stderr}")
            check(not (tmp / "escape.lore").exists(),
                  "archive traversal wrote outside extraction dir")
        finally:
            srv.close()

        # Ed25519 signature mismatch and missing signature
        key, public_key = generate_ed25519(tmp)
        wrong_dir = tmp / "wrongkey"
        wrong_dir.mkdir()
        _, wrong_key = generate_ed25519(wrong_dir)
        routes = dict(base_routes)
        routes["/index.toml.sig"] = (
            200, {}, (b"00" * 64 + b"\n"))
        app, srv = _http_remote_app(tmp / "sigbad", routes, public_key)
        try:
            r = run([LANG, "pkg", "fetch", app], timeout=30)
            check(r.returncode == 1 and
                  "signature verification failed" in r.stderr,
                  f"bad HTTP signature must fail: {r.stdout}{r.stderr}")
        finally:
            srv.close()
        app2, srv2 = _http_remote_app(tmp / "sigmissing", routes, wrong_key)
        try:
            r = run([LANG, "pkg", "fetch", app2], timeout=30)
            check(r.returncode == 1 and
                  "signature verification failed" in r.stderr,
                  f"wrong HTTP key must fail: {r.stdout}{r.stderr}")
        finally:
            srv2.close()
        routes = dict(base_routes)
        app3, srv3 = _http_remote_app(tmp / "signone", routes, public_key)
        try:
            r = run([LANG, "pkg", "fetch", app3], timeout=30)
            check(r.returncode == 1 and "missing index.toml.sig" in r.stderr,
                  f"missing HTTP signature must fail: {r.stdout}{r.stderr}")
        finally:
            srv3.close()
        # signed metadata without configured public key fails closed
        routes = dict(base_routes)
        routes["/index.toml.sig"] = (200, {}, b"00" * 64 + b"\n")
        app4, srv4 = _http_remote_app(tmp / "sigunconf", routes)
        try:
            r = run([LANG, "pkg", "fetch", app4], timeout=30)
            check(r.returncode == 1 and "no public_key is configured" in
                  r.stderr,
                  f"unverified HTTP signature must fail: {r.stdout}{r.stderr}")
        finally:
            srv4.close()

        # redirect rejection: cross-host and HTTPS targets
        routes = dict(base_routes)
        routes["/index.toml"] = (
            302, {"Location": "http://127.0.0.1:1/index.toml"}, b"")
        app, srv = _http_remote_app(tmp / "redir-cross", routes)
        try:
            r = run([LANG, "pkg", "fetch", app], timeout=30)
            check(r.returncode == 1 and "cross-host redirect" in r.stderr,
                  f"cross-host redirect must fail: {r.stdout}{r.stderr}")
        finally:
            srv.close()
        routes = dict(base_routes)
        routes["/index.toml"] = (
            302, {"Location": "https://127.0.0.1/index.toml"}, b"")
        app, srv = _http_remote_app(tmp / "redir-https", routes)
        try:
            r = run([LANG, "pkg", "fetch", app], timeout=30)
            check(r.returncode == 1 and "HTTPS redirect" in r.stderr,
                  f"HTTPS redirect must fail: {r.stdout}{r.stderr}")
        finally:
            srv.close()


def test_http_registry_numeric_ipv4_only() -> None:
    with tempfile.TemporaryDirectory(prefix="lang-pkg-http-v4-") as td:
        tmp = Path(td)
        srv = _RouteServer({
            "/index.toml": (
                200, {}, b"index_version = 1\nschema_version = 1\n"),
            "/index.toml.sig": (404, {}, b"not found\n"),
        })
        try:
            port = srv.server.server_address[1]
            bad_urls = [
                (f"http://localhost:{port}", "numeric IPv4"),
                (f"http://example.com:{port}", "numeric IPv4"),
                (f"http://[::1]:{port}", "IPv6"),
                (f"http://::1:{port}", "numeric IPv4"),
                (f"http://127.0.0.1:99999", "port out of range"),
                (f"http://127.0.0.1:abc", "invalid http registry port"),
            ]
            for i, (url, needle) in enumerate(bad_urls):
                app = tmp / f"bad-{i}"
                make_app(app, 'util = { version = "^1.2", registry = "default" }\n')
                write_registry_config(app, url)
                r = run([LANG, "pkg", "fetch", app], timeout=15)
                check(r.returncode == 1 and needle in r.stderr,
                      f"bad HTTP registry URL {url} must fail with {needle!r}: "
                      f"{r.stdout}{r.stderr}")
                check(not (app / ".lang/pkg").exists(),
                      f"bad HTTP URL {url} created cache")
            check(srv.requests == [],
                  f"invalid HTTP registry URLs contacted network: {srv.requests}")

            # A valid numeric IPv4 registry passes config validation but stays
            # offline for non-network commands.
            app = tmp / "valid"
            make_app(app, 'util = { version = "^1.2", registry = "default" }\n')
            write_registry_config(app, srv.url)
            r = run([LANG, "pkg", "lock", app], timeout=15)
            check(r.returncode == 1 and
                  "requires explicit network fetch" in r.stderr,
                  f"valid HTTP lock must stay offline: {r.stdout}{r.stderr}")
            check(srv.requests == [],
                  f"lock contacted valid HTTP registry: {srv.requests}")
        finally:
            srv.close()


def test_http_registry_truncation_lock_and_cache_recovery() -> None:
    with tempfile.TemporaryDirectory(prefix="lang-pkg-http-bounds-") as td:
        tmp = Path(td)
        pkg = tmp / "pkg"
        write(pkg / "lang.toml", 'name = "util"\nversion = "1.2.0"\n')
        write(pkg / "src/lib.lore", "pub fn value() -> i64 { return 1; }\n")
        sha = tree_sha256(pkg)
        archive = archive_package_bytes(pkg)
        index_ok = (
            "index_version = 1\nschema_version = 1\n"
            "[[package.util]]\nversion = \"1.2.0\"\n"
            "path = \"packages/util/1.2.0\"\n"
            f"tree_sha256 = \"{sha}\"\n").encode()
        base_routes = {
            "/index.toml": (200, {}, index_ok),
            "/packages/util/1.2.0.tar.gz": (200, {}, archive),
        }

        # HTTP status body truncated before declared Content-Length.
        routes = dict(base_routes)
        routes["/index.toml"] = (
            200, {"Content-Length": str(len(index_ok) + 64)}, index_ok)
        app, srv = _http_remote_app(tmp / "trunc-cl", routes)
        try:
            r = run([LANG, "pkg", "fetch", app], timeout=15)
            check(r.returncode == 1 and "truncated" in r.stderr,
                  f"truncated Content-Length must fail: {r.stdout}{r.stderr}")
            check(not (app / ".lang/pkg").exists(),
                  "truncated response created cache")
        finally:
            srv.close()

        # Truncated chunked transfer body.
        routes = dict(base_routes)
        routes["/index.toml"] = (
            200, {"Transfer-Encoding": "chunked"},
            f"{len(index_ok) + 16:x}\r\n".encode() + index_ok[:10])
        app, srv = _http_remote_app(tmp / "trunc-chunk", routes)
        try:
            r = run([LANG, "pkg", "fetch", app], timeout=15)
            check(r.returncode == 1 and "truncated" in r.stderr,
                  f"truncated chunked body must fail: {r.stdout}{r.stderr}")
        finally:
            srv.close()

        # Truncated gzip archive.
        routes = dict(base_routes)
        routes["/packages/util/1.2.0.tar.gz"] = (200, {}, archive[:-8])
        app, srv = _http_remote_app(tmp / "trunc-gz", routes)
        try:
            r = run([LANG, "pkg", "fetch", app], timeout=15)
            check(r.returncode == 1 and "archive" in r.stderr and
                  ("truncated" in r.stderr or "gzip" in r.stderr),
                  f"truncated archive must fail: {r.stdout}{r.stderr}")
            check(not (app / ".lang/pkg").exists(),
                  "truncated archive created cache")
        finally:
            srv.close()

        # Establish a signed-integrity baseline with a valid lock and cache.
        routes = dict(base_routes)
        app, srv = _http_remote_app(tmp / "lock", routes)
        try:
            r = run([LANG, "pkg", "update", app, "--json"], timeout=15)
            check(r.returncode == 0, f"baseline update failed: {r.stderr}")
            lock_path = app / "lang.lock"
            lock_ok = lock_path.read_bytes()
            r = run([LANG, "pkg", "fetch", app, "--locked", "--json"],
                    timeout=15)
            check(r.returncode == 0, f"baseline fetch failed: {r.stderr}")
            good_tree = tree_sha256(app / ".lang/pkg/util")
            good_manifest = (app / ".lang/pkg/fetch.toml").read_bytes()

            # Corrupt cache is rejected offline and repaired atomically online.
            write(app / ".lang/pkg/util/src/lib.lore",
                  "pub fn value() -> i64 { return 999; }\n")
            r = run([LANG, "pkg", "fetch", app, "--offline", "--locked"],
                    timeout=15)
            check(r.returncode == 1 and "cache integrity error" in r.stderr,
                  f"corrupt cache must fail offline: {r.stdout}{r.stderr}")
            r = run([LANG, "pkg", "fetch", app, "--locked", "--json"],
                    timeout=15)
            check(r.returncode == 0, f"corrupt cache recovery failed: "
                                     f"{r.stdout}{r.stderr}")
            check(tree_sha256(app / ".lang/pkg/util") == good_tree,
                  "recovered cache tree hash mismatch")
            check((app / ".lang/pkg/fetch.toml").read_bytes() == good_manifest,
                  "recovered cache manifest mismatch")
            leftovers = [p.name for p in (app / ".lang").iterdir()
                         if p.name != "pkg" and p.name != "registries.toml"]
            check(leftovers == [],
                  f"atomic cache left staging directories: {leftovers}")

            # A corrupt cache path that is a regular file is replaced too.
            shutil.rmtree(app / ".lang/pkg")
            write(app / ".lang/pkg", "not a directory\n")
            r = run([LANG, "pkg", "fetch", app, "--locked", "--json"],
                    timeout=15)
            check(r.returncode == 0, f"cache file recovery failed: "
                                     f"{r.stdout}{r.stderr}")
            check((app / ".lang/pkg").is_dir() and
                  tree_sha256(app / ".lang/pkg/util") == good_tree,
                  "cache file recovery did not install a valid cache")

            # A failed resolution leaves the previous cache byte-intact.
            shutil.rmtree(app / ".lang/pkg")
            write_registry_config(app, "http://127.0.0.1:1")
            r = run([LANG, "pkg", "fetch", app, "--locked"], timeout=15)
            check(r.returncode == 1, "unreachable registry must fail")
            check(not (app / ".lang/pkg").exists(),
                  "failed fetch left partial cache directory")

            write_registry_config(app, srv.url)
            # Pinned lock tree mismatch against a changed index fails closed.
            changed_index = index_ok.replace(sha.encode(), b"0" * 64)
            routes["/index.toml"] = (200, {}, changed_index)
            r = run([LANG, "pkg", "fetch", app, "--locked"], timeout=15)
            check(r.returncode == 1 and
                  ("locked tree hash" in r.stderr or
                   "tree hash mismatch" in r.stderr),
                  f"locked tree mismatch must fail: {r.stdout}{r.stderr}")
            check(not (app / ".lang/pkg").exists(),
                  "locked tree mismatch created cache")
            routes["/index.toml"] = (200, {}, index_ok)

            # Tampered lock hash cannot be silently accepted.
            bad_lock = lock_ok.replace(sha.encode(), b"f" * 64)
            lock_path.write_bytes(bad_lock)
            r = run([LANG, "pkg", "fetch", app, "--locked"], timeout=15)
            check(r.returncode == 1 and "locked tree hash" in r.stderr,
                  f"tampered lock hash must fail: {r.stdout}{r.stderr}")
            check(not (app / ".lang/pkg").exists(),
                  "tampered lock created cache")
            lock_path.write_bytes(lock_ok)

            # Missing pinned version is a lock integrity failure.
            newer_pkg = tmp / "pkg-newer"
            write(newer_pkg / "lang.toml",
                  'name = "util"\nversion = "1.3.0"\n')
            write(newer_pkg / "src/lib.lore",
                  "pub fn value() -> i64 { return 2; }\n")
            newer_sha = tree_sha256(newer_pkg)
            newer_index = (
                "index_version = 1\nschema_version = 1\n"
                "[[package.util]]\nversion = \"1.3.0\"\n"
                "path = \"packages/util/1.3.0\"\n"
                f"tree_sha256 = \"{newer_sha}\"\n").encode()
            routes["/index.toml"] = (200, {}, newer_index)
            r = run([LANG, "pkg", "fetch", app, "--locked"], timeout=15)
            check(r.returncode == 1 and
                  "locked version '1.2.0'" in r.stderr,
                  f"missing locked version must fail: {r.stdout}{r.stderr}")
            locks = lock_path.read_bytes()
            check(locks == lock_ok,
                  "failed locked fetch rewrote lang.lock")
            routes["/index.toml"] = (200, {}, index_ok)

            # Valid index hash but malicious archive payload fails hash check
            # and does not create cache.
            bad_buf = io.BytesIO()
            with tarfile.open(fileobj=bad_buf, mode="w:gz") as tf:
                for rel, data in (
                    ("lang.toml", b'name = "util"\nversion = "1.2.0"\n'),
                    ("src/lib.lore",
                     b"pub fn value() -> i64 { return 666; }\n"),
                ):
                    info = tarfile.TarInfo(rel)
                    info.size = len(data)
                    tf.addfile(info, io.BytesIO(data))
            routes["/packages/util/1.2.0.tar.gz"] = (
                200, {}, bad_buf.getvalue())
            r = run([LANG, "pkg", "fetch", app, "--locked"], timeout=15)
            check(r.returncode == 1 and "tree hash mismatch" in r.stderr,
                  f"malicious archive must fail: {r.stdout}{r.stderr}")
            check(not (app / ".lang/pkg").exists(),
                  "malicious archive created cache")

            # Manifest identity mismatch inside a hash-matching archive fails.
            mismatch_buf = io.BytesIO()
            with tarfile.open(fileobj=mismatch_buf, mode="w:gz") as tf:
                for rel, data in (
                    ("lang.toml", b'name = "evil"\nversion = "1.2.0"\n'),
                    ("src/lib.lore", b"pub fn value() -> i64 { return 1; }\n"),
                ):
                    info = tarfile.TarInfo(rel)
                    info.size = len(data)
                    tf.addfile(info, io.BytesIO(data))
            mismatch_data = mismatch_buf.getvalue()
            mismatch_root = tmp / "mismatch-pkg"
            write(mismatch_root / "lang.toml",
                  'name = "evil"\nversion = "1.2.0"\n')
            write(mismatch_root / "src/lib.lore",
                  "pub fn value() -> i64 { return 1; }\n")
            mismatch_sha = tree_sha256(mismatch_root)
            mismatch_index = (
                "index_version = 1\nschema_version = 1\n"
                "[[package.util]]\nversion = \"1.2.0\"\n"
                "path = \"packages/util/1.2.0\"\n"
                f"tree_sha256 = \"{mismatch_sha}\"\n").encode()
            app_id = tmp / "manifest-id"
            write_registry_config(app_id, srv.url)
            make_app(app_id,
                     'util = { version = "^1.2", registry = "default" }\n')
            routes["/index.toml"] = (200, {}, mismatch_index)
            routes["/packages/util/1.2.0.tar.gz"] = (200, {}, mismatch_data)
            r = run([LANG, "pkg", "fetch", app_id], timeout=15)
            check(r.returncode == 1 and
                  "manifest declares evil@1.2.0" in r.stderr,
                  f"manifest identity mismatch must fail: {r.stdout}{r.stderr}")
            check(not (app_id / ".lang/pkg").exists() and
                  not (app_id / "lang.lock").exists(),
                  "manifest identity mismatch created cache or lock")
        finally:
            srv.close()


def main() -> int:
    if not LANG.exists():
        raise AssertionError(f"{LANG} not built; run `make -s build/lang`")
    tests = [
        test_registry_resolution_lock_fetch_vendor,
        test_signed_registry_metadata,
        test_registry_failure_paths_and_network_refusal,
        test_registry_add_manifest_lock_and_rollback,
        test_registry_encoded_relative_paths_and_subpaths,
        test_pkg_publish_local_signed_and_failures,
        test_workspace_registry_vendor_integrity,
        test_http_registry_transport_success,
        test_http_registry_failures,
        test_http_registry_numeric_ipv4_only,
        test_http_registry_truncation_lock_and_cache_recovery,
    ]
    for test in tests:
        test()
        print(f"PASS: {test.__name__}")
    print("pkg registry CLI tests: OK")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except AssertionError as exc:
        print(f"FAIL: {exc}", file=sys.stderr)
        raise SystemExit(1)
