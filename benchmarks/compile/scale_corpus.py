#!/usr/bin/env python3
"""Deterministic synthetic Lore package generator for compile-scale runs.

This generator streams a synthetic multi-module Lore package to disk without
checking any large fixture into the repository.  A package has the shape

  src/main.lore          root importing the last module, printing one integer
  src/part_0.lore        module 0 (functions + run_0)
  ...
  src/part_{M-1}.lore    module M-1 importing part_{M-2} and calling run_{M-2}

Every module contains exactly ``--lines-per-module`` source lines: deterministic
u64 transform functions, a public ``run_<m>`` entry point applying them in
order, and deterministic trailing comment lines to reach the exact line
target.  Module M and line target L therefore produce exactly M*L + 7 source
lines (the root has 7 lines), so M=4000 and L=25000 is the 100M-LOC target
without committing a fixture.

All bytes are a pure function of ``(seed, module, line/function index)``.
No timestamps, temporary paths, or host data enter generated files.
Supported deterministic edits for compile-scale scenarios:

  none        base corpus
  value       change one numeric constant in the last module (same shape,
              expected stdout changes)
  root        change the root print input initializer (expected stdout changes)
  import      add an alias import line to the root (expected stdout unchanged)
  whitespace  append a whitespace/comment-only line to the root (same output)

Large corpora are refused by the standalone CLI above 5,000,000 LOC unless
``--allow-large`` is passed; the compile-scale harness has an explicit
``--scale-full`` mode for the 100M-LOC shape.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import shutil
import sys
import time
from pathlib import Path

SCHEMA_VERSION = 1
KIND = "compile-scale-corpus"
STEP_LINES = 12
MIN_LINES_PER_MODULE = 20
ROOT_LINES = 7
LARGE_LOC_LIMIT = 5_000_000
EDIT_KINDS = ("none", "value", "root", "import", "whitespace")


class CorpusError(Exception):
  """Invalid generator parameters or corpus state (setup error)."""


def det_int(*parts: object) -> int:
  h = hashlib.sha256("|".join(str(p) for p in parts).encode("utf-8")).digest()
  return int.from_bytes(h[:8], "little")


def step_consts(seed: int, index: int,
                mutate: bool) -> tuple[int, int, int, int, int]:
  a = det_int("a", seed, index) % 97 + 1
  b = det_int("b", seed, index) % 97 + 1
  c = det_int("c", seed, index) % 401 + 100
  d = det_int("d", seed, index) % 40 + 1
  e = det_int("e", seed, index) % 40 + 1
  if mutate:
    b += 1
  return a, b, c, d, e


def lore_step(index: int, c: tuple[int, int, int, int, int]) -> str:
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


def steps_per_module(lines_per_module: int) -> int:
  if lines_per_module < MIN_LINES_PER_MODULE:
    raise CorpusError(
        f"lines_per_module must be >= {MIN_LINES_PER_MODULE}, got "
        f"{lines_per_module}")
  return max(1, (lines_per_module - 7) // 13)


def target_source_lines(modules: int, lines_per_module: int) -> int:
  validate_shape(modules, lines_per_module)
  return modules * lines_per_module + ROOT_LINES


def validate_shape(modules: int, lines_per_module: int) -> None:
  if modules <= 0:
    raise CorpusError(f"modules must be positive, got {modules}")
  if lines_per_module < MIN_LINES_PER_MODULE:
    raise CorpusError(
        f"lines_per_module must be >= {MIN_LINES_PER_MODULE}, got "
        f"{lines_per_module}")


def reference_output(seed: int, modules: int, lines_per_module: int,
                     edited: bool = False, edit: str = "value") -> int:
  validate_shape(modules, lines_per_module)
  if edit not in EDIT_KINDS:
    raise CorpusError(f"unknown edit kind: {edit}")
  spm = steps_per_module(lines_per_module)
  target = (modules - 1) * spm
  x = det_int("input", seed) % 1000
  if edited and edit == "root":
    x = (x + 1) % 1000
  mutate_value = edited and edit == "value"
  mask = (1 << 64) - 1
  for index in range(modules * spm):
    a, b, c, d, e = step_consts(seed, index,
                                mutate_value and index == target)
    y = (x + a) & mask
    y = (y ^ (y >> 7)) & mask
    y = (y + b) & mask
    if y > c:
      y = (y - d) & mask
    else:
      y = (y + e) & mask
    x = y
  return x


class _DigestWriter:
  def __init__(self, path: Path, digest: "hashlib._Hash", rel: str,
               chunk_size: int = 256):
    self.path = path
    self.digest = digest
    self.rel = rel
    self.chunk_size = chunk_size
    self.lines: list[str] = []
    self.count = 0
    self.digest.update(rel.encode("utf-8") + b"\0")
    path.parent.mkdir(parents=True, exist_ok=True)
    self.fh = path.open("w", encoding="utf-8", newline="\n")

  def write(self, text: str, lines: int) -> None:
    if "\n" not in text:
      raise CorpusError("internal generator block has no newline")
    self.lines.append(text)
    self.count += lines
    if len(self.lines) >= self.chunk_size:
      self.flush()

  def flush(self) -> None:
    if not self.lines:
      return
    data = "".join(self.lines)
    self.fh.write(data)
    self.digest.update(data.encode("utf-8"))
    self.lines.clear()

  def close(self) -> None:
    self.flush()
    self.fh.close()
    self.digest.update(b"\0")


def _module_header(seed: int, m: int) -> str:
  return (
      f"// generated by benchmarks/compile/scale_corpus.py "
      f"seed={seed} module={m}\n")


def _root_text(seed: int, modules: int, edited: bool = False,
               edit: str = "none") -> str:
  last = modules - 1
  init = det_int("input", seed) % 1000
  if edited and edit == "root":
    init = (init + 1) % 1000
  lines = [
      f"// generated by benchmarks/compile/scale_corpus.py seed={seed} root\n",
      f"import part_{last};\n",
  ]
  if edited and edit == "import":
    lines.append("import part_0 as import_edit;\n")
  lines.extend([
      "fn main() -> i32 {\n",
      f"  print_u64(part_{last}::run_{last}({init}));\n",
      "  print_nl();\n",
      "  return 0;\n",
      "}\n",
  ])
  if edited and edit == "whitespace":
    lines.append("\n")
    lines.append("// whitespace-only edit\n")
  return "".join(lines)


def _write_module(path: Path, digest: "hashlib._Hash", rel: str, seed: int,
                  m: int, modules: int, lines_per_module: int) -> int:
  spm = steps_per_module(lines_per_module)
  writer = _DigestWriter(path, digest, rel)
  try:
    writer.write(_module_header(seed, m), 1)
    if m > 0:
      writer.write(f"import part_{m - 1};\n", 1)
    start = m * spm
    for k in range(spm):
      index = start + k
      block = lore_step(index, step_consts(seed, index, False))
      writer.write(block, STEP_LINES)
    writer.write(f"pub fn run_{m}(x: u64) -> u64 {{\n", 1)
    writer.write("  u64 y = x;\n", 1)
    if m > 0:
      writer.write(f"  y = part_{m - 1}::run_{m - 1}(y);\n", 1)
    for k in range(spm):
      writer.write(f"  y = step_{start + k}(y);\n", 1)
    writer.write("  return y;\n", 1)
    writer.write("}\n", 1)
    pad = lines_per_module - writer.count
    if pad < 0:
      raise CorpusError(
          f"module {m} generated {writer.count} lines, exceeding target "
          f"{lines_per_module}")
    for p in range(pad):
      writer.write(f"  // pad {p} seed={seed} module={m}\n", 1)
    if writer.count != lines_per_module:
      raise CorpusError(
          f"module {m} generated {writer.count} lines, expected "
          f"{lines_per_module}")
    return writer.count
  finally:
    writer.close()


def write_corpus(out_dir: Path, modules: int, lines_per_module: int,
                 seed: int, edit: str = "none") -> dict:
  validate_shape(modules, lines_per_module)
  if edit not in EDIT_KINDS:
    raise CorpusError(f"unknown edit kind: {edit}")
  out_dir = Path(out_dir)
  if out_dir.exists() and (not out_dir.is_dir() or any(out_dir.iterdir())):
    raise CorpusError(
        f"output directory must be absent or empty: {out_dir}")
  out_dir.mkdir(parents=True, exist_ok=True)
  digest = hashlib.sha256()
  source_lines = 0
  for m in range(modules):
    rel = f"src/part_{m}.lore"
    source_lines += _write_module(out_dir / rel, digest, rel, seed, m,
                                  modules, lines_per_module)
  root_rel = "src/main.lore"
  root_text = _root_text(seed, modules,
                         edited=edit not in ("none", "value"), edit=edit)
  root_path = out_dir / root_rel
  root_path.parent.mkdir(parents=True, exist_ok=True)
  root_path.write_text(root_text, encoding="utf-8", newline="\n")
  digest.update(root_rel.encode("utf-8") + b"\0")
  digest.update(root_text.encode("utf-8") + b"\0")
  source_lines += root_text.count("\n")
  if edit == "value":
    changed = apply_scale_edit(out_dir, modules, lines_per_module, seed,
                               "value")
    if changed != [f"src/part_{modules - 1}.lore"]:
      raise CorpusError(f"value edit changed unexpected files: {changed}")
    digest = hashlib.sha256()
    for rel in sorted(tree_manifest(out_dir)):
      digest.update(rel.encode("utf-8") + b"\0")
      digest.update((out_dir / rel).read_bytes() + b"\0")
  return {
      "schema_version": SCHEMA_VERSION,
      "kind": KIND,
      "modules": modules,
      "lines_per_module": lines_per_module,
      "target_loc": modules * lines_per_module,
      "source_lines": source_lines,
      "steps_per_module": steps_per_module(lines_per_module),
      "files": modules + 1,
      "seed": seed,
      "edit": edit,
      "corpus_sha256": digest.hexdigest(),
  }


def _replace_line(path: Path, line_no: int, old_line: str,
                  new_line: str) -> None:
  tmp = path.with_name(path.name + ".edit.tmp")
  seen = False
  with path.open("r", encoding="utf-8", newline="") as src, tmp.open(
      "w", encoding="utf-8", newline="\n") as dst:
    for idx, line in enumerate(src, 1):
      if idx == line_no:
        if line != old_line:
          src.close()
          dst.close()
          tmp.unlink(missing_ok=True)
          raise CorpusError(
              f"{path}: line {line_no} mismatch: expected {old_line!r}, "
              f"got {line!r}")
        dst.write(new_line)
        seen = True
      else:
        dst.write(line)
  if not seen:
    tmp.unlink(missing_ok=True)
    raise CorpusError(f"{path}: line {line_no} not found")
  os.replace(tmp, path)


def apply_scale_edit(root_dir: Path, modules: int, lines_per_module: int,
                     seed: int, edit: str) -> list[str]:
  validate_shape(modules, lines_per_module)
  if edit not in EDIT_KINDS:
    raise CorpusError(f"unknown edit kind: {edit}")
  root_dir = Path(root_dir)
  if edit == "none":
    return []
  if edit == "value":
    m = modules - 1
    spm = steps_per_module(lines_per_module)
    index = m * spm
    old_b = step_consts(seed, index, False)[1]
    new_b = old_b + 1
    rel = f"src/part_{m}.lore"
    path = root_dir / rel
    if not path.is_file():
      raise CorpusError(f"missing module for value edit: {path}")
    first_step_line = 2 + (1 if m > 0 else 0)
    line_no = first_step_line + 4
    old_line = f"  y = y + {old_b};\n"
    new_line = f"  y = y + {new_b};\n"
    _replace_line(path, line_no, old_line, new_line)
    return [rel]
  main = root_dir / "src" / "main.lore"
  if not main.is_file():
    raise CorpusError(f"missing root source: {main}")
  if edit == "whitespace":
    text = main.read_text(encoding="utf-8")
    tmp = main.with_name(main.name + ".edit.tmp")
    tmp.write_text(text + "\n// whitespace-only edit\n", encoding="utf-8",
                   newline="\n")
    os.replace(tmp, main)
    return ["src/main.lore"]
  new_text = _root_text(seed, modules, edited=True, edit=edit)
  tmp = main.with_name(main.name + ".edit.tmp")
  tmp.write_text(new_text, encoding="utf-8", newline="\n")
  os.replace(tmp, main)
  return ["src/main.lore"]


def tree_manifest(root: Path) -> dict[str, str]:
  root = Path(root)
  out: dict[str, str] = {}
  for path in sorted(root.rglob("*")):
    if not path.is_file():
      continue
    rel = path.relative_to(root).as_posix()
    h = hashlib.sha256()
    with path.open("rb") as fh:
      while True:
        chunk = fh.read(1 << 20)
        if not chunk:
          break
        h.update(chunk)
    out[rel] = h.hexdigest()
  return out


def tree_hash(root: Path) -> str:
  h = hashlib.sha256()
  manifest = tree_manifest(root)
  for rel in sorted(manifest):
    h.update(rel.encode("utf-8") + b"\0")
    h.update(manifest[rel].encode("utf-8") + b"\0")
  return h.hexdigest()


def check_same(a: str | Path, b: str | Path) -> int:
  ma = tree_manifest(Path(a))
  mb = tree_manifest(Path(b))
  if ma == mb:
    print(f"scale_corpus: OK identical ({len(ma)} files, {a} == {b})")
    return 0
  only_a = sorted(set(ma) - set(mb))
  only_b = sorted(set(mb) - set(ma))
  diff = sorted(k for k in set(ma) & set(mb) if ma[k] != mb[k])
  print(
      f"scale_corpus: DIFFERENT: only_a={only_a[:5]} only_b={only_b[:5]} "
      f"diff={diff[:5]}", file=sys.stderr)
  return 1


def main(argv: list[str]) -> int:
  ap = argparse.ArgumentParser(
      description=__doc__,
      formatter_class=argparse.RawDescriptionHelpFormatter)
  ap.add_argument("--modules", type=int, default=None,
                  help="number of module files (default 8)")
  ap.add_argument("--lines-per-module", type=int, default=None,
                  help="exact source lines per module (default 400)")
  ap.add_argument("--loc", type=int, default=0,
                  help="optional target module LOC (modules*lines) shorthand")
  ap.add_argument("--seed", type=int, default=1)
  ap.add_argument("--edit", choices=EDIT_KINDS, default="none")
  ap.add_argument("--out", default="")
  ap.add_argument("--json", action="store_true")
  ap.add_argument("--allow-large", action="store_true",
                  help=f"allow corpora above {LARGE_LOC_LIMIT} LOC")
  ap.add_argument("--check-same", nargs=2, metavar=("A", "B"),
                  help="compare two generated trees and exit 0 if identical")
  args = ap.parse_args(argv)
  if args.check_same:
    return check_same(args.check_same[0], args.check_same[1])
  if not args.out:
    ap.error("--out is required for generation")
  try:
    modules = args.modules if args.modules is not None else 8
    lines_per_module = (args.lines_per_module
                        if args.lines_per_module is not None else 400)
    if args.loc:
      if args.loc <= 0:
        raise CorpusError("--loc must be positive")
      if args.lines_per_module is not None:
        if modules * args.lines_per_module < args.loc:
          raise CorpusError(
              "--lines-per-module conflicts with --loc target")
      else:
        lines_per_module = max(
            MIN_LINES_PER_MODULE,
            (args.loc + modules - 1) // modules)
    validate_shape(modules, lines_per_module)
    target_loc = modules * lines_per_module
    if target_loc > LARGE_LOC_LIMIT and not args.allow_large:
      raise CorpusError(
          f"refusing {target_loc} LOC corpus above {LARGE_LOC_LIMIT} "
          "without --allow-large")
    out_dir = Path(args.out)
    t0 = time.perf_counter()
    meta = write_corpus(out_dir, modules, lines_per_module, args.seed,
                        args.edit)
    meta["seconds"] = round(time.perf_counter() - t0, 3)
  except CorpusError as exc:
    print(f"scale_corpus: error: {exc}", file=sys.stderr)
    return 2
  if args.json:
    print(json.dumps(meta, indent=2, sort_keys=True))
  else:
    print(
        f"scale_corpus: {meta['modules']} modules x "
        f"{meta['lines_per_module']} lines = {meta['target_loc']} module LOC "
        f"({meta['source_lines']} source lines), {meta['files']} files, "
        f"{meta['seconds']}s")
  return 0


if __name__ == "__main__":
  raise SystemExit(main(sys.argv[1:]))
