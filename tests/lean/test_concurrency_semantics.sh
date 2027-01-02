#!/usr/bin/env bash
set -euo pipefail

root="$(cd "$(dirname "$0")/../.." && pwd)"
lean_dir="$root/proofs/lean"

for f in ConcurrencySemantics.lean ConcurrencySafety.lean; do
  if grep -nE '\b(sorry|admit|axiom|native_decide|unsafe)\b' "$lean_dir/$f"; then
    echo "error: forbidden proof token found in $f" >&2
    exit 1
  fi
done

guards="$(grep -c '^#guard ' "$lean_dir/ConcurrencySemantics.lean" "$lean_dir/ConcurrencySafety.lean" | awk -F: '{s+=$2} END {print s}')"
if [ "$guards" -lt 30 ]; then
  echo "error: expected at least 30 executable #guard checks, found $guards" >&2
  exit 1
fi

work="$(mktemp -d "${TMPDIR:-/tmp}/lore-concurrency-semantics.XXXXXX")"
trap 'rm -rf "$work"' EXIT

cp "$lean_dir/ConcurrencySemantics.lean" "$lean_dir/ConcurrencySafety.lean" \
   "$lean_dir/lean-toolchain" "$work/"

cd "$work"
LEAN_PATH=. lean -o ConcurrencySemantics.olean ConcurrencySemantics.lean
LEAN_PATH=. lean -o ConcurrencySafety.olean ConcurrencySafety.lean

cat > ConcurrencyChecks.lean <<'LEAN'
import ConcurrencySafety
open Lore.Concurrency

#check @reachable_wf
#check @reachable_channel_conserved
#check @channel_no_lost_or_duplicate
#check @mutex_mutual_exclusion
#check @rwlock_unique_writer
#check @rwlock_writer_excludes_readers
#check @storeLoc_success_guarded
#check @loadLoc_success_guarded
#check @no_conflicting_mutex_guards
#check @no_conflicting_rwlock_guards
#check @data_race_freedom_guarded
#check @stepTask_wf
#check @execInstr_wf
#check @stepTask_executing
#check @stepTask_trap_of_exec
#check @exec_mutex_unlock_unlocked_traps
#check @exec_mutex_unlock_not_owner_traps
#check @exec_mutex_lock_self_traps
#check @exec_rw_read_lock_already_held_traps
#check @exec_rw_write_lock_upgrade_deadlock_traps
#check @exec_rw_read_unlock_not_reader_traps
#check @exec_rw_write_unlock_not_owner_traps
#check @exec_chan_send_closed_traps
#check @exec_chan_send_nonsend_marker_traps
#check @exec_spawn_nonsend_marker_traps
#check @exec_rwlock_new_requires_share_traps
#check @exec_atomic_new_requires_share_traps
#check @exec_atomic_load_bad_ordering_traps
#check @exec_atomic_store_bad_ordering_traps
#check @exec_chan_close_idempotent
#check @exec_chan_close_marks_closed
#check @exec_chan_recv_closed_empty_ends
#check @normalized_normalize
#check @stepTask_ok_runnable
#check @runnable_step_progress
#check @runnable_step_not_status_error
#check @blocked_wait_disabled
#check @deadlocked_stuck
#check @progress_or_deadlock
#check @task_not_share
#check @task_send_iff
#check @atomic_requires_share
#check @rwlock_requires_share
#check @release_load_invalid
#check @acquire_store_invalid
#check @deadlock_example_stuck
#check @close_twice_idempotent_example
LEAN

LEAN_PATH=. lean ConcurrencyChecks.lean

echo "concurrency semantics and safety lean checks passed ($guards #guard checks)"
