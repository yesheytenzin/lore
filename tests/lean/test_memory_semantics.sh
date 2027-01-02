#!/usr/bin/env bash
set -euo pipefail

root="$(cd "$(dirname "$0")/../.." && pwd)"
lean_dir="$root/proofs/lean"

for f in MemorySemantics.lean MemorySafety.lean; do
  if grep -nE '\b(sorry|admit|axiom|native_decide|unsafe)\b' "$lean_dir/$f"; then
    echo "error: forbidden proof placeholder or unsafe token found in $f" >&2
    exit 1
  fi
done

work="$(mktemp -d "${TMPDIR:-/tmp}/lore-memory-semantics.XXXXXX")"
trap 'rm -rf "$work"' EXIT

cp "$lean_dir/MemorySemantics.lean" "$lean_dir/MemorySafety.lean" \
   "$lean_dir/lean-toolchain" "$work/"

cd "$work"
lean -o MemorySemantics.olean MemorySemantics.lean
LEAN_PATH=. lean MemorySafety.lean

echo "memory semantics and safety lean checks passed"
