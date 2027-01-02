#!/usr/bin/env bash
set -euo pipefail

root="$(cd "$(dirname "$0")/../.." && pwd)"
lean_dir="$root/proofs/lean"

files=(
  RiscvEncode.lean
  RiscvDecode.lean
  RiscvSemantics.lean
  RiscvLowering.lean
)

for f in "${files[@]}"; do
  if grep -nE '\b(sorry|admit|axiom|unsafe|native_decide|implemented_by)\b' "$lean_dir/$f"; then
    echo "error: forbidden proof token found in $f" >&2
    exit 1
  fi
done

guards="$(grep -c '^#guard ' "$lean_dir/RiscvLowering.lean" || true)"
if [ "$guards" -lt 18 ]; then
  echo "error: RiscvLowering expected at least 18 #guard checks, found $guards" >&2
  exit 1
fi

work="$(mktemp -d "${TMPDIR:-/tmp}/lore-riscv-lowering.XXXXXX")"
trap 'rm -rf "$work"' EXIT

cp "$lean_dir/RiscvEncode.lean" \
   "$lean_dir/RiscvDecode.lean" \
   "$lean_dir/RiscvSemantics.lean" \
   "$lean_dir/Semantics.lean" \
   "$lean_dir/IrJson.lean" \
   "$lean_dir/Interp.lean" \
   "$lean_dir/RiscvLowering.lean" \
   "$lean_dir/lean-toolchain" "$work/"

cd "$work"
export PATH="/home/tenz/.elan/bin:$PATH"
lean -o RiscvEncode.olean RiscvEncode.lean
LEAN_PATH=. lean -o RiscvDecode.olean RiscvDecode.lean
LEAN_PATH=. lean -o RiscvSemantics.olean RiscvSemantics.lean
LEAN_PATH=. lean -o Semantics.olean Semantics.lean
LEAN_PATH=. lean -o IrJson.olean IrJson.lean
LEAN_PATH=. lean -o Interp.olean Interp.lean
LEAN_PATH=. lean -o RiscvLowering.olean RiscvLowering.lean

cat > LoweringChecks.lean <<'LEAN'
import RiscvLowering

#check @Lore.RiscvLowering.lower_pushI64
#check @Lore.RiscvLowering.lower_pushU64
#check @Lore.RiscvLowering.lower_pushBool
#check @Lore.RiscvLowering.lower_loadLocal
#check @Lore.RiscvLowering.lower_loadGlobal
#check @Lore.RiscvLowering.lower_storeLocal
#check @Lore.RiscvLowering.lower_storeGlobal
#check @Lore.RiscvLowering.lower_dup
#check @Lore.RiscvLowering.lower_pop
#check @Lore.RiscvLowering.lower_nop
#check @Lore.RiscvLowering.lower_label
#check @Lore.RiscvLowering.lower_add_u64
#check @Lore.RiscvLowering.lower_sub_u64
#check @Lore.RiscvLowering.lower_mul_u64
#check @Lore.RiscvLowering.lower_add_i64
#check @Lore.RiscvLowering.lower_sub_i64
#check @Lore.RiscvLowering.lower_mul_i64
#check @Lore.RiscvLowering.lower_div_u64
#check @Lore.RiscvLowering.lower_mod_u64
#check @Lore.RiscvLowering.lower_div_i64
#check @Lore.RiscvLowering.lower_mod_i64
#check @Lore.RiscvLowering.lower_jmp
#check @Lore.RiscvLowering.lower_jz
#check @Lore.RiscvLowering.lower_jnz
#check @Lore.RiscvLowering.lower_ret
#check @Lore.RiscvLowering.lower_print_nl
#check @Lore.RiscvLowering.lower_call0_entry
#check @Lore.RiscvLowering.lower_call1_entry
#check @Lore.RiscvLowering.lower_call0_continue
#check @Lore.RiscvLowering.lower_call1_continue
#check @Lore.RiscvLowering.lower_call0_bytes
#check @Lore.RiscvLowering.lower_call1_bytes
#check @Lore.RiscvLowering.lower_add_u64_step
#check @Lore.RiscvLowering.lower_add_i64_overflows_to_trap
#check @Lore.RiscvLowering.lower_add_i64_nonoverflow_refines
#check @Lore.RiscvLowering.lower_div_u64_traps_zero
#check @Lore.RiscvLowering.lower_ret_step
#check @Lore.RiscvLowering.mov64Words_value
#check @Lore.RiscvLowering.exec_load_two
#check @Lore.RiscvLowering.frame_binary_finish
#check @Lore.RiscvDecode.decode_mul
#check @Lore.RiscvDecode.decode_div
#check @Lore.RiscvSemantics.stepBytes_mul
#check @Lore.RiscvSemantics.stepBytes_div
LEAN

LEAN_PATH=. lean LoweringChecks.lean

echo "riscv lowering machine-word refinement checks passed ($guards #guard checks)"
