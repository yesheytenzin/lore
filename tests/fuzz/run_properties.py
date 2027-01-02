#!/usr/bin/env python3
"""Deterministic property-based generator + shrinker for Lore programs.

Generates bounded arithmetic/control-flow programs from a seeded grammar,
computes the reference result with a small Python interpreter, and checks
that the checked program, default native execution (`lang run`) and native
local build all agree.
Any mismatch is shrunk greedily to a smaller program that still fails and is
embedded in the receipt (with source hashes and the generated corpus digest),
so failures are reproducible from `--seed` alone.

Usage:
  run_properties.py [--bin build/lang] [--iterations N] [--seed S]
                    [--max-depth D] [--receipt PATH]
"""
from __future__ import annotations

import argparse
import copy
import hashlib
import json
import os
import random
import subprocess
import sys
import tempfile

SAFE_LIMIT = 1_000_000_000
MAX_CONST = 40
MUL_RANGE = (-3, -2, -1, 0, 1, 2, 3)
INT_OPS = ("+", "-")
CMP_OPS = ("==", "!=", "<", "<=", ">", ">=")


class UnsafeCandidate(Exception):
    pass


def bounded(value: int) -> int:
    if abs(value) > SAFE_LIMIT:
        raise UnsafeCandidate("value outside generator bound")
    return value


def gen_bool(rng: random.Random, depth: int, names: list[str]) -> dict:
    if depth > 0 and names and rng.random() < 0.25:
        return {"k": rng.choice(("and", "or")),
                "l": gen_cmp(rng, depth - 1, names),
                "r": gen_cmp(rng, depth - 1, names)}
    return gen_cmp(rng, depth, names)


def gen_cmp(rng: random.Random, depth: int, names: list[str]) -> dict:
    return {"k": "cmp", "op": rng.choice(CMP_OPS),
            "l": gen_int(rng, depth, names),
            "r": gen_int(rng, depth, names)}


def gen_int(rng: random.Random, depth: int, names: list[str]) -> dict:
    if depth <= 0 or rng.random() < 0.35:
        if names and rng.random() < 0.5:
            return {"k": "var", "name": rng.choice(names)}
        return {"k": "const", "v": rng.randint(-MAX_CONST, MAX_CONST)}
    roll = rng.random()
    if roll < 0.2:
        return {"k": "ite",
                "c": gen_bool(rng, max(0, depth - 1), names),
                "a": gen_int(rng, depth - 1, names),
                "b": gen_int(rng, depth - 1, names)}
    if roll < 0.35:
        return {"k": "bin", "op": "*",
                "l": {"k": "const", "v": rng.choice(MUL_RANGE)},
                "r": gen_int(rng, depth - 1, names)}
    return {"k": "bin", "op": rng.choice(INT_OPS),
            "l": gen_int(rng, depth - 1, names),
            "r": gen_int(rng, depth - 1, names)}


def gen_stmt(rng: random.Random, depth: int, names: list[str]) -> dict:
    if depth > 0 and names and rng.random() < 0.3:
        return {
            "k": "if",
            "c": gen_bool(rng, max(0, depth - 1), names),
            "then": [gen_simple_stmt(rng, max(0, depth - 1), names)],
            "else": [gen_simple_stmt(rng, max(0, depth - 1), names)],
        }
    return gen_simple_stmt(rng, depth, names)


def gen_simple_stmt(rng: random.Random, depth: int,
                    names: list[str]) -> dict:
    return {"k": "set", "name": rng.choice(names),
            "e": gen_int(rng, depth, names)}


def gen_program(rng: random.Random, max_depth: int) -> dict:
    n_locals = rng.randint(1, 3)
    names = [f"v{i}" for i in range(n_locals)]
    decls = []
    for i, name in enumerate(names):
        available = names[:i]
        init = gen_int(rng, max(1, max_depth - 1), available)
        decls.append({"name": name, "init": init})
    body = []
    for _ in range(rng.randint(1, 3)):
        body.append(gen_stmt(rng, max_depth, names))
    result = gen_int(rng, max_depth, names)
    return {"decls": decls, "body": body, "result": result}


def emit_source(program: dict) -> str:
    # Emit `ite` as an if/else assignment statement, because Lore's if is a
    # statement form.  A tiny expression-to-statement lowering keeps nested
    # conditionals valid while preserving the AST for shrinking.
    lines = ["fn main() -> i32 {"]
    counter = [0]
    for decl in program["decls"]:
        lines.append(f"  i64 {decl['name']} = "
                     f"{emit_int_lowered(decl['init'], lines, counter)};")
    for stmt in program["body"]:
        emit_stmt_lowered(stmt, lines, counter, "  ")
    lines.append(f"  print_i64({emit_int_lowered(program['result'], lines, counter)});")
    lines.append("  print_nl();")
    lines.append("  return 0;")
    lines.append("}")
    return "\n".join(lines) + "\n"


def emit_int_lowered(e: dict, lines: list[str], counter: list[int]) -> str:
    tag = e["k"]
    if tag == "const":
        return f"{e['v']}i64"
    if tag == "var":
        return e["name"]
    if tag == "bin":
        left = emit_int_lowered(e["l"], lines, counter)
        right = emit_int_lowered(e["r"], lines, counter)
        tmp = f"t{counter[0]}"
        counter[0] += 1
        lines.append(f"  i64 {tmp} = ({left} {e['op']} {right});")
        return tmp
    if tag == "ite":
        # A conditional expression is lowered to a temporary assigned by an
        # if/else statement, with nested conditionals emitted beforehand.
        tmp = f"t{counter[0]}"
        counter[0] += 1
        lines.append(f"  i64 {tmp} = 0;")
        cond = emit_bool_lowered(e["c"], lines, counter)
        lines.append(f"  if {cond} {{")
        a = emit_int_lowered(e["a"], lines, counter)
        lines.append(f"    {tmp} = {a};")
        lines.append("  } else {")
        b = emit_int_lowered(e["b"], lines, counter)
        lines.append(f"    {tmp} = {b};")
        lines.append("  }")
        return tmp
    raise ValueError(f"not an int expression: {tag}")


def emit_bool_lowered(b: dict, lines: list[str],
                      counter: list[int]) -> str:
    tag = b["k"]
    if tag == "bool":
        return "true" if b["v"] else "false"
    if tag == "cmp":
        left = emit_int_lowered(b["l"], lines, counter)
        right = emit_int_lowered(b["r"], lines, counter)
        return f"({left} {b['op']} {right})"
    if tag in ("and", "or"):
        left = emit_bool_lowered(b["l"], lines, counter)
        right = emit_bool_lowered(b["r"], lines, counter)
        op = "&&" if tag == "and" else "||"
        return f"({left} {op} {right})"
    raise ValueError(f"not a bool expression: {tag}")


def emit_stmt_lowered(stmt: dict, lines: list[str], counter: list[int],
                      indent: str) -> None:
    if stmt["k"] == "set":
        value = emit_int_lowered(stmt["e"], lines, counter)
        lines.append(f"{indent}{stmt['name']} = {value};")
        return
    if stmt["k"] == "if":
        cond = emit_bool_lowered(stmt["c"], lines, counter)
        lines.append(f"{indent}if {cond} {{")
        for inner in stmt["then"]:
            emit_stmt_lowered(inner, lines, counter, indent + "  ")
        lines.append(f"{indent}}} else {{")
        for inner in stmt["else"]:
            emit_stmt_lowered(inner, lines, counter, indent + "  ")
        lines.append(f"{indent}}}")
        return
    raise ValueError(f"unknown statement: {stmt['k']}")


def eval_int(e: dict, env: dict[str, int]) -> int:
    tag = e["k"]
    if tag == "const":
        return bounded(e["v"])
    if tag == "var":
        return bounded(env[e["name"]])
    if tag == "bin":
        left = eval_int(e["l"], env)
        right = eval_int(e["r"], env)
        if e["op"] == "+":
            return bounded(left + right)
        if e["op"] == "-":
            return bounded(left - right)
        if e["op"] == "*":
            return bounded(left * right)
        raise ValueError(f"unknown int op: {e['op']}")
    if tag == "ite":
        return eval_int(e["a"] if eval_bool(e["c"], env)
                        else e["b"], env)
    raise ValueError(f"not an int expression: {tag}")


def eval_bool(b: dict, env: dict[str, int]) -> bool:
    tag = b["k"]
    if tag == "bool":
        return bool(b["v"])
    if tag == "cmp":
        left = eval_int(b["l"], env)
        right = eval_int(b["r"], env)
        op = b["op"]
        if op == "==":
            return left == right
        if op == "!=":
            return left != right
        if op == "<":
            return left < right
        if op == "<=":
            return left <= right
        if op == ">":
            return left > right
        if op == ">=":
            return left >= right
        raise ValueError(f"unknown cmp op: {op}")
    if tag == "and":
        return eval_bool(b["l"], env) and eval_bool(b["r"], env)
    if tag == "or":
        return eval_bool(b["l"], env) or eval_bool(b["r"], env)
    raise ValueError(f"not a bool expression: {tag}")


def eval_stmts(stmts: list[dict], env: dict[str, int]) -> None:
    for stmt in stmts:
        if stmt["k"] == "set":
            env[stmt["name"]] = eval_int(stmt["e"], env)
        elif stmt["k"] == "if":
            branch = stmt["then"] if eval_bool(stmt["c"], env) \
                else stmt["else"]
            eval_stmts(branch, env)
        else:
            raise ValueError(f"unknown statement: {stmt['k']}")


def eval_program(program: dict) -> int:
    env: dict[str, int] = {}
    for decl in program["decls"]:
        env[decl["name"]] = eval_int(decl["init"], env)
    eval_stmts(program["body"], env)
    return eval_int(program["result"], env)


def iter_nodes(obj, path=()):
    if isinstance(obj, dict):
        if "k" in obj:
            yield path, obj
        for key, value in obj.items():
            yield from iter_nodes(value, path + (key,))
    elif isinstance(obj, list):
        for i, value in enumerate(obj):
            yield from iter_nodes(value, path + (i,))


def get_path(obj, path):
    cur = obj
    for key in path:
        cur = cur[key]
    return cur


def set_path(obj, path, value):
    cur = obj
    for key in path[:-1]:
        cur = cur[key]
    cur[path[-1]] = value


def node_size(node) -> int:
    if isinstance(node, dict):
        if "k" in node:
            return 1 + sum(node_size(node[k])
                           for k in node if k not in ("k", "op", "name", "v"))
        return sum(node_size(v) for v in node.values())
    if isinstance(node, list):
        return sum(node_size(v) for v in node)
    return 0


def expr_candidates(node: dict):
    tag = node["k"]
    if tag == "const":
        value = node["v"]
        if value != 0:
            yield {"k": "const", "v": 0}
        halved = int(value / 2)
        if abs(halved) < abs(value):
            yield {"k": "const", "v": halved}
        if value != 0:
            step = value - (1 if value > 0 else -1)
            if abs(step) < abs(value):
                yield {"k": "const", "v": step}
        return
    if tag == "bool":
        yield {"k": "bool", "v": not node["v"]}
        return
    if tag == "var":
        yield {"k": "const", "v": 0}
        return
    if tag == "bin":
        yield node["l"]
        yield node["r"]
        yield {"k": "const", "v": 0}
        return
    if tag == "ite":
        yield node["a"]
        yield node["b"]
        yield {"k": "const", "v": 0}
        return
    if tag == "cmp":
        yield {"k": "bool", "v": True}
        yield {"k": "bool", "v": False}
        return
    if tag in ("and", "or"):
        yield node["l"]
        yield node["r"]
        return


def replace_var_nodes(obj, name: str):
    if isinstance(obj, dict):
        if obj.get("k") == "var" and obj.get("name") == name:
            return {"k": "const", "v": 0}
        return {key: replace_var_nodes(value, name)
                for key, value in obj.items()}
    if isinstance(obj, list):
        return [replace_var_nodes(value, name) for value in obj]
    return obj


def shrink_candidates(program: dict):
    for path, node in list(iter_nodes(program)):
        for replacement in expr_candidates(node):
            cand = copy.deepcopy(program)
            set_path(cand, path, replacement)
            yield cand
    body = program["body"]
    for i in range(len(body)):
        cand = copy.deepcopy(program)
        del cand["body"][i]
        yield cand
    for i, stmt in enumerate(body):
        if stmt["k"] == "if":
            for key in ("then", "else"):
                cand = copy.deepcopy(program)
                replacement = copy.deepcopy(stmt[key])
                cand["body"][i:i + 1] = replacement
                yield cand
    for i, decl in enumerate(program["decls"]):
        cand = copy.deepcopy(program)
        del cand["decls"][i]
        yield replace_var_nodes(cand, decl["name"])


def shrink(program: dict, predicate, max_candidates: int = 500) -> tuple[dict, int]:
    current = copy.deepcopy(program)
    tested = 0
    while tested < max_candidates:
        improved = False
        for cand in shrink_candidates(current):
            if cand == current:
                continue
            tested += 1
            if predicate(cand):
                current = cand
                improved = True
                break
            if tested >= max_candidates:
                break
        if not improved:
            break
    return current, tested


def run_cmd(cmd: list[str], timeout: int = 30):
    return subprocess.run(cmd, capture_output=True, text=True,
                          timeout=timeout)


def check_program(lang: str, tmp: str, source: str,
                  expected: int) -> tuple[bool, str]:
    src_path = os.path.join(tmp, "case.lore")
    with open(src_path, "w", encoding="utf-8") as fh:
        fh.write(source)
    want = f"{expected}\n"
    res = run_cmd([lang, "check", src_path, "--json"])
    if res.returncode != 0:
        return False, f"check rc={res.returncode}: {res.stdout}{res.stderr}"
    try:
        doc = json.loads(res.stdout or "{}")
    except json.JSONDecodeError as exc:
        return False, f"check invalid JSON: {exc}: {res.stdout[:120]}"
    if doc.get("diagnostics"):
        return False, f"check diagnostics: {doc['diagnostics']}"
    for label, cmd in (
            ("default-run", [lang, "run", src_path]),
            ("native-build", [lang, "build", src_path, "-o",
                              os.path.join(tmp, "case.bin")])):
        res = run_cmd(cmd)
        if res.returncode != 0:
            return False, f"{label} build/run rc={res.returncode}: " \
                          f"{res.stdout}{res.stderr}"
        if label == "default-run":
            run_out = res.stdout
        else:
            native = run_cmd([os.path.join(tmp, "case.bin")])
            if native.returncode != 0:
                return False, f"native run rc={native.returncode}: " \
                              f"{native.stdout}{native.stderr}"
            native_out = native.stdout
            if run_out != want:
                return False, f"default-run output mismatch: want {want!r}, " \
                              f"got {run_out!r}"
            if native_out != want:
                return False, f"native-build output mismatch: want {want!r}, " \
                              f"got {native_out!r}"
    return True, ""


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--bin", default="build/lang")
    ap.add_argument("--iterations", type=int, default=50)
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--max-depth", type=int, default=3)
    ap.add_argument("--receipt", default="")
    args = ap.parse_args(argv)
    if args.iterations < 0 or args.max_depth < 0:
        print("properties: iterations/max-depth must be >= 0", file=sys.stderr)
        return 2
    if not os.path.isfile(args.bin):
        print(f"properties: compiler binary not found: {args.bin}",
              file=sys.stderr)
        return 1
    rng = random.Random(args.seed)
    corpus_digest = hashlib.sha256()
    cases: list[dict] = []
    failures: list[dict] = []
    with tempfile.TemporaryDirectory(prefix="lang-props-") as tmp:
        for i in range(args.iterations):
            program = gen_program(rng, args.max_depth)
            source = emit_source(program)
            source_bytes = source.encode("utf-8")
            digest = hashlib.sha256(source_bytes).hexdigest()
            corpus_digest.update(source_bytes)
            cases.append({"index": i, "source_sha256": digest})
            try:
                expected = eval_program(program)
            except UnsafeCandidate:
                # The generator stays far inside SAFE_LIMIT; hitting this
                # means the generator itself exceeded its contract.
                print(f"properties: generator produced out-of-bound case {i}",
                      file=sys.stderr)
                return 1
            ok, detail = check_program(args.bin, tmp, source, expected)
            if not ok:
                detail = detail.replace(tmp, "<tmp>")

                def still_fails(cand: dict) -> bool:
                    try:
                        cand_expected = eval_program(cand)
                    except (UnsafeCandidate, KeyError):
                        return False
                    try:
                        cand_src = emit_source(cand)
                    except (KeyError, ValueError):
                        return False
                    cand_ok, _ = check_program(args.bin, tmp, cand_src,
                                               cand_expected)
                    return not cand_ok

                shrunk, steps = shrink(program, still_fails)
                shrunk_src = emit_source(shrunk)
                failure = {
                    "iteration": i,
                    "original_sha256": digest,
                    "detail": detail,
                    "shrink_candidates_tested": steps,
                    "shrunk_sha256": hashlib.sha256(
                        shrunk_src.encode("utf-8")).hexdigest(),
                    "shrunk_original": shrunk == program,
                    "original_source": source,
                    "shrunk_source": shrunk_src,
                }
                failures.append(failure)
                print(f"properties: FAIL iteration {i} "
                      f"shrunk={failure['shrunk_sha256'][:12]}",
                      file=sys.stderr)

    ok = not failures
    receipt = {
        "schema_version": 1,
        "kind": "property-generator-shrinker",
        "seed": args.seed,
        "iterations": args.iterations,
        "max_depth": args.max_depth,
        "corpus_sha256": corpus_digest.hexdigest(),
        "cases": cases,
        "failures": failures,
        "ok": ok,
    }
    if args.receipt:
        parent = os.path.dirname(args.receipt)
        if parent:
            os.makedirs(parent, exist_ok=True)
        with open(args.receipt, "w", encoding="utf-8") as fh:
            json.dump(receipt, fh, indent=2, sort_keys=True)
            fh.write("\n")
    print(f"properties: {'OK' if ok else 'FAILED'} "
          f"(iterations={args.iterations} failures={len(failures)} "
          f"seed={args.seed} corpus={corpus_digest.hexdigest()[:12]})")
    return 0 if ok else 1


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
