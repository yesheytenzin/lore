#!/usr/bin/env python3
"""Deterministic precompiled stdlib interface/header cache tests (task #56).

Covers:
  * deterministic artifact build/verify/list and metadata fields
    (exports/types/effects/derive markers/import edges/interface);
  * verified hits skip stdlib parsing while producing byte-identical check,
    ir-json, executable bytes, and diagnostics as source compilation;
  * missing artifact, stale source content, compiler-hash mismatch, corrupt
    payload, and --no-cache all fall back safely with identical outputs and
    deterministic JSON receipts;
  * parallel --jobs 1/4 check/build determinism and sorted receipts.

Standard library only; requires build/lang (built by `make`). Run from the
repository root after `make -s all`:

    python3 tests/build/test_stdlib_cache.py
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


def fail(message: str) -> None:
    raise AssertionError(message)


def check(cond: bool, message: str) -> None:
    if not cond:
        fail(message)


def clean_env(extra: dict[str, str] | None = None) -> dict[str, str]:
    env = os.environ.copy()
    for key in ("LANG_STDLIB_CACHE", "LANG_STDLIB_CACHE_REPORT",
                "LANG_STDLIB", "LANG_STORE", "LANG_BUILD_CACHE",
                "LANG_BUILD_CACHE_DIR", "LANG_BUILD_CACHE_REPORT"):
        env.pop(key, None)
    if extra:
        env.update(extra)
    return env


def run(args, cwd: Path, env: dict[str, str] | None = None,
        timeout: int = 120) -> subprocess.CompletedProcess[str]:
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


def read_report(path: Path) -> dict:
    check(path.is_file(), f"missing stdlib cache report {path}")
    doc = json.loads(path.read_text(encoding="utf-8"))
    check(doc.get("schema_version") == 1, f"bad report schema: {doc}")
    check(doc.get("kind") == "stdlib-header-cache-receipt",
          f"bad report kind: {doc}")
    return doc


def test_repo_artifact_build_verify() -> None:
    with tempfile.TemporaryDirectory(prefix="lang-stdlib-cache-repo-") as td:
        tmp = Path(td)
        a1 = tmp / "a1.lph"
        a2 = tmp / "a2.lph"
        r1 = run([LANG, "stdlib-cache", "build", "--stdlib", ROOT / "stdlib",
                  "--out", a1, "--json"], tmp)
        check(r1.returncode == 0, f"repo build failed: {r1.stderr}")
        doc = json.loads(r1.stdout)
        check(doc.get("schema_version") == 1 and doc.get("ok") is True,
              f"bad build JSON: {doc}")
        check(doc.get("entry_count") == len(list((ROOT / "stdlib").glob("*.lore"))), f"entry count: {doc}")
        check(len(doc.get("compiler_hash", "")) == 64, "missing compiler hash")
        names = [e["module"] for e in doc["entries"]]
        check(names == sorted(names) and len(set(names)) == len(names),
              "artifact entries not sorted/unique")
        math = next(e for e in doc["entries"] if e["module"] == "math.lore")
        check("gcd_i32" in math["exports"], "math exports missing gcd_i32")
        math_idx = math["exports"].index("gcd_i32")
        check(math["export_kinds"][math_idx] == "fn",
              f"math export kind: {math['export_kinds'][math_idx]}")
        coll = next(e for e in doc["entries"]
                    if e["module"] == "collections.lore")
        check(any(t.startswith("struct ") or t.startswith("enum ")
                  for t in coll["types"]), "collections types missing")
        check(math["imports"] == [], f"math imports: {math['imports']}")
        check(len(math["interface"]) > 100, "math interface text missing")
        check(math["ast_bytes"] > 100, "math AST payload missing")
        r2 = run([LANG, "stdlib-cache", "build", "--stdlib", ROOT / "stdlib",
                  "--out", a2, "--json"], tmp)
        check(r2.returncode == 0, f"repo second build failed: {r2.stderr}")
        check(a1.read_bytes() == a2.read_bytes(),
              "artifact build is not deterministic")
        v = run([LANG, "stdlib-cache", "verify", "--cache", a1,
                 "--stdlib", ROOT / "stdlib", "--json"], tmp)
        check(v.returncode == 0, f"verify failed: {v.stdout}{v.stderr}")
        vdoc = json.loads(v.stdout)
        check(vdoc.get("ok") is True and vdoc.get("entry_count") == len(list((ROOT / "stdlib").glob("*.lore"))),
              f"bad verify JSON: {vdoc}")
        l = run([LANG, "stdlib-cache", "list", "--cache", a1], tmp)
        check(l.returncode == 0 and "math.lore" in l.stdout,
              f"list failed: {l.stdout}{l.stderr}")
        # Corrupt payload byte must fail verification.
        bad = bytearray(a1.read_bytes())
        bad[len(bad) // 2] ^= 0x40
        a_bad = tmp / "bad.lph"
        a_bad.write_bytes(bad)
        bv = run([LANG, "stdlib-cache", "verify", "--cache", a_bad], tmp)
        check(bv.returncode == 1 and "corrupt" in bv.stderr,
              f"corrupt verify not rejected: {bv.returncode} {bv.stderr}")
        # Compiler hash mismatch is reported as stale invalidation.
        stale = bytearray(a1.read_bytes())
        stale[28] = ord("0") if stale[28] != ord("0") else ord("1")
        a_stale = tmp / "stale.lph"
        a_stale.write_bytes(stale)
        sv = run([LANG, "stdlib-cache", "verify", "--cache", a_stale], tmp)
        check(sv.returncode == 1 and "compiler-or-version-mismatch" in sv.stderr,
              f"compiler mismatch not rejected: {sv.returncode} {sv.stderr}")
        # Missing artifact verify fails closed.
        mv = run([LANG, "stdlib-cache", "verify", "--cache",
                  tmp / "missing.lph"], tmp)
        check(mv.returncode == 1 and "missing" in mv.stderr,
              f"missing verify not rejected: {mv.returncode} {mv.stderr}")


def make_custom_stdlib(tmp: Path) -> Path:
    lib = tmp / "stdlib"
    write(lib / "base.lore", """\
pub fn base_value() -> i32 {
  return 40;
}
""")
    write(lib / "feature.lore", """\
import std::base::*;

service Clock {}

@derive(Copy, Eq)
pub struct Pair {
  a: i32,
  b: i32,
}

@derive(Eq)
pub enum Mode {
  Off,
  On(i32),
}

pub fn feature_value() -> i32 {
  Pair p = Pair(base_value(), 2);
  return p.a + p.b;
}

pub fn tick() needs { Clock } {
  return;
}
""")
    return lib


def test_custom_metadata_and_loader() -> None:
    with tempfile.TemporaryDirectory(prefix="lang-stdlib-cache-custom-") as td:
        tmp = Path(td)
        lib = make_custom_stdlib(tmp)
        art = tmp / "headers.lph"
        b = run([LANG, "stdlib-cache", "build", "--stdlib", lib,
                 "--out", art, "--json"], tmp)
        check(b.returncode == 0, f"custom build failed: {b.stderr}")
        bdoc = json.loads(b.stdout)
        check(bdoc.get("entry_count") == 2, f"custom entry count: {bdoc}")
        feat = next(e for e in bdoc["entries"]
                    if e["module"] == "feature.lore")
        check(feat["imports"] == ["std::base::*"],
              f"custom import edges: {feat['imports']}")
        check("feature_value" in feat["exports"] and "Pair" in feat["exports"],
              f"custom exports: {feat['exports']}")
        check(any(t.startswith("struct Pair") for t in feat["types"]),
              f"custom types: {feat['types']}")
        check("tick needs Clock" in feat["effects"],
              f"custom effects: {feat['effects']}")
        check("Pair:Copy,Eq" in feat["derives"] and "Mode:Eq" in feat["derives"],
              f"custom derives: {feat['derives']}")
        v = run([LANG, "stdlib-cache", "verify", "--cache", art,
                 "--stdlib", lib, "--json"], tmp)
        check(v.returncode == 0, f"custom verify failed: {v.stdout}{v.stderr}")

        prog = write(tmp / "main.lore", """\
import std::feature::*;

fn main() -> i32 {
  print_i32(feature_value());
  print_nl();
  return 0;
}
""")
        bad_prog = write(tmp / "bad.lore", """\
import std::feature::*;

fn main() -> i32 {
  i32 x = "not-an-int";
  return x;
}
""")
        base_env = {"LANG_STDLIB": str(lib), "LANG_STORE": str(tmp / "store")}
        # Source-compilation baseline (no cache, no store).
        check_ref = run([LANG, "check", "--no-cache", "--json", prog],
                        tmp, base_env)
        check(check_ref.returncode == 0,
              f"baseline check failed: {check_ref.stdout}{check_ref.stderr}")
        bad_ref = run([LANG, "check", "--no-cache", "--json", bad_prog],
                      tmp, base_env)
        check(bad_ref.returncode == 1 and '"diagnostics"' in bad_ref.stdout,
              f"baseline bad check: {bad_ref.returncode} {bad_ref.stdout}")

        # Hit path with parallel imports and deterministic receipt.
        rep1 = tmp / "rep1.json"
        hit_env = {**base_env, "LANG_STDLIB_CACHE": str(art),
                   "LANG_STDLIB_CACHE_REPORT": str(rep1)}
        hit = run([LANG, "check", "--json", "--jobs", "1", prog], tmp, hit_env)
        check(hit.returncode == 0 and hit.stdout == check_ref.stdout and
              hit.stderr == check_ref.stderr,
              f"hit check parity failed: {hit.stdout}{hit.stderr}")
        d1 = read_report(rep1)
        check(d1["summary"]["hits"] == 2 and d1["summary"]["misses"] == 0 and
              d1["summary"]["stale"] == 0 and d1["summary"]["corrupt"] == 0,
              f"hit summary: {d1['summary']}")
        st = [e["status"] for e in d1["entries"]]
        check(st == ["hit", "hit"], f"hit statuses: {st}")
        check([e["module"] for e in d1["entries"]] ==
              ["base.lore", "feature.lore"], "receipt not sorted")
        feat_r = next(e for e in d1["entries"]
                      if e["module"] == "feature.lore")
        check(feat_r["exports"] >= 4 and feat_r["imports"] == 1 and
              feat_r["effects"] == 1 and feat_r["derives"] == 2,
              f"hit receipt metadata counts: {feat_r}")
        bad_hit = run([LANG, "check", "--json", "--jobs", "4", bad_prog],
                      tmp, hit_env)
        check(bad_hit.returncode == 1 and
              bad_hit.stdout == bad_ref.stdout and
              bad_hit.stderr == bad_ref.stderr,
              "hit diagnostics differ from source compilation")

        # Parallel determinism for check and build emit.
        rep_j1 = tmp / "rep_j1.json"
        rep_j4 = tmp / "rep_j4.json"
        j1 = run([LANG, "check", "--json", "--jobs", "1", prog], tmp,
                 {**base_env, "LANG_STDLIB_CACHE": str(art),
                  "LANG_STDLIB_CACHE_REPORT": str(rep_j1)})
        j4 = run([LANG, "check", "--json", "--jobs", "4", prog], tmp,
                 {**base_env, "LANG_STDLIB_CACHE": str(art),
                  "LANG_STDLIB_CACHE_REPORT": str(rep_j4)})
        check(j1.returncode == 0 and j4.returncode == 0 and
              j1.stdout == j4.stdout, "parallel check output differs")
        dj1 = read_report(rep_j1)
        dj4 = read_report(rep_j4)
        check(dj1["entries"] == dj4["entries"] and
              dj1["summary"] == dj4["summary"],
              "parallel check receipts differ")
        ir1 = run([LANG, "build", "--emit=ir-json", "--jobs", "1", prog],
                  tmp, {**base_env, "LANG_STDLIB_CACHE": str(art)})
        ir4 = run([LANG, "build", "--emit=ir-json", "--jobs", "4", prog],
                  tmp, {**base_env, "LANG_STDLIB_CACHE": str(art)})
        check(ir1.returncode == 0 and ir1.stdout == ir4.stdout,
              "parallel ir-json differs")
        ir_ref = run([LANG, "build", "--emit=ir-json", "--no-cache", prog],
                     tmp, base_env)
        check(ir_ref.returncode == 0 and ir_ref.stdout == ir1.stdout,
              "ir-json hit differs from source compilation")

        # Executable bytes and runtime output parity.
        app_ref = tmp / "app_ref"
        app_hit = tmp / "app_hit"
        br = run([LANG, "build", "--no-cache", "-o", app_ref, prog], tmp,
                 base_env)
        bh = run([LANG, "build", "--cache-dir", tmp / "bc", "-o", app_hit,
                  prog], tmp,
                 {**base_env, "LANG_STDLIB_CACHE": str(art)})
        check(br.returncode == 0 and bh.returncode == 0,
              f"build failed: {br.stderr}{bh.stderr}")
        check(app_ref.read_bytes() == app_hit.read_bytes(),
              "executable bytes differ with stdlib cache")
        rr = subprocess.run([str(app_ref)], text=True, stdout=subprocess.PIPE,
                            stderr=subprocess.PIPE, timeout=30)
        rh = subprocess.run([str(app_hit)], text=True, stdout=subprocess.PIPE,
                            stderr=subprocess.PIPE, timeout=30)
        check((rr.returncode, rr.stdout) == (0, "42\n") ==
              (rh.returncode, rh.stdout), "executable output differs")

        # Missing artifact -> miss receipts and identical output.
        rep_miss = tmp / "rep_miss.json"
        miss_env = {**base_env, "LANG_STDLIB_CACHE": str(tmp / "absent.lph"),
                    "LANG_STDLIB_CACHE_REPORT": str(rep_miss)}
        miss = run([LANG, "check", "--json", prog], tmp, miss_env)
        check(miss.returncode == 0 and miss.stdout == check_ref.stdout,
              "missing cache check parity failed")
        dm = read_report(rep_miss)
        check(dm["summary"]["misses"] == 2 and dm["summary"]["rebuilt"] == 2
              and dm["summary"]["hits"] == 0,
              f"missing summary: {dm['summary']}")

        # --no-cache disables use even when the artifact is configured.
        rep_nc = tmp / "rep_nc.json"
        nc_env = {**base_env, "LANG_STDLIB_CACHE": str(art),
                  "LANG_STDLIB_CACHE_REPORT": str(rep_nc)}
        nc = run([LANG, "check", "--no-cache", "--json", prog], tmp, nc_env)
        check(nc.returncode == 0 and nc.stdout == check_ref.stdout,
              "--no-cache check parity failed")
        dnc = read_report(rep_nc)
        check(dnc["summary"]["disabled"] == 2 and
              dnc["summary"]["hits"] == 0 and
              dnc["summary"]["lookups"] == 2,
              f"--no-cache summary: {dnc['summary']}")

        # Stale invalidation after source content change.
        write(lib / "feature.lore", """\
import std::base::*;

service Clock {}

@derive(Copy, Eq)
pub struct Pair {
  a: i32,
  b: i32,
}

@derive(Eq)
pub enum Mode {
  Off,
  On(i32),
}

pub fn feature_value() -> i32 {
  Pair p = Pair(base_value(), 1);
  return p.a + p.b;
}

pub fn tick() needs { Clock } {
  return;
}
""")
        new_ref = run([LANG, "check", "--no-cache", "--json", prog], tmp,
                      base_env)
        check(new_ref.returncode == 0, "updated baseline check failed")
        rep_stale = tmp / "rep_stale.json"
        stale = run([LANG, "check", "--json", prog], tmp,
                    {**base_env, "LANG_STDLIB_CACHE": str(art),
                     "LANG_STDLIB_CACHE_REPORT": str(rep_stale)})
        check(stale.returncode == 0 and stale.stdout == new_ref.stdout,
              "stale check parity failed")
        ds = read_report(rep_stale)
        check(ds["summary"]["stale"] == 1 and ds["summary"]["hits"] == 1,
              f"stale summary: {ds['summary']}")
        sv = run([LANG, "stdlib-cache", "verify", "--cache", art,
                  "--stdlib", lib], tmp)
        check(sv.returncode == 1 and "content hash changed" in sv.stderr,
              f"stale source verify not rejected: {sv.returncode} {sv.stderr}")

        # Corrupt artifact payload -> corrupt receipt + silent source fallback.
        corrupt = tmp / "corrupt.lph"
        data = bytearray(art.read_bytes())
        data[len(data) - 32] ^= 0xff
        corrupt.write_bytes(data)
        rep_corrupt = tmp / "rep_corrupt.json"
        cor = run([LANG, "check", "--json", prog], tmp,
                  {**base_env, "LANG_STDLIB_CACHE": str(corrupt),
                   "LANG_STDLIB_CACHE_REPORT": str(rep_corrupt)})
        check(cor.returncode == 0 and cor.stdout == new_ref.stdout and
              cor.stderr == new_ref.stderr, "corrupt fallback parity failed")
        dc = read_report(rep_corrupt)
        check(dc["summary"]["corrupt"] == 2 and
              dc["summary"]["hits"] == 0 and
              dc["summary"]["rebuilt"] == 2,
              f"corrupt summary: {dc['summary']}")

        # Compiler-hash mismatch (valid hex) -> stale fallback, no corruption.
        other = tmp / "othercompiler.lph"
        hdr = bytearray(art.read_bytes())
        hdr[28] = ord("0") if hdr[28] != ord("0") else ord("1")
        other.write_bytes(hdr)
        rep_other = tmp / "rep_other.json"
        oth = run([LANG, "check", "--json", prog], tmp,
                  {**base_env, "LANG_STDLIB_CACHE": str(other),
                   "LANG_STDLIB_CACHE_REPORT": str(rep_other)})
        check(oth.returncode == 0 and oth.stdout == new_ref.stdout,
              "compiler mismatch fallback parity failed")
        do = read_report(rep_other)
        check(do["summary"]["stale"] == 2 and do["summary"]["corrupt"] == 0,
              f"compiler mismatch summary: {do['summary']}")


def test_repo_stdlib_hit_parity() -> None:
    with tempfile.TemporaryDirectory(prefix="lang-stdlib-cache-hit-") as td:
        tmp = Path(td)
        art = tmp / "repo.lph"
        b = run([LANG, "stdlib-cache", "build", "--stdlib", ROOT / "stdlib",
                 "--out", art], tmp)
        check(b.returncode == 0, f"repo artifact build failed: {b.stderr}")
        prog = write(tmp / "main.lore", """\
import std::math::*;
import std::text;
import std::format;

fn main() -> i32 {
  print_i32(gcd_i32(48, 18));
  print_nl();
  return 0;
}
""")
        ref = run([LANG, "check", "--no-cache", "--json", prog], tmp)
        check(ref.returncode == 0, f"repo baseline check failed: {ref.stdout}")
        rep1 = tmp / "r1.json"
        rep4 = tmp / "r4.json"
        h1 = run([LANG, "check", "--json", "--jobs", "1", prog], tmp,
                 {"LANG_STDLIB_CACHE": str(art), "LANG_STORE": str(tmp / "s1"),
                  "LANG_STDLIB_CACHE_REPORT": str(rep1)})
        h4 = run([LANG, "check", "--json", "--jobs", "4", prog], tmp,
                 {"LANG_STDLIB_CACHE": str(art), "LANG_STORE": str(tmp / "s4"),
                  "LANG_STDLIB_CACHE_REPORT": str(rep4)})
        check(h1.returncode == 0 and h4.returncode == 0 and
              h1.stdout == h4.stdout == ref.stdout,
              "repo stdlib check hit parity/parallel failed")
        d1 = read_report(rep1)
        d4 = read_report(rep4)
        check(d1["entries"] == d4["entries"] and
              d1["summary"]["hits"] == 4 and d1["summary"]["misses"] == 0,
              f"repo hit report: {d1['summary']} {d1['entries']}")
        ir_ref = run([LANG, "build", "--emit=ir-json", "--no-cache", prog],
                     tmp)
        ir_hit = run([LANG, "build", "--emit=ir-json", "--jobs", "4", prog],
                     tmp, {"LANG_STDLIB_CACHE": str(art)})
        check(ir_ref.returncode == 0 and ir_hit.returncode == 0 and
              ir_ref.stdout == ir_hit.stdout,
              "repo stdlib ir-json hit differs")


def main() -> int:
    if not LANG.exists():
        fail(f"missing {LANG}; run make -s all first")
    test_repo_artifact_build_verify()
    test_custom_metadata_and_loader()
    test_repo_stdlib_hit_parity()
    print("test_stdlib_cache: build/verify/hit/miss/stale/corrupt/"
          "parallel/no-cache parity OK")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
