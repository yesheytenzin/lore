#!/usr/bin/env python3
"""Run self-describing conformance tests (tests/conformance/*.lore).

Directives (before the first code line, as // comments):
  // expect-error: E####   check must fail with exit 1 and this code in JSON
  // expect: <stdout line>   check must succeed (exit 0)
  // expect-exit: N          check exit must be N (only 0 meaningful now)
  // expect-trap: R####      execute with `lang run` (native direct by default,
  //                          explicit --vm / LANG_ENGINE=vm for legacy VM)
  // expect-lint: W####      requires lint

Internal-error `E0000` has no source fixture: it marks compiler bugs / corrupted
IR and is covered by unit tests (tests/unit/test_ir.c) instead.
"""
from __future__ import annotations

import argparse
import glob
import json
import os
import re
import subprocess
import sys

RE_ERROR = re.compile(r"//\s*expect-error\s*:\s*(E\d{4})\b")
RE_TRAP = re.compile(r"//\s*expect-trap\s*:\s*(R\d{4})\b")
RE_LINT = re.compile(r"//\s*expect-lint\s*:\s*(W\d{4})\b")
RE_EXPECT = re.compile(r"//\s*expect\s*:\s*(.*)$")
RE_EXIT = re.compile(r"//\s*expect-exit\s*:\s*(\d+)\b")


def parse_directives(text: str) -> dict:
  d = {"error": None, "trap": None, "lint": None, "expect": [],
       "exit": None}
  for line in text.splitlines():
    s = line.strip()
    if not s.startswith("//"):
      continue
    body = s
    if RE_TRAP.search(body):
      d["trap"] = RE_TRAP.search(body).group(1)
    if RE_LINT.search(body):
      d["lint"] = RE_LINT.search(body).group(1)
    if RE_ERROR.search(body):
      d["error"] = RE_ERROR.search(body).group(1)
    m = RE_EXPECT.search(body)
    if m and not s.startswith("// expect-"):
      d["expect"].append(m.group(1).strip())
    m2 = RE_EXIT.search(body)
    if m2:
      d["exit"] = int(m2.group(1))
  return d


def run_check(binary: str, path: str) -> tuple[int, list[str], str]:
  p = subprocess.run([binary, "check", path, "--json"],
                     stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                     text=True)
  codes = []
  try:
    doc = json.loads(p.stdout or "{}")
    if doc.get("schema_version") == 1:
      codes = [x.get("code", "") for x in doc.get("diagnostics", [])]
  except json.JSONDecodeError:
    pass
  return p.returncode, codes, p.stderr


def run_capture(binary: str, args: list[str]) -> tuple[int, list[str], str, str]:
  p = subprocess.run([binary] + args, stdout=subprocess.PIPE,
                     stderr=subprocess.PIPE, text=True)
  codes = []
  try:
    doc = json.loads(p.stdout or "{}")
    if doc.get("schema_version") == 1:
      codes = [x.get("code", "") for x in doc.get("diagnostics", [])]
  except json.JSONDecodeError:
    pass
  return p.returncode, codes, p.stdout, p.stderr


def main(argv: list[str]) -> int:
  ap = argparse.ArgumentParser()
  ap.add_argument("--bin", default="build/lang")
  ap.add_argument("--json", action="store_true")
  ap.add_argument("paths", nargs="*", default=["tests/conformance"])
  args = ap.parse_args(argv)
  files: list[str] = []
  for p in args.paths:
    if os.path.isdir(p):
      files.extend(sorted(glob.glob(os.path.join(p, "**", "*.lore"),
                                     recursive=True)))
    else:
      files.append(p)
  passed = skipped = failed = 0
  results = []
  for path in files:
    with open(path, encoding="utf-8") as fh:
      d = parse_directives(fh.read())
    if d["trap"] is not None:
      rc, _codes, _out, err = run_capture(args.bin, ["run", path])
      trap_seen = (f"trap: {d['trap']}" in err or
                   re.search(rf"\[{re.escape(d['trap'])}\]", err) is not None)
      ok = (rc == 101 and trap_seen)
      want = f"exit 101 + trap {d['trap']}"
    elif d["lint"] is not None:
      rc, codes, _out, err = run_capture(args.bin, ["lint", path, "--json"])
      ok = (rc == 1 and d["lint"] in codes)
      want = f"lint {d['lint']}"
    else:
      rc, codes, stderr = run_check(args.bin, path)
      if d["error"] is not None:
        ok = (rc == 1 and d["error"] in codes)
        want = f"exit 1 + {d['error']}"
      else:
        want_exit = d["exit"] if d["exit"] is not None else 0
        ok = (rc == want_exit)
        want = f"exit {want_exit}"
    status = "pass" if ok else "fail"
    if ok:
      passed += 1
    else:
      failed += 1
      print(f"conformance: FAIL {path}: want {want}, got exit {rc} "
            f"codes={codes} stderr={stderr.strip()!r}", file=sys.stderr)
    results.append({"file": path, "status": status, "exit": rc,
                    "codes": codes})
  if args.json:
    print(json.dumps({"schema_version": 1, "passed": passed,
                      "skipped": skipped, "failed": failed,
                      "results": results}, indent=2, sort_keys=True))
  else:
    print(f"conformance: {'OK' if failed == 0 else 'FAILED'} "
          f"(passed={passed} skipped={skipped} failed={failed})")
  return 0 if failed == 0 else 1


if __name__ == "__main__":
  raise SystemExit(main(sys.argv[1:]))
