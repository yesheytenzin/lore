#!/usr/bin/env python3
"""Compile-scale gate harness for the Lang scaffold.

Generates a deterministic synthetic corpus with ``benchmarks/scale/gen.py``
and times three incremental-check scenarios against a fresh store:

  * ``cold_check_ms``      fresh corpus + empty store
  * ``warm_check_ms``      same store, no source changes (no-op)
  * ``leaf_edit_check_ms`` same store, one numeric literal changed in a body
                           inside the leaf package (``pkg_0000``)

The receipt is schema version 1 (``kind == "scale-gate"``), written to the
path given by ``--json``.  Exit codes: 0 pass, 1 gate/assertion failure,
2 usage or setup error.

Quick mode (the default) is a CI smoke gate: it checks correctness and
incremental sanity assertions but does not enforce absolute millisecond
budgets.  ``--gate`` (alias ``--budgets-gate``) enforces the relevant
``[compile.targets]`` entries from ``spec/budgets.toml`` only when the corpus
matches a budgeted scale (1M LOC body-edit budget; 100M LOC cold/no-op/body
budgets).  Other corpus sizes are measured and reported without absolute
time gates.

The synthetic generator currently emits C-style ``for (u64 i = 0; ...)``
loops, a two-digit entry file name, and per-package manifests without a
workspace manifest.  Those are incompatible with the scaffold parser/driver
in this tree, so after generation the harness applies a small, deterministic
compatibility normalization (documented in README.md/docs/scale.md) before
checking.  The normalization is idempotent and becomes a no-op if gen.py or
the driver is later aligned.
"""
from __future__ import annotations

import argparse
import importlib.util
import json
import math
import os
import platform
import re
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

try:
  import tomllib
except ModuleNotFoundError:  # pragma: no cover - Python < 3.11
  tomllib = None  # type: ignore[assignment]

SCHEMA_VERSION = 1
KIND = "scale-gate"

DEFAULT_QUICK_LOC = 20_000
DEFAULT_QUICK_PACKAGES = 4
DEFAULT_STANDARD_LOC = 1_000_000
DEFAULT_STANDARD_PACKAGES = 20
DEFAULT_FULL_LOC = 100_000_000
DEFAULT_FULL_PACKAGES = 4000
LARGE_LOC_LIMIT = 5_000_000

SCALE_1M = 1_000_000
SCALE_100M = 100_000_000


class SetupError(Exception):
  """Usage/setup/tooling error reported with exit code 2."""


def _is_number(value: object) -> bool:
  return (isinstance(value, (int, float)) and not isinstance(value, bool)
          and math.isfinite(float(value)))


def lang_root() -> Path:
  """Return the ``lang/`` scaffold root (two levels above this file)."""
  return Path(__file__).resolve().parents[2]


def host_info() -> dict:
  """Host description; matches bbench.py's host_info shape when available."""
  harness = Path(__file__).resolve().parent.parent / "harness" / "bbench.py"
  if harness.is_file():
    try:
      spec = importlib.util.spec_from_file_location("_lang_bbench", harness)
      if spec is not None and spec.loader is not None:
        mod = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(mod)
        info = mod.host_info()
        if isinstance(info, dict):
          return info
    except Exception:
      pass
  return {
      "platform": platform.platform(),
      "machine": platform.machine(),
      "processor": platform.processor() or "unknown",
      "cpu_count": os.cpu_count() or 0,
  }


def load_compile_targets(path: str | Path) -> dict:
  if tomllib is None:
    raise SetupError("Python 3.11+ (tomllib) is required to read budgets")
  p = Path(path)
  try:
    with p.open("rb") as fh:
      data = tomllib.load(fh)
  except OSError as exc:
    raise SetupError(f"cannot read budgets file {p}: {exc}") from exc
  except Exception as exc:
    raise SetupError(f"invalid TOML in budgets file {p}: {exc}") from exc
  compile_table = data.get("compile")
  targets = compile_table.get("targets") if isinstance(compile_table, dict) else None
  if not isinstance(targets, dict):
    raise SetupError(f"{p}: missing [compile.targets] table")
  out: dict[str, float] = {}
  for key, value in targets.items():
    if not _is_number(value) or float(value) < 0:
      raise SetupError(f"{p}: compile.targets.{key} must be a non-negative number")
    out[str(key)] = float(value)
  return out


def budget_scale_for_loc(loc: int) -> str | None:
  """Return the budgeted scale name when loc matches a target scale."""
  if abs(loc - SCALE_1M) <= SCALE_1M * 0.01:
    return "1m"
  if abs(loc - SCALE_100M) <= SCALE_100M * 0.01:
    return "100m"
  return None


def compare_budget(measured: float, limit: float, comparator: str = "<=") -> bool:
  """Pure budget comparison used by the scale gate and its unit tests."""
  if not _is_number(measured) or not _is_number(limit):
    raise ValueError("compare_budget requires finite numeric values")
  if comparator == "<=":
    return float(measured) <= float(limit)
  if comparator == "<":
    return float(measured) < float(limit)
  if comparator == ">=":
    return float(measured) >= float(limit)
  if comparator == ">":
    return float(measured) > float(limit)
  raise ValueError(f"unsupported comparator: {comparator!r}")


def evaluate_budgets(loc: int, scenarios: dict, targets: dict) -> list[dict]:
  """Return applicable budget checks for ``loc`` as a deterministic list.

  Only scenarios whose corpus matches a budgeted scale are compared; there
  are no absolute millisecond checks for quick/small corpora.
  """
  scale = budget_scale_for_loc(loc)
  checks: list[dict] = []

  def add(scenario: str, budget_key: str, limit_ms: float) -> None:
    if budget_key not in targets:
      raise SetupError(
          f"budgets file is missing compile.targets.{budget_key} for {scale} scale")
    if scenario not in scenarios or not _is_number(scenarios[scenario]):
      raise SetupError(f"missing measured scenario {scenario}")
    measured_ms = float(scenarios[scenario])
    limit_ms = float(limit_ms)
    ok = compare_budget(measured_ms, limit_ms)
    checks.append({
        "scenario": scenario,
        "budget_key": budget_key,
        "measured_ms": round(measured_ms, 3),
        "limit_ms": round(limit_ms, 3),
        "ok": ok,
    })

  if scale == "1m":
    if "incremental_check_1m_loc_ms" not in targets:
      raise SetupError(
          "budgets file is missing compile.targets.incremental_check_1m_loc_ms")
    add("leaf_edit_check_ms", "incremental_check_1m_loc_ms",
        float(targets["incremental_check_1m_loc_ms"]))
  elif scale == "100m":
    if "cold_check_100m_loc_s" not in targets:
      raise SetupError(
          "budgets file is missing compile.targets.cold_check_100m_loc_s")
    add("cold_check_ms", "cold_check_100m_loc_s",
        float(targets["cold_check_100m_loc_s"]) * 1000.0)
    if "noop_check_ms" in targets:
      add("warm_check_ms", "noop_check_ms", float(targets["noop_check_ms"]))
    else:
      raise SetupError("budgets file is missing compile.targets.noop_check_ms")
    if "incremental_check_100m_loc_ms" in targets:
      add("leaf_edit_check_ms", "incremental_check_100m_loc_ms",
          float(targets["incremental_check_100m_loc_ms"]))
    else:
      raise SetupError(
          "budgets file is missing compile.targets.incremental_check_100m_loc_ms")
  return checks


def _resolve_executable(arg: str) -> str:
  candidate = Path(arg)
  if not candidate.is_absolute():
    if not candidate.exists():
      alt = lang_root() / candidate
      if alt.exists():
        candidate = alt
  if not candidate.is_file():
    raise SetupError(
        f"compiler binary not found: {arg} (build it first with 'make' in lang/)")
  if not os.access(candidate, os.X_OK):
    raise SetupError(f"compiler binary is not executable: {candidate}")
  return str(candidate.resolve())


def _resolve_budgets_path(arg: str) -> tuple[Path, str]:
  if arg:
    candidate = Path(arg)
    if not candidate.is_absolute() and not candidate.exists():
      alt = lang_root() / candidate
      if alt.exists():
        candidate = alt
    if not candidate.is_file():
      raise SetupError(f"budgets file not found: {arg}")
    display = arg if not os.path.isabs(arg) else str(candidate)
    return candidate.resolve(), display
  default = lang_root() / "spec" / "budgets.toml"
  if not default.is_file():
    raise SetupError(f"budgets file not found: {default}")
  return default.resolve(), "spec/budgets.toml"


def run_timed(cmd: list[str], env: dict | None = None,
              timeout: float = 0.0) -> dict:
  """Run ``cmd`` with temp-file stdout/stderr and wall/CPU/RSS accounting."""
  with tempfile.TemporaryFile() as out_fh, tempfile.TemporaryFile() as err_fh:
    t0 = time.monotonic_ns()
    p = subprocess.Popen(cmd, stdout=out_fh, stderr=err_fh, env=env)
    timed_out = False
    ru = None
    if timeout and timeout > 0:
      deadline = time.monotonic() + timeout
      while True:
        pid, status, rusage = os.wait4(p.pid, os.WNOHANG)
        if pid == p.pid:
          ru = rusage
          break
        if time.monotonic() > deadline:
          try:
            p.kill()
          except ProcessLookupError:
            pass
          try:
            os.wait4(p.pid, 0)
          except ChildProcessError:
            pass
          p.returncode = -9
          timed_out = True
          break
        time.sleep(0.0005)
      wall_ns = time.monotonic_ns() - t0
      if timed_out:
        status = 9
        code = -9
      else:
        code = os.waitstatus_to_exitcode(status)
        p.returncode = code
    else:
      _pid, status, ru = os.wait4(p.pid, 0)
      wall_ns = time.monotonic_ns() - t0
      code = os.waitstatus_to_exitcode(status)
      p.returncode = code
    out_fh.seek(0)
    err_fh.seek(0)
    stdout = out_fh.read().decode("utf-8", errors="replace")
    stderr = err_fh.read().decode("utf-8", errors="replace")
  return {
      "wall_ms": wall_ns / 1e6,
      "exit": code,
      "timed_out": timed_out,
      "stdout": stdout,
      "stderr": stderr,
      "cpu_user_ms": round(ru.ru_utime * 1000.0, 3) if ru is not None else 0.0,
      "cpu_sys_ms": round(ru.ru_stime * 1000.0, 3) if ru is not None else 0.0,
      "maxrss_kb": int(ru.ru_maxrss) if ru is not None else 0,
  }


def _run_gen(gen_py: Path, out_dir: Path, loc: int, packages: int,
             topology: str, profile: str, seed: int) -> None:
  if not gen_py.is_file():
    raise SetupError(f"corpus generator not found: {gen_py}")
  cmd = [
      sys.executable, str(gen_py),
      "--loc", str(loc),
      "--packages", str(packages),
      "--topology", topology,
      "--profile", profile,
      "--seed", str(seed),
      "--out", str(out_dir),
  ]
  try:
    proc = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                          text=True, timeout=1800)
  except OSError as exc:
    raise SetupError(f"cannot run generator {gen_py}: {exc}") from exc
  except subprocess.TimeoutExpired as exc:
    raise SetupError(f"corpus generator timed out after {exc.timeout}s") from exc
  if proc.returncode != 0:
    detail = (proc.stderr or proc.stdout or "").strip()
    if len(detail) > 500:
      detail = detail[-500:]
    raise SetupError(
        f"corpus generator failed with exit {proc.returncode}: {detail}")
  if not out_dir.is_dir():
    raise SetupError(f"corpus generator did not create output directory: {out_dir}")
  if not any(out_dir.rglob("*.lore")):
    raise SetupError(f"corpus directory contains no .lore files: {out_dir}")


def normalize_generated_corpus(root: Path) -> None:
  """Deterministically make gen.py output checkable by the current driver.

  This is a no-op on already-compatible corpora.  See module docstring.
  """
  package_dirs = sorted(
      (p for p in root.iterdir() if p.is_dir() and p.name.startswith("pkg_")),
      key=lambda p: p.name)
  if not package_dirs:
    raise SetupError(f"generated corpus has no pkg_* directories: {root}")

  for pkg in package_dirs:
    manifest = pkg / "lang.toml"
    if manifest.is_file():
      text = manifest.read_text(encoding="utf-8")
      old_entry = 'entry = "src/mod_00.lore"'
      new_entry = 'entry = "src/mod_000.lore"'
      if (old_entry in text and not (pkg / "src" / "mod_00.lore").is_file()
          and (pkg / "src" / "mod_000.lore").is_file()):
        manifest.write_text(text.replace(old_entry, new_entry),
                            encoding="utf-8", newline="\n")

  workspace_manifest = root / "lang.toml"
  if not workspace_manifest.is_file():
    lines = ['name = "synthetic_corpus"', 'version = "0.1.0"', "",
             "[dependencies]"]
    for pkg in package_dirs:
      lines.append(f'{pkg.name} = {{ path = "{pkg.name}" }}')
    workspace_manifest.write_text("\n".join(lines) + "\n",
                                  encoding="utf-8", newline="\n")

  old_for = "    for (u64 i = 0; i < 3; i = i + 1) {\n"
  new_for = "    u64 i = 0;\n    while (i < 3) {\n"
  old_tail = "        }\n    }\n    return y;\n"
  new_tail = "        }\n        i = i + 1;\n    }\n    return y;\n"
  for path in sorted(root.rglob("*.lore")):
    text = path.read_text(encoding="utf-8")
    if old_for not in text:
      continue
    text = text.replace(old_for, new_for)
    text = text.replace(old_tail, new_tail)
    path.write_text(text, encoding="utf-8", newline="\n")


def edit_leaf_body(root: Path) -> Path:
  """Deterministically change one numeric constant in a leaf module body."""
  pkg_0000 = root / "pkg_0000"
  candidates: list[Path] = []
  if pkg_0000.is_dir():
    candidates = sorted(pkg_0000.rglob("*.lore"))
  if not candidates:
    candidates = sorted(root.rglob("*.lore"))
  if not candidates:
    raise SetupError(f"no .lore files available for leaf edit under {root}")
  target = candidates[0]
  try:
    lines = target.read_text(encoding="utf-8").splitlines(keepends=True)
  except OSError as exc:
    raise SetupError(f"cannot read leaf module {target}: {exc}") from exc

  num_re = re.compile(r"(?<![A-Za-z0-9_])[0-9]+(?![A-Za-z0-9_])")
  changed = False
  out_lines: list[str] = []
  for line in lines:
    if not changed and not line.lstrip().startswith("//"):
      new_line, n = num_re.subn(
          lambda m: str(int(m.group(0)) + 1), line, count=1)
      if n:
        line = new_line
        changed = True
    out_lines.append(line)
  if not changed:
    raise SetupError(f"could not find a body constant to edit in {target}")
  new_text = "".join(out_lines)
  if new_text == target.read_text(encoding="utf-8"):
    raise SetupError(f"leaf edit did not change content of {target}")
  try:
    target.write_text(new_text, encoding="utf-8", newline="\n")
  except OSError as exc:
    raise SetupError(f"cannot write edited leaf module {target}: {exc}") from exc
  return target


def _run_check(lang_bin: str, corpus: Path, store: Path,
               label: str, timeout: float) -> dict:
  env = os.environ.copy()
  env["LANG_STORE"] = str(store)
  result = run_timed([lang_bin, "check", str(corpus), "--json"],
                     env=env, timeout=timeout)
  if result["timed_out"]:
    raise SetupError(f"{label}: lang check timed out")
  stdout = result["stdout"].strip()
  if not stdout:
    err = result["stderr"].strip()
    if len(err) > 500:
      err = err[-500:]
    raise SetupError(
        f"{label}: lang check produced no JSON (exit {result['exit']}): {err}")
  try:
    doc = json.loads(stdout)
  except json.JSONDecodeError as exc:
    snippet = stdout[:300]
    raise SetupError(
        f"{label}: lang check emitted malformed JSON (exit {result['exit']}): "
        f"{exc}; output starts {snippet!r}") from exc
  if not isinstance(doc, dict):
    raise SetupError(f"{label}: lang check JSON top level is not an object")
  if doc.get("schema_version") != SCHEMA_VERSION:
    raise SetupError(
        f"{label}: lang check JSON schema_version is {doc.get('schema_version')!r}, "
        f"expected {SCHEMA_VERSION}")
  for field in ("files_total", "files_checked", "files_cached"):
    value = doc.get(field)
    if isinstance(value, bool) or not isinstance(value, int) or value < 0:
      raise SetupError(
          f"{label}: lang check JSON field {field} is invalid: {value!r}")
  if not isinstance(doc.get("ok"), bool) or not isinstance(doc.get("diagnostics"), list):
    raise SetupError(f"{label}: lang check JSON is missing ok/diagnostics")
  result["json"] = doc
  return result


def _budget_report(budgets_display: str, targets: dict, loc: int,
                   scenarios: dict, gate_requested: bool) -> tuple[dict, list[str]]:
  scale = budget_scale_for_loc(loc)
  reasons: list[str] = []
  checks: list[dict] = []
  enforced = bool(gate_requested and scale is not None)
  if enforced:
    checks = evaluate_budgets(loc, scenarios, targets)
    for check in checks:
      if not check["ok"]:
        reasons.append(
            f"budget {check['budget_key']}: {check['scenario']} "
            f"{check['measured_ms']:.3f} ms > {check['limit_ms']:.3f} ms")
  report = {
      "file": budgets_display,
      "compile_targets": targets,
      "scale": scale,
      "gate_requested": bool(gate_requested),
      "enforced": enforced,
      "checks": checks,
      "ok": all(c["ok"] for c in checks),
  }
  return report, reasons


def build_parser() -> argparse.ArgumentParser:
  ap = argparse.ArgumentParser(
      description="Lang compile-scale gate harness (gen.py + incremental check).",
      formatter_class=argparse.RawDescriptionHelpFormatter,
      epilog=__doc__)
  mode = ap.add_mutually_exclusive_group()
  mode.add_argument("--quick", action="store_true",
                    help="quick CI mode: 20,000 LOC / 4 packages (default)")
  mode.add_argument("--standard", action="store_true",
                    help="standard mode: 1,000,000 LOC / 20 packages")
  mode.add_argument("--full", action="store_true",
                    help="full mode: 100,000,000 LOC / 4000 packages (explicit only)")
  ap.add_argument("--loc", type=int, default=None,
                  help="target corpus lines (overrides mode default)")
  ap.add_argument("--packages", type=int, default=None,
                  help="package count (overrides mode default)")
  ap.add_argument("--topology", choices=["linear", "wide", "deep", "mix"],
                  default="mix", help="package dependency topology")
  ap.add_argument("--profile", choices=["monomorphic", "generic", "mixed"],
                  default="mixed", help="generated function-shape profile")
  ap.add_argument("--seed", type=int, default=1, help="generator seed")
  ap.add_argument("--workdir", default="build/scale-gate",
                  help="scratch directory (corpus/ and store/ live inside)")
  ap.add_argument("--bin", default="build/lang",
                  help="path to the built lang compiler binary")
  ap.add_argument("--budgets", default="",
                  help="path to spec/budgets.toml (default: scaffold spec)")
  ap.add_argument("--json", default="",
                  help="write deterministic JSON receipt to this path")
  ap.add_argument("--gate", "--budgets-gate", dest="gate", action="store_true",
                  help="enforce [compile.targets] where corpus LOC matches scale")
  ap.add_argument("--allow-large", action="store_true",
                  help=f"allow corpora larger than {LARGE_LOC_LIMIT} LOC")
  ap.add_argument("--timeout", type=float, default=0.0,
                  help="per-check timeout in seconds (0 = no timeout)")
  return ap


def _select_shape(args: argparse.Namespace) -> tuple[str, int, int]:
  if args.full:
    mode = "full"
    base_loc, base_pkgs = DEFAULT_FULL_LOC, DEFAULT_FULL_PACKAGES
  elif args.standard:
    mode = "standard"
    base_loc, base_pkgs = DEFAULT_STANDARD_LOC, DEFAULT_STANDARD_PACKAGES
  elif args.quick:
    mode = "quick"
    base_loc, base_pkgs = DEFAULT_QUICK_LOC, DEFAULT_QUICK_PACKAGES
  elif args.loc is not None:
    mode = "custom"
    base_loc = args.loc
    base_pkgs = max(1, args.loc // 25000)
  else:
    mode = "quick"
    base_loc, base_pkgs = DEFAULT_QUICK_LOC, DEFAULT_QUICK_PACKAGES

  loc = args.loc if args.loc is not None else base_loc
  if loc <= 0:
    raise SetupError("--loc must be positive")
  if args.packages is not None:
    packages = args.packages
  elif mode == "custom":
    packages = base_pkgs
  else:
    packages = base_pkgs
  if packages <= 0:
    raise SetupError("--packages must be positive")
  if loc > LARGE_LOC_LIMIT and not args.allow_large and not args.full:
    raise SetupError(
        f"refusing corpus larger than {LARGE_LOC_LIMIT} LOC ({loc}); "
        "pass --allow-large or --full explicitly")
  return mode, loc, packages


def run(args: argparse.Namespace) -> dict:
  mode, loc, packages = _select_shape(args)
  lang_bin = _resolve_executable(args.bin)
  budgets_path, budgets_display = _resolve_budgets_path(args.budgets)
  targets = load_compile_targets(budgets_path)

  gen_py = lang_root() / "benchmarks" / "scale" / "gen.py"
  if not gen_py.is_file():
    raise SetupError(f"corpus generator not found: {gen_py}")

  workdir = Path(args.workdir).expanduser()
  try:
    workdir.mkdir(parents=True, exist_ok=True)
  except OSError as exc:
    raise SetupError(f"cannot create workdir {workdir}: {exc}") from exc
  if not workdir.is_dir():
    raise SetupError(f"workdir is not a directory: {workdir}")
  corpus = workdir / "corpus"
  store = workdir / "store"
  try:
    if corpus.exists():
      shutil.rmtree(corpus)
    if store.exists():
      shutil.rmtree(store)
  except OSError as exc:
    raise SetupError(f"cannot clean workdir {workdir}: {exc}") from exc

  _run_gen(gen_py, corpus, loc, packages, args.topology, args.profile, args.seed)
  normalize_generated_corpus(corpus)
  if not corpus.is_dir():
    raise SetupError(f"missing corpus directory: {corpus}")

  failures: list[str] = []
  try:
    cold = _run_check(lang_bin, corpus, store, "cold", args.timeout)
    warm = _run_check(lang_bin, corpus, store, "warm", args.timeout)
    edit_path = edit_leaf_body(corpus)
    edit = _run_check(lang_bin, corpus, store, "leaf edit", args.timeout)
  except SetupError:
    raise

  scenarios = {
      "cold_check_ms": round(cold["wall_ms"], 3),
      "warm_check_ms": round(warm["wall_ms"], 3),
      "leaf_edit_check_ms": round(edit["wall_ms"], 3),
  }
  counts = {
      "cold_files_checked": cold["json"]["files_checked"],
      "warm_files_checked": warm["json"]["files_checked"],
      "edit_files_checked": edit["json"]["files_checked"],
  }

  for label, result in (("cold", cold), ("warm", warm), ("leaf edit", edit)):
    doc = result["json"]
    if result["exit"] != 0:
      failures.append(f"{label}: lang check exited {result['exit']} (expected 0)")
    if not doc["ok"]:
      diag_codes = [str(d.get("code", "?")) for d in doc["diagnostics"][:5]
                    if isinstance(d, dict)]
      failures.append(
          f"{label}: lang check reported ok=false"
          + (f" diagnostics={diag_codes}" if diag_codes else ""))
    if result["exit"] != 0 or not doc["ok"]:
      continue
    total = doc["files_total"]
    checked = doc["files_checked"]
    cached = doc["files_cached"]
    if label == "cold":
      if checked <= 0:
        failures.append("cold: files_checked should be positive")
      if checked != total:
        failures.append(
            f"cold: files_checked={checked} != files_total={total}")
      if cached != 0:
        failures.append(f"cold: files_cached={cached} expected 0")
    elif label == "warm":
      if checked != 0:
        failures.append(
            f"warm: files_checked={checked} expected 0 (no-op cache hit)")
      if cached != total:
        failures.append(
            f"warm: files_cached={cached} expected files_total={total}")
    elif label == "leaf edit":
      if checked != 1:
        failures.append(
            f"leaf edit ({edit_path.relative_to(corpus)}): files_checked="
            f"{checked} expected 1 (only the edited leaf module should be "
            "rechecked)")
      if cached != total - 1:
        failures.append(
            f"leaf edit: files_cached={cached} expected {total - 1}")

  if not failures and scenarios["warm_check_ms"] >= scenarios["cold_check_ms"]:
    failures.append(
        f"sanity: warm_check_ms {scenarios['warm_check_ms']:.3f} >= "
        f"cold_check_ms {scenarios['cold_check_ms']:.3f} (warm run should be "
        "faster than cold check)")

  budget_report, budget_failures = _budget_report(
      budgets_display, targets, loc, scenarios, args.gate)
  failures.extend(budget_failures)

  receipt = {
      "schema_version": SCHEMA_VERSION,
      "kind": KIND,
      "loc": loc,
      "packages": packages,
      "topology": args.topology,
      "profile": args.profile,
      "host": host_info(),
      "scenarios": scenarios,
      "counts": counts,
      "budgets": budget_report,
      "ok": len(failures) == 0,
  }

  if args.json:
    receipt_path = Path(args.json).expanduser()
    try:
      receipt_path.parent.mkdir(parents=True, exist_ok=True)
      with receipt_path.open("w", encoding="utf-8") as fh:
        json.dump(receipt, fh, indent=2, sort_keys=True)
        fh.write("\n")
    except OSError as exc:
      raise SetupError(f"cannot write receipt {receipt_path}: {exc}") from exc

  status = "PASS" if receipt["ok"] else "FAIL"
  host = receipt["host"]
  print(f"scale-gate: {status}")
  print(f"  mode/corpus: loc={loc} packages={packages} "
        f"topology={args.topology} profile={args.profile}")
  print(f"  host: cpu_count={host.get('cpu_count')} "
        f"machine={host.get('machine')} platform={host.get('platform')}")
  print(f"  cold check:   {scenarios['cold_check_ms']:.3f} ms "
        f"(files_checked={counts['cold_files_checked']})")
  print(f"  warm no-op:   {scenarios['warm_check_ms']:.3f} ms "
        f"(files_checked={counts['warm_files_checked']})")
  print(f"  leaf edit:    {scenarios['leaf_edit_check_ms']:.3f} ms "
        f"(files_checked={counts['edit_files_checked']})")
  if budget_report["enforced"]:
    for check in budget_report["checks"]:
      verdict = "ok" if check["ok"] else "FAIL"
      print(f"  budget {check['budget_key']}: {check['scenario']} "
            f"{check['measured_ms']:.3f} ms <= {check['limit_ms']:.3f} ms "
            f"[{verdict}]")
  elif args.gate and budget_report["scale"] is None:
    print("  budgets: --gate set, but corpus LOC matches no budgeted scale; "
          "measurements reported only")
  else:
    scale_note = (f" (applicable scale: {budget_report['scale']})"
                  if budget_report["scale"] else "")
    print(f"  budgets: not enforced without --gate{scale_note}")
  for reason in failures:
    print(f"  FAIL: {reason}")
  if args.json:
    print(f"  receipt: {Path(args.json)}")
  return receipt


def main(argv: list[str] | None = None) -> int:
  parser = build_parser()
  try:
    args = parser.parse_args(argv)
  except SystemExit as exc:
    return int(exc.code) if isinstance(exc.code, int) else 2
  if tomllib is None:
    print("scale_gate: error: Python 3.11+ (tomllib) is required",
          file=sys.stderr)
    return 2
  try:
    receipt = run(args)
  except SetupError as exc:
    print(f"scale_gate: error: {exc}", file=sys.stderr)
    return 2
  except Exception as exc:  # never crash with a traceback on bad input
    print(f"scale_gate: error: {type(exc).__name__}: {exc}", file=sys.stderr)
    return 2
  return 0 if receipt["ok"] else 1


if __name__ == "__main__":
  raise SystemExit(main(sys.argv[1:]))
