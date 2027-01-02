#!/usr/bin/env bash
set -euo pipefail

root="$(cd "$(dirname "$0")/../.." && pwd)"
lean_dir="$root/proofs/lean"

for f in AggregateSemantics.lean AggregateSafety.lean; do
  if grep -nE '\b(sorry|admit|axiom|native_decide|unsafe)\b' "$lean_dir/$f"; then
    echo "error: forbidden proof placeholder or unsafe token found in $f" >&2
    exit 1
  fi
done

work="$(mktemp -d "${TMPDIR:-/tmp}/lore-aggregate-semantics.XXXXXX")"
trap 'rm -rf "$work"' EXIT

cp "$lean_dir/AggregateSemantics.lean" "$lean_dir/AggregateSafety.lean" \
   "$lean_dir/lean-toolchain" "$work/"

cd "$work"
lean -o AggregateSemantics.olean AggregateSemantics.lean
LEAN_PATH=. lean AggregateSafety.lean

echo "aggregate semantics and safety lean checks passed"
