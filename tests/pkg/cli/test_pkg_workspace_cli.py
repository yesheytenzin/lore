#!/usr/bin/env python3
"""Workspace, multi-package manifest, and symlink-policy CLI tests (#103).

Uses only local `file://` git repositories and local paths; no network access.
Run from repository root after `make -s build/lang`:

    python3 tests/pkg/cli/test_pkg_workspace_cli.py
"""
from __future__ import annotations

import json
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
LANG = ROOT / "build" / "lang"
GIT = shutil.which("git")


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


def git(repo: Path, *args: str) -> str:
    check(GIT is not None, "git executable is required for package git tests")
    proc = run([GIT, "-C", repo, *args])
    check(proc.returncode == 0,
          f"git {' '.join(args)} failed in {repo}: {proc.stderr}")
    return proc.stdout.strip()


def git_commit(repo: Path, message: str) -> str:
    git(repo, "add", ".")
    git(repo, "-c", "user.name=Lore Test", "-c", "user.email=lore@test",
        "commit", "-q", "-m", message)
    return git(repo, "rev-parse", "HEAD")


def make_member(root: Path, rel: str, name: str, version: str,
                deps: str = "", extra: str = "") -> Path:
    member = root / rel
    write(member / "lang.toml",
          f'schema_version = 1\n[package]\nname = "{name}"\n'
          f'version = "{version}"\nentry = "src/mod_00.lore"\n{extra}'
          + (f"[dependencies]\n{deps}" if deps else ""))
    write(member / "src/mod_00.lore", "fn main() -> i32 { return 0; }\n")
    write(member / "src/lib.lore", f"pub fn {name}_value() -> i64 {{ return 1; }}\n")
    return member


def test_workspace_discovery_lock_tree_audit_receipts() -> None:
    with tempfile.TemporaryDirectory(prefix="lang-pkg-ws-") as td:
        tmp = Path(td)
        ws = tmp / "ws"
        ext = tmp / "ext"
        write(ws / "lang.toml",
              "schema_version = 1\n[workspace]\n"
              'members = ["apps/*", "libs/*"]\n'
              'exclude = ["apps/ignored"]\n')
        write(ws / "apps/ignored/lang.toml",
              'name = "ignored"\nversion = "0.1.0"\n')
        app = make_member(
            ws, "apps/app", "app", "0.1.0",
            'libb = { workspace = true }\n'
            'ext = { path = "../../../ext" }\n')
        libb = make_member(ws, "libs/libb", "libb", "0.2.0")
        write(ext / "lang.toml", 'name = "ext"\nversion = "0.3.0"\n')
        write(ext / "src/lib.lore", "pub fn e() -> i64 { return 3; }\n")

        r = run([LANG, "pkg", "tree", ws, "--json"])
        check(r.returncode == 0, f"workspace tree failed: {r.stderr}")
        tree = json.loads(r.stdout)
        check(tree["schema_version"] == 1 and tree["command"] == "pkg tree",
              f"bad tree receipt: {tree}")
        check(tree["workspace"]["members"] == ["app", "libb"],
              f"workspace members wrong: {tree['workspace']}")
        check(tree["workspace"]["symlink_policy"] == "reject" and
              tree["symlink_policy"] == "reject",
              f"tree policy wrong: {tree}")
        check(tree["package"] is None, f"virtual root should have no package: {tree}")
        check(tree["lock"]["status"] == "missing", f"lock status: {tree}")
        by_name = {p["name"]: p for p in tree["packages"]}
        check(set(by_name) == {"app", "ext", "libb"}, f"packages: {by_name}")
        check(by_name["app"]["workspace_member"] is True and
              by_name["app"]["path"] == "apps/app" and
              by_name["app"]["dependencies"] == ["ext", "libb"],
              f"app entry wrong: {by_name['app']}")
        check(by_name["libb"]["workspace_member"] is True and
              by_name["libb"]["path"] == "libs/libb",
              f"libb entry wrong: {by_name['libb']}")
        check(by_name["ext"]["workspace_member"] is False and
              by_name["ext"]["path"] == "../ext",
              f"external entry wrong: {by_name['ext']}")
        second = run([LANG, "pkg", "tree", ws, "--json"])
        check(second.returncode == 0 and second.stdout == r.stdout,
              "workspace tree JSON is not deterministic")

        r = run([LANG, "pkg", "tree", ws])
        check(r.returncode == 0 and "workspace: 2 members" in r.stdout and
              "app@0.1.0 apps/app [workspace]" in r.stdout and
              "lock: missing" in r.stdout,
              f"workspace tree text wrong: {r.stdout}{r.stderr}")

        r = run([LANG, "pkg", "lock", ws])
        check(r.returncode == 0 and "workspace member" in r.stdout,
              f"workspace lock failed: {r.stdout}{r.stderr}")
        lock_path = ws / "lang.lock"
        lock1 = lock_path.read_bytes()
        text = lock1.decode("utf-8")
        check("[package.app]" in text and 'path = "apps/app"' in text and
              "workspace_member = true" in text and
              "[package.libb]" in text and 'path = "libs/libb"' in text and
              "[package.ext]" in text and 'path = "../ext"' in text,
              f"workspace lock entries wrong:\n{text}")
        check('dependencies = ["ext", "libb"]' in text,
              f"app dependency edges wrong:\n{text}")
        r = run([LANG, "pkg", "lock", ws])
        check(r.returncode == 0 and lock_path.read_bytes() == lock1,
              "workspace lock not byte-deterministic")
        r = run([LANG, "pkg", "lock", ws, "--check"])
        check(r.returncode == 0 and "workspace, 2 members" in r.stdout,
              f"workspace lock --check failed: {r.stdout}{r.stderr}")

        # invoking from a member uses the workspace root lockfile
        r = run([LANG, "pkg", "tree", app, "--json"])
        check(r.returncode == 0, f"member tree failed: {r.stderr}")
        member_tree = json.loads(r.stdout)
        check(member_tree["lock"]["status"] == "current" and
              member_tree["workspace"]["members"] == ["app", "libb"],
              f"member tree wrong: {member_tree}")
        r = run([LANG, "pkg", "lock", app, "--check"])
        check(r.returncode == 0, f"member lock check failed: {r.stderr}")
        check(not (app / "lang.lock").exists(),
              "member must not get a separate lockfile")

        r = run([LANG, "pkg", "audit", ws, "--json"])
        check(r.returncode == 0, f"workspace audit failed: {r.stderr}")
        audit = json.loads(r.stdout)
        check(audit["command"] == "pkg audit" and audit["ok"] is True and
              audit["package"] is None and
              audit["workspace"]["members"] == ["apps/*", "libs/*"] and
              audit["symlink_policy"] == "reject",
              f"workspace audit wrong: {audit}")
        r = run([LANG, "pkg", "audit", ws])
        check(r.returncode == 0 and "pkg audit: workspace ok" in r.stdout,
              f"workspace audit text wrong: {r.stdout}{r.stderr}")

        # member content change invalidates the single workspace lock
        write(libb / "src/lib.lore", "pub fn libb_value() -> i64 { return 9; }\n")
        stale = json.loads(run([LANG, "pkg", "tree", app, "--json"]).stdout)
        check(stale["lock"]["status"] == "stale", f"expected stale: {stale}")
        r = run([LANG, "pkg", "lock", app, "--check"])
        check(r.returncode == 1 and "out of date" in r.stderr,
              f"stale lock check should fail: {r.stdout}{r.stderr}")
        r = run([LANG, "pkg", "update", app, "--json"])
        check(r.returncode == 0, f"workspace update failed: {r.stderr}")
        rec = json.loads(r.stdout)
        check(rec["command"] == "pkg update" and rec["workspace"] is True and
              rec["changed"] is True, f"update receipt wrong: {rec}")
        r = run([LANG, "pkg", "update", ws, "--json"])
        check(r.returncode == 0 and json.loads(r.stdout)["changed"] is False,
              "second workspace update should report changed=false")

        # add/remove from a member edits member manifest and root lock
        libc = make_member(tmp, "libc", "libc", "0.4.0")
        r = run([LANG, "pkg", "add", app, "libc", "--path", "../../../libc",
                 "--json"])
        check(r.returncode == 0, f"workspace add failed: {r.stderr}")
        rec = json.loads(r.stdout)
        check(rec["command"] == "pkg add" and rec["workspace"] is True and
              rec["dependency"]["path"] == "../../../libc",
              f"workspace add receipt wrong: {rec}")
        check('[package.libc]' in lock_path.read_text(encoding="utf-8"),
              "workspace add did not rewrite root lock")
        before = (app / "lang.toml").read_bytes()
        r = run([LANG, "pkg", "add", app, "broken", "--path",
                 "../../../missing"])
        check(r.returncode == 1, "bad workspace add should fail")
        check((app / "lang.toml").read_bytes() == before,
              "failed workspace add did not restore member manifest")
        r = run([LANG, "pkg", "remove", app, "libc", "--json"])
        check(r.returncode == 0 and json.loads(r.stdout)["workspace"] is True,
              f"workspace remove failed: {r.stdout}{r.stderr}")
        check("[package.libc]" not in lock_path.read_text(encoding="utf-8"),
              "workspace remove left lock entry")

        # virtual workspace root cannot be edited as a package
        r = run([LANG, "pkg", "add", ws, "libc", "--path", "../libc"])
        check(r.returncode == 1 and "no [package]" in r.stderr,
              f"virtual root add must fail: {r.stdout}{r.stderr}")

        # root package + workspace includes "." and root dependencies
        rootpkg = tmp / "rooted"
        write(rootpkg / "lang.toml",
              'schema_version = 1\n[package]\nname = "rootpkg"\n'
              'version = "1.0.0"\nentry = "src/mod_00.lore"\n'
              '[workspace]\nmembers = ["lib"]\n'
              '[dependencies]\nlib = { workspace = true }\n')
        write(rootpkg / "src/mod_00.lore", "fn main() -> i32 { return 0; }\n")
        make_member(rootpkg, "lib", "lib", "0.2.0")
        r = run([LANG, "pkg", "tree", rootpkg, "--json"])
        check(r.returncode == 0, f"rooted workspace tree failed: {r.stderr}")
        rooted = json.loads(r.stdout)
        check(rooted["package"]["name"] == "rootpkg" and
              rooted["workspace"]["members"] == ["rootpkg", "lib"],
              f"rooted workspace tree wrong: {rooted}")
        r = run([LANG, "pkg", "lock", rootpkg])
        check(r.returncode == 0, f"rooted workspace lock failed: {r.stderr}")
        rtext = (rootpkg / "lang.lock").read_text(encoding="utf-8")
        check("[package.rootpkg]" in rtext and 'path = "."' in rtext and
              "[package.lib]" in rtext and 'path = "lib"' in rtext,
              f"rooted workspace lock wrong:\n{rtext}")

        # invalid CLI flag mode is a usage error
        r = run([LANG, "pkg", "tree", ws, "--symlink-policy", "bogus"])
        check(r.returncode == 2 and "invalid --symlink-policy" in r.stderr,
              f"bad symlink mode should be usage error: {r.returncode}{r.stderr}")


def make_git_repo(repo: Path, name: str, version: str, body: str) -> str:
    write(repo / "lang.toml",
          f'name = "{name}"\nversion = "{version}"\n'
          'entry = "src/lib.lore"\n')
    write(repo / "src/lib.lore", body)
    init = run([GIT, "init", "-q", "-b", "main", repo])
    check(init.returncode == 0, f"git init failed: {init.stderr}")
    return git_commit(repo, "initial")


def test_workspace_git_offline_vendor() -> None:
    with tempfile.TemporaryDirectory(prefix="lang-pkg-ws-git-") as td:
        tmp = Path(td)
        repo = tmp / "gitlib-repo"
        first = make_git_repo(repo, "gitlib", "1.2.3",
                              "pub fn value() -> i64 { return 41; }\n")
        url = f"file://{repo}"
        ws = tmp / "ws"
        write(ws / "lang.toml",
              '[workspace]\nmembers = ["apps/*", "libs/*"]\n')
        app = make_member(
            ws, "apps/app", "app", "0.1.0",
            f'gitlib = {{ git = "{url}", branch = "main" }}\n'
            'libb = { workspace = true }\n')
        make_member(ws, "libs/libb", "libb", "0.2.0")

        r = run([LANG, "pkg", "lock", ws])
        check(r.returncode == 0, f"workspace git lock failed: {r.stderr}")
        lock_path = ws / "lang.lock"
        lock1 = lock_path.read_bytes()
        text = lock1.decode("utf-8")
        check(f'commit = "{first}"' in text and 'ref = "branch:main"' in text and
              "[package.app]" in text and "[package.gitlib]" in text and
              "[package.libb]" in text,
              f"workspace git lock wrong:\n{text}")

        write(repo / "src/lib.lore", "pub fn value() -> i64 { return 42; }\n")
        second = git_commit(repo, "advance")
        r = run([LANG, "pkg", "tree", app, "--json"])
        check(r.returncode == 0, f"pinned workspace tree failed: {r.stderr}")
        pkg = {p["name"]: p for p in json.loads(r.stdout)["packages"]}
        check(pkg["gitlib"]["commit"] == first,
              "moving branch changed locked workspace dependency")
        r = run([LANG, "pkg", "lock", ws, "--check"])
        check(r.returncode == 0, f"locked workspace check failed: {r.stderr}")

        r = run([LANG, "pkg", "fetch", app, "--offline", "--locked"])
        check(r.returncode == 1 and "needs fetch" in r.stderr and
              "offline" in r.stderr,
              f"offline workspace fetch should need cache: {r.stdout}{r.stderr}")

        r = run([LANG, "pkg", "fetch", ws, "--json"])
        check(r.returncode == 0, f"workspace fetch failed: {r.stderr}")
        rec = json.loads(r.stdout)
        check(rec["ok"] is True and rec["fetched"] == 1 and
              rec["workspace"]["members"] == ["app", "libb"],
              f"workspace fetch receipt wrong: {rec}")
        cached = ws / ".lang/pkg/gitlib/src/lib.lore"
        check("return 41" in cached.read_text(encoding="utf-8"),
              "workspace cache must hold the locked commit content")
        r = run([LANG, "pkg", "fetch", app, "--offline", "--locked", "--json"])
        check(r.returncode == 0, f"member offline fetch failed: {r.stderr}")
        check(json.loads(r.stdout)["packages"][0]["name"] == "gitlib",
              "member offline fetch receipt wrong")

        write(cached, "pub fn value() -> i64 { return 999; }\n")
        r = run([LANG, "pkg", "fetch", app, "--offline", "--locked"])
        check(r.returncode == 1 and "cache integrity error" in r.stderr,
              f"tampered workspace cache should fail: {r.stdout}{r.stderr}")

        r = run([LANG, "pkg", "update", app, "--json"])
        check(r.returncode == 0, f"workspace update failed: {r.stderr}")
        rec = json.loads(r.stdout)
        check(rec["workspace"] is True and rec["changed"] is True,
              f"workspace git update receipt wrong: {rec}")
        check(f'commit = "{second}"' in lock_path.read_text(encoding="utf-8"),
              "workspace update did not move git pin")

        out1 = tmp / "vout1"
        out2 = tmp / "vout2"
        r = run([LANG, "pkg", "vendor", ws, "--out", out1])
        check(r.returncode == 0, f"workspace vendor failed: {r.stderr}")
        check((out1 / "vendor/gitlib/lang.toml").exists(),
              "workspace vendor missing gitlib")
        check(not (out1 / "vendor/app").exists() and
              not (out1 / "vendor/libb").exists(),
              "workspace vendor must not copy workspace members")
        r = run([LANG, "pkg", "vendor", app, "--out", out2])
        check(r.returncode == 0, f"member vendor failed: {r.stderr}")
        vm1 = (out1 / "vendor/lang-vendor.toml").read_bytes()
        vm2 = (out2 / "vendor/lang-vendor.toml").read_bytes()
        check(vm1 == vm2, "workspace vendor manifest not deterministic")
        check(f'commit = "{second}"' in vm1.decode("utf-8"),
              "workspace vendor manifest missing git commit")

        shutil.copytree(out1 / "vendor", ws / "vendor")
        shutil.rmtree(ws / ".lang")
        r = run([LANG, "pkg", "fetch", app, "--offline", "--locked", "--json"])
        check(r.returncode == 0, f"vendor-only offline fetch failed: {r.stderr}")
        check(json.loads(r.stdout)["packages"][0]["commit"] == second,
              "vendor-only offline fetch commit mismatch")
        write(ws / "vendor/gitlib/src/lib.lore",
              "pub fn value() -> i64 { return 999; }\n")
        r = run([LANG, "pkg", "fetch", app, "--offline", "--locked"])
        check(r.returncode == 1 and "vendor integrity error" in r.stderr,
              f"tampered workspace vendor should fail: {r.stdout}{r.stderr}")

        # remote git URLs are still refused by non-network lock commands
        remote_ws = tmp / "remote-ws"
        write(remote_ws / "lang.toml", '[workspace]\nmembers = ["app"]\n')
        make_member(remote_ws, "app", "remote_app", "0.1.0",
                    'gitlib = { git = "https://invalid.example/repo.git", '
                    'branch = "main" }\n')
        r = run([LANG, "pkg", "lock", remote_ws], timeout=30)
        check(r.returncode == 1 and "remote git dependency" in r.stderr and
              "requires explicit network fetch" in r.stderr,
              f"remote workspace lock should refuse network: {r.stderr}")
        check(not (remote_ws / "lang.lock").exists(),
              "failed remote workspace lock must not write lock")


def test_symlink_policy_cli_and_driver() -> None:
    with tempfile.TemporaryDirectory(prefix="lang-pkg-symlink-") as td:
        tmp = Path(td)
        app = tmp / "app"
        lib = tmp / "lib"
        write(app / "lang.toml",
              '[package]\nname = "app"\nversion = "0.1.0"\n'
              'entry = "src/mod_00.lore"\n'
              '[dependencies]\nlib = { path = "../lib" }\n')
        write(app / "src/mod_00.lore", "fn main() -> i32 { return 0; }\n")
        write(lib / "lang.toml", 'name = "lib"\nversion = "0.2.0"\n')
        write(lib / "src/real.lore", "pub fn x() -> i64 { return 1; }\n")
        write(lib / "src/sub/extra.lore", "pub fn y() -> i64 { return 2; }\n")
        os.symlink("real.lore", lib / "src/alias.lore")
        os.symlink("sub", lib / "src/subalias")

        # fail-closed default rejects symlinks in dependency trees
        r = run([LANG, "pkg", "lock", app])
        check(r.returncode == 1 and "symlinks are not supported" in r.stderr,
              f"default symlink policy must reject: {r.stdout}{r.stderr}")

        # explicit CLI override follows in-tree symlinks
        r = run([LANG, "pkg", "lock", app, "--symlink-policy", "follow"])
        check(r.returncode == 0, f"follow override failed: {r.stderr}")
        lock_path = app / "lang.lock"
        lock1 = lock_path.read_bytes()
        r = run([LANG, "pkg", "lock", app, "--check", "--symlink-policy",
                 "follow"])
        check(r.returncode == 0, f"follow lock check failed: {r.stderr}")
        r = run([LANG, "pkg", "tree", app, "--json", "--symlink-policy",
                 "follow"])
        tree = json.loads(r.stdout)
        check(tree["symlink_policy"] == "follow",
              f"tree should report follow policy: {tree}")

        # manifest policy is enough without a flag
        write(app / "lang.toml",
              '[package]\nname = "app"\nversion = "0.1.0"\n'
              'entry = "src/mod_00.lore"\nsymlink_policy = "follow"\n'
              '[dependencies]\nlib = { path = "../lib" }\n')
        r = run([LANG, "pkg", "lock", app])
        check(r.returncode == 0 and lock_path.read_bytes() == lock1,
              "manifest follow policy should match override lock bytes")
        r = run([LANG, "pkg", "lock", app, "--check", "--symlink-policy",
                 "reject"])
        check(r.returncode == 1 and "symlinks are not supported" in r.stderr,
              f"CLI reject must override manifest follow: {r.stdout}{r.stderr}")

        out = tmp / "vendor-out"
        r = run([LANG, "pkg", "vendor", app, "--out", out])
        check(r.returncode == 0, f"vendor follow failed: {r.stderr}")
        vendored = out / "vendor/lib/src/alias.lore"
        check(vendored.exists() and not vendored.is_symlink() and
              "return 1" in vendored.read_text(encoding="utf-8"),
              "vendored symlink should be materialized as regular file")
        check((out / "vendor/lib/src/subalias/extra.lore").exists(),
              "vendored symlink directory missing followed content")

        # escaping and cyclic symlinks fail closed even under follow
        secret = write(tmp / "secret.lore", "pub fn secret() -> i64 { return 9; }\n")
        os.symlink(secret, lib / "src/escape.lore")
        r = run([LANG, "pkg", "lock", app])
        check(r.returncode == 1 and "escapes package tree" in r.stderr,
              f"escaping symlink must fail closed: {r.stdout}{r.stderr}")
        os.unlink(lib / "src/escape.lore")
        os.symlink("..", lib / "src/loop")
        r = run([LANG, "pkg", "lock", app])
        check(r.returncode == 1 and "cycle" in r.stderr,
              f"cyclic symlink must fail closed: {r.stdout}{r.stderr}")
        os.unlink(lib / "src/loop")

        # driver check honors manifest policy and fails closed by default
        write(app / "lang.toml",
              '[package]\nname = "app"\nversion = "0.1.0"\n'
              'entry = "src/mod_00.lore"\n'
              '[dependencies]\nlib = { path = "../lib" }\n')
        write(app / "src/real.lore", "pub fn real() -> i64 { return 7; }\n")
        os.symlink("real.lore", app / "src/alias.lore")
        r = run([LANG, "check", app])
        check(r.returncode == 1 and "symlinks are not supported" in r.stderr,
              f"driver default symlink policy must reject: {r.stdout}{r.stderr}")
        write(app / "lang.toml",
              '[package]\nname = "app"\nversion = "0.1.0"\n'
              'entry = "src/mod_00.lore"\nsymlink_policy = "follow"\n'
              '[dependencies]\nlib = { path = "../lib" }\n')
        r = run([LANG, "check", app])
        check(r.returncode == 0, f"driver follow symlink check failed: "
              f"{r.stdout}{r.stderr}")

        # workspace members must not disagree on symlink policy
        ws = tmp / "ws"
        write(ws / "lang.toml",
              '[workspace]\nmembers = ["pkg"]\nsymlink_policy = "reject"\n')
        make_member(ws, "pkg", "pkg", "0.1.0", extra='symlink_policy = "follow"\n')
        r = run([LANG, "pkg", "tree", ws])
        check(r.returncode == 1 and "conflicts with workspace root policy"
              in r.stderr,
              f"workspace policy conflict must fail: {r.stdout}{r.stderr}")

        # rich manifest: shorthand path dependency lowers to the same lock
        shorthand = tmp / "shorthand"
        write(shorthand / "lang.toml",
              'name = "shorthand"\nversion = "0.1.0"\n'
              '[workspace]\nmembers = ["member"]\n'
              'symlink_policy = "follow"\n')
        member = make_member(shorthand, "member", "member", "0.1.0",
                             'lib = "../../lib"\n')
        r = run([LANG, "pkg", "lock", member])
        check(r.returncode == 0, f"shorthand path dep lock failed: {r.stderr}")
        mtext = (shorthand / "lang.lock").read_text(encoding="utf-8")
        check("[package.lib]" in mtext and 'path = "../lib"' in mtext,
              f"shorthand path dep lock wrong:\n{mtext}")


def main() -> int:
    check(LANG.exists(), f"{LANG} not built; run `make -s build/lang`")
    tests = [
        test_workspace_discovery_lock_tree_audit_receipts,
        test_workspace_git_offline_vendor,
        test_symlink_policy_cli_and_driver,
    ]
    for test in tests:
        test()
        print(f"PASS: {test.__name__}")
    print("pkg workspace CLI tests: OK")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except AssertionError as exc:
        print(f"FAIL: {exc}", file=sys.stderr)
        raise SystemExit(1)
