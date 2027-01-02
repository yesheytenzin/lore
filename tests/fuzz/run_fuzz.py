#!/usr/bin/env python3
"""Deterministic mutation/fuzz smoke harness for the Lore frontend.

Mutates seeds from tests/conformance, tests/vm, tests/fuzz/corpus and stdlib
with byte flips, deletions, insertions, duplication and truncation, then runs
`lang check --json` under a timeout.  The compiler must exit 0 or 1 and must
never crash/hang or emit an E0000 internal error.  The seed corpus and
generated case sequence are deterministic for a given (seed, iterations)
pair, and the optional receipt records corpus/case digests plus any failing
artifacts (written under --failure-dir when supplied).

Usage:
  run_fuzz.py [--bin build/lang] [--iterations N] [--seed S]
              [--receipt PATH] [--failure-dir DIR] [--timeout SECONDS]
"""
from __future__ import annotations

import argparse
import glob
import hashlib
import json
import os
import random
import subprocess
import sys
import tempfile

SEED_GLOBS = [
    "tests/conformance/*.lore",
    "tests/vm/*.lore",
    "tests/fuzz/corpus/*.lore",
    "stdlib/*.lore",
]
ALPHABET = b"(){}[]<>:=;,+-*/%!&|^~?.@#\"'\\\n\t abcdefghijklmnopqrstuvwxyz0123456789_"


def mutate(data: bytes, rng: random.Random) -> bytes:
    out = bytearray(data)
    for _ in range(rng.randint(1, 8)):
        op = rng.randrange(5)
        if op == 0 and out:  # flip a byte
            i = rng.randrange(len(out))
            out[i] ^= 1 << rng.randrange(8)
        elif op == 1 and out:  # delete a slice
            i = rng.randrange(len(out))
            del out[i:i + rng.randint(1, 8)]
        elif op == 2:  # insert bytes
            i = rng.randrange(len(out) + 1)
            chunk = bytes(rng.choice(ALPHABET) for _ in range(rng.randint(1, 8)))
            out[i:i] = chunk
        elif op == 3 and out:  # duplicate a slice
            i = rng.randrange(len(out))
            j = min(len(out), i + rng.randint(1, 32))
            out[i:i] = out[i:j]
        elif op == 4 and out:  # truncate
            out = out[:rng.randrange(len(out))]
    return bytes(out)


def load_seeds() -> list[bytes]:
    seeds: list[bytes] = []
    seen: set[str] = set()
    for pat in SEED_GLOBS:
        for path in sorted(glob.glob(pat)):
            if path in seen:
                continue
            seen.add(path)
            with open(path, "rb") as fh:
                seeds.append(fh.read())
    return seeds


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--bin", default="build/lang")
    ap.add_argument("--iterations", type=int, default=200)
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--receipt", default="")
    ap.add_argument("--failure-dir", default="")
    ap.add_argument("--timeout", type=float, default=5.0)
    args = ap.parse_args(argv)
    if args.iterations < 0:
        print("fuzz: --iterations must be >= 0", file=sys.stderr)
        return 2
    if not os.path.isfile(args.bin):
        print(f"fuzz: compiler binary not found: {args.bin}", file=sys.stderr)
        return 1
    if args.failure_dir:
        os.makedirs(args.failure_dir, exist_ok=True)

    seeds = load_seeds()
    if not seeds:
        print("fuzz: no seed corpus files found", file=sys.stderr)
        return 1
    seed_digest = hashlib.sha256()
    for seed in seeds:
        seed_digest.update(hashlib.sha256(seed).digest())

    rng = random.Random(args.seed)
    case_digest = hashlib.sha256()
    failures: list[dict] = []
    with tempfile.TemporaryDirectory(prefix="lang-fuzz-") as tmp:
        path = os.path.join(tmp, "case.lore")
        for i in range(args.iterations):
            data = mutate(rng.choice(seeds), rng)
            digest = hashlib.sha256(data).hexdigest()
            case_digest.update(data)
            with open(path, "wb") as fh:
                fh.write(data)
            reason = ""
            detail = ""
            try:
                p = subprocess.run([args.bin, "check", path, "--json"],
                                   text=True, stdout=subprocess.PIPE,
                                   stderr=subprocess.PIPE,
                                   timeout=args.timeout)
            except subprocess.TimeoutExpired:
                reason = "timeout"
            else:
                if p.returncode not in (0, 1):
                    reason = f"crash rc={p.returncode}"
                else:
                    try:
                        doc = json.loads(p.stdout or "{}")
                    except json.JSONDecodeError:
                        reason = "invalid_json"
                        detail = repr(p.stdout[:120])
                    else:
                        codes = [d.get("code") for d in doc.get("diagnostics", [])]
                        if "E0000" in codes:
                            reason = "E0000_internal_error"
            if reason:
                failures.append({
                    "iteration": i,
                    "sha256": digest,
                    "reason": reason,
                    "detail": detail,
                })
                print(f"fuzz: FAIL iteration {i} {reason} sha256={digest}",
                      file=sys.stderr)
                if args.failure_dir:
                    artifact = os.path.join(args.failure_dir,
                                            f"{digest}.lore")
                    with open(artifact, "wb") as fh:
                        fh.write(data)

    ok = not failures
    receipt = {
        "schema_version": 1,
        "kind": "frontend-mutation-fuzz",
        "seed": args.seed,
        "iterations": args.iterations,
        "seed_count": len(seeds),
        "seed_corpus_sha256": seed_digest.hexdigest(),
        "case_corpus_sha256": case_digest.hexdigest(),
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
    print(f"fuzz: {'OK' if ok else 'FAILED'} "
          f"(iterations={args.iterations} failures={len(failures)} "
          f"seeds={len(seeds)} corpus={case_digest.hexdigest()[:12]})")
    return 0 if ok else 1


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
