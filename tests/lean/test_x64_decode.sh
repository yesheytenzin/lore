#!/usr/bin/env bash
set -euo pipefail

root="$(cd "$(dirname "$0")/../.." && pwd)"
lean_dir="$root/proofs/lean"

for f in X64Decode.lean X64Semantics.lean; do
  if grep -nE '\b(sorry|admit|axiom)\b' "$lean_dir/$f"; then
    echo "error: forbidden proof placeholder found in $f" >&2
    exit 1
  fi
done

work="$(mktemp -d "${TMPDIR:-/tmp}/lore-x64-decode.XXXXXX")"
trap 'rm -rf "$work"' EXIT

cp "$lean_dir/X64Encode.lean" "$lean_dir/X64Decode.lean" \
   "$lean_dir/X64Semantics.lean" "$lean_dir/lean-toolchain" "$work/"

cd "$work"
lean -o X64Encode.olean X64Encode.lean
LEAN_PATH=. lean -o X64Decode.olean X64Decode.lean
LEAN_PATH=. lean X64Semantics.lean

echo "x64 decode and semantics lean checks passed"
