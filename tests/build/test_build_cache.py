#!/usr/bin/env python3
"""Deterministic build-cache regression tests (task #50/#57/#65).

Classifies per-module/object cache reuse for native `lang build`:
  * incremental one-module edit rebuilds only that object and relinks;
  * dependency content/interface edits invalidate dependents (no stale
    executable), and deleted imports fail loudly;
  * option changes (opt level/layout/min-size) produce distinct cache keys;
  * corrupt data/metadata is reported, removed, and rebuilt safely;
  * parallel `--jobs 1` vs `--jobs 4` object emit+link is byte-identical;
  * standalone `--emit=*` outputs (IR/IR JSON/asm/obj/elf/pie/C header) and
    LLVM pipeline executable/object/assembly/IR outputs cache with byte
    parity, option/profile/toolchain/sysroot/linker/target invalidation, and
    corrupt-entry recovery;
  * multi-input final-link results are reused when ordered object/input keys
    and link flags are unchanged, and stale otherwise;
  * `--no-cache` / `LANG_BUILD_CACHE=0` disable reads/writes and keep output
    identical without creating cache directories.

Standard library only; requires `build/lang` (built by `make`). Run from the
repository root after `make -s all`:

    python3 tests/build/test_build_cache.py
"""
from __future__ import annotations

import json
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
LANG = ROOT / "build" / "lang"


def fail(message: str) -> None:
    raise AssertionError(message)


def check(cond: bool, message: str) -> None:
    if not cond:
        fail(message)


def clean_env(extra: dict[str, str] | None = None) -> dict[str, str]:
    env = os.environ.copy()
    for key in ("LANG_BUILD_CACHE", "LANG_BUILD_CACHE_DIR",
                "LANG_BUILD_CACHE_REPORT"):
        env.pop(key, None)
    if extra:
        env.update(extra)
    return env


def run(args, cwd: Path, env: dict[str, str] | None = None,
        timeout: int = 90) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        [str(a) for a in args],
        cwd=str(cwd),
        env=clean_env(env),
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        timeout=timeout,
    )


def write(path: Path, text: str) -> Path:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text, encoding="utf-8")
    return path


def report(path: Path) -> dict:
    check(path.is_file(), f"missing cache report {path}")
    data = json.loads(path.read_text(encoding="utf-8"))
    check(data.get("schema_version") == 1,
          f"bad report schema_version: {data}")
    check(data.get("kind") == "build-cache-receipt",
          f"bad report kind: {data}")
    return data


def statuses(doc: dict) -> list[str]:
    return [e["status"] for e in doc.get("entries", [])]


def run_exe(path: Path) -> tuple[int, str]:
    res = subprocess.run([str(path)], text=True, stdout=subprocess.PIPE,
                         stderr=subprocess.PIPE, timeout=30)
    return res.returncode, res.stdout


def test_incremental_one_module_edit_relinks() -> None:
    with tempfile.TemporaryDirectory(prefix="lang-build-cache-inc-") as td:
        tmp = Path(td)
        main_src = write(tmp / "main.lore", """\
fn main() -> i32 {
    print_str("v10");
    print_nl();
    return 0;
}
""")
        lib_src = write(tmp / "lib.lore", """\
pub fn helper(x: i32) -> i32 { return x + 1; }
""")
        cache = tmp / "cache"
        app1 = tmp / "app1"
        r1 = tmp / "r1.json"
        res = run([LANG, "build", main_src, lib_src, "-o", app1,
                   "--cache-dir", cache, "--cache-report", r1], tmp)
        check(res.returncode == 0, f"initial multi-source build failed: "
              f"{res.stdout}{res.stderr}")
        check(run_exe(app1) == (0, "v10\n"), "initial executable output")
        d1 = report(r1)
        check(statuses(d1) == ["miss", "miss", "miss"],
              f"initial statuses: {d1}")
        check(d1["entries"][2]["artifact"] == "link",
              f"missing final-link cache entry: {d1}")
        check(d1["summary"]["writes"] == 3, f"initial writes: {d1}")
        check(d1["summary"]["relinked"] == 3, f"initial relink: {d1}")

        app2 = tmp / "app2"
        r2 = tmp / "r2.json"
        res = run([LANG, "build", "--jobs", "4", main_src, lib_src,
                   "-o", app2, "--cache-dir", cache, "--cache-report", r2],
                  tmp)
        check(res.returncode == 0, f"warm multi-source build failed: "
              f"{res.stdout}{res.stderr}")
        check(statuses(report(r2)) == ["hit", "hit", "hit"],
              f"warm statuses: {report(r2)}")
        check(app1.read_bytes() == app2.read_bytes(),
              "warm multi-source executable bytes differ")
        check(report(r2)["summary"]["writes"] == 0,
              "warm build rewrote cache entries")
        check(report(r2)["summary"]["relinked"] == 0,
              "warm multi-source build relinked despite final-link hit")

        # Edit only the main module: its object is stale/rebuilt, lib hits,
        # and the final executable is relinked with the new output.
        write(main_src, """\
fn main() -> i32 {
    print_str("v11");
    print_nl();
    return 0;
}
""")
        app3 = tmp / "app3"
        r3 = tmp / "r3.json"
        res = run([LANG, "build", "--jobs", "2", main_src, lib_src,
                   "-o", app3, "--cache-dir", cache, "--cache-report", r3],
                  tmp)
        check(res.returncode == 0, f"incremental build failed: "
              f"{res.stdout}{res.stderr}")
        d3 = report(r3)
        check(statuses(d3) == ["stale", "hit", "stale"],
              f"one-module edit statuses: {d3}")
        check(d3["summary"]["writes"] == 2,
              f"one-module edit writes: {d3}")
        check(d3["summary"]["relinked"] == 2,
              f"one-module edit did not relink: {d3}")
        check(run_exe(app3) == (0, "v11\n"),
              "relinked executable has stale output")
        check(app3.read_bytes() != app2.read_bytes(),
              "relinked executable bytes did not change")


def test_dependency_content_and_interface_invalidation() -> None:
    with tempfile.TemporaryDirectory(prefix="lang-build-cache-dep-") as td:
        tmp = Path(td)
        src = tmp / "src"
        dep = write(src / "dep.lore",
                    "pub fn value() -> i32 { return 4; }\n")
        main = write(src / "main.lore", """\
import dep;
fn main() -> i32 {
    print_i32(dep::value());
    print_nl();
    return 0;
}
""")
        cache = tmp / "cache"
        out = tmp / "app"
        r1 = tmp / "r1.json"
        res = run([LANG, "build", main, "-o", out, "--cache-dir", cache,
                   "--cache-report", r1], tmp)
        check(res.returncode == 0, f"import build failed: {res.stderr}")
        check(run_exe(out) == (0, "4\n"), "import program output")
        d1 = report(r1)
        check(statuses(d1) == ["miss"], f"initial import status: {d1}")
        check(d1["entries"][0]["module_count"] == 2,
              f"import graph not recorded: {d1}")
        dep_iface_1 = next(
            m["interface_sha256"] for m in d1["entries"][0]["modules"]
            if m["path"].endswith("dep.lore"))
        dep_content_1 = next(
            m["content_sha256"] for m in d1["entries"][0]["modules"]
            if m["path"].endswith("dep.lore"))

        r2 = tmp / "r2.json"
        res = run([LANG, "build", main, "-o", out, "--cache-dir", cache,
                   "--cache-report", r2], tmp)
        check(res.returncode == 0 and statuses(report(r2)) == ["hit"],
              f"warm import build not cached: {report(r2)}")

        # Body-only edit (same public interface): content hash invalidates the
        # dependent root; no stale executable may be reused.
        write(dep, "pub fn value() -> i32 { return 12; }\n")
        r3 = tmp / "r3.json"
        res = run([LANG, "build", main, "-o", out, "--cache-dir", cache,
                   "--cache-report", r3], tmp)
        check(res.returncode == 0, f"body edit build failed: {res.stderr}")
        check(run_exe(out) == (0, "12\n"), "stale output after dep body edit")
        d3 = report(r3)
        check(statuses(d3) == ["stale"],
              f"body edit statuses: {d3}")
        dep_iface_3 = next(
            m["interface_sha256"] for m in d3["entries"][0]["modules"]
            if m["path"].endswith("dep.lore"))
        dep_content_3 = next(
            m["content_sha256"] for m in d3["entries"][0]["modules"]
            if m["path"].endswith("dep.lore"))
        check(dep_iface_3 == dep_iface_1,
              "body-only edit unexpectedly changed interface hash")
        check(dep_content_3 != dep_content_1,
              "body-only edit did not change content hash")

        # Interface edit (add pub fn + change body): interface hash changes,
        # dependent root is stale and rebuilt with the new value.
        write(dep, """\
pub fn value() -> i32 { return 21; }
pub fn extra() -> i32 { return 2; }
""")
        r4 = tmp / "r4.json"
        res = run([LANG, "build", main, "-o", out, "--cache-dir", cache,
                   "--cache-report", r4], tmp)
        check(res.returncode == 0, f"interface edit build failed: "
              f"{res.stderr}")
        check(run_exe(out) == (0, "21\n"),
              "stale output after dep interface edit")
        d4 = report(r4)
        check(statuses(d4) == ["stale"],
              f"interface edit statuses: {d4}")
        dep_iface_4 = next(
            m["interface_sha256"] for m in d4["entries"][0]["modules"]
            if m["path"].endswith("dep.lore"))
        check(dep_iface_4 != dep_iface_1,
              "interface edit did not change interface hash")

        # Deleted dependency: fail loudly, never reuse the cached executable.
        dep.unlink()
        deleted_out = tmp / "deleted-app"
        r5 = tmp / "r5.json"
        res = run([LANG, "build", main, "-o", deleted_out, "--cache-dir",
                   cache, "--cache-report", r5], tmp)
        check(res.returncode != 0, "deleted import unexpectedly succeeded")
        combined = res.stdout + res.stderr
        check("E0341" in combined or "import" in combined,
              f"deleted import diagnostic unclear: {combined}")
        check(not deleted_out.exists(),
              "deleted import left an executable behind")


def test_option_change_and_corruption_recovery() -> None:
    with tempfile.TemporaryDirectory(prefix="lang-build-cache-opt-") as td:
        tmp = Path(td)
        src = write(tmp / "hello.lore", """\
fn main() -> i32 {
    print_str("ok");
    print_nl();
    return 0;
}
""")
        cache = tmp / "cache"
        out0 = tmp / "app0"
        r0 = tmp / "r0.json"
        res = run([LANG, "build", "-O0", src, "-o", out0, "--cache-dir",
                   cache, "--cache-report", r0], tmp)
        check(res.returncode == 0, f"-O0 build failed: {res.stderr}")
        d0 = report(r0)
        check(statuses(d0) == ["miss"], f"-O0 status: {d0}")
        key0 = d0["entries"][0]["key"]

        # Option change must not reuse the -O0 artifact.
        out1 = tmp / "app1"
        r1 = tmp / "r1.json"
        res = run([LANG, "build", "-O1", src, "-o", out1, "--cache-dir",
                   cache, "--cache-report", r1], tmp)
        check(res.returncode == 0, f"-O1 build failed: {res.stderr}")
        d1 = report(r1)
        check(statuses(d1) == ["stale"], f"-O1 option status: {d1}")
        check(d1["entries"][0]["key"] != key0,
              "-O1 reused -O0 cache key")
        check(d1["entries"][0]["opt"] == 1, f"-O1 receipt opt: {d1}")
        check(run_exe(out1) == (0, "ok\n"), "-O1 output")

        # Same option now hits.
        r2 = tmp / "r2.json"
        res = run([LANG, "build", "-O1", src, "-o", out1, "--cache-dir",
                   cache, "--cache-report", r2], tmp)
        check(res.returncode == 0 and statuses(report(r2)) == ["hit"],
              f"-O1 warm status: {report(r2)}")

        # Corrupt the current entry's data file: must warn, rebuild, and match
        # a clean build byte-for-byte.
        key1 = d1["entries"][0]["key"]
        data_path = cache / "v1" / "executable" / f"{key1}.data"
        check(data_path.is_file(), f"missing cache data {data_path}")
        data_path.write_bytes(b"corrupted-cache-payload")
        r3 = tmp / "r3.json"
        res = run([LANG, "build", "-O1", src, "-o", out1, "--cache-dir",
                   cache, "--cache-report", r3], tmp)
        check(res.returncode == 0,
              f"corrupt cache recovery failed: {res.stdout}{res.stderr}")
        check("corrupt" in res.stderr.lower() and "rebuild" in res.stderr.lower(),
              f"corrupt cache warning missing: {res.stderr!r}")
        d3 = report(r3)
        check(d3["summary"]["corrupt"] >= 1 and statuses(d3) == ["corrupt"],
              f"corrupt receipt status: {d3}")
        check(run_exe(out1) == (0, "ok\n"),
              "recovered executable output mismatch")

        # Corrupt the metadata file too.
        meta_path = cache / "v1" / "executable" / f"{key1}.meta"
        check(meta_path.is_file(), f"missing cache meta {meta_path}")
        meta_path.write_bytes(b"bad-meta")
        r4 = tmp / "r4.json"
        res = run([LANG, "build", "-O1", src, "-o", out1, "--cache-dir",
                   cache, "--cache-report", r4], tmp)
        check(res.returncode == 0,
              f"corrupt meta recovery failed: {res.stdout}{res.stderr}")
        check("corrupt" in res.stderr.lower(),
              f"corrupt meta warning missing: {res.stderr!r}")
        check(statuses(report(r4)) == ["corrupt"],
              f"corrupt meta receipt: {report(r4)}")

        # After recovery a fresh cache dir builds identical bytes.
        clean_out = tmp / "clean"
        clean_cache = tmp / "clean-cache"
        res = run([LANG, "build", "-O1", src, "-o", clean_out, "--cache-dir",
                   clean_cache], tmp)
        check(res.returncode == 0, f"clean build failed: {res.stderr}")
        check(out1.read_bytes() == clean_out.read_bytes(),
              "recovered build differs from clean build")

        # Layout and min-size options also produce distinct keys/statuses.
        r5 = tmp / "r5.json"
        res = run([LANG, "build", "-O1", "--layout=compact", "--min-size",
                   src, "-o", out1, "--cache-dir", cache,
                   "--cache-report", r5], tmp)
        check(res.returncode == 0, f"compact build failed: {res.stderr}")
        d5 = report(r5)
        check(d5["entries"][0]["key"] != key1 and
              d5["entries"][0]["layout"] == "compact" and
              d5["entries"][0]["min_size"] is True,
              f"layout/min-size key receipt: {d5}")
        check(statuses(d5) == ["stale"], f"layout option status: {d5}")


def test_deterministic_parallel_output() -> None:
    with tempfile.TemporaryDirectory(prefix="lang-build-cache-par-") as td:
        tmp = Path(td)
        sources = []
        main_src = write(tmp / "main.lore", """\
fn main() -> i32 {
    print_str("parallel");
    print_nl();
    return 0;
}
""")
        sources.append(main_src)
        for i in range(5):
            sources.append(write(tmp / f"lib{i}.lore",
                                 f"pub fn helper{i}(x: i32) -> i32 "
                                 f"{{ return x + {i}; }}\n"))
        out1 = tmp / "app-j1"
        out4 = tmp / "app-j4"
        r1 = tmp / "r1.json"
        r4 = tmp / "r4.json"
        c1 = tmp / "cache1"
        c4 = tmp / "cache4"
        res = run([LANG, "build", "--jobs", "1", *sources, "-o", out1,
                   "--cache-dir", c1, "--cache-report", r1], tmp)
        check(res.returncode == 0, f"jobs=1 build failed: {res.stderr}")
        res = run([LANG, "build", "--jobs", "4", *sources, "-o", out4,
                   "--cache-dir", c4, "--cache-report", r4], tmp)
        check(res.returncode == 0, f"jobs=4 build failed: {res.stderr}")
        check(out1.read_bytes() == out4.read_bytes(),
              "jobs=1 and jobs=4 multi-source executables differ")
        check(run_exe(out1) == (0, "parallel\n"),
              "parallel executable output mismatch")
        d1 = report(r1)
        d4 = report(r4)
        check(statuses(d1) == ["miss"] * (len(sources) + 1),
              f"jobs=1 receipt statuses: {d1}")
        check(statuses(d4) == ["miss"] * (len(sources) + 1),
              f"jobs=4 receipt statuses: {d4}")
        check(d1["entries"] == d4["entries"],
              "jobs=1/4 cache receipts differ")
        # Repeated parallel warm run is byte-identical and all hits.
        r4b = tmp / "r4b.json"
        out4b = tmp / "app-j4b"
        res = run([LANG, "build", "--jobs", "4", *sources, "-o", out4b,
                   "--cache-dir", c4, "--cache-report", r4b], tmp)
        check(res.returncode == 0, f"warm jobs=4 failed: {res.stderr}")
        check(out4b.read_bytes() == out1.read_bytes(),
              "warm parallel executable differs")
        d4b = report(r4b)
        check(statuses(d4b) == ["hit"] * (len(sources) + 1),
              f"warm parallel statuses: {d4b}")
        check(d4b["summary"]["relinked"] == 0,
              f"warm parallel build relinked: {d4b}")


def test_no_cache_and_env_disabled() -> None:
    with tempfile.TemporaryDirectory(prefix="lang-build-cache-off-") as td:
        tmp = Path(td)
        src = write(tmp / "hello.lore", """\
fn main() -> i32 {
    print_str("nocache");
    print_nl();
    return 0;
}
""")
        # Reference cached build in a separate cwd/cache.
        ref_dir = tmp / "ref"
        ref_dir.mkdir()
        ref_src = write(ref_dir / "hello.lore", src.read_text())
        ref_out = ref_dir / "app"
        res = run([LANG, "build", ref_src, "-o", ref_out, "--cache-dir",
                   ref_dir / "cache"], ref_dir)
        check(res.returncode == 0, f"reference build failed: {res.stderr}")

        off_dir = tmp / "off"
        off_dir.mkdir()
        off_src = write(off_dir / "hello.lore", src.read_text())
        cache = off_dir / ".lang-cache" / "build"
        out1 = off_dir / "app1"
        r1 = off_dir / "r1.json"
        res = run([LANG, "build", "--no-cache", off_src, "-o", out1,
                   "--cache-report", r1], off_dir)
        check(res.returncode == 0, f"--no-cache build failed: {res.stderr}")
        check(not cache.exists(),
              f"--no-cache created build cache directory {cache}")
        d1 = report(r1)
        check(d1["enabled"] is False and d1["summary"]["disabled"] == 1 and
              d1["summary"]["hits"] == 0 and d1["summary"]["writes"] == 0 and
              statuses(d1) == ["disabled"],
              f"--no-cache receipt: {d1}")
        check(out1.read_bytes() == ref_out.read_bytes(),
              "--no-cache output differs from cached output")
        check(run_exe(out1) == (0, "nocache\n"), "--no-cache output mismatch")

        # Explicit warm cache dir plus --no-cache must ignore it entirely.
        warm = off_dir / "explicit-cache"
        warm_out = off_dir / "warm"
        res = run([LANG, "build", off_src, "-o", warm_out, "--cache-dir",
                   warm], off_dir)
        check(res.returncode == 0 and warm.exists(),
              f"warm cache setup failed: {res.stderr}")
        r2 = off_dir / "r2.json"
        out2 = off_dir / "app2"
        res = run([LANG, "build", "--no-cache", off_src, "-o", out2,
                   "--cache-dir", warm, "--cache-report", r2], off_dir)
        check(res.returncode == 0, f"--no-cache warm build failed: "
              f"{res.stderr}")
        d2 = report(r2)
        check(d2["enabled"] is False and statuses(d2) == ["disabled"] and
              d2["summary"]["hits"] == 0 and d2["summary"]["writes"] == 0,
              f"--no-cache reused warm cache: {d2}")
        check(out2.read_bytes() == ref_out.read_bytes(),
              "--no-cache warm output differs")

        # Environment disable behaves the same and never creates the cache.
        env_dir = tmp / "env-off"
        env_dir.mkdir()
        env_src = write(env_dir / "hello.lore", src.read_text())
        env_out = env_dir / "app"
        r3 = env_dir / "r3.json"
        res = run([LANG, "build", env_src, "-o", env_out, "--cache-report",
                   r3], env_dir, env={"LANG_BUILD_CACHE": "0"})
        check(res.returncode == 0, f"env-disabled build failed: {res.stderr}")
        check(not (env_dir / ".lang-cache").exists(),
              "LANG_BUILD_CACHE=0 created .lang-cache")
        d3 = report(r3)
        check(d3["enabled"] is False and statuses(d3) == ["disabled"],
              f"env-disabled receipt: {d3}")
        check(env_out.read_bytes() == ref_out.read_bytes(),
              "env-disabled output differs from cached output")


FAKE_CLANG_TEMPLATE = """#!/bin/sh
# fake clang tool version {version}
out=""
prev=""
for a in "$@"; do
  if [ "$prev" = "-o" ]; then out="$a"; fi
  prev="$a"
done
if [ -z "$out" ]; then exit 2; fi
cat > "$out" <<'ENDOFFAKE'
#!/bin/sh
echo "fake-clang-{version}"
ENDOFFAKE
chmod +x "$out"
exit 0
"""


def write_exec(path: Path, text: str) -> Path:
    path.write_text(text, encoding="utf-8")
    path.chmod(0o755)
    return path


def cache_data_path(cache: Path, artifact: str, key: str) -> Path:
    return cache / "v1" / artifact / f"{key}.data"


def test_standalone_emit_cache_parity_and_corruption() -> None:
    with tempfile.TemporaryDirectory(prefix="lang-emit-cache-") as td:
        tmp = Path(td)
        src = write(tmp / "hello.lore", """\
fn main() -> i32 {
    print_str("emit");
    print_nl();
    return 0;
}
""")
        cache = tmp / "cache"
        emit_cases = [
            ("ir", ["--emit=ir", "-O1"], "emit-ir", "ir"),
            ("ir-json", ["--emit=ir-json"], "emit-ir-json", "json"),
            ("asm", ["--emit=asm"], "emit-asm", "s"),
            ("obj", ["--emit=obj"], "emit-obj", "o"),
            ("elf", ["--emit=elf"], "emit-elf", "elf"),
            ("pie", ["--emit=pie"], "emit-pie", "pie"),
            ("c-header", ["--emit=c-header"], "emit-c-header", "h"),
        ]
        for label, flags, artifact, suffix in emit_cases:
            ref = tmp / f"ref_{label}.{suffix}"
            res = run([LANG, "build", *flags, src, "-o", ref,
                       "--no-cache"], tmp)
            check(res.returncode == 0,
                  f"no-cache {label} reference failed: {res.stderr}")
            out1 = tmp / f"out1_{label}.{suffix}"
            r1 = tmp / f"r1_{label}.json"
            res = run([LANG, "build", *flags, src, "-o", out1,
                       "--cache-dir", cache, "--cache-report", r1], tmp)
            check(res.returncode == 0,
                  f"cached {label} build failed: {res.stderr}")
            check(out1.read_bytes() == ref.read_bytes(),
                  f"{label} cached output differs from no-cache output")
            d1 = report(r1)
            check(statuses(d1) == ["miss"] and
                  d1["entries"][0]["artifact"] == artifact,
                  f"{label} initial cache receipt: {d1}")
            out2 = tmp / f"out2_{label}.{suffix}"
            r2 = tmp / f"r2_{label}.json"
            res = run([LANG, "build", *flags, src, "-o", out2,
                       "--cache-dir", cache, "--cache-report", r2], tmp)
            check(res.returncode == 0,
                  f"warm {label} build failed: {res.stderr}")
            d2 = report(r2)
            check(statuses(d2) == ["hit"] and d2["summary"]["writes"] == 0,
                  f"{label} warm cache receipt: {d2}")
            check(out2.read_bytes() == ref.read_bytes(),
                  f"{label} warm output differs from reference")

        # Option invalidation on a standalone emit.
        r_opt = tmp / "r_opt.json"
        out_opt = tmp / "out_opt.s"
        res = run([LANG, "build", "--emit=asm", "-O2", src, "-o", out_opt,
                   "--cache-dir", cache, "--cache-report", r_opt], tmp)
        check(res.returncode == 0, f"emit -O2 failed: {res.stderr}")
        d_opt = report(r_opt)
        check(statuses(d_opt) == ["stale"], f"emit -O2 status: {d_opt}")
        check(d_opt["entries"][0]["key"] !=
              report(tmp / "r2_asm.json")["entries"][0]["key"],
              "emit -O2 reused -O0 asm key")

        # Corrupt emit entry is reported, removed, rebuilt, and matches ref.
        d_asm1 = report(tmp / "r1_asm.json")
        asm_key = d_asm1["entries"][0]["key"]
        corrupt = cache_data_path(cache, "emit-asm", asm_key)
        check(corrupt.is_file(), f"missing emit cache data {corrupt}")
        corrupt.write_bytes(b"corrupt-asm")
        out3 = tmp / "out3.s"
        r3 = tmp / "r3_asm.json"
        res = run([LANG, "build", "--emit=asm", src, "-o", out3,
                   "--cache-dir", cache, "--cache-report", r3], tmp)
        check(res.returncode == 0, f"corrupt emit recovery failed: {res.stderr}")
        check("corrupt" in res.stderr.lower() and
              "rebuild" in res.stderr.lower(),
              f"corrupt emit warning missing: {res.stderr!r}")
        d3 = report(r3)
        check(statuses(d3) == ["corrupt"] and
              d3["summary"]["corrupt"] == 1,
              f"corrupt emit receipt: {d3}")
        check(out3.read_bytes() ==
              (tmp / "ref_asm.s").read_bytes(),
              "recovered emit output differs from reference")

        # --no-cache emit produces identical bytes and creates no cache dir.
        fresh = tmp / "fresh-cache"
        out_nc = tmp / "out_nc.ir"
        r_nc = tmp / "r_nc.json"
        res = run([LANG, "build", "--emit=ir", src, "-o", out_nc,
                   "--no-cache", "--cache-dir", fresh,
                   "--cache-report", r_nc], tmp)
        check(res.returncode == 0, f"no-cache emit failed: {res.stderr}")
        check(not fresh.exists(), "--no-cache emit created cache directory")
        d_nc = report(r_nc)
        check(d_nc["enabled"] is False and statuses(d_nc) == ["disabled"] and
              d_nc["summary"]["writes"] == 0,
              f"--no-cache emit receipt: {d_nc}")
        check(out_nc.read_bytes() ==
              (tmp / "ref_ir.ir").read_bytes(),
              "--no-cache emit output differs")


def test_final_link_cache_corruption_and_external_inputs() -> None:
    with tempfile.TemporaryDirectory(prefix="lang-link-cache-") as td:
        tmp = Path(td)
        main_src = write(tmp / "main.lore", """\
fn main() -> i32 {
    print_str("link-v1");
    print_nl();
    return 0;
}
""")
        lib_src = write(tmp / "lib.lore",
                        "pub fn helper(x: i32) -> i32 { return x + 2; }\n")
        cache = tmp / "cache"
        out = tmp / "app"
        r1 = tmp / "r1.json"
        res = run([LANG, "build", main_src, lib_src, "-o", out,
                   "--cache-dir", cache, "--cache-report", r1], tmp)
        check(res.returncode == 0, f"initial link build failed: {res.stderr}")
        d1 = report(r1)
        check(statuses(d1) == ["miss", "miss", "miss"],
              f"initial link statuses: {d1}")
        link_entry = d1["entries"][-1]
        check(link_entry["artifact"] == "link" and
              link_entry["relinked"] is True,
              f"initial link entry: {link_entry}")
        link_key = link_entry["key"]

        # Warm final-link hit: no relink, executable identical.
        r2 = tmp / "r2.json"
        res = run([LANG, "build", main_src, lib_src, "-o", out,
                   "--cache-dir", cache, "--cache-report", r2], tmp)
        check(res.returncode == 0, f"warm link build failed: {res.stderr}")
        d2 = report(r2)
        check(statuses(d2) == ["hit", "hit", "hit"] and
              d2["summary"]["relinked"] == 0,
              f"warm link receipt: {d2}")

        # Corrupt link entry: warned, removed, rebuilt, matches clean output.
        clean_cache = tmp / "clean-cache"
        clean_out = tmp / "clean-app"
        res = run([LANG, "build", main_src, lib_src, "-o", clean_out,
                   "--cache-dir", clean_cache], tmp)
        check(res.returncode == 0, f"clean reference failed: {res.stderr}")
        corrupt = cache_data_path(cache, "link", link_key)
        check(corrupt.is_file(), f"missing link cache data {corrupt}")
        corrupt.write_bytes(b"bad-link-payload")
        r3 = tmp / "r3.json"
        res = run([LANG, "build", main_src, lib_src, "-o", out,
                   "--cache-dir", cache, "--cache-report", r3], tmp)
        check(res.returncode == 0, f"corrupt link recovery failed: {res.stderr}")
        check("corrupt" in res.stderr.lower(),
              f"corrupt link warning missing: {res.stderr!r}")
        d3 = report(r3)
        check(statuses(d3) == ["hit", "hit", "corrupt"] and
              d3["entries"][-1]["relinked"] is True,
              f"corrupt link receipt: {d3}")
        check(out.read_bytes() == clean_out.read_bytes(),
              "recovered link output differs from clean build")
        check(run_exe(out) == (0, "link-v1\n"), "recovered link output")

        # External object input: link cached by content hash, invalidated on
        # replacement, and byte-identical to a no-cache link.
        obj = tmp / "prog.o"
        obj_src1 = write(tmp / "obj1.lore", """\
fn main() -> i32 {
    print_str("obj-v1");
    print_nl();
    return 0;
}
""")
        res = run([LANG, "build", "--emit=obj", obj_src1, "-o", obj,
                   "--no-cache"], tmp)
        check(res.returncode == 0, f"object emit failed: {res.stderr}")
        obj_cache = tmp / "obj-cache"
        obj_app = tmp / "obj-app"
        or1 = tmp / "or1.json"
        res = run([LANG, "build", lib_src, obj, "-o", obj_app,
                   "--cache-dir", obj_cache, "--cache-report", or1], tmp)
        check(res.returncode == 0, f"object-input link failed: {res.stderr}")
        do1 = report(or1)
        check(statuses(do1) == ["miss", "miss"] and
              do1["entries"][0]["artifact"] == "object" and
              do1["entries"][1]["artifact"] == "link",
              f"object-input initial receipt: {do1}")
        check(run_exe(obj_app) == (0, "obj-v1\n"),
              "object-input linked executable output")
        or2 = tmp / "or2.json"
        res = run([LANG, "build", lib_src, obj, "-o", obj_app,
                   "--cache-dir", obj_cache, "--cache-report", or2], tmp)
        check(res.returncode == 0, f"object-input warm link failed: {res.stderr}")
        check(statuses(report(or2)) == ["hit", "hit"],
              f"object-input warm receipt: {report(or2)}")
        do2 = report(or2)
        # Replace the object file with different valid contents.
        obj_src2 = write(tmp / "obj2.lore", """\
fn main() -> i32 {
    print_str("obj-v2");
    print_nl();
    return 0;
}
""")
        res = run([LANG, "build", "--emit=obj", obj_src2, "-o", obj,
                   "--no-cache"], tmp)
        check(res.returncode == 0, f"object replace emit failed: {res.stderr}")
        or3 = tmp / "or3.json"
        res = run([LANG, "build", lib_src, obj, "-o", obj_app,
                   "--cache-dir", obj_cache, "--cache-report", or3], tmp)
        check(res.returncode == 0, f"object-input changed link failed: "
              f"{res.stderr}")
        do3 = report(or3)
        check(statuses(do3) == ["hit", "stale"],
              f"object-input changed status: {do3}")
        check(do3["entries"][1]["key"] != do2["entries"][1]["key"],
              "changed object input reused link key")
        check(run_exe(obj_app) == (0, "obj-v2\n"),
              "changed object input returned stale executable")

        # Multi-input --no-cache never touches the cache directory.
        fresh = tmp / "fresh-link-cache"
        nc_out = tmp / "nc-app"
        r_nc = tmp / "r_nc.json"
        res = run([LANG, "build", main_src, lib_src, "-o", nc_out,
                   "--no-cache", "--cache-dir", fresh,
                   "--cache-report", r_nc], tmp)
        check(res.returncode == 0, f"no-cache link failed: {res.stderr}")
        check(not fresh.exists(), "--no-cache multi link created cache dir")
        d_nc = report(r_nc)
        check(d_nc["enabled"] is False and
              statuses(d_nc) == ["disabled", "disabled", "disabled"] and
              d_nc["summary"]["writes"] == 0,
              f"no-cache link receipt: {d_nc}")
        check(nc_out.read_bytes() == clean_out.read_bytes(),
              "--no-cache link output differs")


def test_llvm_cache_hit_parity_and_emits() -> None:
    clang = shutil.which("clang")
    check(clang is not None,
          "clang is required for the LLVM build cache parity test")
    with tempfile.TemporaryDirectory(prefix="lang-llvm-cache-") as td:
        tmp = Path(td)
        src = write(tmp / "hello.lore", """\
fn main() -> i32 {
    print_str("llvm-cache");
    print_nl();
    return 0;
}
""")
        cache = tmp / "cache"
        # Executable parity, hit reuse, and corruption recovery.
        ref_exe = tmp / "ref_exe"
        res = run([LANG, "build", "--backend=llvm", "-O2", src,
                   "-o", ref_exe, "--no-cache"], tmp)
        check(res.returncode == 0, f"LLVM no-cache ref failed: {res.stderr}")
        out1 = tmp / "exe1"
        r1 = tmp / "r1.json"
        res = run([LANG, "build", "--backend=llvm", "-O2", src, "-o", out1,
                   "--cache-dir", cache, "--cache-report", r1], tmp)
        check(res.returncode == 0, f"LLVM cached build failed: {res.stderr}")
        check(out1.read_bytes() == ref_exe.read_bytes(),
              "LLVM cached executable differs from no-cache")
        d1 = report(r1)
        check(statuses(d1) == ["miss"] and
              d1["entries"][0]["artifact"] == "llvm-executable",
              f"LLVM initial receipt: {d1}")
        out2 = tmp / "exe2"
        r2 = tmp / "r2.json"
        res = run([LANG, "build", "--backend=llvm", "-O2", src, "-o", out2,
                   "--cache-dir", cache, "--cache-report", r2], tmp)
        check(res.returncode == 0, f"LLVM warm build failed: {res.stderr}")
        d2 = report(r2)
        check(statuses(d2) == ["hit"] and d2["summary"]["writes"] == 0,
              f"LLVM warm receipt: {d2}")
        check(out2.read_bytes() == ref_exe.read_bytes(),
              "LLVM warm executable differs from no-cache")
        check(run_exe(out2) == (0, "llvm-cache\n"), "LLVM warm output")

        key = d1["entries"][0]["key"]
        corrupt = cache_data_path(cache, "llvm-executable", key)
        check(corrupt.is_file(), f"missing LLVM cache data {corrupt}")
        corrupt.write_bytes(b"corrupt-llvm-exe")
        r3 = tmp / "r3.json"
        res = run([LANG, "build", "--backend=llvm", "-O2", src, "-o", out2,
                   "--cache-dir", cache, "--cache-report", r3], tmp)
        check(res.returncode == 0, f"LLVM corrupt recovery failed: {res.stderr}")
        check("corrupt" in res.stderr.lower(),
              f"LLVM corrupt warning missing: {res.stderr!r}")
        d3 = report(r3)
        check(statuses(d3) == ["corrupt"],
              f"LLVM corrupt receipt: {d3}")
        check(out2.read_bytes() == ref_exe.read_bytes(),
              "recovered LLVM executable differs from no-cache")

        # LLVM object/assembly/IR outputs are cached with byte parity.
        for emit, artifact, suffix in (
            ("obj", "llvm-object", "o"),
            ("asm", "llvm-assembly", "s"),
            ("ir", "llvm-ir", "ll"),
        ):
            ref = tmp / f"ref.{suffix}"
            res = run([LANG, "build", "--backend=llvm", "-O2",
                       f"--emit={emit}", src, "-o", ref, "--no-cache"], tmp)
            check(res.returncode == 0,
                  f"LLVM no-cache emit {emit} failed: {res.stderr}")
            e1 = tmp / f"e1.{suffix}"
            er1 = tmp / f"er1_{emit}.json"
            res = run([LANG, "build", "--backend=llvm", "-O2",
                       f"--emit={emit}", src, "-o", e1,
                       "--cache-dir", cache, "--cache-report", er1], tmp)
            check(res.returncode == 0,
                  f"LLVM emit {emit} failed: {res.stderr}")
            ed1 = report(er1)
            check(statuses(ed1) == ["miss"] and
                  ed1["entries"][0]["artifact"] == artifact,
                  f"LLVM emit {emit} initial receipt: {ed1}")
            check(e1.read_bytes() == ref.read_bytes(),
                  f"LLVM emit {emit} differs from no-cache")
            e2 = tmp / f"e2.{suffix}"
            er2 = tmp / f"er2_{emit}.json"
            res = run([LANG, "build", "--backend=llvm", "-O2",
                       f"--emit={emit}", src, "-o", e2,
                       "--cache-dir", cache, "--cache-report", er2], tmp)
            check(res.returncode == 0,
                  f"LLVM warm emit {emit} failed: {res.stderr}")
            check(statuses(report(er2)) == ["hit"],
                  f"LLVM warm emit {emit} receipt: {report(er2)}")
            check(e2.read_bytes() == ref.read_bytes(),
                  f"LLVM warm emit {emit} differs from no-cache")

        # --no-cache LLVM build produces identical bytes and no cache dir.
        fresh = tmp / "fresh-llvm-cache"
        nc_out = tmp / "nc-exe"
        r_nc = tmp / "r_nc.json"
        res = run([LANG, "build", "--backend=llvm", "-O2", src,
                   "-o", nc_out, "--no-cache", "--cache-dir", fresh,
                   "--cache-report", r_nc], tmp)
        check(res.returncode == 0, f"LLVM no-cache failed: {res.stderr}")
        check(not fresh.exists(), "LLVM --no-cache created cache directory")
        d_nc = report(r_nc)
        check(d_nc["enabled"] is False and statuses(d_nc) == ["disabled"] and
              d_nc["summary"]["writes"] == 0,
              f"LLVM --no-cache receipt: {d_nc}")
        check(nc_out.read_bytes() == ref_exe.read_bytes(),
              "LLVM --no-cache executable differs")


def test_llvm_option_profile_toolchain_sysroot_linker_target_invalidation() -> None:
    with tempfile.TemporaryDirectory(prefix="lang-llvm-cache-inv-") as td:
        tmp = Path(td)
        src = write(tmp / "inv.lore", """\
fn main() -> i32 { return 0; }
""")
        clang1 = write_exec(tmp / "fake-clang-1",
                            FAKE_CLANG_TEMPLATE.format(version="1"))
        cache = tmp / "cache"
        env = {"CLANG": str(clang1)}

        def build(out: Path, report_path: Path, extra: list[str],
                  env_extra: dict[str, str] | None = None):
            e = dict(env)
            if env_extra:
                e.update(env_extra)
            res = run([LANG, "build", "--backend=llvm", *extra, src,
                       "-o", out, "--cache-dir", cache,
                       "--cache-report", report_path], tmp, env=e)
            check(res.returncode == 0,
                  f"LLVM invalidation build failed ({extra}): "
                  f"{res.stdout}{res.stderr}")
            return report(report_path)

        out = tmp / "out"
        d0 = build(out, tmp / "d0.json", ["-O2"])
        k0 = d0["entries"][0]["key"]
        check(statuses(d0) == ["miss"], f"baseline receipt: {d0}")
        d_hit = build(out, tmp / "dh.json", ["-O2"])
        check(statuses(d_hit) == ["hit"], f"baseline warm: {d_hit}")

        # Optimization/option change invalidates.
        d_opt = build(out, tmp / "dopt.json", ["-O1"])
        check(statuses(d_opt) == ["stale"] and
              d_opt["entries"][0]["key"] != k0,
              f"-O1 should be stale: {d_opt}")

        # PGO profile content change invalidates.
        prof = write(tmp / "pgo.profdata", "profile-v1\n")
        d_p1 = build(out, tmp / "dp1.json",
                     ["-O2", "--pgo=use", f"--pgo-profile={prof}"])
        kp1 = d_p1["entries"][0]["key"]
        d_p_hit = build(out, tmp / "dph.json",
                        ["-O2", "--pgo=use", f"--pgo-profile={prof}"])
        check(statuses(d_p_hit) == ["hit"], f"PGO warm receipt: {d_p_hit}")
        prof.write_text("profile-v2\n", encoding="utf-8")
        d_p2 = build(out, tmp / "dp2.json",
                     ["-O2", "--pgo=use", f"--pgo-profile={prof}"])
        check(d_p2["entries"][0]["key"] != kp1 and
              statuses(d_p2) == ["stale"],
              f"PGO profile content change did not invalidate: {d_p2}")

        # Sysroot path/state change invalidates.
        sr1 = tmp / "sysroot1"
        sr2 = tmp / "sysroot2"
        sr1.mkdir()
        sr2.mkdir()
        d_s1 = build(out, tmp / "ds1.json", ["-O2", "--sysroot", str(sr1)])
        ks1 = d_s1["entries"][0]["key"]
        d_s_hit = build(out, tmp / "dsh.json", ["-O2", "--sysroot", str(sr1)])
        check(statuses(d_s_hit) == ["hit"], f"sysroot warm receipt: {d_s_hit}")
        d_s2 = build(out, tmp / "ds2.json", ["-O2", "--sysroot", str(sr2)])
        check(d_s2["entries"][0]["key"] != ks1 and
              statuses(d_s2) == ["stale"],
              f"sysroot change did not invalidate: {d_s2}")

        # Target and linker changes invalidate.
        lld1 = write_exec(tmp / "lld1", "#!/bin/sh\nexit 0\n")
        lld2 = write_exec(tmp / "lld2", "#!/bin/sh\nexit 0\n# v2\n")
        d_t = build(out, tmp / "dt.json",
                    ["-O2", "--target=aarch64", "--lld", str(lld1)])
        kt = d_t["entries"][0]["key"]
        check(kt != k0, "target change reused x86_64 key")
        d_l1 = build(out, tmp / "dl1.json",
                     ["-O2", "--target=aarch64", "--lld", str(lld2)])
        check(d_l1["entries"][0]["key"] != kt and
              statuses(d_l1) == ["stale"],
              f"linker change did not invalidate: {d_l1}")
        d_x86 = build(out, tmp / "dx86.json", ["-O2"])
        check(d_x86["entries"][0]["key"] == k0,
              f"return to x86 key mismatch: {d_x86}")

        # Toolchain path/content change invalidates.
        clang2 = write_exec(tmp / "fake-clang-2",
                            FAKE_CLANG_TEMPLATE.format(version="2"))
        d_tool = build(out, tmp / "dtool.json", ["-O2"],
                       {"CLANG": str(clang2)})
        check(d_tool["entries"][0]["key"] != k0 and
              statuses(d_tool) == ["stale"],
              f"toolchain path change did not invalidate: {d_tool}")
        kt2 = d_tool["entries"][0]["key"]
        write_exec(clang2, FAKE_CLANG_TEMPLATE.format(version="3"))
        d_tool2 = build(out, tmp / "dtool2.json", ["-O2"],
                        {"CLANG": str(clang2)})
        check(d_tool2["entries"][0]["key"] != kt2 and
              statuses(d_tool2) == ["stale"],
              f"toolchain content change did not invalidate: {d_tool2}")


def test_compiler_executable_content_invalidates_key() -> None:
    with tempfile.TemporaryDirectory(prefix="lang-build-cache-compiler-") as td:
        tmp = Path(td)
        src = write(tmp / "main.lore", """\
fn main() -> i32 {
    print_str("ok");
    print_nl();
    return 0;
}
""")
        cache = tmp / "cache"
        original = tmp / "lang-original"
        altered = tmp / "lang-altered"
        shutil.copy2(LANG, original)
        shutil.copy2(LANG, altered)
        with altered.open("ab") as fh:
            fh.write(b"\0compiler-rebuild-marker")
        out1 = tmp / "a1"
        r1 = tmp / "r1.json"
        res = run([original, "build", src, "-o", out1,
                   "--cache-dir", cache, "--cache-report", r1], ROOT)
        check(res.returncode == 0, f"original compiler build failed: {res.stderr}")
        d1 = report(r1)
        check(statuses(d1) == ["miss"], f"original initial status: {d1}")
        k1 = d1["entries"][0]["key"]
        out2 = tmp / "a2"
        r2 = tmp / "r2.json"
        res = run([original, "build", src, "-o", out2,
                   "--cache-dir", cache, "--cache-report", r2], ROOT)
        check(res.returncode == 0, f"original warm build failed: {res.stderr}")
        d2 = report(r2)
        check(statuses(d2) == ["hit"] and
              d2["entries"][0]["key"] == k1,
              f"original warm hit failed: {d2}")
        out3 = tmp / "a3"
        r3 = tmp / "r3.json"
        res = run([altered, "build", src, "-o", out3,
                   "--cache-dir", cache, "--cache-report", r3], ROOT)
        check(res.returncode == 0,
              f"altered compiler build failed: {res.stderr}")
        d3 = report(r3)
        check(statuses(d3) in (["miss"], ["stale"]) and
              d3["entries"][0]["key"] != k1,
              f"compiler binary change did not invalidate cache: {d3}")
        check(run_exe(out3) == (0, "ok\n"),
              "altered compiler output mismatch")


def main() -> int:
    tests = [
        test_incremental_one_module_edit_relinks,
        test_dependency_content_and_interface_invalidation,
        test_option_change_and_corruption_recovery,
        test_deterministic_parallel_output,
        test_no_cache_and_env_disabled,
        test_standalone_emit_cache_parity_and_corruption,
        test_final_link_cache_corruption_and_external_inputs,
        test_llvm_cache_hit_parity_and_emits,
        test_llvm_option_profile_toolchain_sysroot_linker_target_invalidation,
        test_compiler_executable_content_invalidates_key,
    ]
    for test in tests:
        test()
        print(f"PASS: {test.__name__}")
    print(f"build cache tests passed ({len(tests)} tests)")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except AssertionError as exc:
        print(f"FAIL: {exc}", file=sys.stderr)
        raise SystemExit(1)
