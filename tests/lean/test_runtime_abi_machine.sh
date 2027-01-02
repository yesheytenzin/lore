#!/usr/bin/env bash
set -euo pipefail

root="$(cd "$(dirname "$0")/../.." && pwd)"
lean_dir="$root/proofs/lean"

for f in RuntimeAbiMachine.lean RuntimeAbiRefinement.lean; do
  if grep -nE '\b(sorry|admit|axiom|native_decide|unsafe|implemented_by)\b' "$lean_dir/$f"; then
    echo "error: forbidden proof token found in $f" >&2
    exit 1
  fi
done

guards="$(grep -c '^#guard ' "$lean_dir/RuntimeAbiMachine.lean" "$lean_dir/RuntimeAbiRefinement.lean" | awk -F: '{s+=$2} END {print s}')"
if [ "$guards" -lt 120 ]; then
  echo "error: expected at least 120 executable #guard checks, found $guards" >&2
  exit 1
fi

# The bounded slice must reference the actual runtime helper instruction forms
# and the real header constants it models.
x64="$root/src/runtime/librt_x64.S"
arm64="$root/src/runtime/librt_arm64.S"
header="$root/src/runtime/librt.h"
grep -q 'lang_rt_bounds:' "$x64"
grep -q 'lang_rt_add_i32:' "$x64"
grep -q 'lang_rt_assert:' "$x64"
grep -q 'lang_rt_str_len:' "$x64"
grep -q 'movl \$SYS_EXIT_GROUP, %eax' "$x64"
grep -q 'lang_rt_sub_i32:' "$x64"
grep -q 'lang_rt_neg_i32:' "$x64"
grep -q 'lang_rt_add_i64:' "$x64"
grep -q 'lang_rt_sub_i64:' "$x64"
grep -q 'lang_rt_futex_wake:' "$x64"
grep -q 'movl \$LANG_RT_ABI_VERSION, %eax' "$x64"
grep -q 'DEFUN lang_rt_bounds' "$arm64"
grep -q 'DEFUN lang_rt_add_i32' "$arm64"
grep -q 'DEFUN lang_rt_sub_i32' "$arm64"
grep -q 'DEFUN lang_rt_neg_i32' "$arm64"
grep -q 'DEFUN lang_rt_add_i64' "$arm64"
grep -q 'DEFUN lang_rt_sub_i64' "$arm64"
grep -q 'DEFUN lang_rt_assert' "$arm64"
grep -q 'DEFUN lang_rt_futex_wake' "$arm64"
grep -q 'mov x0, #LANG_RT_ABI_VERSION' "$arm64"
grep -q 'mov w2, w1' "$arm64"
grep -q 'mov w1, #FUTEX_WAKE' "$arm64"
grep -q 'adds w2, w0, w1' "$arm64"
grep -q 'sxtw x0, w2' "$arm64"
grep -q 'ubfx x23, x19, #0, #HANDLE_SLOT_BITS' "$arm64"
grep -q 'DEFUN lang_rt_str_len' "$arm64"
grep -q 'lsr x21, x19, #4' "$arm64"
grep -q 'mov x8, #SYS_EXIT_GROUP' "$arm64"
grep -qE '^#define LANG_RT_HANDLE_BASE_SLOTS 4096u$' "$header"

work="$(mktemp -d "${TMPDIR:-/tmp}/lore-runtime-abi-machine.XXXXXX")"
trap 'rm -rf "$work"' EXIT

cp "$lean_dir/RuntimeAbi.lean" "$lean_dir/RuntimeAbiMachine.lean" \
   "$lean_dir/RuntimeAbiRefinement.lean" "$lean_dir/lean-toolchain" "$work/"

cd "$work"
LEAN_PATH=. lean -o RuntimeAbi.olean RuntimeAbi.lean
LEAN_PATH=. lean -o RuntimeAbiMachine.olean RuntimeAbiMachine.lean
LEAN_PATH=. lean -o RuntimeAbiRefinement.olean RuntimeAbiRefinement.lean

cat > MachineChecks.lean <<'LEAN'
import RuntimeAbiRefinement
open Lore.RuntimeAbi
open Lore.RuntimeAbiMachine
open Lore.RuntimeAbiRefinement

#check @x64_bounds_refines
#check @a64_bounds_refines
#check @x64_assert_refines
#check @x64_str_len_refines
#check @a64_str_len_refines
#check @x64_exit_tail_refines
#check @a64_exit_tail_refines
#check @x64_add_i32_refines
#check @a64_add_i32_refines
#check @a64_handle_decode_refines
#check @a64_sizeclass_refines
#check @s32_ofS32
#check @overflow_u_v
#check @s32_add_mod
#check @s32_signextend32
#check @nat_or_shift_add
#check @sub_one_mod64
#check @x64_sub_i32_refines
#check @a64_sub_i32_refines
#check @x64_neg_i32_refines
#check @a64_neg_i32_refines
#check @a64_assert_refines
#check @x64_futex_wake_refines
#check @a64_futex_wake_refines
#check @runtimeAbi_version_refines
LEAN

LEAN_PATH=. lean MachineChecks.lean

echo "runtime ABI bounded machine checks passed ($guards #guard checks)"
