#!/usr/bin/env bash
set -euo pipefail

root="$(cd "$(dirname "$0")/../.." && pwd)"
lean_dir="$root/proofs/lean"

for f in SsaSemantics.lean ValidateOptimizer.lean; do
  if grep -nE '\b(sorry|admit|axiom|native_decide|unsafe|implemented_by)\b' "$lean_dir/$f"; then
    echo "error: forbidden proof token found in $f" >&2
    exit 1
  fi
done

guards="$(grep -c '^#guard ' "$lean_dir/SsaSemantics.lean" "$lean_dir/ValidateOptimizer.lean" | awk -F: '{s+=$2} END {print s}')"
if [ "$guards" -lt 15 ]; then
  echo "error: expected at least 15 executable #guard checks, found $guards" >&2
  exit 1
fi

lean_bin="$(python3 "$root/scripts/proof_audit.py" --print-lean)"

work="$(mktemp -d "${TMPDIR:-/tmp}/lore-ssa-validation.XXXXXX")"
trap 'rm -rf "$work"' EXIT

cp "$lean_dir/Safety.lean" "$lean_dir/OptimizerSemantics.lean" \
   "$lean_dir/OptimizerProofs.lean" "$lean_dir/SsaSemantics.lean" \
   "$lean_dir/ValidateOptimizer.lean" "$lean_dir/lean-toolchain" "$work/"

cd "$work"
LEAN_PATH=. "$lean_bin" -o Safety.olean Safety.lean
LEAN_PATH=. "$lean_bin" -o SsaSemantics.olean SsaSemantics.lean
LEAN_PATH=. "$lean_bin" -o OptimizerSemantics.olean OptimizerSemantics.lean
LEAN_PATH=. "$lean_bin" -o OptimizerProofs.olean OptimizerProofs.lean
LEAN_PATH=. "$lean_bin" -o ValidateOptimizer.olean ValidateOptimizer.lean

cat > SsaValidationChecks.lean <<'LEAN'
import SsaSemantics
import ValidateOptimizer

#check @Lore.SsaIr.validateFunction_sound
#check @Lore.SsaIr.evalUses_typed'
#check @Lore.SsaIr.execOp_typed
#check @Lore.SsaIr.execInstr_typed'
#check @Lore.SsaIr.runBody_typed
#check @Lore.SsaIr.collectPhis_typed
#check @Lore.SsaIr.applyAssigns_typed
#check @Lore.SsaIr.applyPhis_typed
#check @Lore.SsaIr.stepBlock_typed
#check @Lore.ValidateOptimizer.sameShape_spec
#check @Lore.ValidateOptimizer.eq_of_sameShape_sameOracles
#check @Lore.ValidateOptimizer.noIncomingEdge_not_reachable
#check @Lore.ValidateOptimizer.runPass_optStep
#check @Lore.ValidateOptimizer.runSequence_optStep
#check @Lore.ValidateOptimizer.runSequence_oracles
#check @Lore.ValidateOptimizer.checkTransformation_expected
#check @Lore.ValidateOptimizer.checkTransformation_sound
LEAN

LEAN_PATH=. "$lean_bin" SsaValidationChecks.lean

echo "SSA semantics/validator and optimizer translation-validation lean checks passed ($guards #guard checks)"
