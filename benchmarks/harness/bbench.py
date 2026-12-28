#!/usr/bin/env python3
"""bbench scaffold: measurement harness producing JSON receipts.

Commands:
  time [--runs N] [--warmups W] [--timeout S] [--label L] [--cwd DIR]
       [--expect-exit K] [--json PATH] -- CMD [ARGS...]
  self-test

`time` measures wall time (monotonic), child user+sys CPU time, and peak RSS
via os.wait4 for each run, verifies exit codes, and writes a versioned
receipt (schema_version 1) with raw runs and summary statistics. It refuses
to hide failures: a mismatched exit code makes the command exit nonzero
after the receipt is written.
"""
from __future__ import annotations

import argparse
import datetime
import json
import os
import platform
import statistics
import subprocess
import sys
import tempfile
import time


def host_info() -> dict:
  return {
      "platform": platform.platform(),
      "machine": platform.machine(),
      "processor": platform.processor() or "unknown",
      "cpu_count": os.cpu_count() or 0,
  }


def run_once(cmd: list[str], cwd: str | None, timeout: float) -> dict:
  t0 = time.perf_counter_ns()
  p = subprocess.Popen(cmd, cwd=cwd, stdout=subprocess.DEVNULL,
                       stderr=subprocess.DEVNULL)
  status = None
  ru = None
  deadline = t0 + int(timeout * 1e9) if timeout > 0 else 0
  while True:
    pid, st, r = os.wait4(p.pid, os.WNOHANG)
    if pid == p.pid:
      status, ru = st, r
      break
    if deadline and time.perf_counter_ns() > deadline:
      p.kill()
      try:
        os.wait4(p.pid, 0)
      except ChildProcessError:
        pass
      p.returncode = -9
      wall_ns = time.perf_counter_ns() - t0
      return {
          "wall_ms": round(wall_ns / 1e6, 3),
          "cpu_user_ms": 0.0,
          "cpu_sys_ms": 0.0,
          "maxrss_kb": 0,
          "exit": -9,
          "timed_out": True,
      }
    time.sleep(0.0005)
  wall_ns = time.perf_counter_ns() - t0
  code = os.waitstatus_to_exitcode(status)
  p.returncode = code
  return {
      "wall_ms": round(wall_ns / 1e6, 3),
      "cpu_user_ms": round(ru.ru_utime * 1000.0, 3),
      "cpu_sys_ms": round(ru.ru_stime * 1000.0, 3),
      "maxrss_kb": int(ru.ru_maxrss),
      "exit": code,
      "timed_out": False,
  }


def summarize(runs: list[dict]) -> dict:
  walls = [r["wall_ms"] for r in runs]
  rss = [r["maxrss_kb"] for r in runs]
  cpus = [r["cpu_user_ms"] + r["cpu_sys_ms"] for r in runs]
  def med(xs: list[float]) -> float:
    return float(statistics.median(xs)) if xs else 0.0
  def stdev(xs: list[float]) -> float:
    return float(statistics.stdev(xs)) if len(xs) >= 2 else 0.0
  return {
      "wall_ms_median": med(walls),
      "wall_ms_min": min(walls) if walls else 0.0,
      "wall_ms_max": max(walls) if walls else 0.0,
      "wall_ms_stdev": round(stdev(walls), 3),
      "cpu_ms_median": round(med(cpus), 3),
      "maxrss_kb_median": med(rss),
      "exit_codes": [r["exit"] for r in runs],
  }


def cmd_time(args: argparse.Namespace) -> int:
  cmd = list(args.cmd)
  if cmd and cmd[0] == "--":
    cmd = cmd[1:]
  if not cmd:
    print("bbench: error: missing command after --", file=sys.stderr)
    return 2
  for _ in range(args.warmups):
    run_once(cmd, args.cwd, args.timeout)
  runs = [run_once(cmd, args.cwd, args.timeout) for _ in range(args.runs)]
  summary = summarize(runs)
  ok = all(r["exit"] == args.expect_exit for r in runs)
  receipt = {
      "schema_version": 1,
      "kind": "time",
      "label": args.label or os.path.basename(cmd[0]),
      "created_utc": datetime.datetime.now(datetime.timezone.utc)
      .isoformat(timespec="seconds"),
      "host": host_info(),
      "cwd": args.cwd or os.getcwd(),
      "command": cmd,
      "warmups": args.warmups,
      "runs": args.runs,
      "expect_exit": args.expect_exit,
      "ok": ok,
      "raw_runs": runs,
      "summary": summary,
  }
  if args.json:
    os.makedirs(os.path.dirname(os.path.abspath(args.json)), exist_ok=True)
    with open(args.json, "w", encoding="utf-8") as fh:
      json.dump(receipt, fh, indent=2, sort_keys=True)
      fh.write("\n")
  else:
    print(json.dumps(receipt, indent=2, sort_keys=True))
  status = "OK" if ok else "FAILED"
  print(f"bbench time: {status} wall_median={summary['wall_ms_median']} ms "
        f"maxrss={summary['maxrss_kb_median']} KiB (n={args.runs})",
        file=sys.stderr)
  return 0 if ok else 1


def cmd_self_test() -> int:
  failures = 0
  def check(cond: bool, msg: str) -> None:
    nonlocal failures
    if not cond:
      failures += 1
      print(f"bbench self-test: FAIL: {msg}", file=sys.stderr)

  py = sys.executable
  # 1. Successful command: exit 0, positive wall, receipt fields present.
  r = run_once([py, "-c", "x = sum(range(1000))"], None, 30)
  check(r["exit"] == 0, f"expected exit 0, got {r['exit']}")
  check(r["wall_ms"] > 0, "wall_ms should be positive")
  check(r["maxrss_kb"] > 0, "maxrss_kb should be positive")
  check(r["timed_out"] is False, "should not time out")

  # 2. Failing command: exit code captured exactly.
  r = run_once([py, "-c", "import sys; sys.exit(3)"], None, 30)
  check(r["exit"] == 3, f"expected exit 3, got {r['exit']}")

  # 3. Timeout path terminates and reports timed_out.
  r = run_once([py, "-c", "import time; time.sleep(5)"], None, 0.2)
  check(r["timed_out"] is True, "timeout not reported")
  check(r["exit"] == -9, f"timeout exit expected -9, got {r['exit']}")

  # 4. Receipt writing via the CLI produces valid JSON with schema_version.
  with tempfile.TemporaryDirectory() as td:
    out = os.path.join(td, "receipt.json")
    rc = subprocess.call([py, os.path.abspath(__file__), "time", "--runs", "2",
                          "--warmups", "0", "--json", out, "--",
                          py, "-c", "print(1)"],
                         stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    check(rc == 0, f"time subcommand exit {rc}")
    if rc == 0:
      with open(out, encoding="utf-8") as fh:
        rec = json.load(fh)
      check(rec.get("schema_version") == 1, "schema_version != 1")
      check(len(rec.get("raw_runs", [])) == 2, "raw run count != 2")
      check(rec.get("ok") is True, "ok flag not set")
      check(rec["summary"]["wall_ms_median"] > 0, "median wall not positive")
    # 5. non-zero expected-exit mismatch makes the CLI fail.
    out2 = os.path.join(td, "fail.json")
    rc2 = subprocess.call([py, os.path.abspath(__file__), "time", "--runs", "1",
                           "--json", out2, "--", py, "-c", "import sys; sys.exit(4)"],
                          stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    check(rc2 == 1, f"expected exit 1 on mismatch, got {rc2}")
    check(os.path.exists(out2), "receipt should still be written on failure")

  if failures:
    print(f"bbench self-test: FAILED ({failures})", file=sys.stderr)
    return 1
  print("bbench self-test: OK")
  return 0


def main(argv: list[str]) -> int:
  ap = argparse.ArgumentParser(description=__doc__,
                               formatter_class=argparse.RawDescriptionHelpFormatter)
  sub = ap.add_subparsers(dest="sub", required=True)
  t = sub.add_parser("time", help="time a command and emit a receipt")
  t.add_argument("--runs", type=int, default=5)
  t.add_argument("--warmups", type=int, default=1)
  t.add_argument("--timeout", type=float, default=600.0)
  t.add_argument("--label", default="")
  t.add_argument("--cwd", default=None)
  t.add_argument("--expect-exit", type=int, default=0)
  t.add_argument("--json", default="")
  t.add_argument("cmd", nargs=argparse.REMAINDER)
  sub.add_parser("self-test", help="run harness self-tests")
  args = ap.parse_args(argv)
  if args.sub == "self-test":
    return cmd_self_test()
  if args.runs <= 0:
    print("bbench: error: --runs must be positive", file=sys.stderr)
    return 2
  return cmd_time(args)


if __name__ == "__main__":
  raise SystemExit(main(sys.argv[1:]))
