#!/usr/bin/env bash
set -euo pipefail

root="$(cd "$(dirname "$0")/../.." && pwd)"
lean_dir="$root/proofs/lean"

for f in RuntimeAbi.lean RuntimeAbiSafety.lean; do
  if grep -nE '\b(sorry|admit|axiom|native_decide|unsafe)\b' "$lean_dir/$f"; then
    echo "error: forbidden proof token found in $f" >&2
    exit 1
  fi
done

guards="$(grep -c '^#guard ' "$lean_dir/RuntimeAbi.lean" "$lean_dir/RuntimeAbiSafety.lean" | awk -F: '{s+=$2} END {print s}')"
if [ "$guards" -lt 120 ]; then
  echo "error: expected at least 120 executable #guard checks, found $guards" >&2
  exit 1
fi

# Keep the model's public ABI constants pinned to librt.h.
header="$root/src/runtime/librt.h"
check_define() {
  local name="$1" value="$2"
  if ! grep -qE "^#define ${name} ${value}(u|uU|U)?$" "$header"; then
    echo "error: $header does not define ${name} as ${value}" >&2
    exit 1
  fi
}
check_define LANG_RT_TRAP_EXIT_CODE 101
check_define LANG_RT_FATAL_EXIT_CODE 1
check_define LANG_RT_HEAP_STATS_BYTES 80
check_define LANG_RT_HANDLE_SLOTS 65536
check_define LANG_RT_HANDLE_MAX_SLOTS 1048576
check_define LANG_RT_HANDLE_BASE_SLOTS 4096
check_define LANG_RT_TASK_DEFAULT_WORKERS 4

work="$(mktemp -d "${TMPDIR:-/tmp}/lore-runtime-abi.XXXXXX")"
trap 'rm -rf "$work"' EXIT

cp "$lean_dir/RuntimeAbi.lean" "$lean_dir/RuntimeAbiSafety.lean" \
   "$lean_dir/lean-toolchain" "$work/"

cd "$work"
LEAN_PATH=. lean -o RuntimeAbi.olean RuntimeAbi.lean
LEAN_PATH=. lean -o RuntimeAbiSafety.olean RuntimeAbiSafety.lean

cat > RuntimeChecks.lean <<'LEAN'
import RuntimeAbiSafety
open Lore.RuntimeAbi

#check @trapCode_all_codes
#check @trapCode_exitStatus
#check @trapResult_exitStatus
#check @fatalResult_exitStatus
#check @trapLine_r0001
#check @assert_true_ok
#check @assert_false_fatal
#check @checkI32_accept
#check @checkI32_reject
#check @checkU32_accept
#check @checkU64_accept
#check @addI32_ok
#check @addI32_overflow_traps
#check @mulI32_overflow_traps
#check @negI32_min_traps
#check @addI64_overflow_traps
#check @divI32_zero_traps
#check @modI64_zero_traps
#check @divI32_min_neg_one_traps
#check @divU32_zero_traps
#check @divU32_result_bounded
#check @modU32_result_bounded
#check @boundsCheck_ok_iff
#check @boundsCheck_accept_lt
#check @boundsCheck_reject_ge
#check @strReadByte_ok
#check @strReadByte_oob_traps
#check @strReadByte_wellFormed_ok
#check @strSliceChecked_ok
#check @strSliceChecked_start_oob_traps
#check @strSliceChecked_count_oob_traps
#check @strSliceChecked_bounds
#check @strSliceChecked_no_overflow
#check @strSliceChecked_wellFormed
#check @strSliceClamped_len_le
#check @strConcat_overflow_fatal
#check @strConcat_oom_fatal
#check @strConcat_ok
#check @strConcat_never_overflows
#check @strConcat_wellFormed
#check @strEqual_self
#check @strCompare_bounded
#check @strCompare_self_zero
#check @checkedCopyRange_ok
#check @checkedCopyRange_invalid_traps
#check @checkedCopyRange_accept_bounds
#check @aggregateCopy_bounds
#check @arrayCopy_ok_conditions
#check @arrayCopy_accept_bounds
#check @arrayCopy_dst_oob_traps
#check @arrayCopy_byte_overflow_traps
#check @copyBytes_ok_bounds
#check @copyBytes_ok_length
#check @copyBytes_oob_traps
#check @alignUp16_ok_props
#check @allocCapacity_props
#check @allocCapacity_zero
#check @allocCapacity_overflow_null
#check @allocBlockAt_ok_props
#check @allocBlockAt_zero_size
#check @allocBlockAt_misaligned_null
#check @sizeClass_bounds
#check @sizeClass_invalid
#check @cacheClass_bounds
#check @heapStatsRequestOk_ok
#check @heapStatsRequest_null_einval
#check @heapStatsRequest_short_einval
#check @heapStatsRequest_ok_status
#check @decodeSlotRaw_lt_max
#check @decodeGenRaw_lt
#check @encodeHandleRaw_valid_lt
#check @encodeHandle_ok
#check @encodeHandle_reject_gen
#check @encodeHandle_reject_slot
#check @encodeHandle_fits
#check @encodeHandle_base_slot
#check @nextGeneration_lt
#check @nextGeneration_ne_self
#check @lookupHandle_invalid_slot
#check @lookupHandle_empty
#check @lookupHandle_wrong_gen
#check @lookupHandle_accept_props
#check @handleAccept_false_of_stale
#check @abiLayout_argument_count
#check @abiLayout_stack_align_16
#check @abiLayout_argRegs_distinct
#check @abiLayout_calleeSaved_distinct
#check @abiLayout_arg_callee_disjoint
#check @abiLayout_x64_layout
#check @abiLayout_arm64_layout
#check @abiLayout_riscv64_layout
#check @riscv64_syscall_numbers
#check @strDescriptor_layout
#check @x64_syscall_write
#check @arm64_syscall_write
#check @x64_syscall_mmap
#check @arm64_syscall_mmap
#check @syscallNumber_deterministic
#check @decodeSyscallReturn_nonneg
#check @decodeSyscallReturn_error
#check @decodeSyscallReturn_eintr
#check @decodeSyscallReturn_etimedout
#check @decodeSyscallReturn_ecanceled
LEAN

LEAN_PATH=. lean RuntimeChecks.lean

echo "runtime ABI lean checks passed ($guards #guard checks)"
