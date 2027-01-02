#!/usr/bin/env bash
set -euo pipefail

root="$(cd "$(dirname "$0")/../.." && pwd)"
lean_dir="$root/proofs/lean"

files=(
  SourceTypeSystem.lean OwnershipSemantics.lean OwnershipSafety.lean
  CleanupSemantics.lean CleanupSafety.lean ContractSemantics.lean
  ContractSafety.lean CompilerChain.lean
)
for f in "${files[@]}"; do
  if grep -nE '\b(sorry|admit|axiom|unsafe|native_decide|implemented_by)\b' "$lean_dir/$f"; then
    echo "error: forbidden proof token found in $f" >&2
    exit 1
  fi
done

guards="$(grep -c '^#guard ' "$lean_dir/CompilerChain.lean")"
if [ "$guards" -lt 14 ]; then
  echo "error: CompilerChain expected at least 14 #guard checks, found $guards" >&2
  exit 1
fi
source_guards="$(grep -c '^#guard ' "$lean_dir/SourceTypeSystem.lean")"
if [ "$source_guards" -lt 40 ]; then
  echo "error: SourceTypeSystem expected at least 40 #guard checks, found $source_guards" >&2
  exit 1
fi

work="$(mktemp -d "${TMPDIR:-/tmp}/lore-compiler-chain.XXXXXX")"
trap 'rm -rf "$work"' EXIT

cp "$lean_dir/IrJson.lean" "$lean_dir/Semantics.lean" "$lean_dir/Safety.lean" \
   "$lean_dir/Validate.lean" "$lean_dir/SourceTypeSystem.lean" \
   "$lean_dir/MemorySemantics.lean" "$lean_dir/MemorySafety.lean" \
   "$lean_dir/OwnershipSemantics.lean" "$lean_dir/OwnershipSafety.lean" \
   "$lean_dir/CleanupSemantics.lean" "$lean_dir/CleanupSafety.lean" \
   "$lean_dir/ContractSemantics.lean" "$lean_dir/ContractSafety.lean" \
   "$lean_dir/OptimizerSemantics.lean" "$lean_dir/OptimizerProofs.lean" \
   "$lean_dir/ValidateOptimizer.lean" "$lean_dir/CompilerChain.lean" \
   "$lean_dir/lean-toolchain" "$work/"

cd "$work"
LEAN_PATH=. lean -o IrJson.olean IrJson.lean
LEAN_PATH=. lean -o Semantics.olean Semantics.lean
LEAN_PATH=. lean -o Safety.olean Safety.lean
LEAN_PATH=. lean -o Validate.olean Validate.lean
LEAN_PATH=. lean -o SourceTypeSystem.olean SourceTypeSystem.lean
LEAN_PATH=. lean -o MemorySemantics.olean MemorySemantics.lean
LEAN_PATH=. lean -o MemorySafety.olean MemorySafety.lean
LEAN_PATH=. lean -o OwnershipSemantics.olean OwnershipSemantics.lean
LEAN_PATH=. lean -o OwnershipSafety.olean OwnershipSafety.lean
LEAN_PATH=. lean -o CleanupSemantics.olean CleanupSemantics.lean
LEAN_PATH=. lean -o CleanupSafety.olean CleanupSafety.lean
LEAN_PATH=. lean -o ContractSemantics.olean ContractSemantics.lean
LEAN_PATH=. lean -o ContractSafety.olean ContractSafety.lean
LEAN_PATH=. lean -o OptimizerSemantics.olean OptimizerSemantics.lean
LEAN_PATH=. lean -o OptimizerProofs.olean OptimizerProofs.lean
LEAN_PATH=. lean -o ValidateOptimizer.olean ValidateOptimizer.lean
LEAN_PATH=. lean -o CompilerChain.olean CompilerChain.lean

cat > CompilerChainChecks.lean <<'LEAN'
import CompilerChain

-- Source aggregate/tuple/fixed-array/enum and loop/break/continue surfaces
#check @Lore.SourceTypes.evalA_typed
#check @Lore.SourceTypes.evalAList_typed
#check @Lore.SourceTypes.checkLBlock_sound
#check @Lore.SourceTypes.evalLBlock_typed

-- Ownership/borrow plan and cleanup plan checkers
#check @Lore.Ownership.ownsOk_empty
#check @Lore.Ownership.runPlanOp_ownsOk
#check @Lore.Ownership.checkOwnershipPlan_ownsOk
#check @Lore.Ownership.accepted_plan_safe
#check @Lore.Cleanup.checkCleanupPlan_done
#check @Lore.Cleanup.accepted_cleanup_not_trapped
#check @Lore.Cleanup.normal_exit_plan_trace
#check @Lore.Cleanup.repeatStatements_succ
#check @Lore.Cleanup.repeatStatements_length

-- Compositional call-summary contract surfaces
#check @Lore.Contracts.checkSummary_sound
#check @Lore.Contracts.checkImplies_sound
#check @Lore.Contracts.checkCallRequires_sound
#check @Lore.Contracts.compose_call_sound
#check @Lore.Contracts.runCallContract_ok_props
#check @Lore.Contracts.runCallContract_fail_closed

-- Integrated bundle and source-to-optimizer translation-validation surfaces
#check @Lore.Chain.source_contract_ok_props
#check @Lore.Chain.initOwnState_ownsOk
#check @Lore.Chain.supportGate_fields
#check @Lore.Chain.checkSourceBundle_sound
#check @Lore.Chain.bundle_value_and_safety
#check @Lore.Chain.linear_source_optimizer_value_preservation
LEAN

LEAN_PATH=. lean CompilerChainChecks.lean

echo "source/ownership/cleanup/contract/optimizer chain lean checks passed ($guards chain, $source_guards source #guard checks)"
