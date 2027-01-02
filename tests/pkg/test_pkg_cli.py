#!/usr/bin/env python3
"""Package manager CLI integration tests (case #102/#103).

Exercises deterministic git/path dependencies, lockfile pinning, offline/vendor
fetch, add/remove/update receipts, failure rollback, and explicit network
refusal. Git fixtures are local `file://` repositories; no network is used.

Run from the repository root after `make -s build/lang`:

    python3 tests/pkg/test_pkg_cli.py
"""
from __future__ import annotations

import hashlib
import json
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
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


def tree_sha256(root: Path) -> str:
    files: list[tuple[str, Path]] = []
    for dirpath, dirnames, filenames in os.walk(root):
        dirnames[:] = sorted(d for d in dirnames
                             if d not in {".git", ".lang", "build"})
        for name in sorted(filenames):
            p = Path(dirpath) / name
            rel = p.relative_to(root).as_posix()
            files.append((rel, p))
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


def make_git_repo(repo: Path, name: str, version: str, body: str) -> str:
    write(repo / "lang.toml", f'name = "{name}"\nversion = "{version}"\n')
    write(repo / "src/lib.lore", body)
    init = run([GIT, "init", "-q", "-b", "main", repo])
    check(init.returncode == 0, f"git init failed: {init.stderr}")
    return git_commit(repo, "initial")


def make_app(app: Path, name: str, deps: str = "") -> None:
    text = f'name = "{name}"\nversion = "0.1.0"\n'
    if deps:
        text += "[dependencies]\n" + deps
    write(app / "lang.toml", text)
    write(app / "src/mod_00.lore", "fn main() -> i32 { return 0; }\n")


def test_git_lock_fetch_vendor_and_pinning() -> None:
    with tempfile.TemporaryDirectory(prefix="lang-pkg-cli-") as td:
        tmp = Path(td)
        repo = tmp / "gitlib-repo"
        first = make_git_repo(repo, "gitlib", "1.2.3",
                              "pub fn value() -> i64 { return 41; }\n")
        url = f"file://{repo}"
        app = tmp / "app"
        make_app(app, "app",
                 f'gitlib = {{ git = "{url}", branch = "main" }}\n')

        # lock is deterministic and pins branch HEAD plus deterministic tree
        r = run([LANG, "pkg", "lock", app])
        check(r.returncode == 0, f"pkg lock failed: {r.stderr}")
        lock_path = app / "lang.lock"
        lock1 = lock_path.read_bytes()
        lock_text = lock1.decode("utf-8")
        check("lock_version = 1" in lock_text, "missing lock_version")
        check("schema_version = 1" in lock_text, "missing schema_version")
        check("source = \"git\"" in lock_text, "missing git source")
        check(f'git = "{url}"' in lock_text, "missing git URL in lock")
        check('ref = "branch:main"' in lock_text, "missing normalized ref")
        check(f'commit = "{first}"' in lock_text,
              "lock commit does not match repository HEAD")
        expected_tree = tree_sha256(repo)
        check(f'tree_sha256 = "{expected_tree}"' in lock_text,
              "git tree hash mismatch with canonical tree hash")
        r = run([LANG, "pkg", "lock", app])
        check(r.returncode == 0, f"second pkg lock failed: {r.stderr}")
        check(lock_path.read_bytes() == lock1, "pkg lock not byte-deterministic")
        r = run([LANG, "pkg", "lock", app, "--check"])
        check(r.returncode == 0 and "up to date" in r.stdout,
              f"pkg lock --check failed: {r.stderr}")

        r = run([LANG, "pkg", "tree", app, "--json"])
        check(r.returncode == 0, f"pkg tree failed: {r.stderr}")
        tree_json = json.loads(r.stdout)
        check(tree_json["lock"]["status"] == "current", "lock status not current")
        pkg = tree_json["packages"][0]
        check(pkg["source"] == "git" and pkg["commit"] == first and
              pkg["tree_sha256"] == expected_tree,
              f"pkg tree git fields mismatch: {pkg}")
        r = run([LANG, "pkg", "audit", app, "--json"])
        check(r.returncode == 0, f"pkg audit failed: {r.stderr}")
        audit = json.loads(r.stdout)
        check(audit["dependencies"][0]["source"] == "git" and
              audit["dependencies"][0]["git"] == url and
              audit["dependencies"][0]["ref"] == "branch:main",
              f"pkg audit git dependency wrong: {audit}")

        # advancing the branch never changes a locked build
        write(repo / "src/lib.lore",
              "pub fn value() -> i64 { return 42; }\n")
        second = git_commit(repo, "advance")
        check(second != first, "second commit unexpectedly equal")
        expected_tree = tree_sha256(repo)
        r = run([LANG, "pkg", "tree", app, "--json"])
        check(r.returncode == 0, f"pinned tree failed: {r.stderr}")
        pkg = json.loads(r.stdout)["packages"][0]
        check(pkg["commit"] == first, "moving branch changed locked build")
        r = run([LANG, "pkg", "lock", app, "--check"])
        check(r.returncode == 0, "lock check failed after branch advance")

        # offline requires cache/vendor
        r = run([LANG, "pkg", "fetch", app, "--offline", "--locked"])
        check(r.returncode == 1 and "needs fetch" in r.stderr and
              "offline" in r.stderr,
              f"offline fetch without cache should fail: {r.stdout}{r.stderr}")

        # update explicitly moves the pin
        r = run([LANG, "pkg", "update", app, "--json"])
        check(r.returncode == 0, f"pkg update failed: {r.stderr}")
        update_receipt = json.loads(r.stdout)
        check(update_receipt["schema_version"] == 1 and
              update_receipt["command"] == "pkg update" and
              update_receipt["ok"] is True and
              update_receipt["changed"] is True,
              f"bad update receipt: {update_receipt}")
        lock2 = lock_path.read_text(encoding="utf-8")
        check(f'commit = "{second}"' in lock2, "update did not move pin")
        r = run([LANG, "pkg", "update", app, "--json"])
        check(r.returncode == 0 and json.loads(r.stdout)["changed"] is False,
              "unchanged update should report changed=false")

        # online fetch materializes content-addressed-by-hash cache
        r = run([LANG, "pkg", "fetch", app, "--json"])
        check(r.returncode == 0, f"pkg fetch failed: {r.stderr}")
        receipt = json.loads(r.stdout)
        check(receipt["ok"] is True and receipt["fetched"] == 1 and
              receipt["offline"] is False,
              f"bad fetch receipt: {receipt}")
        cached = app / ".lang/pkg/gitlib/src/lib.lore"
        check("return 42" in cached.read_text(encoding="utf-8"),
              "fetched git commit content mismatch")
        fetch_manifest = (app / ".lang/pkg/fetch.toml").read_text(
            encoding="utf-8")
        check(f'commit = "{second}"' in fetch_manifest and
              "source = \"git\"" in fetch_manifest,
              "fetch manifest missing git source/commit")

        r = run([LANG, "pkg", "fetch", app, "--offline", "--locked", "--json"])
        check(r.returncode == 0, f"offline locked fetch failed: {r.stderr}")
        offline = json.loads(r.stdout)
        check(offline["offline"] is True and offline["locked"] is True and
              offline["fetched"] == 0 and offline["packages"][0]["cached"],
              f"bad offline receipt: {offline}")

        # vendor output is deterministic and tamper-evident
        out1 = tmp / "vendor-out-1"
        out2 = tmp / "vendor-out-2"
        check(run([LANG, "pkg", "vendor", app, "--out", out1]).returncode == 0,
              "pkg vendor 1 failed")
        check(run([LANG, "pkg", "vendor", app, "--out", out2]).returncode == 0,
              "pkg vendor 2 failed")
        vm1 = (out1 / "vendor/lang-vendor.toml").read_bytes()
        vm2 = (out2 / "vendor/lang-vendor.toml").read_bytes()
        check(vm1 == vm2, "vendor manifest not deterministic")
        vmt = vm1.decode("utf-8")
        check('source = "git"' in vmt and f'commit = "{second}"' in vmt and
              f'tree_sha256 = "{expected_tree}"' in vmt,
              f"vendor manifest wrong: {vmt}")
        check((out1 / "vendor/gitlib/src/lib.lore").read_bytes() ==
              (out2 / "vendor/gitlib/src/lib.lore").read_bytes(),
              "vendored files not deterministic")
        check(tree_sha256(out1 / "vendor/gitlib") == expected_tree,
              "vendored git tree hash mismatch")

        # vendor directory in project enables offline builds without cache
        shutil.copytree(out1 / "vendor", app / "vendor")
        shutil.rmtree(app / ".lang")
        r = run([LANG, "pkg", "fetch", app, "--offline", "--locked", "--json"])
        check(r.returncode == 0, f"offline vendor fetch failed: {r.stderr}")
        check(json.loads(r.stdout)["packages"][0]["commit"] == second,
              "offline vendor commit mismatch")
        write(app / "vendor/gitlib/src/lib.lore",
              "pub fn value() -> i64 { return 999; }\n")
        r = run([LANG, "pkg", "fetch", app, "--offline", "--locked"])
        check(r.returncode == 1 and "vendor integrity error" in r.stderr,
              f"tampered vendor should fail: {r.stdout}{r.stderr}")
        shutil.rmtree(app / "vendor")

        # tampered cache fails closed and explicit fetch repairs it
        write(cached, "pub fn value() -> i64 { return 999; }\n")
        r = run([LANG, "pkg", "fetch", app, "--offline", "--locked"])
        check(r.returncode == 1 and "cache integrity error" in r.stderr,
              f"tampered cache should fail: {r.stdout}{r.stderr}")
        r = run([LANG, "pkg", "fetch", app])
        check(r.returncode == 0, f"refetch repair failed: {r.stderr}")
        check("return 42" in (app / ".lang/pkg/gitlib/src/lib.lore").read_text(
            encoding="utf-8"), "refetch did not restore cache")


def test_add_remove_and_rollback() -> None:
    with tempfile.TemporaryDirectory(prefix="lang-pkg-add-") as td:
        tmp = Path(td)
        repo = tmp / "gitlib-repo"
        tag_commit = make_git_repo(repo, "gitlib", "1.0.0",
                                   "pub fn value() -> i64 { return 1; }\n")
        git(repo, "tag", "v1.0")
        app = tmp / "app"
        make_app(app, "app")
        lib = tmp / "pathlib"
        write(lib / "lang.toml", 'name = "pathlib"\nversion = "0.2.0"\n')
        write(lib / "src/lib.lore", "pub fn p() -> i64 { return 2; }\n")

        r = run([LANG, "pkg", "add", app, "pathlib", "--path", "../pathlib",
                 "--json"])
        check(r.returncode == 0, f"pkg add path failed: {r.stderr}")
        rec = json.loads(r.stdout)
        check(rec["schema_version"] == 1 and rec["command"] == "pkg add" and
              rec["ok"] is True and rec["changed"] is True and
              rec["dependency"]["source"] == "path" and
              rec["dependency"]["path"] == "../pathlib",
              f"bad add receipt: {rec}")
        manifest = (app / "lang.toml").read_text(encoding="utf-8")
        check("[dependencies]" in manifest and
              'pathlib = { path = "../pathlib" }' in manifest,
              f"manifest not updated: {manifest}")
        lock = (app / "lang.lock").read_text(encoding="utf-8")
        check("[package.pathlib]" in lock and
              'path = "../pathlib"' in lock,
              f"lock not updated: {lock}")
        check(run([LANG, "pkg", "lock", app, "--check"]).returncode == 0,
              "lock not current after add")

        r = run([LANG, "pkg", "add", app, "pathlib", "--path", "../pathlib"])
        check(r.returncode == 1 and "already exists" in r.stderr,
              f"duplicate add should fail: {r.stdout}{r.stderr}")

        # git dependency via tag, added with deterministic receipt
        app_tag = tmp / "app-tag"
        make_app(app_tag, "app_tag")
        url = f"file://{repo}"
        r = run([LANG, "pkg", "add", app_tag, "gitlib", "--git", url,
                 "--tag", "v1.0", "--json"])
        check(r.returncode == 0, f"pkg add git failed: {r.stderr}")
        rec = json.loads(r.stdout)
        check(rec["dependency"]["source"] == "git" and
              rec["dependency"]["tag"] == "v1.0",
              f"bad git add receipt: {rec}")
        tag_lock = (app_tag / "lang.lock").read_text(encoding="utf-8")
        check('ref = "tag:v1.0"' in tag_lock and
              f'commit = "{tag_commit}"' in tag_lock,
              f"tag lock wrong: {tag_lock}")

        # failed add (manifest name mismatch) leaves manifest byte-identical
        app_bad = tmp / "app-bad"
        make_app(app_bad, "app_bad")
        before = (app_bad / "lang.toml").read_bytes()
        r = run([LANG, "pkg", "add", app_bad, "wrongname", "--git", url,
                 "--branch", "main"])
        check(r.returncode == 1 and "manifest declaring name" in r.stderr,
              f"mismatched add should fail: {r.stdout}{r.stderr}")
        check((app_bad / "lang.toml").read_bytes() == before,
              "failed add did not restore manifest")
        check(not (app_bad / "lang.lock").exists(),
              "failed add should not leave a lockfile")

        r = run([LANG, "pkg", "remove", app, "pathlib", "--json"])
        check(r.returncode == 0, f"pkg remove failed: {r.stderr}")
        rec = json.loads(r.stdout)
        check(rec["command"] == "pkg remove" and rec["ok"] is True and
              rec["changed"] is True, f"bad remove receipt: {rec}")
        manifest2 = (app / "lang.toml").read_text(encoding="utf-8")
        check("pathlib" not in manifest2, "remove left dependency in manifest")
        lock2 = (app / "lang.lock").read_text(encoding="utf-8")
        check("pathlib" not in lock2, "remove left dependency in lock")
        r = run([LANG, "pkg", "remove", app, "pathlib"])
        check(r.returncode == 1 and "not found" in r.stderr,
              f"missing remove should fail: {r.stdout}{r.stderr}")

        # CLI usage errors are exit 2
        r = run([LANG, "pkg", "add", app])
        check(r.returncode == 2, "pkg add without args must be usage error")
        r = run([LANG, "pkg", "wat", app])
        check(r.returncode == 2, "unknown pkg subcommand must be usage error")


def test_explicit_network_and_registry_refusal() -> None:
    with tempfile.TemporaryDirectory(prefix="lang-pkg-err-") as td:
        tmp = Path(td)
        app = tmp / "remote-app"
        make_app(app, "remote_app",
                 'gitlib = { git = "https://invalid.example/repo.git", '
                 'branch = "main" }\n')
        r = run([LANG, "pkg", "lock", app], timeout=30)
        check(r.returncode == 1 and "remote git dependency" in r.stderr and
              "requires explicit network fetch" in r.stderr,
              f"remote lock should refuse network: {r.stdout}{r.stderr}")
        check(not (app / "lang.lock").exists(),
              "failed remote lock must not write lockfile")

        reg = tmp / "registry-app"
        make_app(reg, "registry_app",
                 'http = { version = "^1.2", registry = "default" }\n')
        r = run([LANG, "pkg", "audit", reg, "--json"])
        check(r.returncode == 0 and
              json.loads(r.stdout)["dependencies"][0]["source"] == "registry",
              f"registry dependency should be parsed: {r.stdout}{r.stderr}")
        r = run([LANG, "pkg", "lock", reg])
        check(r.returncode == 1 and "registries.toml" in r.stderr,
              f"unconfigured registry must fail closed: {r.stdout}{r.stderr}")
        write(reg / ".lang/registries.toml",
              "registry_version = 1\nschema_version = 1\n"
              '[registry.default]\nurl = "https://invalid.example/reg"\n')
        r = run([LANG, "pkg", "lock", reg], timeout=30)
        check(r.returncode == 1 and "requires explicit network fetch" in r.stderr,
              f"remote registry lock must refuse network: {r.stdout}{r.stderr}")


def test_git_subpath_sources() -> None:
    with tempfile.TemporaryDirectory(prefix="lang-pkg-subpath-") as td:
        tmp = Path(td)
        repo = tmp / "monorepo"
        write(repo / "lang.toml", 'name = "monorepo"\nversion = "0.1.0"\n')
        write(repo / "src/root.lore", "pub fn root() -> i64 { return 0; }\n")
        write(repo / "packages/foo/lang.toml",
              'name = "foo"\nversion = "0.3.0"\n')
        write(repo / "packages/foo/src/lib.lore",
              "pub fn foo() -> i64 { return 33; }\n")
        init = run([GIT, "init", "-q", "-b", "main", repo])
        check(init.returncode == 0, f"git init failed: {init.stderr}")
        commit = git_commit(repo, "monorepo with nested package")
        url = f"file://{repo}"
        foo_tree = tree_sha256(repo / "packages/foo")

        app = tmp / "app"
        make_app(app, "app",
                 f'foo = {{ git = "{url}", branch = "main", '
                 'subpath = "packages/foo" }\n')
        r = run([LANG, "pkg", "lock", app])
        check(r.returncode == 0, f"subpath lock failed: {r.stderr}")
        lock = (app / "lang.lock").read_text(encoding="utf-8")
        check(f'commit = "{commit}"' in lock and
              'subpath = "packages/foo"' in lock and
              f'tree_sha256 = "{foo_tree}"' in lock,
              f"subpath lock fields wrong:\n{lock}")
        check(run([LANG, "pkg", "lock", app, "--check"]).returncode == 0,
              "subpath lock not current")

        r = run([LANG, "pkg", "tree", app, "--json"])
        check(r.returncode == 0, f"subpath tree failed: {r.stderr}")
        pkg = json.loads(r.stdout)["packages"][0]
        check(pkg["name"] == "foo" and pkg["subpath"] == "packages/foo" and
              pkg["tree_sha256"] == foo_tree,
              f"subpath tree fields wrong: {pkg}")
        r = run([LANG, "pkg", "audit", app, "--json"])
        check(r.returncode == 0 and
              json.loads(r.stdout)["dependencies"][0]["subpath"] ==
              "packages/foo", f"subpath audit failed: {r.stdout}{r.stderr}")

        r = run([LANG, "pkg", "fetch", app, "--locked", "--json"])
        check(r.returncode == 0, f"subpath fetch failed: {r.stderr}")
        cached = app / ".lang/pkg/foo"
        check((cached / "lang.toml").is_file() and
              (cached / "src/lib.lore").is_file() and
              not (cached / "packages").exists(),
              "subpath cache must contain only the package tree")
        check(tree_sha256(cached) == foo_tree,
              "subpath cache tree hash mismatch")
        r = run([LANG, "pkg", "fetch", app, "--offline", "--locked", "--json"])
        check(r.returncode == 0, f"subpath offline fetch failed: {r.stderr}")

        out = tmp / "vendor"
        r = run([LANG, "pkg", "vendor", app, "--out", out])
        check(r.returncode == 0, f"subpath vendor failed: {r.stderr}")
        check((out / "vendor/foo/lang.toml").is_file() and
              tree_sha256(out / "vendor/foo") == foo_tree,
              "subpath vendor content mismatch")
        vm = (out / "vendor/lang-vendor.toml").read_text(encoding="utf-8")
        check('subpath = "packages/foo"' in vm,
              f"vendor manifest missing subpath:\n{vm}")
        # pkg add --subpath writes deterministic manifest/lock/receipt
        app2 = tmp / "app-add"
        make_app(app2, "app_add")
        r = run([LANG, "pkg", "add", app2, "foo", "--git", url,
                 "--branch", "main", "--subpath", "packages/foo",
                 "--json"])
        check(r.returncode == 0, f"pkg add subpath failed: {r.stderr}")
        rec = json.loads(r.stdout)
        check(rec["dependency"]["subpath"] == "packages/foo" and
              rec["dependency"]["source"] == "git",
              f"subpath add receipt wrong: {rec}")
        man = (app2 / "lang.toml").read_text(encoding="utf-8")
        check('foo = { git = "' + url +
              '", branch = "main", subpath = "packages/foo" }' in man,
              f"subpath add manifest wrong:\n{man}")
        check('subpath = "packages/foo"' in
              (app2 / "lang.lock").read_text(encoding="utf-8"),
              "subpath add lock missing subpath")

        # missing subpath and escaping subpath fail loudly
        missing = tmp / "app-missing-sub"
        make_app(missing, "app_missing",
                 f'foo = {{ git = "{url}", branch = "main", '
                 'subpath = "packages/nope" }\n')
        r = run([LANG, "pkg", "lock", missing])
        check(r.returncode == 1 and "subpath" in r.stderr and
              "does not exist" in r.stderr,
              f"missing subpath must fail: {r.stdout}{r.stderr}")
        bad = tmp / "app-bad-sub"
        make_app(bad, "app_bad",
                 f'foo = {{ git = "{url}", branch = "main", '
                 'subpath = "../escape" }\n')
        r = run([LANG, "pkg", "lock", bad])
        check(r.returncode == 1 and "invalid git subpath" in r.stderr,
              f"escaping subpath must fail: {r.stdout}{r.stderr}")

        # subpath only applies to git sources
        lib = tmp / "lib"
        write(lib / "lang.toml", 'name = "lib"\nversion = "0.1.0"\n')
        write(lib / "src/lib.lore", "pub fn x() -> i64 { return 1; }\n")
        bad_path = tmp / "app-bad-path-sub"
        make_app(bad_path, "app_bad_path",
                 'lib = { path = "../lib", subpath = "src" }\n')
        r = run([LANG, "pkg", "lock", bad_path])
        check(r.returncode == 1 and "subpath without git" in r.stderr,
              f"path subpath must fail: {r.stdout}{r.stderr}")

        # submodules remain rejected even when a subpath is selected
        subrepo = tmp / "submodule-repo"
        write(subrepo / "lang.toml", 'name = "foo"\nversion = "0.1.0"\n')
        write(subrepo / ".gitmodules",
              '[submodule "x"]\n\tpath = x\n\turl = https://invalid\n')
        check(run([GIT, "init", "-q", "-b", "main", subrepo]).returncode == 0,
              "submodule repo init failed")
        git_commit(subrepo, "submodule")
        subm = tmp / "app-submodule"
        make_app(subm, "app_submodule",
                 f'foo = {{ git = "file://{subrepo}", branch = "main" }}\n')
        r = run([LANG, "pkg", "lock", subm])
        check(r.returncode == 1 and "submodules are not supported" in r.stderr,
              f"submodules must remain rejected: {r.stdout}{r.stderr}")


def test_symlink_policy_rejected() -> None:
    with tempfile.TemporaryDirectory(prefix="lang-pkg-link-") as td:
        tmp = Path(td)
        app = tmp / "app"
        lib = tmp / "lib"
        make_app(app, "app")
        write(lib / "lang.toml", 'name = "lib"\nversion = "0.1.0"\n')
        write(lib / "src/lib.lore", "pub fn x() -> i64 { return 1; }\n")
        os.symlink(lib / "src/lib.lore", lib / "src/alias.lore")
        r = run([LANG, "pkg", "add", app, "lib", "--path", "../lib"])
        check(r.returncode == 1 and "symlinks are not supported" in r.stderr,
              f"symlink path dependency must fail closed: {r.stdout}{r.stderr}")
        check("lib = {" not in (app / "lang.toml").read_text(encoding="utf-8"),
              "failed symlink add did not restore manifest")
        os.unlink(lib / "src/alias.lore")
        r = run([LANG, "pkg", "add", app, "lib", "--path", "../lib"])
        check(r.returncode == 0,
              f"path dependency without symlink failed: {r.stderr}")


def test_help_lists_package_commands() -> None:
    r = run([LANG, "help"])
    check(r.returncode == 0, f"lang help failed: {r.stderr}")
    check("pkg <tree|lock|vendor|fetch|audit|add|remove|update>" in r.stdout,
          "help missing package commands")
    check("path/git deps" in r.stdout, "help missing path/git deps note")


def main() -> int:
    if not LANG.exists():
        raise AssertionError(f"{LANG} not built; run `make -s build/lang`")
    tests = [
        test_git_lock_fetch_vendor_and_pinning,
        test_add_remove_and_rollback,
        test_explicit_network_and_registry_refusal,
        test_git_subpath_sources,
        test_symlink_policy_rejected,
        test_help_lists_package_commands,
    ]
    for test in tests:
        test()
        print(f"PASS: {test.__name__}")
    print("pkg CLI tests: OK")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except AssertionError as exc:
        print(f"FAIL: {exc}", file=sys.stderr)
        raise SystemExit(1)
