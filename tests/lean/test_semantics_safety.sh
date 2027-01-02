#!/usr/bin/env bash
set -euo pipefail

root="$(cd "$(dirname "$0")/../.." && pwd)"
cd "$root/proofs/lean"

if grep -nE '\b(sorry|admit|axiom)\b' Semantics.lean Safety.lean; then
  echo "error: forbidden proof placeholder found" >&2
  exit 1
fi

lean Semantics.lean
lean Safety.lean
echo "semantics and safety lean checks passed"
