#!/usr/bin/env python3
"""Deterministic mutation/fuzz smoke harness for the Lang frontend.

Mutates seeds from tests/conformance and tests/vm with byte flips, deletions,
insertions and truncation, then runs `lang check --json` under a timeout. The
compiler must exit 0 or 1 and must never crash/hang or emit an E0000 internal
error unless the seed already does.

Usage: run_fuzz.py [--bin build/lang] [--iterations N] [--seed S]
"""
from __future__ import annotations

import argparse
import glob
import json
import os
import random
import subprocess
import sys
import tempfile

SEED_GLOBS = ["tests/conformance/*.lore", "tests/vm/*.lore", "stdlib/*.lore"]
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


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--bin", default="build/lang")
    ap.add_argument("--iterations", type=int, default=200)
    ap.add_argument("--seed", type=int, default=1)
    args = ap.parse_args(argv)
    seeds: list[bytes] = []
    for pat in SEED_GLOBS:
        for path in sorted(glob.glob(pat)):
            try:
                seeds.append(open(path, "rb").read())
            except OSError:
                pass
    if not seeds:
        print("fuzz: no seed corpus files found", file=sys.stderr)
        return 1
    rng = random.Random(args.seed)
    crashes = 0
    with tempfile.TemporaryDirectory(prefix="lang-fuzz-") as tmp:
        path = os.path.join(tmp, "case.lore")
        for i in range(args.iterations):
            data = mutate(rng.choice(seeds), rng)
            with open(path, "wb") as fh:
                fh.write(data)
            try:
                p = subprocess.run([args.bin, "check", path, "--json"],
                                   text=True, stdout=subprocess.PIPE,
                                   stderr=subprocess.PIPE, timeout=2.0)
            except subprocess.TimeoutExpired:
                print(f"fuzz: TIMEOUT iteration {i}", file=sys.stderr)
                crashes += 1
                continue
            if p.returncode not in (0, 1):
                print(f"fuzz: CRASH rc={p.returncode} iteration {i}", file=sys.stderr)
                crashes += 1
                continue
            try:
                doc = json.loads(p.stdout or "{}")
            except json.JSONDecodeError:
                print(f"fuzz: invalid JSON iteration {i}: {p.stdout[:120]!r}",
                      file=sys.stderr)
                crashes += 1
                continue
            codes = [d.get("code") for d in doc.get("diagnostics", [])]
            if "E0000" in codes:
                print(f"fuzz: E0000 internal error iteration {i}", file=sys.stderr)
                crashes += 1
    print(f"fuzz: {'OK' if crashes == 0 else 'FAILED'} "
          f"(iterations={args.iterations} crashes={crashes} seeds={len(seeds)})")
    return 0 if crashes == 0 else 1


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
