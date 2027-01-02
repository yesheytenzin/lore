#!/usr/bin/env bash
set -euo pipefail

root="$(cd "$(dirname "$0")/../.." && pwd)"
lean_dir="$root/proofs/lean"

for f in OptimizerSemantics.lean OptimizerProofs.lean; do
  if grep -nE '\b(sorry|admit|axiom|native_decide|unsafe)\b' "$lean_dir/$f"; then
    echo "error: forbidden proof token found in $f" >&2
    exit 1
  fi
done

guards="$(grep -c '^#guard ' "$lean_dir/OptimizerSemantics.lean" "$lean_dir/OptimizerProofs.lean" | awk -F: '{s+=$2} END {print s}')"
if [ "$guards" -lt 10 ]; then
  echo "error: expected at least 10 executable #guard checks, found $guards" >&2
  exit 1
fi

work="$(mktemp -d "${TMPDIR:-/tmp}/lore-optimizer-semantics.XXXXXX")"
trap 'rm -rf "$work"' EXIT

cp "$lean_dir/Safety.lean" "$lean_dir/OptimizerSemantics.lean" \
   "$lean_dir/OptimizerProofs.lean" "$lean_dir/lean-toolchain" "$work/"

cd "$work"
LEAN_PATH=. lean -o Safety.olean Safety.lean
LEAN_PATH=. lean -o OptimizerSemantics.olean OptimizerSemantics.lean
LEAN_PATH=. lean -o OptimizerProofs.olean OptimizerProofs.lean

cat > OptimizerChecks.lean <<'LEAN'
import OptimizerProofs
open Lore.Optimizer

#check @foldBody_sound
#check @copyPropBody_sound
#check @deadPureBody_sound
#check @observeFuel_foldCfg
#check @observeFuel_copyPropCfg
#check @observeFuel_deadPureCfg
#check @observeFuel_elimUnusedStore
#check @observeFuel_branchCleanup
#check @observeFuel_flowCleanup
#check @observeFuel_deleteBlock
#check @wellTyped_foldCfg
#check @wellTyped_copyPropCfg
#check @wellTyped_deadPureCfg
#check @wellTyped_elimUnusedStoreCfg
#check @wellTyped_branchCleanup
#check @wellTyped_flowCleanup
#check @wellTyped_deleteBlock
#check @optStep_observes
#check @star_observes
#check @star_wellTyped
#check @star_haltsWithin_iff
#check @star_diverges_iff
LEAN

LEAN_PATH=. lean OptimizerChecks.lean

echo "optimizer semantics and preservation lean checks passed ($guards #guard checks)"
