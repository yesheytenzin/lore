#!/usr/bin/env bash
set -euo pipefail

root="$(cd "$(dirname "$0")/../.." && pwd)"
lean_dir="$root/proofs/lean"

files=(
  X64Encode.lean
  X64Decode.lean
  X64Semantics.lean
  X64Lowering.lean
)

for f in "${files[@]}"; do
  if grep -nE '\b(sorry|admit|axiom|unsafe|native_decide|implemented_by)\b' "$lean_dir/$f"; then
    echo "error: forbidden proof token found in $f" >&2
    exit 1
  fi
done

guards="$(grep -c '^#guard ' "$lean_dir/X64Lowering.lean" || true)"
if [ "$guards" -lt 12 ]; then
  echo "error: X64Lowering expected at least 12 #guard checks, found $guards" >&2
  exit 1
fi

work="$(mktemp -d "${TMPDIR:-/tmp}/lore-x64-lowering.XXXXXX")"
trap 'rm -rf "$work"' EXIT

cp "$lean_dir/X64Encode.lean" \
   "$lean_dir/X64Decode.lean" \
   "$lean_dir/X64Semantics.lean" \
   "$lean_dir/Semantics.lean" \
   "$lean_dir/IrJson.lean" \
   "$lean_dir/Interp.lean" \
   "$lean_dir/X64Lowering.lean" \
   "$lean_dir/lean-toolchain" "$work/"

cd "$work"
export PATH="/home/tenz/.elan/bin:$PATH"
LEAN_PATH=. lean -o X64Encode.olean X64Encode.lean
LEAN_PATH=. lean -o X64Decode.olean X64Decode.lean
LEAN_PATH=. lean -o X64Semantics.olean X64Semantics.lean
LEAN_PATH=. lean -o Semantics.olean Semantics.lean
LEAN_PATH=. lean -o IrJson.olean IrJson.lean
LEAN_PATH=. lean -o Interp.olean Interp.lean
LEAN_PATH=. lean -o X64Lowering.olean X64Lowering.lean

cat > LoweringChecks.lean <<'LEAN'
import X64Lowering

#check @Lore.X64Lowering.lower_pushI64
#check @Lore.X64Lowering.lower_loadLocal
#check @Lore.X64Lowering.lower_storeLocal
#check @Lore.X64Lowering.lower_add_u64
#check @Lore.X64Lowering.lower_sub_u64
#check @Lore.X64Lowering.lower_mul_u64
#check @Lore.X64Lowering.lower_add_i64
#check @Lore.X64Lowering.lower_add_i64_overflows_to_trap
#check @Lore.X64Lowering.lower_add_i64_nonoverflow_refines
#check @Lore.X64Lowering.lower_div_u64
#check @Lore.X64Lowering.lower_mod_u64
#check @Lore.X64Lowering.lower_div_i64
#check @Lore.X64Lowering.lower_mod_i64
#check @Lore.X64Lowering.lower_cmp_bits
#check @Lore.X64Lowering.lower_jz
#check @Lore.X64Lowering.lower_jnz
#check @Lore.X64Lowering.lower_jmp
#check @Lore.X64Lowering.lower_ret
#check @Lore.X64Lowering.lower_ret_step
#check @Lore.X64Lowering.lower_print_nl
#check @Lore.X64Lowering.lower_call0_entry
#check @Lore.X64Lowering.lower_call1_entry
#check @Lore.X64Lowering.lower_call0_continue
#check @Lore.X64Lowering.lower_call1_continue
LEAN

LEAN_PATH=. lean LoweringChecks.lean

echo "x64 lowering machine-word refinement checks passed ($guards #guard checks)"
