/-
Axiom audit for the verified core theorems. The build script
`scripts/check-lean.sh` verifies that no `sorryAx` appears and that only the
standard Lean axioms are used (if any).
-/
import Lore.IR
import Lore.Machine
import Lore.Optimize
import Lore.Certificate
import Lore.StackVerify
import Lore.Ownership
import Lore.Wave2Ownership
import Lore.Wave2Optimize

#print axioms Lore.compile_sound
#print axioms Lore.compile_fold_sound
#print axioms Lore.fold_sound
#print axioms Lore.rangeI_sound
#print axioms Lore.checkBounds_sound
#print axioms Lore.range_cert_sound
#print axioms Lore.arrGet_elide_sound
#print axioms Lore.StackVerify.verify_sound
#print axioms Lore.StackVerify.preservation
#print axioms Lore.StackVerify.progress
#print axioms Lore.StackVerify.verify_no_typeMismatch
#print axioms Lore.Ownership.check_sound
#print axioms Lore.Ownership.no_use_after_move
#print axioms Lore.Ownership.no_borrow_conflict
#print axioms Lore.Ownership.mut_borrow_unique
#print axioms Lore.Ownership.preservation
#print axioms Lore.Wave2Ownership.check_sound
#print axioms Lore.Wave2Ownership.nll_release_preserves_wf
#print axioms Lore.Wave2Ownership.partial_move_no_use_after_move
#print axioms Lore.Wave2Ownership.partial_move_sibling_safe
#print axioms Lore.Wave2Ownership.field_reinit_restores_live
#print axioms Lore.Wave2Ownership.no_borrow_conflict
#print axioms Lore.Wave2Optimize.refine_and_or_not_sound
#print axioms Lore.Wave2Optimize.and_false_unsound_counterexample
#print axioms Lore.Wave2Optimize.branch_fold_sound
#print axioms Lore.Wave2Optimize.phi_const_sound
#print axioms Lore.Wave2Optimize.licm_hoist_sound
#print axioms Lore.Wave2Optimize.sroa_sound
#print axioms Lore.Wave2Optimize.verify_cert_sound
