#!/usr/bin/env bash
set -euo pipefail

root="$(cd "$(dirname "$0")/../.." && pwd)"
lean_dir="$root/proofs/lean"

files=(
  A64Encode.lean
  A64Decode.lean
  A64Semantics.lean
  A64Lowering.lean
)

for f in "${files[@]}"; do
  if grep -nE '\b(sorry|admit|axiom|unsafe|native_decide|implemented_by)\b' "$lean_dir/$f"; then
    echo "error: forbidden proof token found in $f" >&2
    exit 1
  fi
done

guards="$(grep -c '^#guard ' "$lean_dir/A64Lowering.lean" || true)"
if [ "$guards" -lt 12 ]; then
  echo "error: A64Lowering expected at least 12 #guard checks, found $guards" >&2
  exit 1
fi

work="$(mktemp -d "${TMPDIR:-/tmp}/lore-a64-lowering.XXXXXX")"
trap 'rm -rf "$work"' EXIT

cp "$lean_dir/A64Encode.lean" \
   "$lean_dir/A64Decode.lean" \
   "$lean_dir/A64Semantics.lean" \
   "$lean_dir/Semantics.lean" \
   "$lean_dir/IrJson.lean" \
   "$lean_dir/Interp.lean" \
   "$lean_dir/A64Lowering.lean" \
   "$lean_dir/lean-toolchain" "$work/"

cd "$work"
export PATH="/home/tenz/.elan/bin:$PATH"
lean -o A64Encode.olean A64Encode.lean
LEAN_PATH=. lean -o A64Decode.olean A64Decode.lean
LEAN_PATH=. lean -o A64Semantics.olean A64Semantics.lean
LEAN_PATH=. lean -o Semantics.olean Semantics.lean
LEAN_PATH=. lean -o IrJson.olean IrJson.lean
LEAN_PATH=. lean -o Interp.olean Interp.lean
LEAN_PATH=. lean -o A64Lowering.olean A64Lowering.lean

cat > LoweringChecks.lean <<'LEAN'
import A64Lowering

#check @Lore.A64Lowering.lower_pushI64
#check @Lore.A64Lowering.lower_pushU64
#check @Lore.A64Lowering.lower_pushBool
#check @Lore.A64Lowering.lower_loadLocal
#check @Lore.A64Lowering.lower_loadGlobal
#check @Lore.A64Lowering.lower_storeLocal
#check @Lore.A64Lowering.lower_storeGlobal
#check @Lore.A64Lowering.lower_dup
#check @Lore.A64Lowering.lower_pop
#check @Lore.A64Lowering.lower_nop
#check @Lore.A64Lowering.lower_label
#check @Lore.A64Lowering.lower_add_u64
#check @Lore.A64Lowering.lower_sub_u64
#check @Lore.A64Lowering.lower_mul_u64
#check @Lore.A64Lowering.lower_add_i64
#check @Lore.A64Lowering.lower_sub_i64
#check @Lore.A64Lowering.lower_mul_i64
#check @Lore.A64Lowering.lower_div_u64
#check @Lore.A64Lowering.lower_mod_u64
#check @Lore.A64Lowering.lower_div_i64
#check @Lore.A64Lowering.lower_mod_i64
#check @Lore.A64Lowering.lower_cmp_bits
#check @Lore.A64Lowering.lower_jmp
#check @Lore.A64Lowering.lower_jz
#check @Lore.A64Lowering.lower_jnz
#check @Lore.A64Lowering.lower_ret
#check @Lore.A64Lowering.lower_print_nl
#check @Lore.A64Lowering.lower_call0_entry
#check @Lore.A64Lowering.lower_call1_entry
#check @Lore.A64Lowering.lower_call0_continue
#check @Lore.A64Lowering.lower_call1_continue
#check @Lore.A64Lowering.lower_call0_bytes
#check @Lore.A64Lowering.lower_call1_bytes
#check @Lore.A64Lowering.lower_add_u64_step
#check @Lore.A64Lowering.lower_add_i64_overflows_to_trap
#check @Lore.A64Lowering.lower_add_i64_nonoverflow_refines
#check @Lore.A64Lowering.lower_ret_step
LEAN

LEAN_PATH=. lean LoweringChecks.lean

echo "a64 lowering machine-word refinement checks passed ($guards #guard checks)"
