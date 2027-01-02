#!/usr/bin/env python3
"""Reproducible runtime/memory/binary-size harness (Lore vs C/Rust/Go/Zig).

Builds the deterministic small parity corpus under `benchmarks/runtime/`,
verifies exact stdout parity against a Python reference for every build
profile, times the release binaries with interleaved warmups/runs, records
wall/CPU/peak-RSS statistics, binary sizes, startup latency, and evaluates
the versioned thresholds in `spec/budgets.toml`.

Prerequisites fail loudly: a missing binary, unparsable version, pinned
version mismatch, or missing/mismatched corpus file is a setup error (exit 2).
A build failure, timeout, or output mismatch is a benchmark failure (exit 1)
and still writes the receipt.

Exit codes: 0 pass, 1 benchmark failure (or `--gate` with unmet budgets),
2 usage/setup/toolchain error.
"""
from __future__ import annotations

import argparse
import json
import math
import os
import shutil
import subprocess
import sys
from pathlib import Path

try:
  import tomllib
except ModuleNotFoundError as exc:  # pragma: no cover - Python < 3.11
  raise SystemExit(f"runtime-bench: error: Python 3.11+ required: {exc}") from exc

SCHEMA_VERSION = 1
HERE = Path(__file__).resolve().parent
REPO_ROOT = HERE.parents[1]
COMPILE_DIR = HERE.parent / "compile"
if str(COMPILE_DIR) not in sys.path:
  sys.path.insert(0, str(COMPILE_DIR))
import compile_bench as cbench  # noqa: E402

DEFAULT_TOOLCHAINS = HERE / "toolchains.json"
DEFAULT_BUDGETS = REPO_ROOT / "spec" / "budgets.toml"
DEFAULT_REGRESSION_BUDGETS = HERE / "regression_budgets.json"
TOOL_NAMES = ("lang", "gcc", "rustc", "go", "zig")
RIVALS = ("gcc", "rustc", "go", "zig")
WORKLOAD_NAMES = ("hello", "compute", "alloc", "chain", "sort",
                  "matmul", "hash", "json", "strbuild")
PROFILES = ("release", "size")
SOURCE_REL = {
    "lang": "lang/main.lore",
    "gcc": "c/main.c",
    "rustc": "rust/main.rs",
    "go": "go/main.go",
    "zig": "zig/main.zig",
}
QUICK_PRESET = {"runs": 5, "warmups": 1}
STANDARD_PRESET = {"runs": 10, "warmups": 2}
PROBE_WORKLOADS = ("alloc", "chain", "strbuild")
PROBE_REL = {
    "lang": "lang/probe.lore",
    "gcc": "c/probe.c",
    "rustc": "rust/probe.rs",
    "go": "go/probe.go",
    "zig": "zig/probe.zig",
}
ALLOC_BYTES_METHOD = {
    "lang": "runtime_alloc_capacity_bytes",
    "gcc": "glibc_malloc_usable_bytes",
    "rustc": "glibc_malloc_usable_bytes",
    "go": "runtime_total_alloc_delta",
    "zig": "requested_payload_bytes",
}
TIE_EPS = 1e-9
MASK64 = (1 << 64) - 1


class SetupError(Exception):
  """Bad input, missing/mismatched prerequisite, or setup problem (exit 2)."""


class BenchFailure(Exception):
  """Build/parity/timing failure while running the benchmark (exit 1)."""


# ---------------------------------------------------------------------------
# Toolchain manifest and status
# ---------------------------------------------------------------------------


def load_toolchains(path: Path) -> dict:
  if not path.is_file():
    raise SetupError(f"toolchains file not found: {path}")
  try:
    data = json.loads(path.read_text(encoding="utf-8"))
  except (OSError, json.JSONDecodeError) as exc:
    raise SetupError(f"cannot read toolchains file {path}: {exc}") from exc
  if not isinstance(data, dict) or data.get("schema_version") != SCHEMA_VERSION:
    raise SetupError(f"{path}: toolchains schema_version must be {SCHEMA_VERSION}")
  tools = data.get("tools")
  if not isinstance(tools, dict) or not tools:
    raise SetupError(f"{path}: missing non-empty 'tools' object")
  for name, spec in tools.items():
    if name not in TOOL_NAMES:
      raise SetupError(f"{path}: unsupported toolchain '{name}'")
    if not isinstance(spec, dict):
      raise SetupError(f"{path}: toolchain '{name}' must be an object")
    if not isinstance(spec.get("binary"), str) or not spec["binary"]:
      raise SetupError(f"{path}: toolchain '{name}' requires string 'binary'")
    args = spec.get("version_args")
    if (not isinstance(args, list) or not args
        or any(not isinstance(a, str) for a in args)):
      raise SetupError(
          f"{path}: toolchain '{name}' requires non-empty string list 'version_args'")
    if (not isinstance(spec.get("pinned_version"), str)
        or not spec["pinned_version"]):
      raise SetupError(
          f"{path}: toolchain '{name}' requires non-empty 'pinned_version'")
  missing = [name for name in TOOL_NAMES if name not in tools]
  if missing:
    raise SetupError(f"{path}: missing required toolchain entries: {', '.join(missing)}")
  return tools


def parse_version(name: str, output: str) -> str:
  import re
  patterns = {
      "lang": r"^lang\s+(\S+)",
      "gcc": r"\(GCC\)\s+(\S+)",
      "rustc": r"rustc\s+(\S+)",
      "go": r"go version\s+(\S+)",
      "zig": r"^(\d+\.\d+\.\d+)",
  }
  match = re.search(patterns[name], output, re.MULTILINE)
  if match is None:
    first = output.splitlines()[:1]
    raise SetupError(f"cannot parse version output for {name}: {first}")
  return match.group(1)


def probe_tools(tools_spec: dict, lang_bin: str) -> dict:
  statuses: dict[str, dict] = {}
  errors: list[str] = []
  missing: list[str] = []
  mismatched: list[str] = []
  for name in TOOL_NAMES:
    spec = tools_spec[name]
    entry = {"binary": spec["binary"], "pinned_version": spec["pinned_version"]}
    if name == "lang":
      path = cbench.resolve_lang_bin(lang_bin)
      if not path.is_file() or not os.access(path, os.X_OK):
        entry.update({"available": False, "version": None, "pinned": False,
                      "error": f"compiler binary not found: {lang_bin}"})
        statuses[name] = entry
        missing.append(name)
        errors.append(f"{name}: compiler binary not found: {lang_bin}")
        continue
      executable = str(path)
    else:
      found = shutil.which(spec["binary"])
      if found is None:
        entry.update({"available": False, "version": None, "pinned": False,
                      "error": f"missing required tool: {spec['binary']}"})
        statuses[name] = entry
        missing.append(name)
        errors.append(f"{name}: missing required tool: {spec['binary']}")
        continue
      executable = found
    try:
      proc = subprocess.run(
          [executable, *spec["version_args"]], stdout=subprocess.PIPE,
          stderr=subprocess.STDOUT, text=True, timeout=30, check=False)
    except (OSError, subprocess.TimeoutExpired) as exc:
      msg = f"failed to run {name} version command: {exc}"
      entry.update({"available": False, "version": None, "pinned": False,
                    "error": msg})
      statuses[name] = entry
      missing.append(name)
      errors.append(f"{name}: {msg}")
      continue
    if proc.returncode != 0:
      msg = f"{name} version command exited {proc.returncode}"
      entry.update({"available": False, "version": None, "pinned": False,
                    "error": msg})
      statuses[name] = entry
      missing.append(name)
      errors.append(f"{name}: {msg}")
      continue
    try:
      version = parse_version(name, proc.stdout)
    except SetupError as exc:
      entry.update({"available": False, "version": None, "pinned": False,
                    "error": str(exc)})
      statuses[name] = entry
      missing.append(name)
      errors.append(str(exc))
      continue
    pinned = version == spec["pinned_version"]
    entry.update({"available": True, "version": version, "pinned": pinned})
    if not pinned:
      msg = (f"{name} version mismatch: installed {version}, "
             f"pinned {spec['pinned_version']}")
      entry["error"] = msg
      mismatched.append(name)
      errors.append(f"{name}: {msg}")
    statuses[name] = entry
  return {
      "schema_version": SCHEMA_VERSION,
      "kind": "runtime-bench-status",
      "ok": not errors,
      "tools": statuses,
      "missing": missing,
      "mismatched": mismatched,
      "errors": errors,
  }


# ---------------------------------------------------------------------------
# Workload corpus and fixtures
# ---------------------------------------------------------------------------


def load_workload(name: str) -> dict:
  base = HERE / name
  manifest_path = base / "bench.toml"
  if not manifest_path.is_file():
    raise SetupError(f"missing workload manifest: {manifest_path}")
  try:
    manifest = tomllib.loads(manifest_path.read_text(encoding="utf-8"))
  except (OSError, tomllib.TOMLDecodeError) as exc:
    raise SetupError(f"cannot read workload manifest {manifest_path}: {exc}") from exc
  if manifest.get("schema_version") != SCHEMA_VERSION:
    raise SetupError(f"{manifest_path}: schema_version must be {SCHEMA_VERSION}")
  if manifest.get("name") != name:
    raise SetupError(f"{manifest_path}: name must be '{name}'")
  category = manifest.get("category")
  if category not in ("startup", "runtime", "memory"):
    raise SetupError(f"{manifest_path}: invalid category {category!r}")
  if category != "startup":
    iterations = manifest.get("iterations")
    if (not isinstance(iterations, int) or isinstance(iterations, bool)
        or iterations <= 0):
      raise SetupError(f"{manifest_path}: iterations must be a positive integer")
  sources: dict[str, str] = {}
  for tool in TOOL_NAMES:
    rel = SOURCE_REL[tool]
    path = base / rel
    if not path.is_file():
      raise SetupError(f"missing source for {name}/{tool}: {path}")
    sources[tool] = path.relative_to(REPO_ROOT).as_posix()
  expected_path = base / "expected.txt"
  if not expected_path.is_file():
    raise SetupError(f"missing committed expected output: {expected_path}")
  probe_sources: dict[str, str] = {}
  if name in PROBE_WORKLOADS:
    for tool in TOOL_NAMES:
      rel = PROBE_REL[tool]
      path = base / rel
      if not path.is_file():
        raise SetupError(f"missing allocation probe source for {name}/{tool}: {path}")
      probe_sources[tool] = path.relative_to(REPO_ROOT).as_posix()
  return {
      "name": name,
      "category": category,
      "description": manifest.get("description", ""),
      "iterations": manifest.get("iterations"),
      "sources": sources,
      "probe_sources": probe_sources,
      "expected_file": expected_path,
  }


def load_corpus(workload_names: tuple[str, ...]) -> dict[str, dict]:
  return {name: load_workload(name) for name in workload_names}


def workload_fixture(name: str, seed: int, manifest: dict) -> dict:
  args: list[str]
  if name == "hello":
    args = []
    expected = "hello\n"
    iterations = 0
  elif name == "compute":
    a = cbench.det_int("compute", seed) % 1_000_000_000 + 1
    n = manifest["iterations"]
    x = a
    for _ in range(n):
      x = (x * 1103515245 + 12345) % 2147483647
    args = [str(a), str(n)]
    expected = f"{x}\n"
    iterations = n
  elif name == "alloc":
    a = cbench.det_int("alloc", seed) % 100_000 + 1
    n = manifest["iterations"]
    acc = 0
    for i in range(n):
      acc ^= (i + a) & MASK64
    acc ^= a
    args = [str(a), str(n)]
    expected = f"{acc}\n"
    iterations = n
  elif name == "chain":
    a = cbench.det_int("chain", seed) % 1000 + 1
    n = manifest["iterations"]
    acc = (n * a + n * (n - 1) // 2) & MASK64
    args = [str(a), str(n)]
    expected = f"{acc}\n"
    iterations = n
  elif name == "sort":
    a = cbench.det_int("sort", seed) % 100000 + 1
    n = manifest["iterations"]
    arr = [0] * 256
    x = a
    acc = 0
    for _ in range(n):
      for i in range(256):
        x = (x * 1103515245 + 12345) % 2147483647
        arr[i] = x % 100000
      arr.sort()
      acc = (acc * 1000003 + sum(arr)) % 1000000007
    args = [str(a), str(n)]
    expected = f"{acc}\n"
    iterations = n
  elif name == "matmul":
    a = cbench.det_int("matmul", seed) % 1000000 + 1
    n = manifest["iterations"]
    acc = 0
    for r in range(n):
      mat_a = [[(31 * i + 17 * j + 13 * r + a) % 89 for j in range(20)]
               for i in range(20)]
      mat_b = [[(19 * i + 29 * j + 7 * r + 3 * a) % 83 for j in range(20)]
               for i in range(20)]
      for i in range(20):
        for j in range(20):
          cell = sum(mat_a[i][k] * mat_b[k][j] for k in range(20))
          acc = (acc + cell) % 1000000007
    args = [str(a), str(n)]
    expected = f"{acc}\n"
    iterations = n
  elif name == "hash":
    a = cbench.det_int("hash", seed) % 1000000000 + 1
    n = manifest["iterations"]
    x = a
    h = 2166136261
    for _ in range(n):
      x = (x * 1103515245 + 12345) % 2147483647
      h = ((h ^ (x & 255)) * 16777619) & 0xFFFFFFFF
    args = [str(a), str(n)]
    expected = f"{h}\n"
    iterations = n
  elif name == "json":
    a = cbench.det_int("json", seed) % 99991 + 1
    n = manifest["iterations"]
    doc = {
        "id": a,
        "name": f"item-{a % 97}",
        "active": True,
        "tags": ["alpha", "beta", f"t{a % 50}"],
        "metrics": {"x": a % 1000, "y": (a * 3) % 1000,
                    "z": (a * 7) % 1000},
        "values": [(a + k * 17) % 100 for k in range(8)],
        "nested": {"flag": False, "items": [1, 2, a % 9 + 1],
                   "note": None},
    }
    doc_text = json.dumps(doc, indent=2)
    compact = json.dumps(doc, separators=(",", ":")).encode("utf-8")
    h = 2166136261
    for b in compact:
      h = ((h ^ b) * 16777619) & 0xFFFFFFFF
    args = [doc_text, str(n)]
    expected = f"{len(compact) * n} {h * n}\n"
    iterations = n
  elif name == "strbuild":
    a = cbench.det_int("strbuild", seed) % 1000000000 + 1
    n = manifest["iterations"]
    pieces = ["alpha", "beta", "gamma", "delta"]
    x = a
    out = ""
    for _ in range(n):
      x = (x * 1103515245 + 12345) % 2147483647
      out += pieces[x % 4]
    data = out.encode("utf-8")
    h = 2166136261
    for b in data:
      h = ((h ^ b) * 16777619) & 0xFFFFFFFF
    args = [str(a), str(n)]
    expected = f"{len(data)} {h}\n"
    iterations = n
  else:
    raise SetupError(f"unknown workload: {name}")
  if seed == 1:
    committed = manifest["expected_file"].read_text(encoding="utf-8")
    if committed != expected:
      raise SetupError(
          f"{name}/expected.txt does not match the seed-1 reference output")
  return {
      "args": args,
      "expected_stdout": expected,
      "expected_stdout_sha256": cbench.sha256_text(expected),
      "fixture_sha256": cbench.sha256_text("\0".join([*args, expected])),
      "iterations": iterations,
      "allocations_per_run": iterations if name in ("alloc", "chain", "strbuild") else 0,
  }


# ---------------------------------------------------------------------------
# Builds and measurement
# ---------------------------------------------------------------------------


def build_plan(tool: str, workload: str, profile: str, source: Path,
               out: Path, build_dir: Path, lang_bin: str, workdir: Path) -> dict:
  if tool == "lang":
    flags = ["-O3"] if profile == "release" else ["--min-size"]
    cmd = [str(cbench.resolve_lang_bin(lang_bin)), "build", str(source),
           *flags, "-o", str(out)]
    display = ["<lang>", "build", "<source>", *flags, "-o", "<out>"]
    return {"cmd": cmd, "cwd": build_dir, "env": cbench.base_env({}),
            "display": display, "display_env": {}}
  tool_bin = shutil.which(tool)
  if tool_bin is None:
    raise SetupError(f"missing required tool: {tool}")
  if tool == "gcc":
    if profile == "release":
      flags = ["-std=c11", "-O3"]
    else:
      flags = ["-std=c11", "-Os", "-s", "-ffunction-sections",
               "-fdata-sections", "-Wl,--gc-sections"]
    cmd = ["gcc", *flags, str(source), "-o", str(out)]
    display = ["gcc", *flags, "<source>", "-o", "<out>"]
    return {"cmd": cmd, "cwd": build_dir, "env": cbench.base_env({}),
            "display": display, "display_env": {}}
  if tool == "rustc":
    if profile == "release":
      flags = ["--edition=2021", "-C", "opt-level=3", "-C", "lto=fat",
               "-C", "codegen-units=1", "-C", "panic=abort"]
    else:
      flags = ["--edition=2021", "-C", "opt-level=z", "-C", "lto=fat",
               "-C", "codegen-units=1", "-C", "panic=abort",
               "-C", "strip=symbols"]
    cmd = ["rustc", *flags, str(source), "-o", str(out)]
    display = ["rustc", *flags, "<source>", "-o", "<out>"]
    return {"cmd": cmd, "cwd": build_dir, "env": cbench.base_env({}),
            "display": display, "display_env": {}}
  if tool == "go":
    local = build_dir / "main.go"
    shutil.copyfile(source, local)
    cache = workdir / "go-cache"
    cache.mkdir(parents=True, exist_ok=True)
    env = cbench.base_env({
        "GOCACHE": str(cache), "GOENV": "off", "GOFLAGS": "",
        "GOPROXY": "off", "GOTOOLCHAIN": "local", "GOTELEMETRY": "off",
        "CGO_ENABLED": "0",
    })
    flags = ["-trimpath"]
    if profile == "size":
      flags += ["-ldflags=-s -w"]
    cmd = ["go", "build", *flags, "-o", str(out), "main.go"]
    display = ["go", "build", *flags, "-o", "<out>", "main.go"]
    display_env = {"GOCACHE": "<workdir>/go-cache", "GOPROXY": "off",
                   "GOTOOLCHAIN": "local", "CGO_ENABLED": "0"}
    return {"cmd": cmd, "cwd": build_dir, "env": env, "display": display,
            "display_env": display_env}
  if tool == "zig":
    opt = "ReleaseFast" if profile == "release" else "ReleaseSmall"
    flags = ["-O", opt, "-fstrip", f"-femit-bin={out}"]
    cmd = ["zig", "build-exe", str(source), *flags]
    display = ["zig", "build-exe", "<source>", "-O", opt, "-fstrip",
               "-femit-bin=<out>"]
    return {"cmd": cmd, "cwd": build_dir, "env": cbench.base_env({}),
            "display": display, "display_env": {}}
  raise SetupError(f"unsupported tool: {tool}")


def build_one(tool: str, workload: str, profile: str, source: Path,
              lang_bin: str, workdir: Path, timeout: float) -> dict:
  build_dir = workdir / "build" / workload / profile / tool
  if build_dir.exists():
    shutil.rmtree(build_dir)
  build_dir.mkdir(parents=True)
  out = build_dir / "app"
  plan = build_plan(tool, workload, profile, source, out, build_dir, lang_bin,
                    workdir)
  cbench.run_setup(plan["cmd"], plan["cwd"], plan["env"], timeout)
  if not out.is_file() or not os.access(out, os.X_OK):
    raise BenchFailure(f"built executable not found: {out.name}")
  return {
      "ok": True,
      "command": plan["display"],
      "env": plan["display_env"],
      "binary_size_bytes": out.stat().st_size,
      "output_matches": False,
  }


def verify_binary(binary: Path, args: list[str], expected: bytes,
                  timeout: float) -> dict:
  try:
    proc = subprocess.run([str(binary), *args], stdout=subprocess.PIPE,
                          stderr=subprocess.PIPE, timeout=timeout, check=False)
  except (OSError, subprocess.TimeoutExpired) as exc:
    raise BenchFailure(f"executing compiled program failed: {exc}") from exc
  matches = proc.returncode == 0 and proc.stdout == expected
  if not matches:
    raise BenchFailure(
        f"output mismatch or nonzero exit (exit {proc.returncode}, "
        f"got sha {cbench.sha256_text(proc.stdout.decode('utf-8', 'replace'))}, "
        f"expected sha {cbench.sha256_text(expected.decode('utf-8'))})")
  return {"exit": proc.returncode, "output_matches": True,
          "output_sha256": cbench.sha256_text(proc.stdout.decode("utf-8"))}


def build_probe_plan(tool: str, source: Path, out: Path, build_dir: Path,
                     lang_bin: str, workdir: Path, timeout: float) -> dict:
  if tool == "lang":
    flags = ["-O3"]
    cmd = [str(cbench.resolve_lang_bin(lang_bin)), "build", str(source),
           *flags, "-o", str(out)]
    return {"cmd": cmd, "cwd": build_dir, "env": cbench.base_env({}),
            "display": ["<lang>", "build", "<probe>", *flags, "-o", "<out>"]}
  if tool == "gcc":
    gcc = shutil.which("gcc")
    if gcc is None:
      raise SetupError("missing required tool: gcc")
    cmd = [gcc, "-std=c11", "-O2", str(source), "-o", str(out),
           "-Wl,--wrap=malloc,--wrap=free"]
    return {"cmd": cmd, "cwd": build_dir, "env": cbench.base_env({}),
            "display": ["gcc", "-std=c11", "-O2", "<probe>", "-o", "<out>",
                        "-Wl,--wrap=malloc,--wrap=free"]}
  if tool == "rustc":
    rustc = shutil.which("rustc")
    if rustc is None:
      raise SetupError("missing required tool: rustc")
    cmd = [rustc, "--edition=2021", "-C", "opt-level=2", str(source),
           "-o", str(out)]
    return {"cmd": cmd, "cwd": build_dir, "env": cbench.base_env({}),
            "display": ["rustc", "--edition=2021", "-C", "opt-level=2",
                        "<probe>", "-o", "<out>"]}
  if tool == "go":
    go = shutil.which("go")
    if go is None:
      raise SetupError("missing required tool: go")
    local = build_dir / "probe.go"
    shutil.copyfile(source, local)
    cache = workdir / "go-probe-cache"
    cache.mkdir(parents=True, exist_ok=True)
    env = cbench.base_env({
        "GOCACHE": str(cache), "GOENV": "off", "GOFLAGS": "",
        "GOPROXY": "off", "GOTOOLCHAIN": "local", "GOTELEMETRY": "off",
        "CGO_ENABLED": "0",
    })
    cmd = [go, "build", "-trimpath", "-o", str(out), "probe.go"]
    return {"cmd": cmd, "cwd": build_dir, "env": env,
            "display": ["go", "build", "-trimpath", "-o", "<out>", "probe.go"]}
  if tool == "zig":
    zig = shutil.which("zig")
    if zig is None:
      raise SetupError("missing required tool: zig")
    cmd = [zig, "build-exe", str(source), "-O", "ReleaseFast", "-fstrip",
           f"-femit-bin={out}"]
    return {"cmd": cmd, "cwd": build_dir, "env": cbench.base_env({}),
            "display": ["zig", "build-exe", "<probe>", "-O", "ReleaseFast",
                        "-fstrip", "-femit-bin=<out>"]}
  raise SetupError(f"unsupported probe tool: {tool}")


def measure_allocation_probe(tool: str, workload: str, source: Path,
                             args: list[str], expected: bytes,
                             lang_bin: str, workdir: Path,
                             timeout: float) -> dict:
  """Build and run an untimed instrumented probe twice; parse alloc_bytes."""
  build_dir = workdir / "probe" / workload / tool
  if build_dir.exists():
    shutil.rmtree(build_dir)
  build_dir.mkdir(parents=True)
  out = build_dir / "probe"
  plan = build_probe_plan(tool, source, out, build_dir, lang_bin, workdir,
                          timeout)
  cbench.run_setup(plan["cmd"], plan["cwd"], plan["env"], timeout)
  if not out.is_file() or not os.access(out, os.X_OK):
    raise BenchFailure(f"allocation probe executable not found: {out.name}")
  outputs: list[bytes] = []
  for _ in range(2):
    try:
      proc = subprocess.run([str(out), *args], stdout=subprocess.PIPE,
                            stderr=subprocess.PIPE, timeout=timeout,
                            check=False)
    except (OSError, subprocess.TimeoutExpired) as exc:
      raise BenchFailure(f"allocation probe failed to run: {exc}") from exc
    if proc.returncode != 0:
      raise BenchFailure(
          f"allocation probe exited {proc.returncode}: "
          f"{proc.stderr.decode('utf-8', 'replace')[-500:]}")
    outputs.append(proc.stdout)
  if outputs[0] != outputs[1]:
    raise BenchFailure("allocation probe output is not deterministic")
  out_bytes = outputs[0]
  if not out_bytes.startswith(expected):
    raise BenchFailure(
        "allocation probe stdout prefix does not match expected workload output")
  rest = out_bytes[len(expected):]
  try:
    rest_text = rest.decode("ascii")
  except UnicodeDecodeError as exc:
    raise BenchFailure(f"allocation probe stats line is not ASCII: {exc}") from exc
  if not rest_text.startswith("alloc_bytes=") or not rest_text.endswith("\n"):
    raise BenchFailure(
        f"malformed allocation probe stats line: {rest_text!r}")
  value_text = rest_text[len("alloc_bytes="):-1]
  if not value_text.isdigit():
    raise BenchFailure(f"malformed allocation probe byte count: {value_text!r}")
  return {
      "ok": True,
      "command": plan["display"],
      "alloc_bytes": int(value_text),
      "method": ALLOC_BYTES_METHOD[tool],
      "deterministic_repeat": True,
      "output_matches_workload": True,
  }


def compile_launcher(workdir: Path) -> Path:
  gcc = shutil.which("gcc")
  if gcc is None:
    raise SetupError("missing required tool: gcc")
  source = HERE / "launcher.c"
  if not source.is_file():
    raise SetupError(f"missing measurement launcher source: {source}")
  out = workdir / "launcher"
  try:
    proc = subprocess.run(
        [gcc, "-std=c11", "-O2", "-static", "-Wall", "-Wextra", "-Werror",
         str(source), "-o", str(out)],
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
        timeout=60, check=False)
  except (OSError, subprocess.TimeoutExpired) as exc:
    raise SetupError(f"cannot compile measurement launcher: {exc}") from exc
  if proc.returncode != 0:
    raise SetupError(
        f"measurement launcher build failed (exit {proc.returncode}):\n"
        f"{proc.stdout[-2000:]}")
  if not out.is_file() or not os.access(out, os.X_OK):
    raise SetupError("measurement launcher was not produced")
  return out


def parse_launcher_metrics(text: str) -> dict:
  fields: dict[str, str] = {}
  for token in text.strip().split():
    if "=" not in token:
      raise BenchFailure(f"malformed launcher output: {text.strip()!r}")
    key, value = token.split("=", 1)
    fields[key] = value
  required = ("wall_ns", "user_ms", "sys_ms", "maxrss_kb", "exit", "timed_out")
  missing = [key for key in required if key not in fields]
  if missing:
    raise BenchFailure(
        f"launcher output missing {', '.join(missing)}: {text.strip()!r}")
  return {
      "wall_ms": round(int(fields["wall_ns"]) / 1e6, 3),
      "cpu_user_ms": round(float(fields["user_ms"]), 3),
      "cpu_sys_ms": round(float(fields["sys_ms"]), 3),
      "maxrss_kb": int(fields["maxrss_kb"]),
      "exit": int(fields["exit"]),
      "timed_out": fields["timed_out"] != "0",
  }


def measure_program(launcher: Path, out_file: Path, binary: Path,
                    args: list[str], expected: bytes, timeout: float) -> dict:
  timeout_ms = int(timeout * 1000) if timeout > 0 else 0
  try:
    proc = subprocess.run(
        [str(launcher), str(timeout_ms), str(out_file), str(binary), *args],
        stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
        timeout=timeout + 30, check=False)
  except (OSError, subprocess.TimeoutExpired) as exc:
    raise BenchFailure(f"measurement launcher failed: {exc}") from exc
  if proc.returncode != 0:
    detail = (proc.stderr or proc.stdout).strip()
    raise BenchFailure(
        f"measurement launcher exited {proc.returncode}: {detail[-500:]}")
  measured = parse_launcher_metrics(proc.stdout)
  captured = out_file.read_bytes() if out_file.is_file() else b""
  measured["output_matches"] = (measured["exit"] == 0
                                and not measured["timed_out"]
                                and captured == expected)
  measured["output_sha256"] = cbench.sha256_text(
      captured.decode("utf-8", "replace"))
  return measured


def summarize_timing(raw_runs: list[dict]) -> dict:
  walls = [r["wall_ms"] for r in raw_runs]
  cpus = [r["cpu_user_ms"] + r["cpu_sys_ms"] for r in raw_runs]
  rss = [float(r["maxrss_kb"]) for r in raw_runs]
  return {
      "wall_ms": cbench.summarize(walls),
      "cpu_ms": cbench.summarize(cpus),
      "maxrss_kb": cbench.summarize(rss),
  }


# ---------------------------------------------------------------------------
# Aggregation and budget evaluation
# ---------------------------------------------------------------------------


def geomean_or_none(values: list[float]) -> float | None:
  if not values or any(not math.isfinite(v) or v <= 0 for v in values):
    return None
  return round(math.exp(math.fsum(math.log(v) for v in values) / len(values)), 6)


def build_comparisons(workloads: list[str], results: dict) -> dict:
  comparisons: dict[str, dict] = {}
  for name in workloads:
    langs = results[name]["languages"]
    lang = langs.get("lang", {})
    if not lang.get("ok") or not lang.get("timing"):
      comparisons[name] = {}
      continue
    lang_wall = lang["timing"]["summary"]["wall_ms"]["median"]
    lang_rss = lang["timing"]["summary"]["maxrss_kb"]["median"]
    lang_release_size = lang["builds"]["release"]["binary_size_bytes"]
    lang_size_size = lang["builds"]["size"]["binary_size_bytes"]
    entry: dict[str, dict] = {}
    for tool in RIVALS:
      rival = langs.get(tool, {})
      if not rival.get("ok") or not rival.get("timing"):
        continue
      rival_wall = rival["timing"]["summary"]["wall_ms"]["median"]
      rival_rss = rival["timing"]["summary"]["maxrss_kb"]["median"]
      rival_release = rival["builds"]["release"]["binary_size_bytes"]
      rival_size = rival["builds"]["size"]["binary_size_bytes"]
      entry[tool] = {
          "wall_ratio_vs_lang": (round(rival_wall / lang_wall, 6)
                                 if lang_wall > 0 else 0.0),
          "rss_ratio_vs_lang": (round(lang_rss / rival_rss, 6)
                                if rival_rss > 0 else 0.0),
          "release_size_ratio_vs_lang": (round(lang_release_size / rival_release, 6)
                                         if rival_release > 0 else 0.0),
          "size_ratio_vs_lang": (round(lang_size_size / rival_size, 6)
                                 if rival_size > 0 else 0.0),
      }
      lang_alloc = lang.get("allocation_bytes")
      rival_alloc = rival.get("allocation_bytes")
      if (isinstance(lang_alloc, int) and isinstance(rival_alloc, int)
          and lang_alloc >= 0 and rival_alloc > 0):
        entry[tool]["alloc_bytes_ratio_vs_lang"] = round(
            lang_alloc / rival_alloc, 6)
    comparisons[name] = entry
  return comparisons


def build_aggregates(workloads: list[str], results: dict,
                     comparisons: dict) -> dict:
  wall_geo: dict[str, float | None] = {}
  rss_geo: dict[str, float | None] = {}
  size_geo: dict[str, float | None] = {}
  release_size_geo: dict[str, float | None] = {}
  alloc_bytes_geo: dict[str, float | None] = {}
  for tool in RIVALS:
    wall_vals: list[float] = []
    rss_vals: list[float] = []
    size_vals: list[float] = []
    rel_vals: list[float] = []
    alloc_vals: list[float] = []
    for name in workloads:
      comp = comparisons.get(name, {}).get(tool)
      if comp:
        wall_vals.append(comp["wall_ratio_vs_lang"])
        rss_vals.append(comp["rss_ratio_vs_lang"])
        size_vals.append(comp["size_ratio_vs_lang"])
        rel_vals.append(comp["release_size_ratio_vs_lang"])
        if "alloc_bytes_ratio_vs_lang" in comp:
          alloc_vals.append(comp["alloc_bytes_ratio_vs_lang"])
    wall_geo[tool] = geomean_or_none(wall_vals)
    rss_geo[tool] = geomean_or_none(rss_vals)
    size_geo[tool] = geomean_or_none(size_vals)
    release_size_geo[tool] = geomean_or_none(rel_vals)
    alloc_bytes_geo[tool] = geomean_or_none(alloc_vals)
  startup = {}
  for tool in TOOL_NAMES:
    res = results["hello"]["languages"].get(tool, {}) if "hello" in results else {}
    if res.get("ok") and res.get("timing"):
      startup[tool] = res["timing"]["summary"]["wall_ms"]["median"]
  return {
      "wall_ratio_geomean_vs": wall_geo,
      "rss_ratio_geomean_vs": rss_geo,
      "size_ratio_geomean_vs": size_geo,
      "release_size_ratio_geomean_vs": release_size_geo,
      "alloc_bytes_ratio_geomean_vs": alloc_bytes_geo,
      "startup_latency_ms": startup,
      "runtime_workloads": [n for n in workloads
                            if results[n]["category"] in ("runtime", "memory")],
  }


def load_budgets(path: Path) -> dict:
  if not path.is_file():
    raise SetupError(f"budgets file not found: {path}")
  try:
    data = tomllib.loads(path.read_text(encoding="utf-8"))
  except (OSError, tomllib.TOMLDecodeError) as exc:
    raise SetupError(f"cannot read budgets file {path}: {exc}") from exc
  if data.get("schema_version") != SCHEMA_VERSION:
    raise SetupError(f"{path}: schema_version must be {SCHEMA_VERSION}")
  runtime = data.get("runtime", {}).get("targets")
  memory = data.get("memory", {}).get("targets")
  size = data.get("size", {}).get("targets")
  if not isinstance(runtime, dict) or not isinstance(memory, dict) or not isinstance(size, dict):
    raise SetupError(f"{path}: missing runtime/memory/size targets")
  return {"runtime": runtime, "memory": memory, "size": size}


def receipts_workload_category(receipt: dict, name: str) -> str:
  return receipt.get("workloads", {}).get(name, {}).get("category", "")


def evaluate_budgets(receipt: dict, budgets: dict) -> dict:
  workloads = receipt["config"]["workloads"]
  comparisons = receipt["comparisons"]
  aggregates = receipt["aggregates"]

  def ratios_for(key: str, tool: str) -> list[float]:
    vals = []
    for name in workloads:
      entry = comparisons.get(name, {}).get(tool)
      if entry is not None and key in entry:
        vals.append(float(entry[key]))
    return vals

  rt = budgets["runtime"]
  wall_ratios = ratios_for("wall_ratio_vs_lang", "rustc")
  wall_geo = geomean_or_none(wall_ratios)
  losses = sum(1 for r in wall_ratios if r < 1.0 - TIE_EPS)
  loss_fraction = round(losses / len(workloads), 6) if workloads else 0.0
  rt_checks = {
      "all_measured": len(wall_ratios) == len(workloads),
      "min_ratio_every_benchmark": {
          "measured": min(wall_ratios) if wall_ratios else None,
          "limit": float(rt["min_ratio_every_benchmark"]),
          "ok": bool(wall_ratios) and len(wall_ratios) == len(workloads)
          and min(wall_ratios) >= float(rt["min_ratio_every_benchmark"]),
      },
      "min_geomean_ratio": {
          "measured": wall_geo,
          "limit": float(rt["min_geomean_ratio"]),
          "ok": wall_geo is not None and wall_geo >= float(rt["min_geomean_ratio"]),
      },
      "max_loss_fraction": {
          "measured": loss_fraction,
          "limit": float(rt["max_loss_fraction"]),
          "ok": loss_fraction <= float(rt["max_loss_fraction"]),
      },
  }
  rt_ok = all(v["ok"] if isinstance(v, dict) else v for k, v in rt_checks.items()
              if k != "all_measured") and rt_checks["all_measured"]

  mem = budgets["memory"]
  rss_ratios = ratios_for("rss_ratio_vs_lang", "rustc")
  rss_geo = geomean_or_none(rss_ratios)
  mem_checks = {
      "all_measured": len(rss_ratios) == len(workloads),
      "max_rss_geomean_ratio_vs_rust": {
          "measured": rss_geo,
          "limit": float(mem["max_rss_geomean_ratio_vs_rust"]),
          "ok": rss_geo is not None
          and rss_geo <= float(mem["max_rss_geomean_ratio_vs_rust"]),
      },
      "max_rss_any_benchmark_ratio": {
          "measured": max(rss_ratios) if rss_ratios else None,
          "limit": float(mem["max_rss_any_benchmark_ratio"]),
          "ok": bool(rss_ratios)
          and max(rss_ratios) <= float(mem["max_rss_any_benchmark_ratio"]),
      },
  }
  rss_ok = (all(v["ok"] if isinstance(v, dict) else v for k, v in mem_checks.items()
                if k != "all_measured")
            and mem_checks["all_measured"])
  memory_workloads = [
      n for n in workloads
      if receipts_workload_category(receipt, n) == "memory"
  ]
  alloc_ratios = ratios_for("alloc_bytes_ratio_vs_lang", "rustc")
  alloc_measured = (bool(memory_workloads)
                    and len(alloc_ratios) == len(memory_workloads))
  alloc_geo = geomean_or_none(alloc_ratios) if alloc_measured else None
  if "max_alloc_bytes_geomean_ratio_vs_rust" in mem:
    mem_checks["max_alloc_bytes_geomean_ratio_vs_rust"] = {
        "measured": alloc_geo,
        "limit": float(mem["max_alloc_bytes_geomean_ratio_vs_rust"]),
        "ok": alloc_geo is not None
        and alloc_geo <= float(mem["max_alloc_bytes_geomean_ratio_vs_rust"]),
    }
  unmeasured = []
  if "max_alloc_bytes_geomean_ratio_vs_rust" in mem and not alloc_measured:
    unmeasured.append("max_alloc_bytes_geomean_ratio_vs_rust")
  if "max_startup_allocations" in mem:
    unmeasured.append("max_startup_allocations")
  alloc_ok = ("max_alloc_bytes_geomean_ratio_vs_rust" not in mem
              or (alloc_measured
                  and mem_checks["max_alloc_bytes_geomean_ratio_vs_rust"]["ok"]))
  mem_ok = rss_ok and alloc_ok

  size = budgets["size"]
  hello_res = receipt["workloads"].get("hello", {}).get("languages", {}).get("lang", {})
  hello_size = None
  if hello_res.get("ok") and hello_res.get("builds", {}).get("size"):
    hello_size = hello_res["builds"]["size"]["binary_size_bytes"]
  size_checks = {
      "hello_freestanding_bytes": {
          "measured": hello_size,
          "limit": int(size["hello_freestanding_bytes"]),
          "ok": hello_size is not None
          and hello_size <= int(size["hello_freestanding_bytes"]),
      },
  }
  size_tool_keys = {
      "vs_zig_geomean_max": ("zig", "zig"),
      "vs_rust_geomean_max": ("rustc", "rust"),
      "vs_go_geomean_max": ("go", "go"),
  }
  for budget_key, (tool, label) in size_tool_keys.items():
    vals = ratios_for("size_ratio_vs_lang", tool)
    geo = geomean_or_none(vals)
    size_checks[f"size_geomean_ratio_vs_{label}"] = {
        "measured": geo,
        "limit": float(size[budget_key]),
        "ok": geo is not None and len(vals) == len(workloads)
        and geo <= float(size[budget_key]),
    }
  size_ok = all(v["ok"] for v in size_checks.values())

  runtime_claim = bool(rt_ok)
  memory_claim = bool(mem_ok and not unmeasured)
  size_claim = bool(size_ok)
  return {
      "ok": runtime_claim and memory_claim and size_claim,
      "runtime": {"ok": runtime_claim, "checks": rt_checks,
                  "ratios_vs_rust": wall_ratios},
      "memory": {"ok": memory_claim, "rss_ok": rss_ok, "alloc_ok": alloc_ok,
                 "checks": mem_checks, "ratios_vs_rust": rss_ratios,
                 "alloc_ratios_vs_rust": alloc_ratios,
                 "unmeasured": unmeasured},
      "size": {"ok": size_claim, "checks": size_checks},
      "superiority_claims": {
          "runtime": runtime_claim,
          "memory": memory_claim,
          "binary_size": size_claim,
      },
  }


# ---------------------------------------------------------------------------
# Pinned-host regression budgets (same-machine timing/allocation gate)
# ---------------------------------------------------------------------------


def resolve_regression_budgets_path(value: str) -> Path:
  if value:
    candidate = Path(value)
    if not candidate.is_absolute():
      cwd_candidate = Path.cwd() / candidate
      candidate = cwd_candidate if cwd_candidate.exists() else (
          REPO_ROOT / candidate)
    return candidate
  return DEFAULT_REGRESSION_BUDGETS


def load_regression_budgets(path: Path) -> dict:
  if not path.is_file():
    raise SetupError(f"regression budgets file not found: {path}")
  try:
    data = json.loads(path.read_text(encoding="utf-8"))
  except (OSError, json.JSONDecodeError) as exc:
    raise SetupError(f"cannot read regression budgets file {path}: {exc}") from exc
  if not isinstance(data, dict) or data.get("schema_version") != SCHEMA_VERSION:
    raise SetupError(
        f"{path}: regression budgets schema_version must be {SCHEMA_VERSION}")
  if data.get("kind") != "pinned-host-regression-budgets":
    raise SetupError(
        f"{path}: regression budgets kind must be "
        "'pinned-host-regression-budgets'")
  if data.get("claim_status") != "not-claimed":
    raise SetupError(
        f"{path}: claim_status must default to 'not-claimed' until a "
        "qualified host baseline passes")
  qual = data.get("qualified_host")
  if not isinstance(qual, dict):
    raise SetupError(f"{path}: missing qualified_host object")
  for key, typ in (("min_logical_cpus", int), ("min_memory_gib", float)):
    value = qual.get(key)
    if (not isinstance(value, (int, float)) or isinstance(value, bool)
        or not math.isfinite(float(value)) or float(value) <= 0):
      raise SetupError(f"{path}: qualified_host.{key} must be positive")
  if not isinstance(qual.get("require_host_fingerprint"), bool):
    raise SetupError(
        f"{path}: qualified_host.require_host_fingerprint must be boolean")
  thresholds = data.get("thresholds")
  if not isinstance(thresholds, dict):
    raise SetupError(f"{path}: missing thresholds object")
  required = (
      "max_wall_median_ratio",
      "max_wall_p95_ratio",
      "max_cpu_median_ratio",
      "max_rss_median_ratio",
      "max_variance_ratio",
      "max_alloc_bytes_ratio",
  )
  for key in required:
    if key not in thresholds:
      raise SetupError(f"{path}: thresholds missing required key '{key}'")
    value = thresholds[key]
    if (not isinstance(value, (int, float)) or isinstance(value, bool)
        or not math.isfinite(float(value)) or float(value) < 1.0):
      raise SetupError(
          f"{path}: thresholds.{key} must be finite and >= 1.0")
  return data


def evaluate_regression_host(host: dict, budgets: dict) -> dict:
  qual = budgets["qualified_host"]
  reasons: list[str] = []
  cpu_count = int(host.get("cpu_count") or 0)
  min_cpu = int(qual["min_logical_cpus"])
  if cpu_count < min_cpu:
    reasons.append(
        f"host has {cpu_count} logical CPUs; qualified host requires >= "
        f"{min_cpu}")
  mem = host.get("memory_gib")
  min_mem = float(qual["min_memory_gib"])
  if mem is None:
    reasons.append("host memory size unavailable; cannot qualify host")
  elif float(mem) < min_mem:
    reasons.append(
        f"host has {float(mem):.3f} GiB RAM; qualified host requires >= "
        f"{min_mem:.3f} GiB")
  if qual["require_host_fingerprint"] and not host.get("fingerprint_sha256"):
    reasons.append("host metadata lacks deterministic fingerprint_sha256")
  return {
      "qualified": not reasons,
      "reasons": reasons,
      "host_fingerprint": host.get("fingerprint_sha256"),
  }


def extract_runtime_regression_metrics(receipt: dict) -> tuple[dict, dict]:
  metrics: dict[str, dict] = {}
  allocs: dict[str, int] = {}
  for name in sorted(receipt.get("workloads", {})):
    languages = receipt["workloads"][name]["languages"]
    for tool in sorted(languages):
      res = languages[tool]
      if not res.get("ok"):
        raise SetupError(
            f"cannot record baseline: {name}/{tool} did not succeed")
      summary = res.get("timing", {}).get("summary")
      if not isinstance(summary, dict):
        raise SetupError(f"cannot record baseline: {name}/{tool} has no timing")
      entry: dict = {}
      for family in ("wall_ms", "cpu_ms", "maxrss_kb"):
        src = summary.get(family)
        if not isinstance(src, dict):
          raise SetupError(f"{name}/{tool}: missing summary {family}")
        entry[family] = {}
        for stat in ("median", "p95", "variance"):
          value = src.get(stat)
          if (not isinstance(value, (int, float)) or isinstance(value, bool)
              or not math.isfinite(float(value)) or float(value) < 0):
            raise SetupError(
                f"{name}/{tool}: summary {family}.{stat} invalid")
          entry[family][stat] = round(float(value), 6)
      metrics[f"{name}/{tool}"] = entry
      alloc = res.get("allocation_bytes")
      if isinstance(alloc, int) and alloc >= 0:
        allocs[f"{name}/{tool}"] = alloc
  if not metrics:
    raise SetupError("receipt contains no successful metrics for baseline")
  return metrics, allocs


def runtime_regression_baseline_document(receipt: dict, budgets: dict) -> dict:
  host = receipt["host"]
  host_qual = evaluate_regression_host(host, budgets)
  if not host_qual["qualified"]:
    raise SetupError(
        "refusing to record a pinned-host regression baseline on an "
        "unqualified host: " + "; ".join(host_qual["reasons"]))
  metrics, allocs = extract_runtime_regression_metrics(receipt)
  toolchains = {
      name: {
          "version": info.get("version"),
          "binary": info.get("binary"),
          "pinned": info.get("pinned"),
      } for name, info in sorted(receipt.get("tools", {}).items())
  }
  config = receipt["config"]
  return {
      "schema_version": SCHEMA_VERSION,
      "kind": "runtime-bench-regression-baseline",
      "benchmark": "runtime-bench",
      "update_command": (
          "python3 benchmarks/runtime/runtime_bench.py "
          "--write-regression-baseline PATH --quick"),
      "host": host,
      "host_fingerprint": host.get("fingerprint_sha256"),
      "toolchains": toolchains,
      "config": {
          "seed": receipt["seed"],
          "runs": config["runs"],
          "warmups": config["warmups"],
          "workloads": config["workloads"],
      },
      "fixtures": {
          name: receipt["fixtures"][name]["fixture_sha256"]
          for name in sorted(receipt.get("fixtures", {}))
      },
      "metrics": metrics,
      "allocation_bytes": allocs,
  }


def evaluate_runtime_regression(receipt: dict, baseline: dict,
                                budgets: dict) -> dict:
  if baseline.get("schema_version") != SCHEMA_VERSION:
    raise SetupError("regression baseline schema_version must be 1")
  if baseline.get("kind") != "runtime-bench-regression-baseline":
    raise SetupError(
        "regression baseline kind must be 'runtime-bench-regression-baseline'")
  host = receipt.get("host", {})
  host_qual = evaluate_regression_host(host, budgets)
  base_fp = baseline.get("host_fingerprint")
  current_fp = host.get("fingerprint_sha256")
  host_match = bool(base_fp) and base_fp == current_fp
  reasons: list[str] = list(host_qual["reasons"])
  if not host_match:
    reasons.append(
        "host fingerprint mismatch: baseline "
        f"{str(base_fp)[:16]} != current {str(current_fp)[:16]}")
  failures: list[str] = []
  checks: list[dict] = []
  thresholds = budgets["thresholds"]
  current_metrics, current_allocs = extract_runtime_regression_metrics(receipt)
  base_metrics = baseline.get("metrics")
  if not isinstance(base_metrics, dict) or not base_metrics:
    raise SetupError("regression baseline missing metrics object")
  for key in sorted(base_metrics):
    base = base_metrics[key]
    cur = current_metrics.get(key)
    if not isinstance(base, dict) or not isinstance(cur, dict):
      failures.append(f"{key}: missing current or baseline metric entry")
      checks.append({"key": key, "ok": False, "error": "missing metric"})
      continue
    key_ok = True
    factors = (
        ("wall_ms", "median", "max_wall_median_ratio"),
        ("wall_ms", "p95", "max_wall_p95_ratio"),
        ("cpu_ms", "median", "max_cpu_median_ratio"),
        ("maxrss_kb", "median", "max_rss_median_ratio"),
        ("wall_ms", "variance", "max_variance_ratio"),
    )
    for family, stat, budget_key in factors:
      try:
        base_val = float(base[family][stat])
        cur_val = float(cur[family][stat])
      except (KeyError, TypeError, ValueError) as exc:
        failures.append(f"{key}: malformed {family}.{stat}: {exc}")
        key_ok = False
        continue
      if base_val <= 0.0:
        if family == "wall_ms" and stat == "variance":
          continue
        failures.append(f"{key}: invalid baseline {family}.{stat}={base_val}")
        key_ok = False
        continue
      ratio = round(cur_val / base_val, 6)
      limit = float(thresholds[budget_key])
      ok = ratio <= limit
      checks.append({
          "key": key,
          "family": family,
          "stat": stat,
          "budget_key": budget_key,
          "baseline": round(base_val, 6),
          "current": round(cur_val, 6),
          "ratio": ratio,
          "limit": limit,
          "ok": ok,
      })
      if not ok:
        failures.append(
            f"{key}: {family}.{stat} regressed {base_val:.3f} -> "
            f"{cur_val:.3f} ({ratio:.3f}x > {limit:.3f}x)")
        key_ok = False
    if key_ok:
      checks.append({"key": key, "ok": True})
  base_allocs = baseline.get("allocation_bytes")
  if isinstance(base_allocs, dict):
    alloc_limit = float(thresholds["max_alloc_bytes_ratio"])
    for key in sorted(base_allocs):
      base_val = base_allocs[key]
      cur_val = current_allocs.get(key)
      if not isinstance(base_val, int) or base_val < 0 or cur_val is None:
        failures.append(f"{key}: missing allocation-byte measurement")
        checks.append({"key": key, "family": "allocation_bytes",
                       "ok": False, "error": "missing allocation metric"})
        continue
      ratio = round(cur_val / base_val, 6) if base_val > 0 else (
          0.0 if cur_val == 0 else float("inf"))
      ok = cur_val <= base_val * alloc_limit
      checks.append({
          "key": key,
          "family": "allocation_bytes",
          "stat": "exact",
          "budget_key": "max_alloc_bytes_ratio",
          "baseline": base_val,
          "current": cur_val,
          "ratio": ratio,
          "limit": alloc_limit,
          "ok": ok,
      })
      if not ok:
        failures.append(
            f"{key}: allocation_bytes regressed {base_val} -> {cur_val} "
            f"({ratio:.3f}x > {alloc_limit:.3f}x)")
  config_ok = True
  base_cfg = baseline.get("config", {})
  observed_cfg = {
      "seed": receipt.get("seed"),
      "runs": receipt["config"].get("runs"),
      "warmups": receipt["config"].get("warmups"),
      "workloads": receipt["config"].get("workloads"),
  }
  for field in ("seed", "runs", "warmups", "workloads"):
    if base_cfg.get(field) != observed_cfg[field]:
      config_ok = False
      failures.append(
          f"config.{field} mismatch: baseline {base_cfg.get(field)!r}, "
          f"current {observed_cfg[field]!r}")
  base_fixtures = baseline.get("fixtures", {})
  for name in sorted(receipt.get("fixtures", {})):
    if base_fixtures.get(name) != receipt["fixtures"][name]["fixture_sha256"]:
      config_ok = False
      failures.append(f"fixture {name} changed since baseline")
  base_tools = baseline.get("toolchains", {})
  for name, info in sorted(receipt.get("tools", {}).items()):
    expected = base_tools.get(name, {})
    if expected.get("version") != info.get("version"):
      config_ok = False
      failures.append(
          f"toolchain {name} version mismatch: baseline "
          f"{expected.get('version')!r}, current {info.get('version')!r}")
  baseline_ok = not failures and config_ok
  qualified = bool(host_qual["qualified"] and host_match)
  claimed = bool(qualified and baseline_ok)
  if not qualified:
    status = "not-claimed"
  elif baseline_ok:
    status = "passed"
  else:
    status = "failed"
  if not qualified:
    reasons.append(
        "pinned-host runtime regression gate has not passed on this host")
  reasons.extend(failures)
  return {
      "ok": bool(qualified and baseline_ok),
      "claimed": claimed,
      "status": status,
      "host_qualified": host_qual["qualified"],
      "host_match": host_match,
      "host_fingerprint": current_fp,
      "baseline_host_fingerprint": base_fp,
      "config_ok": config_ok,
      "checks": checks,
      "failures": failures,
      "reasons": reasons,
      "thresholds": thresholds,
  }


# ---------------------------------------------------------------------------
# Suite execution
# ---------------------------------------------------------------------------


def run_benchmark(args: argparse.Namespace) -> tuple[int, dict | None]:
  tools_spec = load_toolchains(
      Path(args.toolchains) if args.toolchains else DEFAULT_TOOLCHAINS)
  tool_status = probe_tools(tools_spec, args.lang_bin)
  if not tool_status["ok"]:
    for msg in tool_status["errors"]:
      print(f"runtime-bench: error: {msg}", file=sys.stderr)
    return 2, tool_status

  if args.workloads:
    requested = tuple(w.strip() for w in args.workloads.split(",") if w.strip())
    if not requested:
      raise SetupError("--workloads must name at least one workload")
    unknown = [w for w in requested if w not in WORKLOAD_NAMES]
    if unknown:
      raise SetupError(f"unknown workload(s): {', '.join(unknown)}")
    workloads = tuple(w for w in WORKLOAD_NAMES if w in requested)
  else:
    workloads = WORKLOAD_NAMES

  quick = bool(args.quick)
  preset = QUICK_PRESET if quick else STANDARD_PRESET
  runs = args.runs if args.runs is not None else preset["runs"]
  warmups = args.warmups if args.warmups is not None else preset["warmups"]
  if runs <= 0 or warmups < 0:
    raise SetupError("--runs must be positive and --warmups non-negative")
  if args.timeout <= 0:
    raise SetupError("--timeout must be positive")

  corpus = load_corpus(workloads)
  fixtures = {name: workload_fixture(name, args.seed, corpus[name])
              for name in workloads}
  budgets = load_budgets(Path(args.budgets) if args.budgets else DEFAULT_BUDGETS)

  workdir = Path(args.workdir) if args.workdir else REPO_ROOT / "build" / "runtime-bench"
  if not workdir.is_absolute():
    workdir = Path.cwd() / workdir
  if workdir.exists():
    if not workdir.is_dir():
      raise SetupError(f"workdir exists and is not a directory: {workdir}")
    shutil.rmtree(workdir)
  workdir.mkdir(parents=True)
  launcher = compile_launcher(workdir)
  out_file = workdir / "_stdout.tmp"

  results: dict[str, dict] = {}
  reasons: list[str] = []
  for name in workloads:
    manifest = corpus[name]
    fixture = fixtures[name]
    expected_bytes = fixture["expected_stdout"].encode("utf-8")
    workload_result: dict = {
        "category": manifest["category"],
        "description": manifest["description"],
        "iterations": fixture["iterations"],
        "allocations_per_run": fixture["allocations_per_run"],
        "args": fixture["args"],
        "expected_stdout": fixture["expected_stdout"],
        "expected_stdout_sha256": fixture["expected_stdout_sha256"],
        "fixture_sha256": fixture["fixture_sha256"],
        "allocation_bytes": {},
        "languages": {},
    }
    for tool in TOOL_NAMES:
      source = REPO_ROOT / manifest["sources"][tool]
      tool_res: dict = {
          "ok": False,
          "source": manifest["sources"][tool],
          "source_sha256": cbench.sha256_text(
              source.read_text(encoding="utf-8")),
          "expected_stdout_sha256": fixture["expected_stdout_sha256"],
          "builds": {},
      }
      try:
        for profile in PROFILES:
          built = build_one(tool, name, profile, source, args.lang_bin,
                            workdir, args.timeout)
          parity = verify_binary(
              workdir / "build" / name / profile / tool / "app",
              fixture["args"], expected_bytes, args.timeout)
          built["output_matches"] = parity["output_matches"]
          built["output_sha256"] = parity["output_sha256"]
          tool_res["builds"][profile] = built
          if profile == "release":
            raw_runs: list[dict] = []
            total = warmups + runs
            for idx in range(total):
              measured = measure_program(
                  launcher, out_file,
                  workdir / "build" / name / "release" / tool / "app",
                  fixture["args"], expected_bytes, args.timeout)
              if measured["timed_out"]:
                raise BenchFailure(
                    f"timed out after {args.timeout} s")
              if measured["exit"] != 0 or not measured["output_matches"]:
                raise BenchFailure(
                    f"timed run mismatch (exit {measured['exit']}, "
                    f"got sha {measured['output_sha256']}, "
                    f"expected sha {fixture['expected_stdout_sha256']})")
              if idx >= warmups:
                raw_runs.append(measured)
            tool_res["timing"] = {
                "runs": runs,
                "warmups": warmups,
                "raw_runs": raw_runs,
                "summary": summarize_timing(raw_runs),
            }
        if name in PROBE_WORKLOADS:
          probe_src = REPO_ROOT / manifest["probe_sources"][tool]
          probe = measure_allocation_probe(
              tool, name, probe_src, fixture["args"], expected_bytes,
              args.lang_bin, workdir, args.timeout)
          tool_res["allocation_probe"] = probe
          tool_res["allocation_bytes"] = probe["alloc_bytes"]
        tool_res["ok"] = True
      except (BenchFailure, SetupError) as exc:
        msg = f"{name}/{tool}: {exc}"
        reasons.append(msg)
        tool_res["error"] = str(exc)
      if "allocation_bytes" in tool_res:
        workload_result["allocation_bytes"][tool] = tool_res["allocation_bytes"]
      workload_result["languages"][tool] = tool_res
    results[name] = workload_result

  comparisons = build_comparisons(list(workloads), results)
  aggregates = build_aggregates(list(workloads), results, comparisons)
  parity_ok = all(
      res.get("ok")
      and all(b.get("output_matches") for b in res.get("builds", {}).values())
      and (not res.get("timing") or all(
          r.get("output_matches") for r in res["timing"]["raw_runs"]))
      for name in workloads
      for res in results[name]["languages"].values())
  workloads_ok = {
      name: all(res.get("ok") for res in results[name]["languages"].values())
      for name in workloads
  }
  fastest_wall: dict[str, str] = {}
  fastest_size: dict[str, str] = {}
  for name in workloads:
    ok_tools = [t for t in TOOL_NAMES
                if results[name]["languages"][t].get("ok")]
    if ok_tools:
      fastest_wall[name] = min(
          ok_tools,
          key=lambda t: (results[name]["languages"][t]["timing"]["summary"]
                         ["wall_ms"]["median"], t))
      size_tools = [t for t in ok_tools
                    if results[name]["languages"][t].get("builds", {}).get("size")]
      if size_tools:
        fastest_size[name] = min(
            size_tools,
            key=lambda t: (results[name]["languages"][t]["builds"]["size"]
                           ["binary_size_bytes"], t))
  ok = (not reasons and all(workloads_ok.values())
        and parity_ok and len(results) == len(workloads))
  receipt = {
      "schema_version": SCHEMA_VERSION,
      "kind": "runtime-bench",
      "ok": ok,
      "mode": "quick" if quick else "standard",
      "seed": args.seed,
      "config": {
          "runs": runs,
          "warmups": warmups,
          "workloads": list(workloads),
          "timeout_s": args.timeout,
      },
      "host": cbench.host_info(),
      "tools": tool_status["tools"],
      "fixtures": {
          name: {
              "args": fixtures[name]["args"],
              "iterations": fixtures[name]["iterations"],
              "fixture_sha256": fixtures[name]["fixture_sha256"],
              "expected_stdout": fixtures[name]["expected_stdout"],
              "expected_stdout_sha256": fixtures[name]["expected_stdout_sha256"],
          } for name in workloads
      },
      "corpus": {
          name: {
              "category": corpus[name]["category"],
              "sources": corpus[name]["sources"],
              "probe_sources": corpus[name]["probe_sources"],
          } for name in workloads
      },
      "workloads": results,
      "comparisons": comparisons,
      "aggregates": aggregates,
      "reasons": reasons,
  }
  budget_checks = evaluate_budgets(receipt, budgets)
  receipt["budget_checks"] = budget_checks
  receipt["status"] = {
      "schema_version": SCHEMA_VERSION,
      "kind": "runtime-bench-status",
      "ok": ok,
      "all_tools_available": all(
          tool_status["tools"][t]["available"] for t in TOOL_NAMES),
      "all_versions_pinned": all(
          tool_status["tools"][t]["pinned"] for t in TOOL_NAMES),
      "parity_ok": parity_ok,
      "workloads_ok": workloads_ok,
      "fastest_wall_tool": fastest_wall,
      "smallest_size_tool": fastest_size,
      "startup_latency_ms": aggregates["startup_latency_ms"],
      "allocation_bytes": {
          name: results[name]["allocation_bytes"]
          for name in workloads if results[name]["allocation_bytes"]
      },
      "allocation_probe_ok": all(
          results[name]["languages"][tool].get("allocation_probe", {}).get("ok")
          for name in workloads if name in PROBE_WORKLOADS
          for tool in TOOL_NAMES),
      "superiority_claims": budget_checks["superiority_claims"],
  }
  gate_ok = bool(budget_checks["ok"])
  receipt["gate"] = {"requested": bool(args.gate), "ok": gate_ok}
  ok = ok and (not args.gate or gate_ok)
  if args.write_regression_baseline:
    budgets_path = resolve_regression_budgets_path(args.regression_budgets)
    reg_budgets = load_regression_budgets(budgets_path)
    if not ok:
      raise SetupError("refusing to write regression baseline from a failed run")
    baseline_doc = runtime_regression_baseline_document(receipt, reg_budgets)
    baseline_path = Path(args.write_regression_baseline)
    if not baseline_path.is_absolute():
      baseline_path = Path.cwd() / baseline_path
    cbench.write_json(str(baseline_path), baseline_doc)
    receipt["regression_baseline"] = {
        "path": str(baseline_path),
        "written": True,
        "host_fingerprint": baseline_doc["host_fingerprint"],
        "metrics": len(baseline_doc["metrics"]),
        "budgets_sha256": cbench.sha256_file(budgets_path),
    }
  if args.regression_gate:
    budgets_path = resolve_regression_budgets_path(args.regression_budgets)
    reg_budgets = load_regression_budgets(budgets_path)
    baseline_path = Path(args.regression_gate)
    if not baseline_path.is_absolute():
      baseline_path = Path.cwd() / baseline_path
    if not baseline_path.is_file():
      raise SetupError(f"regression baseline not found: {baseline_path}")
    try:
      baseline = json.loads(baseline_path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
      raise SetupError(
          f"cannot read regression baseline {baseline_path}: {exc}") from exc
    gate = evaluate_runtime_regression(receipt, baseline, reg_budgets)
    gate["baseline"] = str(baseline_path)
    gate["budgets_file"] = str(budgets_path)
    gate["budgets_sha256"] = cbench.sha256_file(budgets_path)
    receipt["regression_gate"] = gate
    if not gate["ok"]:
      receipt["ok"] = False
      ok = False
    if gate["status"] == "not-claimed":
      raise SetupError("; ".join(gate["reasons"]))
  return (0 if ok else 1), receipt


def print_summary(receipt: dict) -> None:
  for name in receipt["config"]["workloads"]:
    print(f"[{name}]")
    langs = receipt["workloads"][name]["languages"]
    for tool in TOOL_NAMES:
      res = langs[tool]
      if not res.get("ok"):
        print(f"  {tool:6s} FAILED: {res.get('error', 'unknown error')}")
        continue
      rel = res["builds"]["release"]["binary_size_bytes"]
      siz = res["builds"]["size"]["binary_size_bytes"]
      summ = res["timing"]["summary"]
      alloc = res.get("allocation_bytes")
      alloc_text = f" allocB={alloc}" if isinstance(alloc, int) else ""
      print(
          f"  {tool:6s} wall={summ['wall_ms']['median']:.3f}ms "
          f"p95={summ['wall_ms']['p95']:.3f}ms "
          f"var={summ['wall_ms']['variance']:.3f} "
          f"rss={summ['maxrss_kb']['median']:.0f}KiB "
          f"bin={rel}/{siz}B{alloc_text}")
  verdict = "PASS" if receipt["ok"] else "FAIL"
  claims = receipt["budget_checks"]["superiority_claims"]
  print(f"runtime-bench: {verdict} "
        f"(seed={receipt['seed']}, ran={receipt['config']['runs']}, "
        f"workloads={','.join(receipt['config']['workloads'])})")
  print("budget claims: "
        f"runtime={claims['runtime']} memory={claims['memory']} "
        f"binary_size={claims['binary_size']}")
  if receipt["gate"]["requested"]:
    print(f"budget gate: {'PASS' if receipt['gate']['ok'] else 'FAIL'}")


def build_parser() -> argparse.ArgumentParser:
  ap = argparse.ArgumentParser(
      description="Reproducible runtime/memory/binary-size benchmark harness.",
      formatter_class=argparse.RawDescriptionHelpFormatter,
      epilog=__doc__)
  ap.add_argument("--status", action="store_true",
                  help="probe pinned toolchains and emit status JSON")
  ap.add_argument("--quick", action="store_true",
                  help="small CI preset (runs=5, warmups=1)")
  ap.add_argument("--seed", type=int, default=1)
  ap.add_argument("--runs", type=int, default=None)
  ap.add_argument("--warmups", type=int, default=None)
  ap.add_argument("--workloads", default="",
                  help="comma-separated subset of " + ",".join(WORKLOAD_NAMES))
  ap.add_argument("--timeout", type=float, default=120.0)
  ap.add_argument("--toolchains", default="")
  ap.add_argument("--budgets", default="")
  ap.add_argument("--lang-bin", default="build/lang")
  ap.add_argument("--workdir", default="")
  ap.add_argument("--gate", action="store_true",
                  help="fail unless all spec/budgets.toml targets are met")
  ap.add_argument("--write-regression-baseline", default="",
                  help="write a pinned-host regression baseline JSON from "
                       "this run (requires a qualified host)")
  ap.add_argument("--regression-gate", default="",
                  help="enforce pinned-host regression budgets against a "
                       "stored baseline JSON on the same host fingerprint")
  ap.add_argument("--regression-budgets", default="",
                  help="pinned-host regression budget/threshold config JSON")
  ap.add_argument("--json", default="",
                  help="write receipt (or status) JSON to this path")
  return ap


def main(argv: list[str]) -> int:
  args = build_parser().parse_args(argv)
  if args.status:
    try:
      tools_spec = load_toolchains(
          Path(args.toolchains) if args.toolchains else DEFAULT_TOOLCHAINS)
      status = probe_tools(tools_spec, args.lang_bin)
    except SetupError as exc:
      print(f"runtime-bench: error: {exc}", file=sys.stderr)
      return 2
    if args.json:
      cbench.write_json(args.json, status)
    else:
      print(json.dumps(status, indent=2, sort_keys=True))
    return 0 if status["ok"] else 2
  try:
    if args.regression_gate:
      budgets_path = resolve_regression_budgets_path(args.regression_budgets)
      reg_budgets = load_regression_budgets(budgets_path)
      baseline_path = Path(args.regression_gate)
      if not baseline_path.is_absolute():
        baseline_path = Path.cwd() / baseline_path
      if not baseline_path.is_file():
        raise SetupError(f"regression baseline not found: {baseline_path}")
      try:
        baseline = json.loads(baseline_path.read_text(encoding="utf-8"))
      except (OSError, json.JSONDecodeError) as exc:
        raise SetupError(
            f"cannot read regression baseline {baseline_path}: {exc}") from exc
      host = cbench.host_info()
      host_qual = evaluate_regression_host(host, reg_budgets)
      base_fp = baseline.get("host_fingerprint")
      cur_fp = host.get("fingerprint_sha256")
      if (not host_qual["qualified"] or not base_fp or base_fp != cur_fp):
        reasons = list(host_qual["reasons"])
        if not base_fp or base_fp != cur_fp:
          reasons.append(
              f"host fingerprint mismatch: baseline {str(base_fp)[:16]} != "
              f"current {str(cur_fp)[:16]}")
        raise SetupError(
            "pinned-host runtime regression gate not-claimed: "
            + "; ".join(reasons))
    rc, payload = run_benchmark(args)
  except SetupError as exc:
    print(f"runtime-bench: error: {exc}", file=sys.stderr)
    return 2
  if payload is None:
    print("runtime-bench: error: no receipt produced", file=sys.stderr)
    return 2
  if rc == 2:
    return 2
  if args.json:
    cbench.write_json(args.json, payload)
    print_summary(payload)
    if "regression_gate" in payload:
      gate = payload["regression_gate"]
      print(f"regression gate: {gate['status']} "
            f"(claimed={str(gate['claimed']).lower()}, "
            f"failures={len(gate['failures'])})")
  else:
    print(json.dumps(payload, indent=2, sort_keys=True))
  return rc


if __name__ == "__main__":
  raise SystemExit(main(sys.argv[1:]))
