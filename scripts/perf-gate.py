#!/usr/bin/env python3
"""Deterministic no-regression performance/structural gate.

Builds one small fixture across the Lore backend/optimization matrix
(direct, fast, arm64, llvm; -O0..-O3, --min-size, LLVM --lto), executes every
artifact (arm64 via qemu-aarch64[-static]), checks identical stdout and exit
status, extracts deterministic ELF image/code/rodata/data/bss sizes, and
compares them against the committed baseline file.  Timing fields in the
receipt are informational only and are never used as host-dependent gates.

Only the explicit `--update-baselines` command writes the baseline file;
there is no silent waiver or automatic baseline refresh.

Exit codes: 0 pass, 1 regression/output/build failure, 2 setup/tool/baseline
error (missing compiler/tool/fixture/baseline, malformed baseline/toolchain).
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import platform
import re
import shutil
import struct
import subprocess
import sys
import time
from pathlib import Path

SCHEMA_VERSION = 1
KIND = "perf-gate"
BASELINE_KIND = "perf-gate-baselines"
HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
HARNESS_DIR = ROOT / "benchmarks" / "harness"
if str(HARNESS_DIR) not in sys.path:
  sys.path.insert(0, str(HARNESS_DIR))
import hostmeta  # noqa: E402
DEFAULT_FIXTURE = ROOT / "benchmarks" / "perf-gate" / "fixture.lore"
DEFAULT_BASELINE = ROOT / "benchmarks" / "perf-gate" / "baselines.json"
TOOLCHAINS = ROOT / "benchmarks" / "compile" / "toolchains.json"
BACKENDS = ("direct", "fast", "arm64", "llvm")
BASE_VARIANTS = (
    ("O0", ["-O0"], "debug"),
    ("O1", ["-O1"], "optimized"),
    ("O2", ["-O2"], "optimized"),
    ("O3", ["-O3"], "release"),
    ("min-size", ["--min-size"], "min-size"),
    ("min-size-O3", ["--min-size", "-O3"], "min-size-release"),
)
LLVM_EXTRA_VARIANTS = (
    ("O3-lto", ["-O3", "--lto"], "release-lto"),
)
METRICS = (
    "image_size_bytes",
    "load_filesz_bytes",
    "load_memsz_bytes",
    "code_bytes",
    "rodata_bytes",
    "data_bytes",
    "bss_bytes",
    "section_count",
)
DEFAULT_EXPECTED_STDOUT = b"144\n1168012\n-123456789\n"
EXPECTED_STDOUT = DEFAULT_EXPECTED_STDOUT
EXPECTED_EXIT = 0
UPDATE_COMMAND = "python3 scripts/perf-gate.py --update-baselines"


class SetupError(Exception):
  """Missing/mismatched tool, fixture, baseline, or usage error (exit 2)."""


class GateFailure(Exception):
  """Build/output/metric regression failure (exit 1)."""


def sha256_bytes(data: bytes) -> str:
  return hashlib.sha256(data).hexdigest()


def load_pinned_toolchains() -> dict:
  if not TOOLCHAINS.is_file():
    raise SetupError(f"missing pinned toolchain manifest: {TOOLCHAINS}")
  try:
    data = json.loads(TOOLCHAINS.read_text(encoding="utf-8"))
  except (OSError, json.JSONDecodeError) as exc:
    raise SetupError(f"cannot read {TOOLCHAINS}: {exc}") from exc
  tools = data.get("tools") if isinstance(data, dict) else None
  if not isinstance(tools, dict):
    raise SetupError(f"{TOOLCHAINS}: missing tools object")
  for name in ("lang", "clang"):
    spec = tools.get(name)
    if not isinstance(spec, dict) or not isinstance(spec.get("pinned_version"), str):
      raise SetupError(f"{TOOLCHAINS}: missing pinned version for {name}")
  return tools


def run_version(binary: str, args: list[str], pattern: str, label: str) -> str:
  try:
    proc = subprocess.run([binary, *args], stdout=subprocess.PIPE,
                          stderr=subprocess.STDOUT, text=True, timeout=30,
                          check=False)
  except OSError as exc:
    raise SetupError(f"cannot execute {label} ({binary}): {exc}") from exc
  except subprocess.TimeoutExpired as exc:
    raise SetupError(f"{label} version command timed out") from exc
  if proc.returncode != 0:
    raise SetupError(f"{label} version command exited {proc.returncode}")
  match = re.search(pattern, proc.stdout, re.MULTILINE)
  if match is None:
    raise SetupError(f"cannot parse {label} version from: {proc.stdout[:200]!r}")
  return match.group(1)


def check_prerequisites(lang_bin: str, pinned: dict) -> dict:
  lang = Path(lang_bin)
  if not lang.is_absolute():
    cand = ROOT / lang
    lang = cand if cand.exists() else Path.cwd() / lang
  if not lang.is_file() or not os.access(lang, os.X_OK):
    raise SetupError(f"missing executable Lore compiler: {lang_bin} (run make)")
  lang_version = run_version(str(lang), ["version"], r"^lang\s+(\S+)", "lang")
  if lang_version != pinned["lang"]["pinned_version"]:
    raise SetupError(
        f"lang version {lang_version} does not match pinned "
        f"{pinned['lang']['pinned_version']}; update the pin and baselines "
        f"explicitly")
  pinned_clang = pinned["clang"]["pinned_version"]
  clang_env = os.environ.get("CLANG", "")
  candidates: list[str] = []
  if clang_env:
    candidates.append(clang_env)
  else:
    seen: set[str] = set()
    for entry in os.environ.get("PATH", "").split(os.pathsep):
      if not entry or entry in seen:
        continue
      seen.add(entry)
      cand = Path(entry) / "clang"
      if cand.is_file() and os.access(cand, os.X_OK):
        candidates.append(str(cand))
  if not candidates:
    raise SetupError("missing required tool: clang (required for LLVM matrix)")
  versions: list[tuple[str, str]] = []
  selected: tuple[str, str] | None = None
  for cand in candidates:
    try:
      ver = run_version(cand, ["--version"], r"clang version\s+(\S+)",
                        "clang")
    except SetupError:
      continue
    versions.append((cand, ver))
    if ver == pinned_clang:
      selected = (cand, ver)
      break
  if selected is None:
    found = ", ".join(f"{path}={ver}" for path, ver in versions) or "none"
    raise SetupError(
        f"clang version does not match pinned {pinned_clang} "
        f"(checked: {found}); install the pinned tool, set CLANG, or update "
        f"the pin and baselines explicitly")
  clang, clang_version = selected
  qemu = shutil.which("qemu-aarch64-static") or shutil.which("qemu-aarch64")
  if qemu is None:
    raise SetupError(
        "missing required tool: qemu-aarch64-static or qemu-aarch64 "
        "(required to execute arm64 matrix cases)")
  return {
      "lang_bin": str(lang),
      "lang_version": lang_version,
      "clang_path": clang,
      "clang_version": clang_version,
      "qemu": qemu,
      "machine": platform.machine(),
      "host": hostmeta.host_metadata(),
  }


def matrix_cases() -> list[dict]:
  cases: list[dict] = []
  for backend in BACKENDS:
    variants = list(BASE_VARIANTS)
    if backend == "llvm":
      variants.extend(LLVM_EXTRA_VARIANTS)
    for name, flags, profile in variants:
      cases.append({
          "id": f"{backend}/{name}",
          "backend": backend,
          "variant": name,
          "profile": profile,
          "flags": list(flags),
      })
  return cases


def parse_elf_metrics(data: bytes, path: str) -> dict:
  if len(data) < 64 or data[:4] != b"\x7fELF":
    raise GateFailure(f"{path}: not an ELF image")
  if data[4] != 2 or data[5] != 1:
    raise GateFailure(f"{path}: expected ELF64 little-endian image")
  (e_type, e_machine, _version, _entry, e_phoff, e_shoff, _flags,
   _ehsize, e_phentsize, e_phnum, e_shentsize, e_shnum,
   e_shstrndx) = struct.unpack_from("<HHIQQQIHHHHHH", data, 16)
  if e_phnum and e_phentsize < 56:
    raise GateFailure(f"{path}: invalid program header entry size")
  if e_shnum and e_shentsize < 64:
    raise GateFailure(f"{path}: invalid section header entry size")
  if e_phoff + e_phnum * e_phentsize > len(data):
    raise GateFailure(f"{path}: program header table exceeds file size")
  if e_shoff + e_shnum * e_shentsize > len(data):
    raise GateFailure(f"{path}: section header table exceeds file size")
  load_filesz = 0
  load_memsz = 0
  for idx in range(e_phnum):
    off = e_phoff + idx * e_phentsize
    (p_type, _p_flags, _p_offset, _p_vaddr, _p_paddr, p_filesz, p_memsz,
     _p_align) = struct.unpack_from("<IIQQQQQQ", data, off)
    if p_type == 1:  # PT_LOAD
      load_filesz += p_filesz
      load_memsz += p_memsz

  raw_sections: list[tuple[int, ...]] = []
  for idx in range(e_shnum):
    off = e_shoff + idx * e_shentsize
    raw_sections.append(struct.unpack_from("<IIQQQQIIQQ", data, off))

  def section_bytes(sec: tuple[int, ...]) -> bytes:
    sh_offset, sh_size = sec[4], sec[5]
    if sh_offset + sh_size > len(data):
      raise GateFailure(f"{path}: section exceeds file size")
    return data[sh_offset:sh_offset + sh_size]

  shstr = b""
  if e_shstrndx < len(raw_sections):
    shstr = section_bytes(raw_sections[e_shstrndx])

  def cstring(table: bytes, offset: int) -> str:
    if offset >= len(table):
      return ""
    end = table.find(b"\0", offset)
    if end < 0:
      end = len(table)
    return table[offset:end].decode("utf-8", errors="replace")

  code_bytes = 0
  rodata_bytes = 0
  data_bytes = 0
  bss_bytes = 0
  for sec in raw_sections:
    sh_name, sh_type, sh_flags, _sh_addr, _sh_offset, sh_size = sec[:6]
    name = cstring(shstr, sh_name)
    if sh_type == 8:  # SHT_NOBITS
      if sh_flags & 0x2 and sh_flags & 0x1:
        bss_bytes += sh_size
      continue
    if sh_type != 1:  # SHT_PROGBITS
      continue
    if sh_flags & 0x4:  # SHF_EXECINSTR
      code_bytes += sh_size
    elif sh_flags & 0x2:  # SHF_ALLOC
      if sh_flags & 0x1:  # SHF_WRITE
        data_bytes += sh_size
      else:
        rodata_bytes += sh_size
  return {
      "image_size_bytes": len(data),
      "load_filesz_bytes": load_filesz,
      "load_memsz_bytes": load_memsz,
      "code_bytes": code_bytes,
      "rodata_bytes": rodata_bytes,
      "data_bytes": data_bytes,
      "bss_bytes": bss_bytes,
      "section_count": e_shnum,
      "elf_type": e_type,
      "elf_machine": e_machine,
  }


def build_case(case: dict, fixture: Path, workdir: Path, prereq: dict,
               timeout: float,
               expected_stdout: bytes = DEFAULT_EXPECTED_STDOUT) -> dict:
  out_dir = workdir / case["backend"] / case["variant"]
  out_dir.mkdir(parents=True, exist_ok=True)
  out = out_dir / "app"
  if out.exists():
    out.unlink()
  cmd = [prereq["lang_bin"], "build", f"--backend={case['backend']}",
         *case["flags"], str(fixture), "-o", str(out)]
  env = dict(os.environ)
  env.update({
      "LC_ALL": "C", "LANG": "C", "TZ": "UTC",
      "SOURCE_DATE_EPOCH": "0", "ZERO_AR_DATE": "1",
      "CLANG": prereq["clang_path"],
  })
  start = time.perf_counter_ns()
  try:
    proc = subprocess.run(cmd, cwd=str(ROOT), env=env, stdout=subprocess.PIPE,
                          stderr=subprocess.PIPE, text=True,
                          timeout=timeout, check=False)
  except OSError as exc:
    raise SetupError(f"cannot run compiler for {case['id']}: {exc}") from exc
  except subprocess.TimeoutExpired as exc:
    raise GateFailure(f"{case['id']}: build timed out after {timeout}s") from exc
  wall_ms = round((time.perf_counter_ns() - start) / 1e6, 3)
  if proc.returncode != 0:
    raise GateFailure(
        f"{case['id']}: build exited {proc.returncode}\n"
        f"stdout: {proc.stdout[-1000:]}\nstderr: {proc.stderr[-2000:]}")
  if not out.is_file() or not os.access(out, os.X_OK):
    raise GateFailure(f"{case['id']}: build did not produce executable {out}")
  data = out.read_bytes()
  metrics = parse_elf_metrics(data, str(out))
  run_cmd = [str(out)]
  if case["backend"] == "arm64":
    run_cmd = [prereq["qemu"], str(out)]
  try:
    run = subprocess.run(run_cmd, cwd=str(ROOT), env=env,
                         stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                         timeout=timeout, check=False)
  except OSError as exc:
    raise SetupError(f"cannot execute {case['id']}: {exc}") from exc
  except subprocess.TimeoutExpired as exc:
    raise GateFailure(f"{case['id']}: execution timed out") from exc
  if run.returncode != EXPECTED_EXIT:
    raise GateFailure(
        f"{case['id']}: exit {run.returncode} != {EXPECTED_EXIT}\n"
        f"stderr: {run.stderr.decode('utf-8', 'replace')[-1000:]}")
  if run.stdout != expected_stdout:
    raise GateFailure(
        f"{case['id']}: stdout mismatch; got sha "
        f"{sha256_bytes(run.stdout)} expected {sha256_bytes(expected_stdout)}")
  return {
      "id": case["id"],
      "backend": case["backend"],
      "variant": case["variant"],
      "profile": case["profile"],
      "flags": case["flags"],
      "command": ["<lang>", "build", f"--backend={case['backend']}",
                  *case["flags"], "<fixture>", "-o", "<out>"],
      "metrics": metrics,
      "binary_sha256": sha256_bytes(data),
      "expected_stdout_sha256": sha256_bytes(expected_stdout),
      "expected_exit": EXPECTED_EXIT,
      "output_matches": True,
      "build_wall_ms": wall_ms,
      "timing_gating": False,
  }


def baseline_document(cases: list[dict], fixture: Path, prereq: dict,
                      expected_stdout: bytes = DEFAULT_EXPECTED_STDOUT) -> dict:
  return {
      "schema_version": SCHEMA_VERSION,
      "kind": BASELINE_KIND,
      "update_command": UPDATE_COMMAND,
      "fixture": fixture.relative_to(ROOT).as_posix()
      if fixture.is_relative_to(ROOT) else str(fixture),
      "fixture_sha256": sha256_bytes(fixture.read_bytes()),
      "toolchains": {
          "lang_version": prereq["lang_version"],
          "clang_version": prereq["clang_version"],
      },
      "expected_stdout_sha256": sha256_bytes(expected_stdout),
      "expected_exit": EXPECTED_EXIT,
      "cases": {
          c["id"]: {
              "backend": c["backend"],
              "variant": c["variant"],
              "profile": c["profile"],
              "flags": c["flags"],
              "metrics": {m: c["metrics"][m] for m in METRICS},
              "expected_stdout_sha256": c["expected_stdout_sha256"],
              "expected_exit": c["expected_exit"],
          } for c in cases
      },
  }


def write_json(path: Path, data: dict) -> None:
  path.parent.mkdir(parents=True, exist_ok=True)
  path.write_text(json.dumps(data, indent=2, sort_keys=True) + "\n",
                  encoding="utf-8")


def compare_to_baseline(results: list[dict], baseline: dict, fixture: Path,
                        prereq: dict, fixture_path: Path,
                        expected_stdout: bytes = DEFAULT_EXPECTED_STDOUT) -> dict:
  if baseline.get("schema_version") != SCHEMA_VERSION:
    raise SetupError("baseline schema_version must be 1")
  if baseline.get("kind") != BASELINE_KIND:
    raise SetupError(f"baseline kind must be '{BASELINE_KIND}'")
  fixture_sha = sha256_bytes(fixture.read_bytes())
  if baseline.get("fixture_sha256") != fixture_sha:
    raise SetupError(
        f"fixture changed since baseline (sha {fixture_sha}); rerun "
        f"`{UPDATE_COMMAND}` explicitly")
  base_tools = baseline.get("toolchains", {})
  for key, value in (("lang_version", prereq["lang_version"]),
                     ("clang_version", prereq["clang_version"])):
    if base_tools.get(key) != value:
      raise SetupError(
          f"baseline toolchain mismatch for {key}: baseline "
          f"{base_tools.get(key)!r}, installed {value!r}; rerun "
          f"`{UPDATE_COMMAND}` on the pinned toolchain")
  base_cases = baseline.get("cases")
  if not isinstance(base_cases, dict):
    raise SetupError("baseline missing cases object")
  failures: list[str] = []
  rows: list[dict] = []
  for result in results:
    case_id = result["id"]
    entry = base_cases.get(case_id)
    if not isinstance(entry, dict) or not isinstance(entry.get("metrics"), dict):
      failures.append(f"{case_id}: missing baseline entry; run `{UPDATE_COMMAND}`")
      rows.append({"id": case_id, "ok": False, "error": "missing baseline"})
      continue
    if entry.get("expected_stdout_sha256") != sha256_bytes(expected_stdout):
      failures.append(f"{case_id}: baseline expected stdout is not fixture output")
    if entry.get("expected_exit") != EXPECTED_EXIT:
      failures.append(f"{case_id}: baseline expected exit is not {EXPECTED_EXIT}")
    comparisons: dict[str, dict] = {}
    case_ok = True
    for metric in METRICS:
      limit = entry["metrics"].get(metric)
      actual = result["metrics"][metric]
      if not isinstance(limit, int) or isinstance(limit, bool):
        failures.append(f"{case_id}: baseline metric '{metric}' invalid")
        case_ok = False
        continue
      delta = actual - limit
      ok = actual <= limit
      comparisons[metric] = {"baseline": limit, "actual": actual,
                             "delta": delta, "ok": ok}
      if not ok:
        failures.append(
            f"{case_id}: {metric} regressed {limit} -> {actual} (+{delta})")
        case_ok = False
    rows.append({"id": case_id, "ok": case_ok, "metrics": comparisons})
  return {"ok": not failures, "rows": rows, "failures": failures}


def run_gate(args: argparse.Namespace) -> tuple[int, dict]:
  pinned = load_pinned_toolchains()
  fixture = Path(args.fixture) if args.fixture else DEFAULT_FIXTURE
  if not fixture.is_absolute():
    fixture = Path.cwd() / fixture
  if not fixture.is_file():
    raise SetupError(f"missing perf-gate fixture: {fixture}")
  baseline_path = Path(args.baseline) if args.baseline else DEFAULT_BASELINE
  if not baseline_path.is_absolute():
    baseline_path = Path.cwd() / baseline_path
  prereq = check_prerequisites(args.lang_bin, pinned)
  expected_stdout = DEFAULT_EXPECTED_STDOUT
  if args.expected_stdout_file:
    expected_path = Path(args.expected_stdout_file)
    if not expected_path.is_absolute():
      expected_path = Path.cwd() / expected_path
    if not expected_path.is_file():
      raise SetupError(f"missing expected stdout file: {expected_path}")
    expected_stdout = expected_path.read_bytes()
  cases = matrix_cases()
  workdir = Path(args.workdir) if args.workdir else Path("/tmp/lore-perf-gate")
  if not workdir.is_absolute():
    workdir = Path.cwd() / workdir
  if workdir.exists():
    shutil.rmtree(workdir)
  workdir.mkdir(parents=True)

  if args.update_baselines and not args.check:
    # Explicit update mode still builds+runs the whole matrix and refuses to
    # write a baseline if any case fails correctness.
    results = [build_case(c, fixture, workdir, prereq, args.timeout,
                          expected_stdout)
               for c in cases]
    baseline = baseline_document(results, fixture, prereq, expected_stdout)
    write_json(baseline_path, baseline)
    receipt = {
        "schema_version": SCHEMA_VERSION,
        "kind": KIND,
        "mode": "update-baselines",
        "ok": True,
        "baseline": str(baseline_path),
        "fixture_sha256": baseline["fixture_sha256"],
        "toolchains": baseline["toolchains"],
        "host": prereq.get("host"),
        "cases": results,
        "comparison": {"ok": True, "rows": [], "failures": []},
        "timing_gating": False,
    }
    return 0, receipt

  if not baseline_path.is_file():
    raise SetupError(
        f"baseline file not found: {baseline_path}; create it with "
        f"`{UPDATE_COMMAND}`")
  try:
    baseline = json.loads(baseline_path.read_text(encoding="utf-8"))
  except (OSError, json.JSONDecodeError) as exc:
    raise SetupError(f"cannot read baseline {baseline_path}: {exc}") from exc

  results: list[dict] = []
  failures: list[str] = []
  for case in cases:
    try:
      results.append(build_case(case, fixture, workdir, prereq, args.timeout,
                                expected_stdout))
    except GateFailure as exc:
      failures.append(f"{case['id']}: {exc}")
      results.append({
          "id": case["id"], "backend": case["backend"],
          "variant": case["variant"], "profile": case["profile"],
          "flags": case["flags"], "ok": False, "error": str(exc),
      })
  comparison = compare_to_baseline(results, baseline, fixture, prereq,
                                   fixture_path=fixture,
                                   expected_stdout=expected_stdout)
  all_failures = failures + comparison["failures"]
  ok = not all_failures
  receipt = {
      "schema_version": SCHEMA_VERSION,
      "kind": KIND,
      "mode": "check",
      "ok": ok,
      "baseline": str(baseline_path),
      "fixture_sha256": sha256_bytes(fixture.read_bytes()),
      "toolchains": {
          "lang_version": prereq["lang_version"],
          "clang_version": prereq["clang_version"],
      },
      "host": prereq.get("host"),
      "cases": results,
      "comparison": {
          "ok": comparison["ok"] and not failures,
          "rows": comparison["rows"],
          "failures": all_failures,
      },
      "timing_gating": False,
  }
  return (0 if ok else 1), receipt


def print_text(receipt: dict) -> None:
  mode = receipt["mode"]
  print(f"perf-gate: {mode} fixture={receipt['fixture_sha256'][:16]} "
        f"lang={receipt['toolchains']['lang_version']} "
        f"clang={receipt['toolchains']['clang_version']}")
  if mode == "update-baselines":
    for case in receipt["cases"]:
      m = case["metrics"]
      print(f"  {case['id']:24s} image={m['image_size_bytes']} "
            f"code={m['code_bytes']} rodata={m['rodata_bytes']} "
            f"data={m['data_bytes']} bss={m['bss_bytes']}")
    print(f"perf-gate: wrote baseline {receipt['baseline']}")
    return
  rows = {r["id"]: r for r in receipt["comparison"]["rows"]}
  for case in receipt["cases"]:
    row = rows.get(case["id"], {})
    if not case.get("ok", True):
      print(f"  FAIL {case['id']}: {case.get('error', 'build/run failure')}")
      continue
    if not row.get("ok"):
      print(f"  FAIL {case['id']}: {row.get('error', 'metric regression')}")
      continue
    m = case["metrics"]
    print(f"  PASS {case['id']:24s} image={m['image_size_bytes']} "
          f"code={m['code_bytes']} rodata={m['rodata_bytes']}")
  for failure in receipt["comparison"]["failures"]:
    if not failure.startswith(tuple(c["id"] + ":" for c in receipt["cases"])):
      print(f"perf-gate: {failure}", file=sys.stderr)
    else:
      print(f"perf-gate: {failure}", file=sys.stderr)
  print(f"perf-gate: {'PASS' if receipt['ok'] else 'FAIL'} "
        f"({len(receipt['cases'])} cases)")


def build_parser() -> argparse.ArgumentParser:
  ap = argparse.ArgumentParser(
      description="Deterministic no-regression performance gate.",
      formatter_class=argparse.RawDescriptionHelpFormatter,
      epilog=__doc__)
  ap.add_argument("--lang-bin", default="build/lang")
  ap.add_argument("--fixture", default="")
  ap.add_argument("--expected-stdout-file", default="",
                  help="file containing exact expected stdout (default: built-in fixture output)")
  ap.add_argument("--baseline", default="")
  ap.add_argument("--workdir", default="")
  ap.add_argument("--json", default="",
                  help="write receipt JSON to this path")
  ap.add_argument("--timeout", type=float, default=60.0)
  ap.add_argument("--update-baselines", action="store_true",
                  help=f"explicitly rewrite stored baselines ({UPDATE_COMMAND})")
  ap.add_argument("--check", action="store_true",
                  help="run check mode even if --update-baselines is passed")
  return ap


def main(argv: list[str]) -> int:
  args = build_parser().parse_args(argv)
  if args.timeout <= 0:
    print("perf-gate: error: --timeout must be positive", file=sys.stderr)
    return 2
  if args.update_baselines and args.check:
    print("perf-gate: error: --update-baselines and --check are mutually exclusive",
          file=sys.stderr)
    return 2
  try:
    rc, receipt = run_gate(args)
  except SetupError as exc:
    print(f"perf-gate: error: {exc}", file=sys.stderr)
    return 2
  if args.json:
    out = Path(args.json)
    if not out.is_absolute():
      out = Path.cwd() / out
    write_json(out, receipt)
  print_text(receipt)
  return rc


if __name__ == "__main__":
  raise SystemExit(main(sys.argv[1:]))
