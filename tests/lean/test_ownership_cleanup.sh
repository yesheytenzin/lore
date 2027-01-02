#!/usr/bin/env bash
set -euo pipefail

root="$(cd "$(dirname "$0")/../.." && pwd)"
lean_dir="$root/proofs/lean"

files=(
  OwnershipSemantics.lean
  OwnershipSafety.lean
  CleanupSemantics.lean
  CleanupSafety.lean
)

for f in "${files[@]}"; do
  if grep -nE '\b(sorry|admit|axiom|unsafe|native_decide|implemented_by)\b' "$lean_dir/$f"; then
    echo "error: forbidden proof token found in $f" >&2
    exit 1
  fi
done

guards="$(grep -h -c '^#guard ' "$lean_dir/OwnershipSemantics.lean" "$lean_dir/CleanupSemantics.lean" | awk '{s+=$1} END {print s}')"
if [ "$guards" -lt 30 ]; then
  echo "error: expected at least 30 executable #guard checks, found $guards" >&2
  exit 1
fi

work="$(mktemp -d "${TMPDIR:-/tmp}/lore-ownership-cleanup.XXXXXX")"
trap 'rm -rf "$work"' EXIT

cp "$lean_dir/MemorySemantics.lean" "$lean_dir/MemorySafety.lean" \
   "$lean_dir/OwnershipSemantics.lean" "$lean_dir/OwnershipSafety.lean" \
   "$lean_dir/CleanupSemantics.lean" "$lean_dir/CleanupSafety.lean" \
   "$lean_dir/lean-toolchain" "$work/"

cd "$work"
LEAN_PATH=. lean -o MemorySemantics.olean MemorySemantics.lean
LEAN_PATH=. lean -o MemorySafety.olean MemorySafety.lean
LEAN_PATH=. lean -o OwnershipSemantics.olean OwnershipSemantics.lean
LEAN_PATH=. lean -o OwnershipSafety.olean OwnershipSafety.lean
LEAN_PATH=. lean -o CleanupSemantics.olean CleanupSemantics.lean
LEAN_PATH=. lean -o CleanupSafety.olean CleanupSafety.lean

cat > OwnershipCleanupChecks.lean <<'LEAN'
import OwnershipSafety
import CleanupSafety

-- Ownership move / use-after-move / partial-move surfaces
#check @Lore.Ownership.moveSlot_moved_src_traps
#check @Lore.Ownership.moveSlot_ok_src_moved
#check @Lore.Ownership.moveSlot_ok_then_move_traps
#check @Lore.Ownership.moveSlot_ok_then_use_traps
#check @Lore.Ownership.useWhole_moved_traps
#check @Lore.Ownership.useField_moved_traps
#check @Lore.Ownership.moveField_ok_src_field_moved
#check @Lore.Ownership.moveField_ok_other_field_ok
#check @Lore.Ownership.moveField_ok_src_use_traps
#check @Lore.Ownership.mem_presentFieldIndices

-- Double-drop / double-free surfaces
#check @Lore.Ownership.dropSlot_then_drop_traps
#check @Lore.Ownership.freeBoxSlot_then_free_traps
#check @Lore.Ownership.freeBoxSlot_dead_cell_traps
#check @Lore.Ownership.dropSlot_live_fields_exact

-- Borrowing, view lifetime, owner escape, and memory bridge surfaces
#check @Lore.Ownership.borrow_shared_conflicts_exclusive
#check @Lore.Ownership.borrow_exclusive_conflicts_any
#check @Lore.Ownership.moveSlot_borrowed_traps
#check @Lore.Ownership.dropSlot_borrowed_traps
#check @Lore.Ownership.checkView_missing_loan_traps
#check @Lore.Ownership.checkView_dead_origin_traps
#check @Lore.Ownership.viewWrite_readonly_traps
#check @Lore.Ownership.viewWrite_bounds_traps
#check @Lore.Ownership.viewRead_bounds_traps
#check @Lore.Ownership.returnView_local_origin_traps
#check @Lore.Ownership.returnView_outer_origin_ok
#check @Lore.Ownership.borrow_local_then_return_traps
#check @Lore.Ownership.frameExit_invalidates_origin
#check @Lore.Ownership.frameExit_view_dangling
#check @Lore.Ownership.ownsOk_moveSlot
#check @Lore.Ownership.ownsOk_moveField
#check @Lore.Ownership.ownsOk_dropSlot
#check @Lore.Ownership.ownsOk_freeBoxSlot
#check @Lore.Ownership.ownsOk_borrowView
#check @Lore.Ownership.ownsOk_endBorrow
#check @Lore.Ownership.ownsOk_frameExit
#check @Lore.Ownership.ownsOk_toMemory_heapSlotsOk
#check @Lore.Ownership.owned_box_free_memory_double_free_trap
#check @Lore.Ownership.owned_box_free_blocks_raw_pointer

-- Cleanup drop/defer/errdefer order, exact-once, partial-move and path surfaces
#check @Lore.Cleanup.cleanup_phase_trace
#check @Lore.Cleanup.cleanup_defers_before_drops
#check @Lore.Cleanup.fallthrough_cleanup
#check @Lore.Cleanup.exit_path_cleanup
#check @Lore.Cleanup.mem_deferEvents
#check @Lore.Cleanup.deferEvents_count
#check @Lore.Cleanup.errdefer_skipped_non_error
#check @Lore.Cleanup.applicable_defer_appears_once
#check @Lore.Cleanup.dropEventsFor_live
#check @Lore.Cleanup.dropEventsFor_moved
#check @Lore.Cleanup.dropEventsFor_fields_exact
#check @Lore.Cleanup.partial_move_drop_exact
#check @Lore.Cleanup.local_drop_order_descending
#check @Lore.Cleanup.progress
#check @Lore.Cleanup.terminal_stuck
#check @Lore.Cleanup.trap_aborts_cleanup
#check @Lore.Cleanup.cleanup_terminates
LEAN

LEAN_PATH=. lean OwnershipCleanupChecks.lean

echo "ownership/borrowing/cleanup lean checks passed ($guards #guard checks)"
