#!/usr/bin/env bash
set -euo pipefail

root="$(cd "$(dirname "$0")/../.." && pwd)"
lean_dir="$root/proofs/lean"

for f in A64Encode.lean A64Decode.lean A64Semantics.lean; do
  if grep -nE '\b(sorry|admit|axiom)\b' "$lean_dir/$f"; then
    echo "error: forbidden proof placeholder found in $f" >&2
    exit 1
  fi
done

work="$(mktemp -d "${TMPDIR:-/tmp}/lore-a64-decode.XXXXXX")"
trap 'rm -rf "$work"' EXIT

cp "$lean_dir/A64Encode.lean" "$lean_dir/A64Decode.lean" \
   "$lean_dir/A64Semantics.lean" "$lean_dir/lean-toolchain" "$work/"

cd "$work"
lean -o A64Encode.olean A64Encode.lean
LEAN_PATH=. lean -o A64Decode.olean A64Decode.lean
LEAN_PATH=. lean A64Semantics.lean

echo "a64 decode and semantics lean checks passed"
