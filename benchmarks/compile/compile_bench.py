#!/usr/bin/env python3
"""Reproducible compile-speed comparison harness (Lore vs C/Go/Rust).

Generates a deterministic small parity corpus in Lore, C, Go, and Rust,
compiles it with pinned toolchains, verifies exact stdout parity by running
each produced executable, and records wall time, CPU time, peak RSS, median,
p95, and variance in a schema-version-1 JSON receipt.

Toolchains are never silently skipped: a missing binary, unparsable version,
or pinned-version mismatch is a setup error (exit 2). A compile failure,
timeout, or output mismatch is a benchmark failure (exit 1) and still writes
the receipt.

`--scale` runs the compile-scale harness mode against a streaming synthetic
Lore package generator (`benchmarks/compile/scale_corpus.py`): clean,
incremental, root/import/whitespace edit scenarios, and an N-module parallel
scaling curve from 1 to available cores (capped at `--max-jobs`, hard ceiling
64), with median/p95/variance wall/CPU/peak-RSS receipts and byte-identical
artifact checks. A separate `--scale-gate` pinned-host mode evaluates
`scale_budgets.json` only on a host meeting its qualification requirements and
otherwise exits 2 with an explicit `claimed=false`/`not-claimed` status.
`--claim-status` prints that status document without running a build.

Subcommands/flags:
  compile_bench.py [run] [--quick] [--seed N] [--runs N] [--warmups N]
                   [--modules N] [--funcs-per-module N] [--toolchains FILE]
                   [--lang-bin PATH] [--workdir DIR] [--json PATH]
  compile_bench.py --scale [--scale-quick|--scale-full]
                   [--scale-modules N] [--scale-lines-per-module L]
                   [--scale-jobs J1,J2,...] [--max-jobs N] [--allow-large]
                   [--scale-gate] [--scale-budgets FILE] [--json PATH]
  compile_bench.py --claim-status [--scale-budgets FILE] [--json PATH]
  compile_bench.py --status [--toolchains FILE] [--lang-bin PATH] [--json PATH]
"""
from __future__ import annotations

import argparse
import hashlib
import json
import math
import os
import platform
import re
import shutil
import signal
import statistics
import subprocess
import sys
import time
from pathlib import Path

SCHEMA_VERSION = 1
HERE = Path(__file__).resolve().parent
REPO_ROOT = HERE.parents[1]
DEFAULT_TOOLCHAINS = HERE / "toolchains.json"
DEFAULT_SCALE_BUDGETS = HERE / "scale_budgets.json"
DEFAULT_REGRESSION_BUDGETS = HERE / "regression_budgets.json"
if str(HERE) not in sys.path:
  sys.path.insert(0, str(HERE))
import scale_corpus  # noqa: E402
HARNESS_DIR = REPO_ROOT / "benchmarks" / "harness"
if str(HARNESS_DIR) not in sys.path:
  sys.path.insert(0, str(HARNESS_DIR))
import hostmeta  # noqa: E402
SCENARIOS = (
    "single_clean",
    "single_warm",
    "single_incremental",
    "single_whitespace",
    "multi_clean",
    "multi_incremental",
    "multi_root_edit",
    "multi_import_edit",
)
# scenario -> (mode, needs_edit, timing_kind, edit_kind)
SCENARIO_KINDS = {
    "single_clean": ("single", False, "clean", "none"),
    "single_warm": ("single", False, "warm", "none"),
    "single_incremental": ("single", True, "incremental", "value"),
    "single_whitespace": ("single", True, "incremental", "whitespace"),
    "multi_clean": ("multi", False, "clean", "none"),
    "multi_incremental": ("multi", True, "incremental", "value"),
    "multi_root_edit": ("multi", True, "incremental", "root"),
    "multi_import_edit": ("multi", True, "incremental", "import"),
}
TOOL_NAMES = ("lang", "gcc", "clang", "go", "rustc", "cargo")
TOOL_FAMILY = {
    "lang": "lore",
    "gcc": "c",
    "clang": "c",
    "go": "go",
    "rustc": "rust",
    "cargo": "rust",
}
QUICK_PRESET = {"runs": 3, "warmups": 1, "modules": 4, "funcs_per_module": 2}
STANDARD_PRESET = {"runs": 5, "warmups": 1, "modules": 6, "funcs_per_module": 4}
SCALE_QUICK_PRESET = {
    "modules": 8,
    "lines_per_module": 400,
    "runs": 2,
    "warmups": 0,
}
SCALE_FULL_PRESET = {
    "modules": 4000,
    "lines_per_module": 25000,
    "runs": 1,
    "warmups": 0,
}
SCALE_SCENARIOS = (
    "clean",
    "incremental",
    "root_edit",
    "import_edit",
    "whitespace_edit",
)
SCALE_SCENARIO_EDITS = {
    "clean": "none",
    "incremental": "value",
    "root_edit": "root",
    "import_edit": "import",
    "whitespace_edit": "whitespace",
}
MAX_JOBS_CAP = 64
LARGE_SCALE_LOC_LIMIT = 5_000_000


class SetupError(Exception):
  """Bad input, missing/mismatched tool, or other setup problem (exit 2)."""


class BenchFailure(Exception):
  """Compile/parity failure while running the benchmark (exit 1)."""


class GateNotQualified(SetupError):
  """Pinned-host scale gate refused on this host or scale shape."""

  def __init__(self, message: str, status_doc: dict):
    super().__init__(message)
    self.status_doc = status_doc


def det_int(*parts: object) -> int:
  h = hashlib.sha256("|".join(str(p) for p in parts).encode("utf-8")).digest()
  return int.from_bytes(h[:8], "little")


def sha256_text(text: str) -> str:
  return hashlib.sha256(text.encode("utf-8")).hexdigest()


def host_info() -> dict:
  return hostmeta.host_metadata()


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
    raise SetupError(
        f"{path}: toolchains schema_version must be {SCHEMA_VERSION}")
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
  patterns = {
      "lang": r"^lang\s+(\S+)",
      "gcc": r"\(GCC\)\s+(\S+)",
      "clang": r"clang version\s+(\S+)",
      "go": r"go version\s+(\S+)",
      "rustc": r"rustc\s+(\S+)",
      "cargo": r"cargo\s+(\S+)",
  }
  match = re.search(patterns[name], output, re.MULTILINE)
  if match is None:
    raise SetupError(f"cannot parse version output for {name}: {output.splitlines()[:1]}")
  return match.group(1)


def resolve_lang_bin(value: str) -> Path:
  p = Path(value)
  if p.is_absolute():
    return p
  cwd_candidate = Path.cwd() / p
  if cwd_candidate.exists():
    return cwd_candidate
  return REPO_ROOT / p


def probe_tools(tools_spec: dict, lang_bin: str,
                names: tuple[str, ...] = TOOL_NAMES) -> dict:
  statuses: dict[str, dict] = {}
  errors: list[str] = []
  missing: list[str] = []
  mismatched: list[str] = []
  for name in names:
    if name not in tools_spec:
      raise SetupError(f"toolchains missing required entry '{name}'")
    spec = tools_spec[name]
    entry = {
        "binary": spec["binary"],
        "pinned_version": spec["pinned_version"],
    }
    if name == "lang":
      path = resolve_lang_bin(lang_bin)
      if not path.is_file() or not os.access(path, os.X_OK):
        entry.update({
            "available": False,
            "version": None,
            "pinned": False,
            "error": f"compiler binary not found: {lang_bin}",
        })
        statuses[name] = entry
        missing.append(name)
        errors.append(f"{name}: compiler binary not found: {lang_bin}")
        continue
      executable = str(path)
    else:
      found = shutil.which(spec["binary"])
      if found is None:
        entry.update({
            "available": False,
            "version": None,
            "pinned": False,
            "error": f"missing required tool: {spec['binary']}",
        })
        statuses[name] = entry
        missing.append(name)
        errors.append(f"{name}: missing required tool: {spec['binary']}")
        continue
      executable = found
    try:
      proc = subprocess.run(
          [executable, *spec["version_args"]],
          stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
          timeout=30, check=False)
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
  ok = not errors
  return {
      "schema_version": SCHEMA_VERSION,
      "kind": "compile-bench-status",
      "ok": ok,
      "tools": statuses,
      "missing": missing,
      "mismatched": mismatched,
      "errors": errors,
  }


# ---------------------------------------------------------------------------
# Deterministic parity corpus
# ---------------------------------------------------------------------------


def edit_step_index(mode: str, modules: int, funcs_per_module: int) -> int:
  if mode == "single":
    return 0
  return (modules - 1) * funcs_per_module


def step_consts(seed: int, index: int, mutate: bool) -> tuple[int, int, int, int, int]:
  a = det_int("a", seed, index) % 97 + 1
  b = det_int("b", seed, index) % 97 + 1
  c = det_int("c", seed, index) % 401 + 100
  d = det_int("d", seed, index) % 40 + 1
  e = det_int("e", seed, index) % 40 + 1
  if mutate:
    b += 1
  return a, b, c, d, e


def reference_output(seed: int, mode: str, modules: int,
                     funcs_per_module: int, edited: bool,
                     edit: str = "value") -> int:
  target = edit_step_index(mode, modules, funcs_per_module)
  x = det_int("input", seed) % 1000
  if edited and edit == "root":
    x = (x + 1) % 1000
  mutate_value = edited and edit == "value"
  mask = (1 << 64) - 1
  total = modules * funcs_per_module
  for index in range(total):
    a, b, c, d, e = step_consts(seed, index, mutate_value and index == target)
    y = (x + a) & mask
    y = (y ^ (y >> 7)) & mask
    y = (y + b) & mask
    if y > c:
      y = (y - d) & mask
    else:
      y = (y + e) & mask
    x = y
  return x


def _header(lang: str, seed: int, mode: str) -> str:
  return (f"// generated by benchmarks/compile/compile_bench.py "
          f"lang={lang} seed={seed} mode={mode}\n")


def _root_rel(tool: str) -> str:
  family = TOOL_FAMILY[tool]
  if family == "lore":
    return "src/main.lore"
  if family == "c":
    return "src/main.c"
  if family == "go":
    return "src/main.go"
  return "src/main.rs"


def _apply_edit_variant(tool: str, mode: str, modules: int,
                        files: dict[str, str], edit: str) -> dict[str, str]:
  if edit == "whitespace":
    root = _root_rel(tool)
    files[root] = files[root] + "\n// whitespace-only edit\n"
    return files
  if edit != "import":
    return files
  if mode != "multi":
    raise BenchFailure("import edit requires a multi-module corpus")
  family = TOOL_FAMILY[tool]
  root = _root_rel(tool)
  text = files[root]
  if family == "lore":
    last = modules - 1
    needle = f"import part_{last};\n"
    if needle not in text:
      raise BenchFailure("lore root has no import line for import edit")
    text = text.replace(needle, needle + "import part_0 as import_edit;\n", 1)
  elif family == "c":
    old = "#include <stdint.h>\n#include <stdio.h>\n"
    new = "#include <stdio.h>\n#include <stdint.h>\n"
    if old not in text:
      raise BenchFailure("C root has no include block for import edit")
    text = text.replace(old, new, 1)
  elif family == "go":
    last = modules - 1
    old = f'import (\n\t"fmt"\n\t"compilebench/part{last}"\n)'
    new = f'import (\n\t"compilebench/part{last}"\n\t"fmt"\n)'
    if old not in text:
      raise BenchFailure("Go root has no import block for import edit")
    text = text.replace(old, new, 1)
  else:
    if modules >= 2:
      a = "mod part_0;\n"
      b = "mod part_1;\n"
      if a not in text or b not in text:
        raise BenchFailure("Rust root has no module declarations for import edit")
      text = text.replace(a + b, b + a, 1)
    else:
      old = "mod part_0;\n"
      if old not in text:
        raise BenchFailure("Rust root has no module declaration for import edit")
      text = text.replace(old, "#[allow(dead_code)] mod part_0;\n", 1)
  files[root] = text
  return files


def generated_files(tool: str, mode: str, seed: int, modules: int,
                    funcs_per_module: int, edited: bool,
                    edit: str = "value") -> dict[str, str]:
  family = TOOL_FAMILY[tool]
  total = modules * funcs_per_module
  target = edit_step_index(mode, modules, funcs_per_module)
  init = det_int("input", seed) % 1000
  if edited and edit == "root":
    init = (init + 1) % 1000
  mutate_value = edited and edit == "value"
  constants = [
      step_consts(seed, i, mutate_value and i == target)
      for i in range(total)
  ]
  files: dict[str, str] = {}
  if family == "lore":
    files.update(_lore_files(seed, mode, modules, funcs_per_module, init,
                             constants, edited))
  elif family == "c":
    files.update(_c_files(seed, mode, modules, funcs_per_module, init,
                          constants, edited))
  elif family == "go":
    files.update(_go_files(seed, mode, modules, funcs_per_module, init,
                           constants, edited))
  else:
    files.update(_rust_files(seed, mode, modules, funcs_per_module, init,
                             constants, edited))
  if edited and edit in ("whitespace", "import"):
    files = _apply_edit_variant(tool, mode, modules, files, edit)
  return files


def _lore_step(index: int, c: tuple[int, int, int, int, int]) -> str:
  a, b, threshold, d, e = c
  return (
      f"fn step_{index}(x: u64) -> u64 {{\n"
      f"  u64 y = x;\n"
      f"  y = y + {a};\n"
      f"  y = y ^ (y >> 7);\n"
      f"  y = y + {b};\n"
      f"  if (y > {threshold}) {{\n"
      f"    y = y - {d};\n"
      f"  }} else {{\n"
      f"    y = y + {e};\n"
      f"  }}\n"
      f"  return y;\n"
      f"}}\n"
  )


def _lore_files(seed: int, mode: str, modules: int, funcs_per_module: int,
                init: int, constants: list[tuple[int, int, int, int, int]],
                edited: bool) -> dict[str, str]:
  total = modules * funcs_per_module
  if mode == "single":
    out = [_header("lore", seed, mode)]
    for i in range(total):
      out.append(_lore_step(i, constants[i]))
    out.append("fn run_all(x: u64) -> u64 {\n")
    out.append("  u64 y = x;\n")
    for i in range(total):
      out.append(f"  y = step_{i}(y);\n")
    out.append("  return y;\n")
    out.append("}\n")
    out.append("fn main() -> i32 {\n")
    out.append(f"  print_u64(run_all({init}));\n")
    out.append("  print_nl();\n")
    out.append("  return 0;\n")
    out.append("}\n")
    return {"src/main.lore": "".join(out)}
  files: dict[str, str] = {}
  for m in range(modules):
    out = [_header("lore", seed, f"multi/part_{m}")]
    if m > 0:
      out.append(f"import part_{m - 1};\n")
    start = m * funcs_per_module
    for i in range(start, start + funcs_per_module):
      out.append(_lore_step(i, constants[i]))
    out.append(f"pub fn run_{m}(x: u64) -> u64 {{\n")
    out.append("  u64 y = x;\n")
    if m > 0:
      out.append(f"  y = part_{m - 1}::run_{m - 1}(y);\n")
    for i in range(start, start + funcs_per_module):
      out.append(f"  y = step_{i}(y);\n")
    out.append("  return y;\n")
    out.append("}\n")
    files[f"src/part_{m}.lore"] = "".join(out)
  last = modules - 1
  out = [_header("lore", seed, "multi/main")]
  out.append(f"import part_{last};\n")
  out.append("fn main() -> i32 {\n")
  out.append(f"  print_u64(part_{last}::run_{last}({init}));\n")
  out.append("  print_nl();\n")
  out.append("  return 0;\n")
  out.append("}\n")
  files["src/main.lore"] = "".join(out)
  return files


def _c_step(index: int, c: tuple[int, int, int, int, int]) -> str:
  a, b, threshold, d, e = c
  return (
      f"static uint64_t step_{index}(uint64_t x) {{\n"
      f"  uint64_t y = x;\n"
      f"  y = y + UINT64_C({a});\n"
      f"  y = y ^ (y >> 7);\n"
      f"  y = y + UINT64_C({b});\n"
      f"  if (y > UINT64_C({threshold})) {{\n"
      f"    y = y - UINT64_C({d});\n"
      f"  }} else {{\n"
      f"    y = y + UINT64_C({e});\n"
      f"  }}\n"
      f"  return y;\n"
      f"}}\n"
  )


def _c_files(seed: int, mode: str, modules: int, funcs_per_module: int,
             init: int, constants: list[tuple[int, int, int, int, int]],
             edited: bool) -> dict[str, str]:
  total = modules * funcs_per_module
  if mode == "single":
    out = [_header("c", seed, mode)]
    out.append("#include <stdint.h>\n#include <stdio.h>\n\n")
    for i in range(total):
      out.append(_c_step(i, constants[i]))
      out.append("\n")
    out.append("static uint64_t run_all(uint64_t x) {\n  uint64_t y = x;\n")
    for i in range(total):
      out.append(f"  y = step_{i}(y);\n")
    out.append("  return y;\n}\n\n")
    out.append("int main(void) {\n")
    out.append(f"  printf(\"%llu\\n\", (unsigned long long)run_all(UINT64_C({init})));\n")
    out.append("  return 0;\n}\n")
    return {"src/main.c": "".join(out)}
  files: dict[str, str] = {}
  for m in range(modules):
    out = [_header("c", seed, f"multi/part_{m}")]
    out.append("#include <stdint.h>\n")
    if m > 0:
      out.append(f"extern uint64_t run_{m - 1}(uint64_t);\n")
    out.append("\n")
    start = m * funcs_per_module
    for i in range(start, start + funcs_per_module):
      out.append(_c_step(i, constants[i]))
      out.append("\n")
    out.append(f"uint64_t run_{m}(uint64_t x) {{\n  uint64_t y = x;\n")
    if m > 0:
      out.append(f"  y = run_{m - 1}(y);\n")
    for i in range(start, start + funcs_per_module):
      out.append(f"  y = step_{i}(y);\n")
    out.append("  return y;\n}\n")
    files[f"src/part_{m}.c"] = "".join(out)
  last = modules - 1
  out = [_header("c", seed, "multi/main")]
  out.append("#include <stdint.h>\n#include <stdio.h>\n\n")
  out.append(f"extern uint64_t run_{last}(uint64_t);\n\n")
  out.append("int main(void) {\n")
  out.append(f"  printf(\"%llu\\n\", (unsigned long long)run_{last}(UINT64_C({init})));\n")
  out.append("  return 0;\n}\n")
  files["src/main.c"] = "".join(out)
  return files


def _go_step(index: int, c: tuple[int, int, int, int, int]) -> str:
  a, b, threshold, d, e = c
  return (
      f"func step{index}(x uint64) uint64 {{\n"
      f"\ty := x\n"
      f"\ty = y + {a}\n"
      f"\ty = y ^ (y >> 7)\n"
      f"\ty = y + {b}\n"
      f"\tif y > {threshold} {{\n"
      f"\t\ty = y - {d}\n"
      f"\t}} else {{\n"
      f"\t\ty = y + {e}\n"
      f"\t}}\n"
      f"\treturn y\n"
      f"}}\n"
  )


def _go_files(seed: int, mode: str, modules: int, funcs_per_module: int,
              init: int, constants: list[tuple[int, int, int, int, int]],
              edited: bool) -> dict[str, str]:
  total = modules * funcs_per_module
  if mode == "single":
    out = [_header("go", seed, mode)]
    out.append("package main\n\nimport \"fmt\"\n\n")
    for i in range(total):
      out.append(_go_step(i, constants[i]))
      out.append("\n")
    out.append("func runAll(x uint64) uint64 {\n\ty := x\n")
    for i in range(total):
      out.append(f"\ty = step{i}(y)\n")
    out.append("\treturn y\n}\n\n")
    out.append("func main() {\n")
    out.append(f"\tfmt.Println(runAll({init}))\n")
    out.append("}\n")
    return {
        "src/go.mod": "module compilebench\n\ngo 1.23\n",
        "src/main.go": "".join(out),
    }
  files: dict[str, str] = {
      "src/go.mod": "module compilebench\n\ngo 1.23\n",
  }
  for m in range(modules):
    out = [_header("go", seed, f"multi/part{m}")]
    out.append(f"package part{m}\n\n")
    if m > 0:
      out.append(f"import \"compilebench/part{m - 1}\"\n\n")
    start = m * funcs_per_module
    for i in range(start, start + funcs_per_module):
      out.append(_go_step(i, constants[i]))
      out.append("\n")
    out.append("func Run(x uint64) uint64 {\n\ty := x\n")
    if m > 0:
      out.append(f"\ty = part{m - 1}.Run(y)\n")
    for i in range(start, start + funcs_per_module):
      out.append(f"\ty = step{i}(y)\n")
    out.append("\treturn y\n}\n")
    files[f"src/part{m}/part{m}.go"] = "".join(out)
  last = modules - 1
  out = [_header("go", seed, "multi/main")]
  out.append("package main\n\n")
  out.append(f"import (\n\t\"fmt\"\n\t\"compilebench/part{last}\"\n)\n\n")
  out.append("func main() {\n")
  out.append(f"\tfmt.Println(part{last}.Run({init}))\n")
  out.append("}\n")
  files["src/main.go"] = "".join(out)
  return files


def _rust_step(index: int, c: tuple[int, int, int, int, int]) -> str:
  a, b, threshold, d, e = c
  return (
      f"fn step_{index}(x: u64) -> u64 {{\n"
      f"    let mut y = x;\n"
      f"    y = y + {a};\n"
      f"    y = y ^ (y >> 7);\n"
      f"    y = y + {b};\n"
      f"    if y > {threshold} {{\n"
      f"        y = y - {d};\n"
      f"    }} else {{\n"
      f"        y = y + {e};\n"
      f"    }}\n"
      f"    y\n"
      f"}}\n"
  )


def _rust_files(seed: int, mode: str, modules: int, funcs_per_module: int,
                init: int, constants: list[tuple[int, int, int, int, int]],
                edited: bool) -> dict[str, str]:
  total = modules * funcs_per_module
  if mode == "single":
    out = [_header("rust", seed, mode)]
    for i in range(total):
      out.append(_rust_step(i, constants[i]))
      out.append("\n")
    out.append("fn run_all(x: u64) -> u64 {\n    let mut y = x;\n")
    for i in range(total):
      out.append(f"    y = step_{i}(y);\n")
    out.append("    y\n}\n\n")
    out.append("fn main() {\n")
    out.append(f"    println!(\"{{}}\", run_all({init}));\n")
    out.append("}\n")
    return {"src/main.rs": "".join(out)}
  files: dict[str, str] = {}
  for m in range(modules):
    out = [_header("rust", seed, f"multi/part_{m}")]
    if m > 0:
      out.append(f"use crate::part_{m - 1};\n\n")
    start = m * funcs_per_module
    for i in range(start, start + funcs_per_module):
      out.append(_rust_step(i, constants[i]))
      out.append("\n")
    out.append(f"pub fn run_{m}(x: u64) -> u64 {{\n    let mut y = x;\n")
    if m > 0:
      out.append(f"    y = part_{m - 1}::run_{m - 1}(y);\n")
    for i in range(start, start + funcs_per_module):
      out.append(f"    y = step_{i}(y);\n")
    out.append("    y\n}\n")
    files[f"src/part_{m}.rs"] = "".join(out)
  last = modules - 1
  out = [_header("rust", seed, "multi/main")]
  for m in range(modules):
    out.append(f"mod part_{m};\n")
  out.append("\nfn main() {\n")
  out.append(f"    println!(\"{{}}\", part_{last}::run_{last}({init}));\n")
  out.append("}\n")
  files["src/main.rs"] = "".join(out)
  return files


def corpus_hash(files: dict[str, str]) -> str:
  h = hashlib.sha256()
  for rel in sorted(files):
    h.update(rel.encode("utf-8") + b"\0")
    h.update(files[rel].encode("utf-8") + b"\0")
  return h.hexdigest()


def source_lines(files: dict[str, str]) -> int:
  return sum(len(text.splitlines()) for text in files.values())


def write_files(base: Path, files: dict[str, str]) -> None:
  for rel in sorted(files):
    path = base / rel
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(files[rel], encoding="utf-8", newline="\n")


def apply_edit(base: Path, original: dict[str, str], edited: dict[str, str]) -> list[str]:
  changed = [rel for rel in sorted(original) if original[rel] != edited.get(rel)]
  for rel in changed:
    (base / rel).write_text(edited[rel], encoding="utf-8", newline="\n")
  if not changed:
    raise BenchFailure("generated edit changed no source files")
  return changed


# ---------------------------------------------------------------------------
# Measurement
# ---------------------------------------------------------------------------


def measure_command(cmd: list[str], cwd: Path, env: dict[str, str],
                    timeout: float) -> dict:
  t0 = time.perf_counter_ns()
  proc = subprocess.Popen(
      cmd, cwd=str(cwd), env=env, stdout=subprocess.DEVNULL,
      stderr=subprocess.DEVNULL, start_new_session=True)
  deadline = t0 + int(timeout * 1e9) if timeout > 0 else 0
  status = None
  ru = None
  while True:
    pid, st, usage = os.wait4(proc.pid, os.WNOHANG)
    if pid == proc.pid:
      status, ru = st, usage
      break
    if deadline and time.perf_counter_ns() > deadline:
      try:
        os.killpg(proc.pid, signal.SIGKILL)
      except ProcessLookupError:
        pass
      try:
        os.wait4(proc.pid, 0)
      except ChildProcessError:
        pass
      proc.returncode = -9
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
  proc.returncode = code
  return {
      "wall_ms": round(wall_ns / 1e6, 3),
      "cpu_user_ms": round(ru.ru_utime * 1000.0, 3),
      "cpu_sys_ms": round(ru.ru_stime * 1000.0, 3),
      "maxrss_kb": int(ru.ru_maxrss),
      "exit": code,
      "timed_out": False,
  }


def run_setup(cmd: list[str], cwd: Path, env: dict[str, str],
              timeout: float) -> None:
  try:
    proc = subprocess.run(
        cmd, cwd=str(cwd), env=env, stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT, text=True, timeout=timeout, check=False)
  except (OSError, subprocess.TimeoutExpired) as exc:
    raise BenchFailure(f"setup command failed: {cmd[0]}: {exc}") from exc
  if proc.returncode != 0:
    raise BenchFailure(
        f"setup command exited {proc.returncode}: {' '.join(cmd)}\n"
        f"{proc.stdout[-2000:]}")


def percentile_nearest_rank(sorted_values: list[float], pct: float) -> float:
  if not sorted_values:
    return 0.0
  rank = max(1, math.ceil(pct * len(sorted_values)))
  return float(sorted_values[min(len(sorted_values) - 1, rank - 1)])


def summarize(values: list[float]) -> dict:
  if not values:
    return {"median": 0.0, "p95": 0.0, "variance": 0.0, "stdev": 0.0,
            "min": 0.0, "max": 0.0}
  ordered = sorted(float(v) for v in values)
  variance = statistics.variance(ordered) if len(ordered) >= 2 else 0.0
  stdev = statistics.stdev(ordered) if len(ordered) >= 2 else 0.0
  return {
      "median": round(float(statistics.median(ordered)), 3),
      "p95": round(percentile_nearest_rank(ordered, 0.95), 3),
      "variance": round(float(variance), 3),
      "stdev": round(float(stdev), 3),
      "min": round(ordered[0], 3),
      "max": round(ordered[-1], 3),
  }


def base_env(overrides: dict[str, str]) -> dict[str, str]:
  env = dict(os.environ)
  env["LC_ALL"] = "C"
  env.update(overrides)
  return env


def go_env(cache_dir: Path) -> dict[str, str]:
  return base_env({
      "GOCACHE": str(cache_dir),
      "GOENV": "off",
      "GOFLAGS": "",
      "GOPROXY": "off",
      "GOTOOLCHAIN": "local",
      "GOTELEMETRY": "off",
      "CGO_ENABLED": "0",
  })


def prepare_go_template(workdir: Path, go_bin: str, timeout: float) -> Path:
  template = workdir / "_go_cache_template"
  probe = workdir / "_go_probe"
  if template.exists():
    shutil.rmtree(template)
  if probe.exists():
    shutil.rmtree(probe)
  template.mkdir(parents=True)
  probe.mkdir(parents=True)
  (probe / "go.mod").write_text(
      "module compilebenchprobe\n\ngo 1.23\n", encoding="utf-8")
  (probe / "main.go").write_text(
      "package main\n\nimport \"fmt\"\n\nfunc main() {\n\tfmt.Println(1)\n}\n",
      encoding="utf-8")
  run_setup([go_bin, "build", "-buildvcs=false", "-o", "probe", "."],
            probe, go_env(template), timeout)
  return template


def copy_go_cache(template: Path, dest: Path) -> None:
  if dest.exists():
    shutil.rmtree(dest)
  shutil.copytree(template, dest)


def check_binary_output(binary: Path, expected: str, timeout: float) -> dict:
  if not binary.is_file() or not os.access(binary, os.X_OK):
    raise BenchFailure(f"compiled executable not found: {binary.name}")
  try:
    proc = subprocess.run([str(binary)], stdout=subprocess.PIPE,
                          stderr=subprocess.PIPE, timeout=timeout, check=False)
  except (OSError, subprocess.TimeoutExpired) as exc:
    raise BenchFailure(f"executing compiled program failed: {exc}") from exc
  got = proc.stdout
  want = expected.encode("utf-8")
  return {
      "exit": proc.returncode,
      "output_matches": proc.returncode == 0 and got == want,
      "output_sha256": hashlib.sha256(got).hexdigest(),
      "expected_sha256": hashlib.sha256(want).hexdigest(),
  }


def prepare_trial(
    tool: str, scenario: str, trial_dir: Path, original: dict[str, str],
    edited: dict[str, str], lang_bin: str, go_bin: str,
    go_template: Path | None, timeout: float,
    lang_jobs: int | None = None) -> dict:
  mode, needs_edit, timing_kind, _edit = SCENARIO_KINDS[scenario]
  if trial_dir.exists():
    shutil.rmtree(trial_dir)
  trial_dir.mkdir(parents=True)
  write_files(trial_dir, original)
  env = base_env({})
  if tool == "lang":
    root = "src/main.lore"
    app = trial_dir / "app"
    cmd = [str(resolve_lang_bin(lang_bin)), "build", root, "-o", "app"]
    display_cmd = ["<lang>", "build", root, "-o", "app"]
    if lang_jobs is not None:
      cmd += ["--jobs", str(lang_jobs)]
      display_cmd += ["--jobs", str(lang_jobs)]
    display_env: dict[str, str] = {}
    if timing_kind != "clean":
      run_setup(cmd, trial_dir, env, timeout)
      if needs_edit:
        apply_edit(trial_dir, original, edited)
    return {
        "cmd": cmd, "cwd": trial_dir, "env": env, "binary": app,
        "display_cmd": display_cmd, "display_env": display_env,
    }
  if tool in ("gcc", "clang"):
    compiler = shutil.which(tool)
    if compiler is None:
      raise SetupError(f"missing required tool: {tool}")
    app = trial_dir / "app"
    display_env = {}
    if mode == "single":
      cmd = [compiler, "-std=c11", "-O0", "src/main.c", "-o", "app"]
      display_cmd = [tool, "-std=c11", "-O0", "src/main.c", "-o", "app"]
      if timing_kind != "clean":
        run_setup(cmd, trial_dir, env, timeout)
        if needs_edit:
          apply_edit(trial_dir, original, edited)
      return {"cmd": cmd, "cwd": trial_dir, "env": env, "binary": app,
              "display_cmd": display_cmd, "display_env": display_env}
    sources = ["src/main.c"] + [f"src/part_{m}.c" for m in range(
        max(1, len([r for r in original if r.startswith("src/part_")]))) ]
    if timing_kind == "clean":
      cmd = [compiler, "-std=c11", "-O0", *sources, "-o", "app"]
      display_cmd = [tool, "-std=c11", "-O0", *sources, "-o", "app"]
      return {"cmd": cmd, "cwd": trial_dir, "env": env, "binary": app,
              "display_cmd": display_cmd, "display_env": display_env}
    for rel in sources:
      obj = rel[:-2] + ".o"
      run_setup([compiler, "-std=c11", "-O0", "-c", rel, "-o", obj],
                trial_dir, env, timeout)
    changed = apply_edit(trial_dir, original, edited) if needs_edit else []
    if len(changed) != 1:
      raise BenchFailure(
          f"{scenario}: expected one edited C source, got {changed}")
    changed_rel = changed[0]
    objects = [rel[:-2] + ".o" for rel in sources if rel != changed_rel]
    cmd = [compiler, "-std=c11", "-O0", changed_rel, *objects, "-o", "app"]
    display_cmd = [tool, "-std=c11", "-O0", changed_rel, *objects, "-o", "app"]
    return {"cmd": cmd, "cwd": trial_dir, "env": env, "binary": app,
            "display_cmd": display_cmd, "display_env": display_env}
  if tool == "go":
    proj = trial_dir / "src"
    cache = trial_dir / "gocache"
    if go_template is None:
      raise SetupError("missing Go cache template")
    copy_go_cache(go_template, cache)
    env = go_env(cache)
    cmd = [go_bin, "build", "-buildvcs=false", "-o", "../app", "."]
    display_cmd = ["go", "build", "-buildvcs=false", "-o", "../app", "."]
    display_env = {"GOCACHE": "<fresh-template-copy>", "GOPROXY": "off",
                   "GOTOOLCHAIN": "local", "CGO_ENABLED": "0"}
    if timing_kind != "clean":
      run_setup(cmd, proj, env, timeout)
      if needs_edit:
        apply_edit(trial_dir, original, edited)
    return {"cmd": cmd, "cwd": proj, "env": env, "binary": trial_dir / "app",
            "display_cmd": display_cmd, "display_env": display_env}
  if tool == "rustc":
    rustc = shutil.which("rustc")
    if rustc is None:
      raise SetupError("missing required tool: rustc")
    cmd = [rustc, "--edition=2021", "-C", "opt-level=0"]
    display_cmd = ["rustc", "--edition=2021", "-C", "opt-level=0"]
    if timing_kind != "clean":
      inc = trial_dir / "rust-incremental"
      cmd += ["-C", f"incremental={inc}"]
      display_cmd += ["-C", "incremental=<trial>/rust-incremental"]
    cmd += ["src/main.rs", "-o", "app"]
    display_cmd += ["src/main.rs", "-o", "app"]
    display_env = {}
    if timing_kind != "clean":
      run_setup(cmd, trial_dir, env, timeout)
      if needs_edit:
        apply_edit(trial_dir, original, edited)
    return {"cmd": cmd, "cwd": trial_dir, "env": env,
            "binary": trial_dir / "app", "display_cmd": display_cmd,
            "display_env": display_env}
  # cargo
  cargo = shutil.which("cargo")
  if cargo is None:
    raise SetupError("missing required tool: cargo")
  proj = trial_dir
  env = base_env({
      "CARGO_TERM_COLOR": "never",
      "CARGO_NET_OFFLINE": "true",
  })
  cmd = [cargo, "build", "--offline", "--quiet"]
  display_cmd = ["cargo", "build", "--offline", "--quiet"]
  display_env = {"CARGO_NET_OFFLINE": "true"}
  if timing_kind != "clean":
    run_setup(cmd, proj, env, timeout)
    if needs_edit:
      apply_edit(trial_dir, original, edited)
  return {"cmd": cmd, "cwd": proj, "env": env,
          "binary": proj / "target" / "debug" / "compile_bench",
          "display_cmd": display_cmd, "display_env": display_env}


def run_trial(
    tool: str, scenario: str, trial_dir: Path, original: dict[str, str],
    edited: dict[str, str], expected: str, lang_bin: str, go_bin: str,
    go_template: Path | None, timeout: float) -> tuple[dict, dict]:
  plan = prepare_trial(tool, scenario, trial_dir, original, edited, lang_bin,
                       go_bin, go_template, timeout)
  measured = measure_command(plan["cmd"], plan["cwd"], plan["env"], timeout)
  if measured["timed_out"]:
    raise BenchFailure(
        f"{scenario}/{tool}: timed out after {timeout} s: "
        f"{' '.join(plan['display_cmd'])}")
  if measured["exit"] != 0:
    detail = ""
    try:
      proc = subprocess.run(
          plan["cmd"], cwd=str(plan["cwd"]), env=plan["env"],
          stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
          timeout=timeout, check=False)
      detail = proc.stdout[-2000:]
    except (OSError, subprocess.TimeoutExpired) as exc:
      detail = f"(rerun failed: {exc})"
    raise BenchFailure(
        f"{scenario}/{tool}: compile exited {measured['exit']}: "
        f"{' '.join(plan['display_cmd'])}\n{detail}")
  parity = check_binary_output(plan["binary"], expected, timeout)
  measured.update({
      "output_sha256": parity["output_sha256"],
      "output_matches": parity["output_matches"],
  })
  if not parity["output_matches"]:
    raise BenchFailure(
        f"{scenario}/{tool}: output mismatch or nonzero exit "
        f"(exit {parity['exit']}, got sha {parity['output_sha256']}, "
        f"expected sha {parity['expected_sha256']})")
  meta = {
      "command": plan["display_cmd"],
      "env": plan["display_env"],
  }
  return measured, meta


def needs_cargo_files(files: dict[str, str]) -> dict[str, str]:
  manifest = (
      "[package]\n"
      "name = \"compile_bench\"\n"
      "version = \"0.1.0\"\n"
      "edition = \"2021\"\n\n"
      "[workspace]\n"
  )
  if "src/main.rs" in files:
    return {"Cargo.toml": manifest, **files}
  return files


def program_files(tool: str, mode: str, seed: int, modules: int,
                  funcs_per_module: int, edited: bool,
                  edit: str = "value") -> dict[str, str]:
  files = generated_files(tool, mode, seed, modules, funcs_per_module,
                          edited, edit)
  if tool == "cargo":
    files = needs_cargo_files(files)
  return files


def scaling_jobs(cpu_count: int, max_jobs: int) -> list[int]:
  """Deterministic 1..cap job list: powers of two plus the capped core count."""
  if cpu_count < 1:
    cpu_count = 1
  if max_jobs < 1 or max_jobs > MAX_JOBS_CAP:
    raise SetupError(
        f"--max-jobs must be between 1 and {MAX_JOBS_CAP}, got {max_jobs}")
  cap = min(cpu_count, max_jobs)
  jobs = [1]
  value = 2
  while value <= cap:
    jobs.append(value)
    value *= 2
  if jobs[-1] != cap:
    jobs.append(cap)
  return jobs


def parse_scale_jobs(value: str, available_cores: int) -> list[int]:
  if not value.strip():
    raise SetupError("--scale-jobs must be a non-empty comma-separated list")
  jobs: list[int] = []
  for token in value.split(","):
    token = token.strip()
    if not token:
      raise SetupError(f"empty entry in --scale-jobs: {value!r}")
    try:
      job = int(token)
    except ValueError as exc:
      raise SetupError(f"invalid --scale-jobs entry: {token!r}") from exc
    if job <= 0:
      raise SetupError(f"--scale-jobs entries must be positive, got {job}")
    if job > MAX_JOBS_CAP:
      raise SetupError(
          f"oversubscription refused: --scale-jobs entry {job} exceeds hard "
          f"cap {MAX_JOBS_CAP}")
    if job > available_cores:
      raise SetupError(
          f"oversubscription refused: --scale-jobs entry {job} exceeds "
          f"available cores {available_cores}")
    if jobs and job <= jobs[-1]:
      raise SetupError("--scale-jobs entries must be strictly increasing")
    jobs.append(job)
  if jobs[0] != 1:
    raise SetupError("--scale-jobs must start at 1 for a scaling curve")
  return jobs


def run_scaling(workdir: Path, seed: int, modules: int,
                funcs_per_module: int, lang_bin: str, timeout: float,
                runs: int, warmups: int, max_jobs: int) -> dict:
  cpu_count = os.cpu_count() or 1
  jobs_values = scaling_jobs(cpu_count, max_jobs)
  cap = min(cpu_count, max_jobs)
  original = program_files("lang", "multi", seed, modules, funcs_per_module,
                           False)
  expected = (f"{reference_output(seed, 'multi', modules, funcs_per_module, False)}"
              "\n")
  reasons: list[str] = []
  curve: list[dict] = []
  binary_hashes: set[str] = set()
  outputs_match = True
  for jobs in jobs_values:
    point: dict = {
        "jobs": jobs,
        "ok": False,
        "runs": runs,
        "warmups": warmups,
        "raw_runs": [],
    }
    raw_runs: list[dict] = []
    binary_hashes_for_job: set[str] = set()
    try:
      for idx in range(warmups + runs):
        trial_dir = workdir / "scaling" / f"jobs_{jobs}" / f"run_{idx}"
        plan = prepare_trial(
            "lang", "multi_clean", trial_dir, original, original, lang_bin,
            "go", None, timeout, lang_jobs=jobs)
        measured = measure_command(plan["cmd"], plan["cwd"], plan["env"],
                                   timeout)
        if measured["timed_out"]:
          raise BenchFailure(
              f"timed out after {timeout} s: {' '.join(plan['display_cmd'])}")
        if measured["exit"] != 0:
          raise BenchFailure(
              f"compile exited {measured['exit']}: "
              f"{' '.join(plan['display_cmd'])}")
        parity = check_binary_output(plan["binary"], expected, timeout)
        measured.update({
            "output_sha256": parity["output_sha256"],
            "output_matches": parity["output_matches"],
        })
        if not parity["output_matches"]:
          raise BenchFailure(
              f"output mismatch for --jobs {jobs} (got sha "
              f"{parity['output_sha256']}, expected {parity['expected_sha256']})")
        binary_sha = hashlib.sha256(plan["binary"].read_bytes()).hexdigest()
        binary_hashes_for_job.add(binary_sha)
        binary_hashes.add(binary_sha)
        if idx >= warmups:
          raw_runs.append(measured)
      walls = [r["wall_ms"] for r in raw_runs]
      cpus = [r["cpu_user_ms"] + r["cpu_sys_ms"] for r in raw_runs]
      rss = [float(r["maxrss_kb"]) for r in raw_runs]
      point.update({
          "ok": True,
          "command": plan["display_cmd"],
          "source_lines": source_lines(original),
          "summary": {
              "wall_ms": summarize(walls),
              "cpu_ms": summarize(cpus),
              "maxrss_kb": summarize(rss),
              "lines_per_second_median": (
                  round(source_lines(original) * 1000.0
                        / summarize(walls)["median"], 3)
                  if summarize(walls)["median"] > 0 else 0.0),
          },
          "raw_runs": raw_runs,
          "binary_sha256": sorted(binary_hashes_for_job),
          "output_matches": all(r["output_matches"] for r in raw_runs),
      })
      if not point["output_matches"]:
        outputs_match = False
    except (BenchFailure, SetupError) as exc:
      msg = f"scaling/jobs={jobs}: {exc}"
      reasons.append(msg)
      point["error"] = str(exc)
      point["raw_runs"] = raw_runs
    curve.append(point)
  binary_identical = len(binary_hashes) == 1 and all(
      len(set(p.get("binary_sha256", []))) == 1 for p in curve
      if p.get("ok"))
  if not binary_identical and not reasons:
    reasons.append("scaling: emitted executable bytes differ across --jobs values")
  all_points_ok = all(p.get("ok") for p in curve)
  ok = all_points_ok and binary_identical and outputs_match and not reasons
  last = curve[-1] if curve else {}
  parallel_build = {
      "jobs": jobs_values[-1] if jobs_values else 1,
      "modules": modules,
      "ok": bool(ok),
      "output_matches": outputs_match,
      "binary_identical_across_jobs": binary_identical,
      "binary_sha256": next(iter(binary_hashes)) if len(binary_hashes) == 1 else None,
      "summary": last.get("summary"),
      "raw_runs": last.get("raw_runs", []),
  }
  return {
      "ok": ok,
      "tool": "lang",
      "available_cores": cpu_count,
      "max_jobs": max_jobs,
      "capped_jobs": cap,
      "jobs": jobs_values,
      "modules": modules,
      "expected_stdout_sha256": sha256_text(expected),
      "parallel_build": parallel_build,
      "curve": curve,
      "binary_identical_across_jobs": binary_identical,
      "output_matches": outputs_match,
      "reasons": reasons,
  }


# ---------------------------------------------------------------------------
# Compile-scale mode: synthetic package corpus, budgets, claim status
# ---------------------------------------------------------------------------


def host_memory_gib() -> float | None:
  try:
    text = Path("/proc/meminfo").read_text(encoding="utf-8")
  except OSError:
    return None
  for line in text.splitlines():
    if line.startswith("MemTotal:"):
      parts = line.split()
      if len(parts) >= 2:
        try:
          return round(int(parts[1]) / (1024.0 * 1024.0), 3)
        except ValueError:
          return None
  return None


def scale_host_info() -> dict:
  return host_info()


def sha256_file(path: Path) -> str:
  h = hashlib.sha256()
  with path.open("rb") as fh:
    while True:
      chunk = fh.read(1 << 20)
      if not chunk:
        break
      h.update(chunk)
  return h.hexdigest()


def _is_finite_number(value: object) -> bool:
  return (isinstance(value, (int, float)) and not isinstance(value, bool)
          and math.isfinite(float(value)))


def _require_positive_int(obj: dict, key: str, where: str) -> int:
  value = obj.get(key)
  if type(value) is not int or value <= 0:
    raise SetupError(f"{where}: {key} must be a positive integer")
  return value


def _require_nonneg_number(obj: dict, key: str, where: str) -> float:
  value = obj.get(key)
  if not _is_finite_number(value) or float(value) < 0:
    raise SetupError(f"{where}: {key} must be a finite non-negative number")
  return float(value)


def display_path(path: Path) -> str:
  resolved = Path(path).resolve()
  try:
    return resolved.relative_to(REPO_ROOT.resolve()).as_posix()
  except ValueError:
    return str(path)


def resolve_scale_budgets_path(value: str) -> Path:
  if value:
    candidate = Path(value)
    if not candidate.is_absolute():
      cwd_candidate = Path.cwd() / candidate
      candidate = cwd_candidate if cwd_candidate.exists() else (
          REPO_ROOT / candidate)
    return candidate
  return DEFAULT_SCALE_BUDGETS


def load_scale_budgets(path: Path) -> dict:
  if not path.is_file():
    raise SetupError(f"scale budgets file not found: {path}")
  try:
    data = json.loads(path.read_text(encoding="utf-8"))
  except (OSError, json.JSONDecodeError) as exc:
    raise SetupError(f"cannot read scale budgets file {path}: {exc}") from exc
  if not isinstance(data, dict) or data.get("schema_version") != SCHEMA_VERSION:
    raise SetupError(
        f"{path}: scale budgets schema_version must be {SCHEMA_VERSION}")
  if data.get("kind") != "compile-scale-budgets":
    raise SetupError(f"{path}: scale budgets kind must be 'compile-scale-budgets'")
  if data.get("claim_status") != "not-claimed":
    raise SetupError(
        f"{path}: claim_status must default to 'not-claimed' until a "
        "qualified host gate passes")
  qual = data.get("qualified_host")
  if not isinstance(qual, dict):
    raise SetupError(f"{path}: missing qualified_host object")
  _require_positive_int(qual, "min_logical_cpus", f"{path}: qualified_host")
  _require_nonneg_number(qual, "min_memory_gib", f"{path}: qualified_host")
  if "host_fingerprint" in qual:
    fp = qual["host_fingerprint"]
    if not isinstance(fp, str) or len(fp) != 64:
      raise SetupError(
          f"{path}: qualified_host.host_fingerprint must be a 64-char "
          "SHA-256 hex digest")
    try:
      int(fp, 16)
    except ValueError as exc:
      raise SetupError(
          f"{path}: qualified_host.host_fingerprint must be hex") from exc
  req = data.get("required_scale")
  if not isinstance(req, dict):
    raise SetupError(f"{path}: missing required_scale object")
  req_modules = _require_positive_int(
      req, "modules", f"{path}: required_scale")
  req_lines = _require_positive_int(
      req, "lines_per_module", f"{path}: required_scale")
  req_loc = _require_positive_int(req, "target_loc", f"{path}: required_scale")
  req_jobs = _require_positive_int(req, "scaling_jobs", f"{path}: required_scale")
  req_max_jobs = _require_positive_int(
      req, "max_jobs", f"{path}: required_scale")
  if req_modules * req_lines != req_loc:
    raise SetupError(
        f"{path}: required_scale target_loc must equal "
        "modules * lines_per_module")
  if req_max_jobs > MAX_JOBS_CAP or req_jobs > req_max_jobs:
    raise SetupError(
        f"{path}: required_scale jobs exceed hard cap {MAX_JOBS_CAP}")
  scenarios = data.get("scenarios")
  if (not isinstance(scenarios, list)
      or tuple(scenarios) != SCALE_SCENARIOS):
    raise SetupError(
        f"{path}: scenarios must be {list(SCALE_SCENARIOS)}")
  thresholds = data.get("thresholds")
  if not isinstance(thresholds, dict):
    raise SetupError(f"{path}: missing thresholds object")
  required_thresholds = [
      *(f"{sc}_wall_ms_max" for sc in SCALE_SCENARIOS),
      *(f"{sc}_maxrss_kb_max" for sc in SCALE_SCENARIOS),
      "parallel_speedup_min",
  ]
  for key in required_thresholds:
    if key not in thresholds:
      raise SetupError(f"{path}: thresholds missing required key '{key}'")
    _require_nonneg_number(thresholds, key, f"{path}: thresholds")
  return data


def evaluate_host_qualification(host: dict, budgets: dict) -> dict:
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
  target_fp = qual.get("host_fingerprint")
  if target_fp is not None:
    observed_fp = host.get("fingerprint_sha256")
    if observed_fp != target_fp:
      reasons.append(
          f"host fingerprint {str(observed_fp)[:16]} does not match pinned "
          f"{target_fp[:16]}")
  return {
      "qualified": not reasons,
      "reasons": reasons,
      "min_logical_cpus": min_cpu,
      "min_memory_gib": min_mem,
      "host_fingerprint": target_fp,
  }


def claim_status_document(budgets: dict, budgets_path: Path,
                          host: dict, gate_requested: bool = False,
                          extra_reasons: list[str] | None = None) -> dict:
  qual = evaluate_host_qualification(host, budgets)
  reasons = list(qual["reasons"])
  if extra_reasons:
    reasons.extend(extra_reasons)
  if not qual["qualified"]:
    reasons.append(
        "pinned-host compile-scale gate has not been run on a qualified host")
  else:
    reasons.append(
        "pinned-host compile-scale gate has not passed on this host")
  max_jobs_req = budgets["required_scale"]["max_jobs"]
  return {
      "schema_version": SCHEMA_VERSION,
      "kind": "compile-scale-claim-status",
      "claimed": False,
      "status": "not-claimed",
      "gate_requested": gate_requested,
      "host_qualified": qual["qualified"],
      "host": host,
      "budgets": {
          "file": display_path(budgets_path),
          "sha256": sha256_file(budgets_path),
          "schema_version": budgets["schema_version"],
          "kind": budgets["kind"],
      },
      "requirements": {
          "min_logical_cpus": qual["min_logical_cpus"],
          "min_memory_gib": qual["min_memory_gib"],
          "required_scale": budgets["required_scale"],
          "thresholds": budgets["thresholds"],
          "max_jobs_cap": max_jobs_req,
      },
      "reasons": reasons,
  }


def evaluate_scale_claim(scenarios: dict, scaling: dict, config: dict,
                         budgets: dict, host: dict) -> dict:
  qual = evaluate_host_qualification(host, budgets)
  checks: list[dict] = []
  reasons: list[str] = list(qual["reasons"])
  thresholds = budgets["thresholds"]

  req = budgets["required_scale"]
  scale_match = (
      config["modules"] == req["modules"]
      and config["lines_per_module"] == req["lines_per_module"]
      and config["target_loc"] == req["target_loc"]
      and config["max_jobs"] == req["max_jobs"]
  )
  checks.append({
      "kind": "required_scale",
      "ok": scale_match,
      "required_modules": req["modules"],
      "required_lines_per_module": req["lines_per_module"],
      "required_target_loc": req["target_loc"],
      "required_max_jobs": req["max_jobs"],
      "observed_modules": config["modules"],
      "observed_lines_per_module": config["lines_per_module"],
      "observed_target_loc": config["target_loc"],
      "observed_max_jobs": config["max_jobs"],
  })
  if not scale_match:
    reasons.append(
        "pinned-host gate requires the configured 100M-LOC scale shape "
        f"({req['modules']} modules x {req['lines_per_module']} lines, "
        f"max_jobs={req['max_jobs']})")

  for scenario in SCALE_SCENARIOS:
    result = scenarios.get(scenario, {})
    ok_scenario = bool(result.get("ok"))
    if not ok_scenario:
      reasons.append(f"scenario {scenario} did not complete successfully")
    wall = (result.get("summary", {}).get("wall_ms", {}).get("median")
            if ok_scenario else None)
    limit = float(thresholds[f"{scenario}_wall_ms_max"])
    passed = ok_scenario and wall is not None and float(wall) <= limit
    checks.append({
        "kind": "scenario_wall_ms",
        "scenario": scenario,
        "budget_key": f"{scenario}_wall_ms_max",
        "measured": round(float(wall), 3) if wall is not None else None,
        "limit": limit,
        "ok": passed,
    })
    if not passed and ok_scenario:
      reasons.append(
          f"{scenario} median wall {float(wall):.3f} ms exceeds {limit:.3f} ms")
    rss_key = f"{scenario}_maxrss_kb_max"
    if rss_key in thresholds:
      rss = (result.get("summary", {}).get("maxrss_kb", {}).get("median")
             if ok_scenario else None)
      rss_limit = float(thresholds[rss_key])
      rss_ok = ok_scenario and rss is not None and float(rss) <= rss_limit
      checks.append({
          "kind": "scenario_maxrss_kb",
          "scenario": scenario,
          "budget_key": rss_key,
          "measured": round(float(rss), 3) if rss is not None else None,
          "limit": rss_limit,
          "ok": rss_ok,
      })
      if not rss_ok and ok_scenario:
        reasons.append(
            f"{scenario} median peak RSS {float(rss):.0f} KiB exceeds "
            f"{rss_limit:.0f} KiB")

  jobs = scaling.get("jobs", [])
  points = {p.get("jobs"): p for p in scaling.get("curve", []) if p.get("ok")}
  req_jobs = int(req["scaling_jobs"])
  jobs_ok = 1 in points and req_jobs in jobs
  if not jobs_ok:
    reasons.append(
        f"scaling curve missing required jobs 1 or {req_jobs}")
  speedup = None
  if jobs_ok and req_jobs in points:
    walls = {}
    for job in (1, req_jobs):
      walls[job] = points[job].get("summary", {}).get("wall_ms", {}).get(
          "median")
    if walls[1] and walls[req_jobs] and float(walls[req_jobs]) > 0:
      speedup = float(walls[1]) / float(walls[req_jobs])
  speed_limit = float(thresholds["parallel_speedup_min"])
  speed_ok = speedup is not None and speedup >= speed_limit
  checks.append({
      "kind": "parallel_speedup",
      "budget_key": "parallel_speedup_min",
      "jobs": req_jobs,
      "measured": round(speedup, 3) if speedup is not None else None,
      "limit": speed_limit,
      "ok": speed_ok,
  })
  if not speed_ok:
    if speedup is None:
      reasons.append(
          f"parallel speedup at {req_jobs} jobs could not be measured")
    else:
      reasons.append(
          f"parallel speedup {speedup:.3f}x at {req_jobs} jobs is below "
          f"{speed_limit:.3f}x")
  identity_ok = bool(
      scaling.get("binary_identical_across_jobs")
      and scaling.get("output_matches"))
  checks.append({
      "kind": "scaling_artifact_identity",
      "ok": identity_ok,
  })
  if not identity_ok:
    reasons.append("scaling outputs/artifacts are not byte-identical")
  all_checks_ok = all(c["ok"] for c in checks)
  claimed = bool(qual["qualified"] and all_checks_ok)
  if claimed:
    status = "passed"
    reasons = []
  elif qual["qualified"]:
    status = "failed"
  else:
    status = "not-claimed"
  return {
      "host_qualified": qual["qualified"],
      "host_reasons": qual["reasons"],
      "checks": checks,
      "ok": all_checks_ok,
      "claimed": claimed,
      "status": status,
      "reasons": reasons,
  }


# ---------------------------------------------------------------------------
# Pinned-host regression budgets (same-machine timing/value no-regression gate)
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
  _require_positive_int(qual, "min_logical_cpus", f"{path}: qualified_host")
  _require_nonneg_number(qual, "min_memory_gib", f"{path}: qualified_host")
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
  )
  for key in required:
    if key not in thresholds:
      raise SetupError(f"{path}: thresholds missing required key '{key}'")
    value = _require_nonneg_number(thresholds, key, f"{path}: thresholds")
    if value < 1.0:
      raise SetupError(
          f"{path}: thresholds.{key} must be >= 1.0 (regression ratio)")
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


def _metric_subset(entry: dict) -> dict:
  out: dict = {}
  for family in ("wall_ms", "cpu_ms", "maxrss_kb"):
    src = entry.get(family)
    if not isinstance(src, dict):
      raise SetupError(f"missing summary family '{family}'")
    out[family] = {}
    for stat in ("median", "p95", "variance"):
      value = src.get(stat)
      if not _is_finite_number(value) or float(value) < 0:
        raise SetupError(f"summary {family}.{stat} must be a finite non-negative number")
      out[family][stat] = round(float(value), 6)
  return out


def extract_compile_regression_metrics(receipt: dict) -> dict:
  metrics: dict[str, dict] = {}
  for scenario in sorted(receipt.get("scenarios", {})):
    tools = receipt["scenarios"][scenario]
    for tool in sorted(tools):
      res = tools[tool]
      if not res.get("ok") or not res.get("summary"):
        raise SetupError(f"cannot record baseline: {scenario}/{tool} did not succeed")
      metrics[f"{scenario}/{tool}"] = _metric_subset(res["summary"])
  scaling = receipt.get("scaling", {})
  for point in scaling.get("curve", []):
    if point.get("ok") and point.get("summary"):
      metrics[f"scaling/jobs_{point['jobs']}"] = _metric_subset(point["summary"])
  if not metrics:
    raise SetupError("receipt contains no successful metrics for baseline")
  return metrics


def compile_regression_baseline_document(receipt: dict, budgets: dict) -> dict:
  host = receipt["host"]
  host_qual = evaluate_regression_host(host, budgets)
  if not host_qual["qualified"]:
    raise SetupError(
        "refusing to record a pinned-host regression baseline on an "
        "unqualified host: " + "; ".join(host_qual["reasons"]))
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
      "kind": "compile-bench-regression-baseline",
      "benchmark": "compile-bench",
      "update_command": (
          "python3 benchmarks/compile/compile_bench.py "
          "--write-regression-baseline PATH --quick"),
      "host": host,
      "host_fingerprint": host.get("fingerprint_sha256"),
      "toolchains": toolchains,
      "config": {
          "seed": receipt["seed"],
          "runs": config["runs"],
          "warmups": config["warmups"],
          "modules": config["modules"],
          "funcs_per_module": config["funcs_per_module"],
      },
      "corpus": {
          "single_source_sha256": receipt["corpus"]["single_source_sha256"],
          "multi_source_sha256": receipt["corpus"]["multi_source_sha256"],
      },
      "metrics": extract_compile_regression_metrics(receipt),
  }


def evaluate_compile_regression(receipt: dict, baseline: dict,
                                budgets: dict) -> dict:
  if baseline.get("schema_version") != SCHEMA_VERSION:
    raise SetupError("regression baseline schema_version must be 1")
  if baseline.get("kind") != "compile-bench-regression-baseline":
    raise SetupError(
        "regression baseline kind must be 'compile-bench-regression-baseline'")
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
  checks: list[dict] = []
  failures: list[str] = []
  thresholds = budgets["thresholds"]
  current_metrics = extract_compile_regression_metrics(receipt)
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
    factors = (
        ("wall_ms", "median", "max_wall_median_ratio"),
        ("wall_ms", "p95", "max_wall_p95_ratio"),
        ("cpu_ms", "median", "max_cpu_median_ratio"),
        ("maxrss_kb", "median", "max_rss_median_ratio"),
        ("wall_ms", "variance", "max_variance_ratio"),
    )
    key_ok = True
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
  config_ok = True
  base_cfg = baseline.get("config", {})
  for field in ("seed", "runs", "warmups", "modules", "funcs_per_module"):
    if base_cfg.get(field) != receipt["config"].get(field):
      config_ok = False
      failures.append(
          f"config.{field} mismatch: baseline {base_cfg.get(field)!r}, "
          f"current {receipt['config'].get(field)!r}")
  base_corpus = baseline.get("corpus", {})
  for field in ("single_source_sha256", "multi_source_sha256"):
    if base_corpus.get(field) != receipt["corpus"].get(field):
      config_ok = False
      failures.append(f"corpus.{field} changed since baseline")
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
        "pinned-host compile regression gate has not passed on this host")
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


def clone_corpus_tree(source: Path, dest: Path) -> None:
  if dest.exists():
    shutil.rmtree(dest)
  dest.mkdir(parents=True)
  for path in sorted(source.rglob("*")):
    rel = path.relative_to(source)
    target = dest / rel
    if path.is_dir():
      target.mkdir(parents=True, exist_ok=True)
      continue
    target.parent.mkdir(parents=True, exist_ok=True)
    try:
      os.link(path, target)
    except OSError:
      shutil.copy2(path, target)


def scale_build_plan(trial_dir: Path, lang_bin: str, jobs: int) -> dict:
  lang = str(resolve_lang_bin(lang_bin))
  cmd = [lang, "build", "src/main.lore", "-o", "app", "--jobs", str(jobs)]
  display = ["<lang>", "build", "src/main.lore", "-o", "app",
             "--jobs", str(jobs)]
  return {
      "cmd": cmd,
      "display_cmd": display,
      "cwd": trial_dir,
      "env": base_env({}),
      "binary": trial_dir / "app",
  }


def run_scale_measured_build(plan: dict, expected: str, timeout: float,
                             label: str) -> tuple[dict, str]:
  measured = measure_command(plan["cmd"], plan["cwd"], plan["env"], timeout)
  if measured["timed_out"]:
    raise BenchFailure(
        f"{label}: timed out after {timeout} s: "
        f"{' '.join(plan['display_cmd'])}")
  if measured["exit"] != 0:
    detail = ""
    try:
      proc = subprocess.run(
          plan["cmd"], cwd=str(plan["cwd"]), env=plan["env"],
          stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
          timeout=timeout, check=False)
      detail = proc.stdout[-2000:]
    except (OSError, subprocess.TimeoutExpired) as exc:
      detail = f"(rerun failed: {exc})"
    raise BenchFailure(
        f"{label}: compile exited {measured['exit']}: "
        f"{' '.join(plan['display_cmd'])}\n{detail}")
  parity = check_binary_output(plan["binary"], expected, timeout)
  measured.update({
      "output_sha256": parity["output_sha256"],
      "output_matches": parity["output_matches"],
  })
  if not parity["output_matches"]:
    raise BenchFailure(
        f"{label}: output mismatch or nonzero exit (exit {parity['exit']}, "
        f"got sha {parity['output_sha256']}, expected sha "
        f"{parity['expected_sha256']})")
  binary_sha = sha256_file(plan["binary"])
  measured["binary_sha256"] = binary_sha
  return measured, binary_sha


def run_scale_benchmark(args: argparse.Namespace) -> tuple[int, dict]:
  budgets_path = resolve_scale_budgets_path(args.scale_budgets)
  budgets = load_scale_budgets(budgets_path)
  host = scale_host_info()
  gate_requested = bool(args.scale_gate)

  if args.scale_quick and args.scale_full:
    raise SetupError("--scale-quick and --scale-full are mutually exclusive")
  if args.scale_full and args.quick:
    raise SetupError("--scale-full cannot be combined with --quick")
  full = bool(args.scale_full)
  quick = not full
  preset = SCALE_FULL_PRESET if full else SCALE_QUICK_PRESET
  modules = (args.scale_modules if args.scale_modules is not None
             else preset["modules"])
  lines_per_module = (args.scale_lines_per_module
                      if args.scale_lines_per_module is not None
                      else preset["lines_per_module"])
  runs = args.runs if args.runs is not None else preset["runs"]
  warmups = args.warmups if args.warmups is not None else preset["warmups"]
  if runs <= 0 or warmups < 0:
    raise SetupError("--runs must be positive and --warmups non-negative")
  if args.timeout <= 0:
    raise SetupError("--timeout must be positive")
  if args.max_jobs <= 0 or args.max_jobs > MAX_JOBS_CAP:
    raise SetupError(
        f"--max-jobs must be between 1 and {MAX_JOBS_CAP}, got "
        f"{args.max_jobs}")
  try:
    scale_corpus.validate_shape(modules, lines_per_module)
  except scale_corpus.CorpusError as exc:
    raise SetupError(str(exc)) from exc
  target_loc = modules * lines_per_module
  if target_loc > LARGE_SCALE_LOC_LIMIT and not (
      full or args.allow_large):
    raise SetupError(
        f"refusing {target_loc} LOC compile-scale corpus above "
        f"{LARGE_SCALE_LOC_LIMIT} without --scale-full or --allow-large")
  available_cores = os.cpu_count() or 1
  if args.scale_jobs:
    jobs_values = parse_scale_jobs(args.scale_jobs, available_cores)
  else:
    jobs_values = scaling_jobs(available_cores, args.max_jobs)

  if gate_requested:
    extra_reasons: list[str] = []
    req = budgets["required_scale"]
    if (modules != req["modules"]
        or lines_per_module != req["lines_per_module"]
        or target_loc != req["target_loc"]
        or args.max_jobs != req["max_jobs"]
        or req["scaling_jobs"] not in jobs_values):
      extra_reasons.append(
          "pinned-host gate requires the configured scale shape "
          f"({req['modules']} modules x {req['lines_per_module']} lines, "
          f"max_jobs={req['max_jobs']}, jobs including {req['scaling_jobs']})")
    status_doc = claim_status_document(
        budgets, budgets_path, host, gate_requested=True,
        extra_reasons=extra_reasons)
    if not status_doc["host_qualified"] or extra_reasons:
      join = "; ".join(status_doc["reasons"])
      raise GateNotQualified(
          f"pinned-host compile-scale gate refused: {join}", status_doc)

  toolchains_path = (Path(args.toolchains) if args.toolchains
                     else DEFAULT_TOOLCHAINS)
  tools_spec = load_toolchains(toolchains_path)
  tool_status = probe_tools(tools_spec, args.lang_bin, names=("lang",))
  if not tool_status["ok"]:
    raise SetupError("; ".join(tool_status["errors"]))

  workdir = (Path(args.workdir) if args.workdir
             else REPO_ROOT / "build" / "compile-scale")
  if not workdir.is_absolute():
    workdir = Path.cwd() / workdir
  if workdir.exists():
    if not workdir.is_dir():
      raise SetupError(f"workdir exists and is not a directory: {workdir}")
    shutil.rmtree(workdir)
  workdir.mkdir(parents=True)

  base_dir = workdir / "base"
  try:
    corpus_meta = scale_corpus.write_corpus(
        base_dir, modules, lines_per_module, args.seed, edit="none")
  except scale_corpus.CorpusError as exc:
    raise SetupError(str(exc)) from exc

  spm = scale_corpus.steps_per_module(lines_per_module)
  base_output = scale_corpus.reference_output(
      args.seed, modules, lines_per_module, False)
  incremental_output = scale_corpus.reference_output(
      args.seed, modules, lines_per_module, True, "value")
  root_output = scale_corpus.reference_output(
      args.seed, modules, lines_per_module, True, "root")
  expected_outputs = {
      "clean": f"{base_output}\n",
      "incremental": f"{incremental_output}\n",
      "root_edit": f"{root_output}\n",
      "import_edit": f"{base_output}\n",
      "whitespace_edit": f"{base_output}\n",
  }
  edit_files = {
      "clean": [],
      "incremental": [f"src/part_{modules - 1}.lore"],
      "root_edit": ["src/main.lore"],
      "import_edit": ["src/main.lore"],
      "whitespace_edit": ["src/main.lore"],
  }
  source_lines = corpus_meta["source_lines"]

  scenarios_out: dict[str, dict] = {}
  reasons: list[str] = []
  for scenario in SCALE_SCENARIOS:
    edit = SCALE_SCENARIO_EDITS[scenario]
    expected = expected_outputs[scenario]
    result: dict = {
        "ok": False,
        "edit": edit,
        "changed_files": edit_files[scenario],
        "expected_stdout_sha256": sha256_text(expected),
        "source_lines": source_lines,
        "command": ["<lang>", "build", "src/main.lore", "-o", "app",
                    "--jobs", "1"],
        "env": {},
        "raw_runs": [],
    }
    raw_runs: list[dict] = []
    artifact_hashes: set[str] = set()
    try:
      for idx in range(warmups + runs):
        label = f"scale/{scenario}/run_{idx}"
        trial_dir = workdir / "trials" / scenario / f"run_{idx}"
        clone_corpus_tree(base_dir, trial_dir)
        plan = scale_build_plan(trial_dir, args.lang_bin, 1)
        if edit != "none":
          run_setup(plan["cmd"], plan["cwd"], plan["env"], args.timeout)
          try:
            changed = scale_corpus.apply_scale_edit(
                trial_dir, modules, lines_per_module, args.seed, edit)
          except scale_corpus.CorpusError as exc:
            raise BenchFailure(f"applying {edit} edit failed: {exc}") from exc
          if changed != edit_files[scenario]:
            raise BenchFailure(
                f"{scenario}: edit changed {changed}, expected "
                f"{edit_files[scenario]}")
        measured, binary_sha = run_scale_measured_build(
            plan, expected, args.timeout, label)
        artifact_hashes.add(binary_sha)
        if idx >= warmups:
          raw_runs.append(measured)
      walls = [r["wall_ms"] for r in raw_runs]
      cpus = [r["cpu_user_ms"] + r["cpu_sys_ms"] for r in raw_runs]
      rss = [float(r["maxrss_kb"]) for r in raw_runs]
      wall_summary = summarize(walls)
      artifact_identical = len(artifact_hashes) == 1
      if not artifact_identical:
        reasons.append(
            f"scale/{scenario}: emitted artifacts differ across runs")
      result.update({
          "ok": True,
          "runs": runs,
          "warmups": warmups,
          "summary": {
              "wall_ms": wall_summary,
              "cpu_ms": summarize(cpus),
              "maxrss_kb": summarize(rss),
              "lines_per_second_median": (
                  round(source_lines * 1000.0 / wall_summary["median"], 3)
                  if wall_summary["median"] > 0 else 0.0),
          },
          "raw_runs": raw_runs,
          "artifact_sha256": sorted(artifact_hashes),
          "artifact_identical": artifact_identical,
          "output_matches": all(r["output_matches"] for r in raw_runs),
      })
    except (BenchFailure, SetupError) as exc:
      msg = f"scale/{scenario}: {exc}"
      reasons.append(msg)
      result["error"] = str(exc)
      result["raw_runs"] = raw_runs
      result["artifact_sha256"] = sorted(artifact_hashes)
      result["artifact_identical"] = len(artifact_hashes) <= 1
      result["output_matches"] = bool(raw_runs) and all(
          r["output_matches"] for r in raw_runs)
    scenarios_out[scenario] = result

  curve: list[dict] = []
  binary_hashes: set[str] = set()
  outputs_match = True
  for jobs in jobs_values:
    point: dict = {
        "jobs": jobs,
        "ok": False,
        "runs": runs,
        "warmups": warmups,
        "raw_runs": [],
    }
    raw_runs = []
    job_binary_hashes: set[str] = set()
    try:
      for idx in range(warmups + runs):
        label = f"scale/scaling/jobs={jobs}/run_{idx}"
        trial_dir = workdir / "scaling" / f"jobs_{jobs}" / f"run_{idx}"
        clone_corpus_tree(base_dir, trial_dir)
        plan = scale_build_plan(trial_dir, args.lang_bin, jobs)
        measured, binary_sha = run_scale_measured_build(
            plan, expected_outputs["clean"], args.timeout, label)
        job_binary_hashes.add(binary_sha)
        binary_hashes.add(binary_sha)
        if idx >= warmups:
          raw_runs.append(measured)
      walls = [r["wall_ms"] for r in raw_runs]
      cpus = [r["cpu_user_ms"] + r["cpu_sys_ms"] for r in raw_runs]
      rss = [float(r["maxrss_kb"]) for r in raw_runs]
      point.update({
          "ok": True,
          "command": ["<lang>", "build", "src/main.lore", "-o", "app",
                      "--jobs", str(jobs)],
          "source_lines": source_lines,
          "summary": {
              "wall_ms": summarize(walls),
              "cpu_ms": summarize(cpus),
              "maxrss_kb": summarize(rss),
              "lines_per_second_median": (
                  round(source_lines * 1000.0
                        / summarize(walls)["median"], 3)
                  if summarize(walls)["median"] > 0 else 0.0),
          },
          "raw_runs": raw_runs,
          "binary_sha256": sorted(job_binary_hashes),
          "artifact_identical": len(job_binary_hashes) == 1,
          "output_matches": all(r["output_matches"] for r in raw_runs),
      })
      if not point["output_matches"]:
        outputs_match = False
      if len(job_binary_hashes) != 1:
        reasons.append(
            f"scale/scaling/jobs={jobs}: emitted artifacts differ across runs")
    except (BenchFailure, SetupError) as exc:
      msg = f"scale/scaling/jobs={jobs}: {exc}"
      reasons.append(msg)
      point["error"] = str(exc)
      point["raw_runs"] = raw_runs
      point["binary_sha256"] = sorted(job_binary_hashes)
      point["artifact_identical"] = len(job_binary_hashes) <= 1
      point["output_matches"] = bool(raw_runs) and all(
          r["output_matches"] for r in raw_runs)
    curve.append(point)

  binary_identical = len(binary_hashes) == 1 and all(
      len(set(p.get("binary_sha256", []))) == 1 for p in curve
      if p.get("ok"))
  if not binary_identical:
    reasons.append(
        "scale/scaling: emitted executable bytes differ across runs or jobs")
  all_points_ok = all(p.get("ok") for p in curve)
  scaling_ok = (all_points_ok and binary_identical and outputs_match
                and not any(r.startswith("scale/scaling") for r in reasons))
  last_point = curve[-1] if curve else {}
  parallel_build = {
      "jobs": jobs_values[-1] if jobs_values else 1,
      "modules": modules,
      "ok": scaling_ok,
      "output_matches": outputs_match,
      "binary_identical_across_jobs": binary_identical,
      "binary_sha256": (next(iter(binary_hashes))
                        if len(binary_hashes) == 1 else None),
      "summary": last_point.get("summary"),
      "raw_runs": last_point.get("raw_runs", []),
  }
  scaling = {
      "ok": scaling_ok,
      "tool": "lang",
      "available_cores": available_cores,
      "max_jobs": args.max_jobs,
      "capped_jobs": min(available_cores, args.max_jobs),
      "jobs": jobs_values,
      "modules": modules,
      "expected_stdout_sha256": sha256_text(expected_outputs["clean"]),
      "parallel_build": parallel_build,
      "curve": curve,
      "binary_identical_across_jobs": binary_identical,
      "output_matches": outputs_match,
      "oversubscribed": any(j > available_cores for j in jobs_values),
      "reasons": [r for r in reasons if r.startswith("scale/scaling")],
  }

  scenarios_ok = {sc: bool(scenarios_out[sc]["ok"])
                  for sc in SCALE_SCENARIOS}
  parity_ok = all(
      scenarios_out[sc]["ok"]
      and scenarios_out[sc]["output_matches"]
      and scenarios_out[sc]["artifact_identical"]
      for sc in SCALE_SCENARIOS)
  parity_ok = (parity_ok and scaling["output_matches"]
               and scaling["binary_identical_across_jobs"])
  measurement_ok = (not reasons and all(scenarios_ok.values())
                    and scaling["ok"] and parity_ok)

  config = {
      "modules": modules,
      "lines_per_module": lines_per_module,
      "target_loc": target_loc,
      "source_lines": source_lines,
      "steps_per_module": spm,
      "runs": runs,
      "warmups": warmups,
      "scenario_jobs": 1,
      "max_jobs": args.max_jobs,
      "available_cores": available_cores,
      "capped_jobs": min(available_cores, args.max_jobs),
      "jobs": jobs_values,
      "timeout_s": args.timeout,
      "gate_requested": gate_requested,
  }
  if gate_requested:
    claim = evaluate_scale_claim(
        scenarios_out, scaling, config, budgets, host)
    budgets_report = {
        "file": display_path(budgets_path),
        "sha256": sha256_file(budgets_path),
        "loaded": True,
        "gate_requested": True,
        "host_qualified": claim["host_qualified"],
        "claimed": claim["claimed"],
        "status": claim["status"],
        "checks": claim["checks"],
        "reasons": claim["reasons"],
    }
    if not claim["claimed"]:
      reasons.extend(claim["reasons"])
  else:
    claim = {
        "claimed": False,
        "status": "not-claimed",
        "host_qualified": evaluate_host_qualification(
            host, budgets)["qualified"],
        "reasons": [
            "measurement-only compile-scale run; pinned-host gate not "
            "requested"
        ],
    }
    budgets_report = {
        "file": display_path(budgets_path),
        "sha256": sha256_file(budgets_path),
        "loaded": True,
        "gate_requested": False,
        "host_qualified": claim["host_qualified"],
        "claimed": False,
        "status": "not-claimed",
        "checks": [],
        "reasons": ["pinned-host compile-scale gate not requested"],
    }
  ok = measurement_ok and (claim["claimed"] if gate_requested else True)
  receipt = {
      "schema_version": SCHEMA_VERSION,
      "kind": "compile-scale",
      "ok": ok,
      "measurement_ok": measurement_ok,
      "mode": "full" if full else ("quick" if quick else "custom"),
      "seed": args.seed,
      "config": config,
      "corpus": {
          "generator": "benchmarks/compile/scale_corpus.py",
          "corpus_sha256": corpus_meta["corpus_sha256"],
          "modules": modules,
          "lines_per_module": lines_per_module,
          "target_loc": target_loc,
          "source_lines": source_lines,
          "steps_per_module": spm,
          "files": corpus_meta["files"],
          "expected_stdout_sha256": {
              sc: sha256_text(expected_outputs[sc])
              for sc in SCALE_SCENARIOS
          },
          "expected_stdout": {
              sc: expected_outputs[sc] for sc in SCALE_SCENARIOS
          },
          "edit_files": edit_files,
      },
      "host": host,
      "tools": tool_status["tools"],
      "scenarios": scenarios_out,
      "scaling": scaling,
      "budgets": budgets_report,
      "claim": claim,
      "status": {
          "schema_version": SCHEMA_VERSION,
          "kind": "compile-scale-status",
          "ok": ok,
          "measurement_ok": measurement_ok,
          "all_tools_available": all(
              tool_status["tools"][t]["available"]
              for t in tool_status["tools"]),
          "all_versions_pinned": all(
              tool_status["tools"][t]["pinned"]
              for t in tool_status["tools"]),
          "parity_ok": parity_ok,
          "scenarios_ok": scenarios_ok,
          "scaling_ok": scaling["ok"],
          "host_qualified": budgets_report["host_qualified"],
          "claimed": claim["claimed"],
          "claim_status": claim["status"],
      },
      "reasons": reasons,
  }
  return (0 if ok else 1), receipt


def print_scale_summary(receipt: dict) -> None:
  for scenario in SCALE_SCENARIOS:
    res = receipt["scenarios"][scenario]
    if not res.get("ok"):
      print(f"[{scenario}] FAILED: {res.get('error', 'unknown error')}")
      continue
    summ = res["summary"]
    print(
        f"[{scenario}] median={summ['wall_ms']['median']:.3f}ms "
        f"p95={summ['wall_ms']['p95']:.3f}ms "
        f"var={summ['wall_ms']['variance']:.3f} "
        f"rss={summ['maxrss_kb']['median']:.0f}KiB "
        f"loc/s={summ['lines_per_second_median']:.0f} "
        f"identical={res['artifact_identical']}")
  scaling = receipt["scaling"]
  print(f"[scale-scaling {scaling['tool']} modules={scaling['modules']} "
        f"cores={scaling['available_cores']} cap={scaling['capped_jobs']}]")
  for point in scaling["curve"]:
    if not point.get("ok"):
      print(f"  jobs={point['jobs']} FAILED: "
            f"{point.get('error', 'unknown')}")
      continue
    summ = point["summary"]
    print(
        f"  jobs={point['jobs']:<2} median={summ['wall_ms']['median']:.3f}ms "
        f"p95={summ['wall_ms']['p95']:.3f}ms "
        f"var={summ['wall_ms']['variance']:.3f} "
        f"rss={summ['maxrss_kb']['median']:.0f}KiB "
        f"identical={point['artifact_identical']}")
  claim = receipt["claim"]
  print(f"claim: {claim['status']} (claimed={str(claim['claimed']).lower()}, "
        f"gate_requested={str(receipt['config']['gate_requested']).lower()}, "
        f"host_qualified={str(claim['host_qualified']).lower()})")
  verdict = "PASS" if receipt["ok"] else "FAIL"
  print(f"compile-scale: {verdict} "
        f"(seed={receipt['seed']}, "
        f"modules={receipt['config']['modules']}, "
        f"lines/module={receipt['config']['lines_per_module']}, "
        f"jobs={receipt['config']['jobs']})")


def run_benchmark(args: argparse.Namespace) -> tuple[int, dict | None]:
  toolchains_path = (Path(args.toolchains) if args.toolchains
                     else DEFAULT_TOOLCHAINS)
  tools_spec = load_toolchains(toolchains_path)
  tool_status = probe_tools(tools_spec, args.lang_bin)
  if not tool_status["ok"]:
    for msg in tool_status["errors"]:
      print(f"compile-bench: error: {msg}", file=sys.stderr)
    return 2, tool_status
  quick = bool(args.quick)
  preset = QUICK_PRESET if quick else STANDARD_PRESET
  runs = args.runs if args.runs is not None else preset["runs"]
  warmups = args.warmups if args.warmups is not None else preset["warmups"]
  modules = args.modules if args.modules is not None else preset["modules"]
  funcs_per_module = (args.funcs_per_module
                      if args.funcs_per_module is not None
                      else preset["funcs_per_module"])
  if runs <= 0 or warmups < 0:
    raise SetupError("--runs must be positive and --warmups non-negative")
  if modules <= 0 or funcs_per_module <= 0:
    raise SetupError("--modules and --funcs-per-module must be positive")
  if args.timeout <= 0:
    raise SetupError("--timeout must be positive")
  if args.max_jobs <= 0 or args.max_jobs > MAX_JOBS_CAP:
    raise SetupError(
        f"--max-jobs must be between 1 and {MAX_JOBS_CAP}, got "
        f"{args.max_jobs}")
  workdir = Path(args.workdir) if args.workdir else REPO_ROOT / "build" / "compile-bench"
  if not workdir.is_absolute():
    workdir = Path.cwd() / workdir
  if workdir.exists():
    if not workdir.is_dir():
      raise SetupError(f"workdir exists and is not a directory: {workdir}")
    shutil.rmtree(workdir)
  workdir.mkdir(parents=True)

  lang_bin_abs = resolve_lang_bin(args.lang_bin)
  go_bin = shutil.which("go")
  if go_bin is None:
    raise SetupError("missing required tool: go")
  go_template: Path | None = None
  try:
    go_template = prepare_go_template(workdir, go_bin, args.timeout)
  except BenchFailure as exc:
    raise SetupError(str(exc)) from exc

  edits_by_mode: dict[str, set[str]] = {"single": {"none"}, "multi": {"none"}}
  for scenario in SCENARIOS:
    mode, needs_edit, _timing_kind, edit = SCENARIO_KINDS[scenario]
    if needs_edit:
      edits_by_mode[mode].add(edit)
  files_cache: dict[tuple[str, str, str], dict[str, str]] = {}
  for tool in TOOL_NAMES:
    for mode in ("single", "multi"):
      for edit in sorted(edits_by_mode[mode]):
        files_cache[(tool, mode, edit)] = program_files(
            tool, mode, args.seed, modules, funcs_per_module,
            edit != "none", edit if edit != "none" else "value")

  expected_outputs: dict[str, str] = {}
  for scenario in SCENARIOS:
    mode, needs_edit, _timing_kind, edit = SCENARIO_KINDS[scenario]
    out = reference_output(
        args.seed, mode, modules, funcs_per_module, needs_edit,
        edit=edit if needs_edit else "value")
    expected_outputs[scenario] = f"{out}\n"

  scenarios_out: dict[str, dict] = {sc: {} for sc in SCENARIOS}
  reasons: list[str] = []
  for scenario in SCENARIOS:
    mode, needs_edit, _timing_kind, edit = SCENARIO_KINDS[scenario]
    expected = expected_outputs[scenario]
    for tool in sorted(TOOL_NAMES):
      original = files_cache[(tool, mode, "none")]
      edited = files_cache[(tool, mode, edit)] if needs_edit else original
      tool_result: dict = {
          "ok": False,
          "expected_stdout_sha256": sha256_text(expected),
          "source_lines": source_lines(original),
      }
      raw_runs: list[dict] = []
      try:
        total_iters = warmups + runs
        for idx in range(total_iters):
          trial_dir = workdir / "trials" / tool / scenario / f"run_{idx}"
          measured, meta = run_trial(
              tool, scenario, trial_dir, original, edited, expected,
              args.lang_bin, go_bin or "go", go_template, args.timeout)
          tool_result.setdefault("command", meta["command"])
          tool_result.setdefault("env", meta["env"])
          if idx >= warmups:
            raw_runs.append(measured)
        walls = [r["wall_ms"] for r in raw_runs]
        cpus = [r["cpu_user_ms"] + r["cpu_sys_ms"] for r in raw_runs]
        rss = [float(r["maxrss_kb"]) for r in raw_runs]
        wall_summary = summarize(walls)
        tool_result.update({
            "ok": True,
            "runs": runs,
            "warmups": warmups,
            "summary": {
                "wall_ms": wall_summary,
                "cpu_ms": summarize(cpus),
                "maxrss_kb": summarize(rss),
                "lines_per_second_median": (
                    round(source_lines(original) * 1000.0
                          / wall_summary["median"], 3)
                    if wall_summary["median"] > 0 else 0.0),
            },
            "raw_runs": raw_runs,
            "output_matches": all(r["output_matches"] for r in raw_runs),
        })
      except (BenchFailure, SetupError) as exc:
        msg = f"{scenario}/{tool}: {exc}"
        reasons.append(msg)
        tool_result["error"] = str(exc)
        tool_result["raw_runs"] = raw_runs
      scenarios_out[scenario][tool] = tool_result

  comparisons: dict[str, dict] = {}
  for scenario in SCENARIOS:
    tools = scenarios_out[scenario]
    lang_res = tools.get("lang")
    if not lang_res or not lang_res.get("ok"):
      continue
    lang_wall = lang_res["summary"]["wall_ms"]["median"]
    lang_rss = lang_res["summary"]["maxrss_kb"]["median"]
    comp: dict[str, dict] = {}
    for tool in sorted(TOOL_NAMES):
      if tool == "lang":
        continue
      res = tools.get(tool)
      if not res or not res.get("ok"):
        continue
      rival_wall = res["summary"]["wall_ms"]["median"]
      rival_rss = res["summary"]["maxrss_kb"]["median"]
      comp[tool] = {
          "wall_ratio_vs_lang": (round(rival_wall / lang_wall, 6)
                                 if lang_wall > 0 else 0.0),
          "rss_ratio_vs_lang": (round(lang_rss / rival_rss, 6)
                                if rival_rss > 0 else 0.0),
      }
    comparisons[scenario] = comp

  scenario_status: dict[str, bool] = {}
  fastest: dict[str, str] = {}
  for scenario in SCENARIOS:
    tools = scenarios_out[scenario]
    scenario_status[scenario] = all(
        tools[t]["ok"] for t in TOOL_NAMES if t in tools)
    ok_tools = [t for t in sorted(tools) if tools[t].get("ok")]
    if ok_tools:
      fastest[scenario] = min(
          ok_tools,
          key=lambda t: (tools[t]["summary"]["wall_ms"]["median"], t))

  parity_ok = all(
      scenarios_out[sc][tool].get("ok")
      and scenarios_out[sc][tool].get("output_matches")
      for sc in SCENARIOS for tool in scenarios_out[sc])
  scaling = run_scaling(
      workdir, args.seed, modules, funcs_per_module, args.lang_bin,
      args.timeout, runs, warmups, args.max_jobs)
  reasons.extend(scaling["reasons"])
  parity_ok = parity_ok and scaling["output_matches"] and scaling[
      "binary_identical_across_jobs"]
  ok = (not reasons and all(scenario_status.values()) and scaling["ok"])
  receipt = {
      "schema_version": SCHEMA_VERSION,
      "kind": "compile-bench",
      "ok": ok,
      "mode": "quick" if quick else "standard",
      "seed": args.seed,
      "config": {
          "runs": runs,
          "warmups": warmups,
          "modules": modules,
          "funcs_per_module": funcs_per_module,
          "funcs_total": modules * funcs_per_module,
          "timeout_s": args.timeout,
          "max_jobs": args.max_jobs,
      },
      "corpus": {
          "generator": "benchmarks/compile/compile_bench.py",
          "single_source_sha256": {
              tool: corpus_hash(files_cache[(tool, "single", "none")])
              for tool in sorted(TOOL_NAMES)
          },
          "multi_source_sha256": {
              tool: corpus_hash(files_cache[(tool, "multi", "none")])
              for tool in sorted(TOOL_NAMES)
          },
          "scenario_source_sha256": {
              sc: {
                  tool: corpus_hash(files_cache[(
                      tool, SCENARIO_KINDS[sc][0],
                      SCENARIO_KINDS[sc][3] if SCENARIO_KINDS[sc][1] else "none")])
                  for tool in sorted(TOOL_NAMES)
              } for sc in SCENARIOS
          },
          "expected_stdout_sha256": {
              sc: sha256_text(expected_outputs[sc]) for sc in SCENARIOS
          },
          "expected_stdout": {
              sc: expected_outputs[sc] for sc in SCENARIOS
          },
      },
      "host": host_info(),
      "tools": tool_status["tools"],
      "scenarios": scenarios_out,
      "comparisons": comparisons,
      "scaling": scaling,
      "status": {
          "schema_version": SCHEMA_VERSION,
          "kind": "compile-bench-status",
          "ok": ok,
          "all_tools_available": all(
              tool_status["tools"][t]["available"] for t in TOOL_NAMES),
          "all_versions_pinned": all(
              tool_status["tools"][t]["pinned"] for t in TOOL_NAMES),
          "parity_ok": parity_ok,
          "scenarios_ok": scenario_status,
          "scaling_ok": scaling["ok"],
          "fastest_wall_tool": fastest,
      },
      "reasons": reasons,
  }
  if args.write_regression_baseline:
    budgets_path = resolve_regression_budgets_path(args.regression_budgets)
    budgets = load_regression_budgets(budgets_path)
    if not ok:
      raise SetupError(
          "refusing to write regression baseline from a failed run")
    baseline_doc = compile_regression_baseline_document(receipt, budgets)
    baseline_path = Path(args.write_regression_baseline)
    if not baseline_path.is_absolute():
      baseline_path = Path.cwd() / baseline_path
    write_json(str(baseline_path), baseline_doc)
    receipt["regression_baseline"] = {
        "path": str(baseline_path),
        "written": True,
        "host_fingerprint": baseline_doc["host_fingerprint"],
        "metrics": len(baseline_doc["metrics"]),
        "budgets_sha256": sha256_file(budgets_path),
    }
  if args.regression_gate:
    budgets_path = resolve_regression_budgets_path(args.regression_budgets)
    budgets = load_regression_budgets(budgets_path)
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
    gate = evaluate_compile_regression(receipt, baseline, budgets)
    gate["baseline"] = str(baseline_path)
    gate["budgets_file"] = display_path(budgets_path)
    gate["budgets_sha256"] = sha256_file(budgets_path)
    receipt["regression_gate"] = gate
    if not gate["ok"]:
      receipt["ok"] = False
      ok = False
    if gate["status"] == "not-claimed":
      raise SetupError("; ".join(gate["reasons"]))
  return (0 if ok else 1), receipt


def print_summary(receipt: dict) -> None:
  for scenario in SCENARIOS:
    print(f"[{scenario}]")
    tools = receipt["scenarios"][scenario]
    for tool in sorted(tools):
      res = tools[tool]
      if not res.get("ok"):
        print(f"  {tool:6s} FAILED: {res.get('error', 'unknown error')}")
        continue
      summ = res["summary"]
      print(
          f"  {tool:6s} median={summ['wall_ms']['median']:.3f}ms "
          f"p95={summ['wall_ms']['p95']:.3f}ms "
          f"var={summ['wall_ms']['variance']:.3f} "
          f"rss={summ['maxrss_kb']['median']:.0f}KiB "
          f"loc/s={summ['lines_per_second_median']:.0f}")
  scaling = receipt.get("scaling")
  if scaling:
    print(f"[scaling {scaling['tool']} modules={scaling['modules']} "
          f"cores={scaling['available_cores']} cap={scaling['capped_jobs']}]")
    for point in scaling["curve"]:
      if not point.get("ok"):
        print(f"  jobs={point['jobs']} FAILED: {point.get('error', 'unknown')}")
        continue
      summ = point["summary"]
      print(
          f"  jobs={point['jobs']:<2} median={summ['wall_ms']['median']:.3f}ms "
          f"p95={summ['wall_ms']['p95']:.3f}ms "
          f"var={summ['wall_ms']['variance']:.3f} "
          f"rss={summ['maxrss_kb']['median']:.0f}KiB "
          f"identical={point['binary_sha256'][0][:12]}")
    print(f"scaling: {'PASS' if scaling['ok'] else 'FAIL'}")
  verdict = "PASS" if receipt["ok"] else "FAIL"
  print(f"compile-bench: {verdict} "
        f"(seed={receipt['seed']}, runs={receipt['config']['runs']}, "
        f"modules={receipt['config']['modules']}, "
        f"funcs/module={receipt['config']['funcs_per_module']})")


def build_parser() -> argparse.ArgumentParser:
  ap = argparse.ArgumentParser(
      description="Reproducible compile-speed comparison harness.",
      formatter_class=argparse.RawDescriptionHelpFormatter,
      epilog=__doc__)
  ap.add_argument("--status", action="store_true",
                  help="probe pinned toolchains and emit status JSON")
  ap.add_argument("--quick", action="store_true",
                  help="use small CI preset (runs=3, warmups=1, 4x2 functions)")
  ap.add_argument("--scale", action="store_true",
                  help="run the synthetic compile-scale harness mode")
  ap.add_argument("--scale-quick", action="store_true",
                  help="compile-scale quick preset (8 modules x 400 lines)")
  ap.add_argument("--scale-full", action="store_true",
                  help="compile-scale full 100M-LOC shape (4000 x 25000)")
  ap.add_argument("--scale-modules", type=int, default=None,
                  help="synthetic package module count for --scale")
  ap.add_argument("--scale-lines-per-module", type=int, default=None,
                  help="exact source lines per module for --scale")
  ap.add_argument("--scale-jobs", default="",
                  help="explicit comma-separated scaling jobs (must start 1, "
                       "stay <= available cores and <= 64)")
  ap.add_argument("--scale-gate", action="store_true",
                  help="pinned-host gate mode: enforce scale_budgets.json only "
                       "on a qualified host, else exit 2 as not-claimed")
  ap.add_argument("--scale-budgets", default="",
                  help="compile-scale budget/threshold config JSON")
  ap.add_argument("--allow-large", action="store_true",
                  help="allow custom compile-scale corpus above 5M LOC")
  ap.add_argument("--claim-status", action="store_true",
                  help="emit explicit not-claimed compile-scale status JSON")
  ap.add_argument("--write-regression-baseline", default="",
                  help="write a pinned-host regression baseline JSON from "
                       "this run (requires a qualified host)")
  ap.add_argument("--regression-gate", default="",
                  help="enforce pinned-host regression budgets against a "
                       "stored baseline JSON on the same host fingerprint")
  ap.add_argument("--regression-budgets", default="",
                  help="pinned-host regression budget/threshold config JSON")
  ap.add_argument("--seed", type=int, default=1)
  ap.add_argument("--runs", type=int, default=None)
  ap.add_argument("--warmups", type=int, default=None)
  ap.add_argument("--modules", type=int, default=None)
  ap.add_argument("--funcs-per-module", type=int, default=None)
  ap.add_argument("--timeout", type=float, default=120.0)
  ap.add_argument("--max-jobs", type=int, default=64,
                  help="cap for the 1..N core scaling curve (default 64)")
  ap.add_argument("--toolchains", default="")
  ap.add_argument("--lang-bin", default="build/lang")
  ap.add_argument("--workdir", default="")
  ap.add_argument("--json", default="",
                  help="write receipt (or status) JSON to this path")
  return ap


def write_json(path_value: str, data: dict) -> None:
  path = Path(path_value)
  if not path.is_absolute():
    path = Path.cwd() / path
  path.parent.mkdir(parents=True, exist_ok=True)
  path.write_text(json.dumps(data, indent=2, sort_keys=True) + "\n",
                  encoding="utf-8")


def main(argv: list[str]) -> int:
  args = build_parser().parse_args(argv)
  if args.claim_status:
    try:
      budgets_path = resolve_scale_budgets_path(args.scale_budgets)
      budgets = load_scale_budgets(budgets_path)
      doc = claim_status_document(
          budgets, budgets_path, scale_host_info(), gate_requested=False)
    except SetupError as exc:
      print(f"compile-bench: error: {exc}", file=sys.stderr)
      return 2
    if args.json:
      write_json(args.json, doc)
      print(f"compile-scale claim status: {doc['status']} "
            f"(claimed=false, host_qualified="
            f"{str(doc['host_qualified']).lower()})")
    else:
      print(json.dumps(doc, indent=2, sort_keys=True))
    return 0
  if args.status:
    try:
      tools_spec = load_toolchains(
          Path(args.toolchains) if args.toolchains else DEFAULT_TOOLCHAINS)
      status = probe_tools(tools_spec, args.lang_bin)
    except SetupError as exc:
      print(f"compile-bench: error: {exc}", file=sys.stderr)
      return 2
    if args.json:
      write_json(args.json, status)
    else:
      print(json.dumps(status, indent=2, sort_keys=True))
    return 0 if status["ok"] else 2
  if args.scale or args.scale_quick or args.scale_full:
    if args.write_regression_baseline or args.regression_gate:
      print("compile-bench: error: regression baseline flags are only "
            "supported for the small corpus harness, not --scale",
            file=sys.stderr)
      return 2
    try:
      rc, payload = run_scale_benchmark(args)
    except GateNotQualified as exc:
      if args.json:
        write_json(args.json, exc.status_doc)
      print(f"compile-bench: error: {exc}", file=sys.stderr)
      return 2
    except SetupError as exc:
      print(f"compile-bench: error: {exc}", file=sys.stderr)
      return 2
    if payload is None:
      print("compile-bench: error: no receipt produced", file=sys.stderr)
      return 2
    if args.json:
      write_json(args.json, payload)
      print_scale_summary(payload)
    else:
      print(json.dumps(payload, indent=2, sort_keys=True))
    return rc
  try:
    if args.regression_gate:
      budgets_path = resolve_regression_budgets_path(args.regression_budgets)
      budgets = load_regression_budgets(budgets_path)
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
      host = host_info()
      host_qual = evaluate_regression_host(host, budgets)
      base_fp = baseline.get("host_fingerprint")
      cur_fp = host.get("fingerprint_sha256")
      if (not host_qual["qualified"] or not base_fp or base_fp != cur_fp):
        reasons = list(host_qual["reasons"])
        if not base_fp or base_fp != cur_fp:
          reasons.append(
              f"host fingerprint mismatch: baseline {str(base_fp)[:16]} != "
              f"current {str(cur_fp)[:16]}")
        raise SetupError(
            "pinned-host compile regression gate not-claimed: "
            + "; ".join(reasons))
    rc, payload = run_benchmark(args)
  except SetupError as exc:
    print(f"compile-bench: error: {exc}", file=sys.stderr)
    return 2
  if payload is None:
    print("compile-bench: error: no receipt produced", file=sys.stderr)
    return 2
  if rc == 2:
    return 2
  if args.json:
    write_json(args.json, payload)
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
