#!/usr/bin/env bash
set -euo pipefail

root="$(cd "$(dirname "$0")/../.." && pwd)"
lean_dir="$root/proofs/lean"

for f in ContractSemantics.lean ContractSafety.lean; do
  if grep -nE '\b(sorry|admit|axiom|native_decide|unsafe)\b' "$lean_dir/$f"; then
    echo "error: forbidden proof token found in $f" >&2
    exit 1
  fi
done

guards="$(grep -c '^#guard ' "$lean_dir/ContractSemantics.lean" "$lean_dir/ContractSafety.lean" | awk -F: '{s+=$2} END {print s}')"
if [ "$guards" -lt 12 ]; then
  echo "error: expected at least 12 executable #guard checks, found $guards" >&2
  exit 1
fi

work="$(mktemp -d "${TMPDIR:-/tmp}/lore-contract-semantics.XXXXXX")"
trap 'rm -rf "$work"' EXIT

cp "$lean_dir/ContractSemantics.lean" "$lean_dir/ContractSafety.lean" \
   "$lean_dir/lean-toolchain" "$work/"

cd "$work"
LEAN_PATH=. lean -o ContractSemantics.olean ContractSemantics.lean
LEAN_PATH=. lean -o ContractSafety.olean ContractSafety.lean

cat > ContractChecks.lean <<'LEAN'
import ContractSafety
open Lore.Contracts

#check @runtimeCheck_traps_on_false
#check @runtimeCheck_fail_closed
#check @ensures_traps_on_false
#check @refinement_traps_on_false
#check @classify_proved_sound
#check @classify_failed_sound
#check @proved_obligation_never_false
#check @classifiedObligation_statusSound
#check @applyWaiver_never_proves
#check @waiver_cannot_masquerade_as_proved
#check @bindSites_fields
#check @bindObligation_id_matches_site
#check @bindSites_two_equal_sites_distinct_ids
#check @measured_loop_terminates
#check @decreases_traps_on_negative
LEAN

LEAN_PATH=. lean ContractChecks.lean

echo "contract semantics and safety lean checks passed ($guards #guard checks)"
