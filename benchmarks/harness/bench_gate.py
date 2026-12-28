#!/usr/bin/env python3
"""bench_gate.py: evaluate bbench JSON receipts against spec/budgets.toml.

Inputs are `kind == "time"` receipts written by `bbench.py`.  Receipts can be
supplied either as directories of files (matched by benchmark name), as single
JSON files, or through a `--pairs` manifest:

    python3 benchmarks/harness/bench_gate.py \
        --budgets spec/budgets.toml \
        --lang-receipts benchmarks/results/2026-01-01/lang \
        --rival-receipts benchmarks/results/2026-01-01/rust \
        --rival-name rust [--waivers waivers.json] [--json|--table]

Discovery rules (flat directories, non-recursive):
  Lang:  <name>.json or <name>-lang.json
  Rival: <name>.json or <name>-<rival-name>.json
A single file is named the same way; a directory must not contain duplicate
benchmark names.  Lang and rival name sets must match exactly.

Exit codes: 0 = suite PASS, 1 = gate FAIL, 2 = usage/input/schema error.
"""
from __future__ import annotations

import argparse
import json
import math
import os
import statistics
import sys

try:
  import tomllib
except ModuleNotFoundError:  # pragma: no cover - Python < 3.11 fallback
  tomllib = None  # type: ignore[assignment]

SCHEMA_VERSION = 1
TIE_EPS = 1e-9

REQUIRED_RUNTIME_KEYS = (
    "min_ratio_every_benchmark",
    "min_geomean_ratio",
    "max_loss_fraction",
)


class GateError(Exception):
  """Bad input/usage; reported to stderr and exits with status 2."""


def _is_number(value: object) -> bool:
  return (isinstance(value, (int, float)) and not isinstance(value, bool)
          and math.isfinite(float(value)))


def load_budgets(path: str) -> dict:
  try:
    with open(path, "rb") as fh:
      data = tomllib.load(fh)
  except OSError as exc:
    raise GateError(f"cannot read budgets file {path}: {exc}") from exc
  except Exception as exc:  # tomllib.TOMLDecodeError
    raise GateError(f"invalid TOML in budgets file {path}: {exc}") from exc
  runtime = data.get("runtime", {}).get("targets")
  if not isinstance(runtime, dict):
    raise GateError(f"{path}: missing [runtime.targets] table")
  for key in REQUIRED_RUNTIME_KEYS:
    if key not in runtime:
      raise GateError(f"{path}: missing runtime.targets.{key}")
    if not _is_number(runtime[key]):
      raise GateError(f"{path}: runtime.targets.{key} must be a finite number")
  if float(runtime["min_ratio_every_benchmark"]) <= 0:
    raise GateError(f"{path}: runtime.targets.min_ratio_every_benchmark must be > 0")
  if float(runtime["min_geomean_ratio"]) <= 0:
    raise GateError(f"{path}: runtime.targets.min_geomean_ratio must be > 0")
  if not (0.0 <= float(runtime["max_loss_fraction"]) <= 1.0):
    raise GateError(f"{path}: runtime.targets.max_loss_fraction must be in [0, 1]")
  memory = data.get("memory", {}).get("targets")
  if memory is not None:
    if not isinstance(memory, dict):
      raise GateError(f"{path}: [memory.targets] must be a table")
    for key in ("max_rss_geomean_ratio_vs_rust",
                "max_rss_any_benchmark_ratio"):
      if key in memory and (not _is_number(memory[key])
                            or float(memory[key]) <= 0):
        raise GateError(f"{path}: memory.targets.{key} must be a positive number")
  return {
      "path": path,
      "runtime": {k: float(runtime[k]) for k in REQUIRED_RUNTIME_KEYS},
      "memory": ({k: float(v) for k, v in memory.items() if _is_number(v)}
                 if isinstance(memory, dict) else None),
      "memory_present": memory is not None,
  }


def ratio(rival_median: float, lang_median: float) -> float:
  """Runtime ratio: rival_median / lang_median (>1 means Lang is faster)."""
  if not _is_number(rival_median) or not _is_number(lang_median):
    raise GateError("ratio() requires finite numeric medians")
  if float(rival_median) <= 0 or float(lang_median) <= 0:
    raise GateError("ratio() requires positive medians")
  return float(rival_median) / float(lang_median)


def rss_ratio(lang_rss: float, rival_rss: float) -> float:
  """Memory ratio: lang_rss / rival_rss (<1 means Lang uses less memory)."""
  if not _is_number(lang_rss) or not _is_number(rival_rss):
    raise GateError("rss_ratio() requires finite numeric medians")
  if float(lang_rss) <= 0 or float(rival_rss) <= 0:
    raise GateError("rss_ratio() requires positive medians")
  return float(lang_rss) / float(rival_rss)


def classify_verdict(r: float) -> str:
  if r > 1.0 + TIE_EPS:
    return "win"
  if r < 1.0 - TIE_EPS:
    return "loss"
  return "tie"


def geomean(values: list[float]) -> float:
  if not values:
    raise GateError("geomean() requires at least one value")
  for value in values:
    if not _is_number(value) or float(value) <= 0:
      raise GateError("geomean() requires positive finite values")
  return math.exp(math.fsum(math.log(float(v)) for v in values) / len(values))


def load_receipt(path: str, bench: str, role: str) -> dict:
  try:
    with open(path, encoding="utf-8") as fh:
      rec = json.load(fh)
  except OSError as exc:
    raise GateError(f"{role} receipt for {bench}: cannot read {path}: {exc}") from exc
  except json.JSONDecodeError as exc:
    raise GateError(f"{role} receipt for {bench}: invalid JSON in {path}: {exc}") from exc
  if not isinstance(rec, dict):
    raise GateError(f"{role} receipt for {bench}: top level must be an object ({path})")
  schema = rec.get("schema_version")
  if isinstance(schema, bool) or schema != SCHEMA_VERSION:
    raise GateError(
        f"{role} receipt for {bench}: schema_version must be {SCHEMA_VERSION}, "
        f"got {schema!r} ({path})")
  if rec.get("kind") != "time":
    raise GateError(
        f"{role} receipt for {bench}: kind must be 'time', got {rec.get('kind')!r} ({path})")
  if "ok" in rec and rec["ok"] is not True:
    raise GateError(f"{role} receipt for {bench}: receipt reports ok != true ({path})")
  summary = rec.get("summary")
  if not isinstance(summary, dict):
    raise GateError(f"{role} receipt for {bench}: missing summary object ({path})")
  for field in ("wall_ms_median", "maxrss_kb_median"):
    if field not in summary:
      raise GateError(f"{role} receipt for {bench}: missing summary.{field} ({path})")
    value = summary[field]
    if not _is_number(value):
      raise GateError(
          f"{role} receipt for {bench}: summary.{field} must be a finite number "
          f"({path})")
    if float(value) <= 0:
      raise GateError(
          f"{role} receipt for {bench}: summary.{field} must be > 0, got {value!r} "
          f"({path})")
  return {
      "path": path,
      "wall_ms_median": float(summary["wall_ms_median"]),
      "maxrss_kb_median": float(summary["maxrss_kb_median"]),
      "label": rec.get("label"),
  }


def _derive_name(filename: str, role: str, rival_name: str) -> str:
  if not filename.endswith(".json"):
    raise GateError(f"receipt filename must end in .json: {filename}")
  stem = filename[:-5]
  if role == "lang":
    if stem.endswith("-lang"):
      stem = stem[:-5]
  else:
    suffix = f"-{rival_name}"
    if stem.endswith(suffix):
      stem = stem[:-len(suffix)]
  if not stem:
    raise GateError(f"cannot derive benchmark name from receipt filename: {filename}")
  return stem


def discover_receipts(path: str, role: str, rival_name: str) -> dict[str, dict]:
  if not os.path.exists(path):
    raise GateError(f"{role} receipts path does not exist: {path}")
  if os.path.isfile(path):
    name = _derive_name(os.path.basename(path), role, rival_name)
    return {name: load_receipt(path, name, role)}
  if not os.path.isdir(path):
    raise GateError(f"{role} receipts path is not a file or directory: {path}")
  entries = sorted(e for e in os.listdir(path)
                   if e.endswith(".json") and os.path.isfile(os.path.join(path, e)))
  if not entries:
    raise GateError(f"{role} receipts directory contains no .json receipts: {path}")
  found: dict[str, dict] = {}
  for entry in entries:
    name = _derive_name(entry, role, rival_name)
    if name in found:
      raise GateError(
          f"{role} receipts directory has duplicate benchmark {name!r}: "
          f"{os.path.basename(found[name]['path'])} and {entry}")
    found[name] = load_receipt(os.path.join(path, entry), name, role)
  return found


def resolve_path(base_file: str, value: str) -> str:
  if os.path.isabs(value):
    return value
  return os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(base_file)), value))


def load_pairs_manifest(path: str, rival_name_pref: str) -> tuple[dict[str, dict], dict[str, str | None]]:
  try:
    with open(path, encoding="utf-8") as fh:
      data = json.load(fh)
  except OSError as exc:
    raise GateError(f"cannot read pairs manifest {path}: {exc}") from exc
  except json.JSONDecodeError as exc:
    raise GateError(f"invalid JSON in pairs manifest {path}: {exc}") from exc
  if not isinstance(data, dict) or not data:
    raise GateError(f"pairs manifest {path} must be a non-empty object")
  pairs: dict[str, dict] = {}
  rivals_used: dict[str, str | None] = {}
  for name in sorted(data):
    if not isinstance(name, str) or not name:
      raise GateError(f"pairs manifest {path}: benchmark names must be non-empty strings")
    entry = data[name]
    if not isinstance(entry, dict):
      raise GateError(f"pairs manifest {path}: entry {name!r} must be an object")
    lang_path = entry.get("lang")
    rivals_obj = entry.get("rivals")
    if not isinstance(lang_path, str) or not lang_path:
      raise GateError(f"pairs manifest {path}: entry {name!r} missing 'lang' path")
    if not isinstance(rivals_obj, dict) or not rivals_obj:
      raise GateError(f"pairs manifest {path}: entry {name!r} missing non-empty 'rivals' object")
    for rname, rpath in rivals_obj.items():
      if not isinstance(rname, str) or not rname or not isinstance(rpath, str) or not rpath:
        raise GateError(
            f"pairs manifest {path}: entry {name!r} has invalid rival mapping")
    # Deterministic primary rival: preferred name, then rust, then sorted first.
    candidates = [rival_name_pref, "rust"]
    selected = None
    for cand in candidates:
      if cand in rivals_obj:
        selected = cand
        break
    if selected is None:
      selected = sorted(rivals_obj)[0]
    lang_abs = resolve_path(path, lang_path)
    rival_abs = resolve_path(path, rivals_obj[selected])
    pairs[name] = {
        "lang": load_receipt(lang_abs, name, "lang"),
        "rival": load_receipt(rival_abs, name, f"{selected} rival"),
        "rival_name": selected,
    }
    rivals_used[name] = selected
  return pairs, rivals_used


def load_waivers(path: str, benchmark_names: set[str]) -> dict[str, dict]:
  if not path:
    return {}
  try:
    with open(path, encoding="utf-8") as fh:
      data = json.load(fh)
  except OSError as exc:
    raise GateError(f"cannot read waivers file {path}: {exc}") from exc
  except json.JSONDecodeError as exc:
    raise GateError(f"invalid JSON in waivers file {path}: {exc}") from exc
  if not isinstance(data, dict):
    raise GateError(f"waivers file {path} must be a JSON object mapping benchmark -> waiver")
  waivers: dict[str, dict] = {}
  for name, entry in sorted(data.items()):
    if name not in benchmark_names:
      raise GateError(f"waiver for unknown benchmark {name!r} in {path}")
    if not isinstance(entry, dict):
      raise GateError(f"waiver for {name!r} must be an object with reason and issue")
    reason = entry.get("reason")
    issue = entry.get("issue")
    if not isinstance(reason, str) or not reason.strip():
      raise GateError(f"waiver for {name!r} requires a non-empty 'reason' string")
    if not isinstance(issue, str) or not issue.strip():
      raise GateError(f"waiver for {name!r} requires a non-empty 'issue' string")
    waivers[name] = {"reason": reason, "issue": issue}
  return waivers


def _round(value: float, digits: int = 6) -> float:
  return round(float(value), digits)


def evaluate(budgets: dict, pairs: dict[str, dict], waivers: dict[str, dict],
             rival_name_pref: str = "rust") -> dict:
  names = sorted(pairs)
  if not names:
    raise GateError("no benchmarks to evaluate")
  rt = budgets["runtime"]
  mem = budgets["memory"] if budgets["memory_present"] else None

  rows = []
  runtime_ratios = []
  rss_ratios = []
  selected_rivals = set()
  total_losses = 0
  waived_losses = 0
  unwaived_losses = 0
  reasons: list[str] = []
  waived_failures: list[str] = []

  for name in names:
    pair = pairs[name]
    lang_rec = pair["lang"]
    rival_rec = pair["rival"]
    rname = pair.get("rival_name") or rival_name_pref
    selected_rivals.add(rname)
    r = ratio(rival_rec["wall_ms_median"], lang_rec["wall_ms_median"])
    rr = rss_ratio(lang_rec["maxrss_kb_median"], rival_rec["maxrss_kb_median"])
    runtime_ratios.append(r)
    rss_ratios.append(rr)
    verdict = classify_verdict(r)
    waiver = waivers.get(name)
    waived = waiver is not None
    if verdict == "loss":
      total_losses += 1
      if waived:
        waived_losses += 1
      else:
        unwaived_losses += 1

    row_failures: list[str] = []
    if r < rt["min_ratio_every_benchmark"]:
      msg = (f"benchmark {name}: ratio {r:.6f} < "
             f"min_ratio_every_benchmark {rt['min_ratio_every_benchmark']:.6f}")
      row_failures.append(msg)
    if mem is not None and "max_rss_any_benchmark_ratio" in mem:
      limit = mem["max_rss_any_benchmark_ratio"]
      if rr > limit:
        row_failures.append(
            f"benchmark {name}: rss ratio {rr:.6f} > "
            f"max_rss_any_benchmark_ratio {limit:.6f}")
    for msg in row_failures:
      if waived:
        waived_failures.append(f"{msg} (waived: {waiver['issue']})")
      else:
        reasons.append(msg)

    row = {
        "name": name,
        "lang_wall_ms_median": _round(lang_rec["wall_ms_median"]),
        "rival_wall_ms_median": _round(rival_rec["wall_ms_median"]),
        "ratio": _round(r),
        "verdict": verdict,
        "rival": rname,
        "waived": waived,
        "lang_maxrss_kb_median": _round(lang_rec["maxrss_kb_median"]),
        "rival_maxrss_kb_median": _round(rival_rec["maxrss_kb_median"]),
        "rss_ratio": _round(rr),
    }
    if waived:
      row["waiver"] = waiver
    rows.append(row)

  geo = geomean(runtime_ratios)
  loss_fraction = total_losses / len(names)
  unwaived_loss_fraction = unwaived_losses / len(names)

  if geo < rt["min_geomean_ratio"]:
    reasons.append(
        f"geomean_ratio {geo:.6f} < min_geomean_ratio "
        f"{rt['min_geomean_ratio']:.6f}")
  if unwaived_loss_fraction > rt["max_loss_fraction"] + 1e-12:
    reasons.append(
        f"unwaived loss fraction {unwaived_loss_fraction:.6f} "
        f"({unwaived_losses}/{len(names)}) > max_loss_fraction "
        f"{rt['max_loss_fraction']:.6f}")

  rss_geomean = geomean(rss_ratios)
  if mem is not None and "max_rss_geomean_ratio_vs_rust" in mem:
    limit = mem["max_rss_geomean_ratio_vs_rust"]
    if rss_geomean > limit:
      reasons.append(
          f"rss geomean ratio {rss_geomean:.6f} > "
          f"max_rss_geomean_ratio_vs_rust {limit:.6f}")

  lang_medians = [pairs[n]["lang"]["wall_ms_median"] for n in names]
  rival_medians = [pairs[n]["rival"]["wall_ms_median"] for n in names]
  committed_ms = float(statistics.median(lang_medians))
  rival_ms = float(statistics.median(rival_medians))
  rival_label = (next(iter(selected_rivals)) if len(selected_rivals) == 1
                 else "mixed")

  budgets_out = {
      "min_ratio_every_benchmark": rt["min_ratio_every_benchmark"],
      "min_geomean_ratio": rt["min_geomean_ratio"],
      "max_loss_fraction": rt["max_loss_fraction"],
  }
  if mem is not None:
    if "max_rss_geomean_ratio_vs_rust" in mem:
      budgets_out["max_rss_geomean_ratio_vs_rust"] = mem[
          "max_rss_geomean_ratio_vs_rust"]
    if "max_rss_any_benchmark_ratio" in mem:
      budgets_out["max_rss_any_benchmark_ratio"] = mem[
          "max_rss_any_benchmark_ratio"]

  return {
      "schema_version": SCHEMA_VERSION,
      "suite": "runtime",
      "ok": len(reasons) == 0,
      "rival": rival_label,
      "benchmark_count": len(names),
      "committed_wall_ms_median": _round(committed_ms),
      "lang_ms_median": _round(committed_ms),
      "rival_ms_median": _round(rival_ms),
      "geomean_ratio": _round(geo),
      "loss_fraction": _round(loss_fraction),
      "unwaived_loss_fraction": _round(unwaived_loss_fraction),
      "total_losses": total_losses,
      "waived_losses": waived_losses,
      "unwaived_losses": unwaived_losses,
      "rss_geomean_ratio": _round(rss_geomean),
      "memory_evaluated": mem is not None,
      "budgets": budgets_out,
      "verdicts": rows,
      "reasons": reasons,
      "waived_failures": waived_failures,
  }


def format_table(report: dict) -> str:
  headers = ["benchmark", "lang_ms", "rival_ms", "ratio", "verdict",
             "rss_kb", "rival_rss_kb", "rss_ratio", "waived"]
  rows = []
  for row in report["verdicts"]:
    rows.append([
        row["name"],
        f"{row['lang_wall_ms_median']:.3f}",
        f"{row['rival_wall_ms_median']:.3f}",
        f"{row['ratio']:.6f}",
        row["verdict"],
        f"{row['lang_maxrss_kb_median']:.0f}",
        f"{row['rival_maxrss_kb_median']:.0f}",
        f"{row['rss_ratio']:.6f}",
        "yes" if row["waived"] else "no",
    ])
  widths = [len(h) for h in headers]
  for r in rows:
    for i, cell in enumerate(r):
      widths[i] = max(widths[i], len(cell))
  def fmt(cells: list[str]) -> str:
    return "  ".join(cell.ljust(widths[i]) for i, cell in enumerate(cells))
  lines = [fmt(headers), "  ".join("-" * w for w in widths)]
  lines.extend(fmt(r) for r in rows)
  lines.append("")
  lines.append(f"rival: {report['rival']}  benchmarks: {report['benchmark_count']}")
  lines.append(f"geomean_ratio: {report['geomean_ratio']:.6f}  "
               f"loss_fraction: {report['loss_fraction']:.6f} "
               f"({report['total_losses']}/{report['benchmark_count']}, "
               f"waived losses: {report['waived_losses']})  "
               f"unwaived_loss_fraction: "
               f"{report['unwaived_loss_fraction']:.6f}")
  if report["memory_evaluated"]:
    lines.append(f"rss_geomean_ratio: {report['rss_geomean_ratio']:.6f}")
  if report["waived_failures"]:
    lines.append("waived failures:")
    lines.extend(f"  - {item}" for item in report["waived_failures"])
  if report["reasons"]:
    lines.append("failure reasons:")
    lines.extend(f"  - {item}" for item in report["reasons"])
  lines.append(f"suite verdict: {'PASS' if report['ok'] else 'FAIL'}")
  return "\n".join(lines)


def build_parser() -> argparse.ArgumentParser:
  ap = argparse.ArgumentParser(
      description="Evaluate bbench receipts against runtime/memory budgets.",
      formatter_class=argparse.RawDescriptionHelpFormatter,
      epilog=__doc__)
  ap.add_argument("--budgets", default="spec/budgets.toml",
                  help="path to budgets TOML (default: spec/budgets.toml)")
  ap.add_argument("--lang-receipts", default="",
                  help="directory or single JSON receipt for Lang")
  ap.add_argument("--rival-receipts", default="",
                  help="directory or single JSON receipt for the rival")
  ap.add_argument("--rival-name", default="rust",
                  help="rival name used for filename matching (default: rust)")
  ap.add_argument("--pairs", default="",
                  help="JSON manifest mapping name -> {lang: path, rivals: {name: path}}")
  ap.add_argument("--waivers", default="",
                  help="JSON file mapping benchmark -> {reason, issue}")
  out = ap.add_mutually_exclusive_group()
  out.add_argument("--json", action="store_true",
                   help="print deterministic JSON report")
  out.add_argument("--table", action="store_true",
                   help="print human-readable table (default)")
  return ap


def run(args: argparse.Namespace) -> dict:
  if args.pairs:
    if args.lang_receipts or args.rival_receipts:
      raise GateError("--pairs cannot be combined with --lang-receipts/--rival-receipts")
    pairs, _ = load_pairs_manifest(args.pairs, args.rival_name)
  else:
    if not args.lang_receipts or not args.rival_receipts:
      raise GateError("provide --lang-receipts and --rival-receipts, or --pairs")
    lang = discover_receipts(args.lang_receipts, "lang", args.rival_name)
    rival = discover_receipts(args.rival_receipts, "rival", args.rival_name)
    lang_names = set(lang)
    rival_names = set(rival)
    if lang_names != rival_names:
      missing_rival = sorted(lang_names - rival_names)
      missing_lang = sorted(rival_names - lang_names)
      parts = []
      if missing_rival:
        parts.append("missing rival receipt(s) for: " + ", ".join(missing_rival))
      if missing_lang:
        parts.append("missing lang receipt(s) for: " + ", ".join(missing_lang))
      raise GateError("benchmark name mismatch: " + "; ".join(parts))
    pairs = {name: {"lang": lang[name], "rival": rival[name],
                    "rival_name": args.rival_name} for name in lang_names}
  budgets = load_budgets(args.budgets)
  waivers = load_waivers(args.waivers, set(pairs))
  return evaluate(budgets, pairs, waivers, rival_name_pref=args.rival_name)


def main(argv: list[str] | None = None) -> int:
  ap = build_parser()
  try:
    args = ap.parse_args(argv)
  except SystemExit as exc:
    return int(exc.code) if isinstance(exc.code, int) else 2
  if tomllib is None:
    print("bench_gate: error: Python 3.11+ (tomllib) is required", file=sys.stderr)
    return 2
  try:
    report = run(args)
  except GateError as exc:
    print(f"bench_gate: error: {exc}", file=sys.stderr)
    return 2
  except Exception as exc:  # never crash on bad input
    print(f"bench_gate: error: {type(exc).__name__}: {exc}", file=sys.stderr)
    return 2
  if args.json:
    print(json.dumps(report, indent=2, sort_keys=True))
  else:
    print(format_table(report))
  return 0 if report["ok"] else 1


if __name__ == "__main__":
  raise SystemExit(main(sys.argv[1:]))
