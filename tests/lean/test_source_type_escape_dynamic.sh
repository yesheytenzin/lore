#!/usr/bin/env bash
set -euo pipefail

root="$(cd "$(dirname "$0")/../.." && pwd)"
lean_dir="$root/proofs/lean"

files=(
  SourceTypeSystem.lean
  EscapeBoundary.lean
  DynamicBoundary.lean
)

for f in "${files[@]}"; do
  if grep -nE '\b(sorry|admit|axiom|unsafe|native_decide|implemented_by)\b' "$lean_dir/$f"; then
    echo "error: forbidden proof token found in $f" >&2
    exit 1
  fi
done

guard_count() {
  grep -c '^#guard ' "$lean_dir/$1" || true
}
source_guards="$(guard_count SourceTypeSystem.lean)"
escape_guards="$(guard_count EscapeBoundary.lean)"
dynamic_guards="$(guard_count DynamicBoundary.lean)"
if [ "$source_guards" -lt 17 ]; then
  echo "error: SourceTypeSystem expected at least 17 #guard checks, found $source_guards" >&2
  exit 1
fi
if [ "$escape_guards" -lt 10 ]; then
  echo "error: EscapeBoundary expected at least 10 #guard checks, found $escape_guards" >&2
  exit 1
fi
if [ "$dynamic_guards" -lt 7 ]; then
  echo "error: DynamicBoundary expected at least 7 #guard checks, found $dynamic_guards" >&2
  exit 1
fi

work="$(mktemp -d "${TMPDIR:-/tmp}/lore-source-type-escape.XXXXXX")"
trap 'rm -rf "$work"' EXIT

cp "$lean_dir/IrJson.lean" \
   "$lean_dir/Semantics.lean" \
   "$lean_dir/Safety.lean" \
   "$lean_dir/Validate.lean" \
   "$lean_dir/SourceTypeSystem.lean" \
   "$lean_dir/EscapeBoundary.lean" \
   "$lean_dir/DynamicBoundary.lean" \
   "$lean_dir/lean-toolchain" "$work/"

cd "$work"
LEAN_PATH=. lean -o IrJson.olean IrJson.lean
LEAN_PATH=. lean -o Semantics.olean Semantics.lean
LEAN_PATH=. lean -o Safety.olean Safety.lean
LEAN_PATH=. lean -o Validate.olean Validate.lean
LEAN_PATH=. lean -o SourceTypeSystem.olean SourceTypeSystem.lean
LEAN_PATH=. lean -o EscapeBoundary.olean EscapeBoundary.lean
LEAN_PATH=. lean -o DynamicBoundary.olean DynamicBoundary.lean

cat > SourceEscapeChecks.lean <<'LEAN'
import SourceTypeSystem
import EscapeBoundary
import DynamicBoundary

#check @Lore.SourceTypes.infer_sound
#check @Lore.SourceTypes.checkFunction_source_wellTyped
#check @Lore.SourceTypes.checkFunction_sound
#check @Lore.SourceTypes.checkFunction_progress
#check @Lore.SourceTypes.checkFunction_preservation
#check @Lore.SourceTypes.checkBlock_sound_accepts
#check @Lore.SourceTypes.evalExpr_typed
#check @Lore.SourceTypes.evalBlock_typed
#check @Lore.SourceTypes.evalBlock_returns
#check @Lore.SourceTypes.compileExpr_runs
#check @Lore.SourceTypes.compileBlock_runs_accepted
#check @Lore.SourceTypes.checkFunction_value_preservation

#check @Lore.Escape.waiver_requires_approval_and_justification
#check @Lore.Escape.unaudited_site_never_authorized
#check @Lore.Escape.failed_or_unproved_without_valid_waiver_not_authorized
#check @Lore.Escape.checkProgram_all_sites_authorized
#check @Lore.Escape.checkProgram_all_nodes_ok
#check @Lore.Escape.callOk_node_target_exists
#check @Lore.Escape.callOk_unsafe_primitive_has_authorized_site
#check @Lore.Escape.checkProgram_unsafe_call_backed_by_audited_site
#check @Lore.Escape.safe_node_never_calls_unsafe_primitive
#check @Lore.Escape.checkProgram_rejects_unaudited_unsafe_primitive_call

#check @Lore.DynamicBoundary.checkStaticImage_sound
#check @Lore.DynamicBoundary.accepted_image_has_no_dynamic_feature
#check @Lore.DynamicBoundary.accepted_image_imports_static
#check @Lore.DynamicBoundary.dynamic_library_import_rejected
#check @Lore.DynamicBoundary.dynamic_relocation_rejected
#check @Lore.DynamicBoundary.shared_object_writer_rejected
#check @Lore.DynamicBoundary.loader_symbol_rejected
LEAN

LEAN_PATH=. lean SourceEscapeChecks.lean

echo "source typing and escape/dynamic boundary lean checks passed ($source_guards/$escape_guards/$dynamic_guards #guard checks)"
