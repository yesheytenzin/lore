#!/usr/bin/env bash
set -euo pipefail

root="$(cd "$(dirname "$0")/../.." && pwd)"
lean_dir="$root/proofs/lean"

for f in RuntimeAbiLifecycle.lean RuntimeAbiLifecycleSafety.lean; do
  if grep -nE '\b(sorry|admit|axiom|native_decide|unsafe|implemented_by)\b' "$lean_dir/$f"; then
    echo "error: forbidden proof token found in $f" >&2
    exit 1
  fi
done

guards="$(grep -c '^#guard ' "$lean_dir/RuntimeAbiLifecycle.lean" "$lean_dir/RuntimeAbiLifecycleSafety.lean" | awk -F: '{s+=$2} END {print s}')"
if [ "$guards" -lt 35 ]; then
  echo "error: expected at least 35 executable #guard checks, found $guards" >&2
  exit 1
fi

# Pin the modeled lifecycle constants and transitions to librt.h / the assembly.
header="$root/src/runtime/librt.h"
x64="$root/src/runtime/librt_x64.S"
arm64="$root/src/runtime/librt_arm64.S"
check_define() {
  local name="$1" value="$2"
  if ! grep -qE "^#define ${name} ${value}(u|uU|U)?$" "$header"; then
    echo "error: $header does not define ${name} as ${value}" >&2
    exit 1
  fi
}
check_define LANG_RT_ABI_VERSION 6
check_define LANG_RT_TRAP_EXIT_CODE 101
check_define LANG_RT_FATAL_EXIT_CODE 1
check_define LANG_RT_HEAP_STATS_BYTES 80
check_define LANG_RT_HANDLE_SLOTS 65536
check_define LANG_RT_HANDLE_MAX_SLOTS 1048576
check_define LANG_RT_HANDLE_BASE_SLOTS 4096

grep -q 'lang_rt_alloc:' "$x64"
grep -q 'lang_rt_free:' "$x64"
grep -q 'lang_rt_str_free:' "$x64"
grep -q 'lang_rt_heap_stats:' "$x64"
grep -q 'lang_rt_heap_alloc_bytes:' "$x64"
grep -q 'lang_rt_heap_double_free_count' "$x64"
grep -q 'lang_rt_heap_alloc_count' "$x64"
grep -q 'lang_rt_heap_live_bytes' "$x64"
grep -q '\.Lhandle_insert:' "$x64"
grep -q '\.Lhandle_acquire:' "$x64"
grep -q '\.Lhandle_unlink:' "$x64"
grep -q 'HANDLE_GEN_MASK' "$x64"
grep -q 'DEFUN lang_rt_alloc' "$arm64"
grep -q 'DEFUN lang_rt_free' "$arm64"
grep -q 'DEFUN lang_rt_str_free' "$arm64"
grep -q 'DEFUN lang_rt_futex_wake' "$arm64"
grep -q 'DEFUN lang_rt_heap_stats' "$arm64"
grep -q '\.Lhandle_insert' "$arm64"
grep -q '\.Lhandle_acquire' "$arm64"
grep -q '\.Lhandle_unlink' "$arm64"

work="$(mktemp -d "${TMPDIR:-/tmp}/lore-runtime-abi-lifecycle.XXXXXX")"
trap 'rm -rf "$work"' EXIT

cp "$lean_dir/RuntimeAbi.lean" "$lean_dir/RuntimeAbiSafety.lean" \
   "$lean_dir/RuntimeAbiLifecycle.lean" "$lean_dir/RuntimeAbiLifecycleSafety.lean" \
   "$lean_dir/lean-toolchain" "$work/"

cd "$work"
LEAN_PATH=. lean -o RuntimeAbi.olean RuntimeAbi.lean
LEAN_PATH=. lean -o RuntimeAbiSafety.olean RuntimeAbiSafety.lean
LEAN_PATH=. lean -o RuntimeAbiLifecycle.olean RuntimeAbiLifecycle.lean
LEAN_PATH=. lean -o RuntimeAbiLifecycleSafety.olean RuntimeAbiLifecycleSafety.lean

cat > LifecycleChecks.lean <<'LEAN'
import RuntimeAbiLifecycleSafety
open Lore.RuntimeAbiLifecycle

#check @decodeHandle_encodeHandleRaw
#check @encodeHandleRaw_validDecode
#check @decodeSlotRaw_encodeHandleRaw
#check @decodeGenRaw_encodeHandleRaw
#check @handleInsert_ok_props
#check @handleInsert_full_unchanged
#check @handleAcquire_ok_props
#check @handleAcquire_invalid_unchanged
#check @handleRelease_ok_props
#check @handleRelease_ok_token_stale
#check @handleRelease_invalid_unchanged
#check @handleAcquire_after_release_invalid
#check @allocState_ok_props
#check @allocState_null_unchanged
#check @takeReusable_spec
#check @freeBlockById_spec
#check @freeState_freed_props
#check @freeState_doubleFree_props
#check @freeState_null_unchanged
#check @freeState_invalid_unchanged
#check @strFreeState_ok_props
#check @strFreeState_invalid_unchanged
#check @heapStateContract_sound
#check @handleTableContract_sound
#check @emptyHeap_contract
#check @emptyHandleTable_contract
#check @futexWait_mismatch_unchanged
#check @futexWait_parked_props
#check @futexWake_zero_unchanged
#check @futexWake_conserves
#check @futexWake_never_overwakes
#check @startup_mismatch_aborts_unchanged
#check @startup_accept_ready
#check @exitStatusFor_ok
#check @exitStatusFor_trap
#check @exitStatusFor_fatal
#check @exit_group_request_all_arches
LEAN

LEAN_PATH=. lean LifecycleChecks.lean

echo "runtime ABI lifecycle checks passed ($guards #guard checks)"
