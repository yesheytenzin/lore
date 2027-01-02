#!/usr/bin/env bash
set -euo pipefail

root="$(cd "$(dirname "$0")/../.." && pwd)"
lean_dir="$root/proofs/lean"

for f in SemanticsExtended.lean SafetyExtended.lean; do
  if grep -nE '\b(sorry|admit|axiom)\b' "$lean_dir/$f"; then
    echo "error: forbidden proof placeholder found in $f" >&2
    exit 1
  fi
done

work="$(mktemp -d "${TMPDIR:-/tmp}/lore-semantics-extended.XXXXXX")"
trap 'rm -rf "$work"' EXIT

cp "$lean_dir/SemanticsExtended.lean" "$lean_dir/SafetyExtended.lean" \
   "$lean_dir/lean-toolchain" "$work/"

cd "$work"
lean -o SemanticsExtended.olean SemanticsExtended.lean
LEAN_PATH=. lean SafetyExtended.lean

echo "extended semantics and safety lean checks passed"
