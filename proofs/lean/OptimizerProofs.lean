import OptimizerSemantics

/-!
# Semantics-preservation proofs for the core optimizer transforms

This file proves the executable transforms in `OptimizerSemantics.lean`
preserve observable behavior of the core CFG program model:

* constant folding and algebraic identities;
* intra-block copy propagation;
* dead pure-instruction elimination and unused-local store elimination;
* branch inversion/folding, jump threading, jump-to-fallthrough cleanup, and
  unreachable block deletion;
* finite composition (`Star`).

Theorems are stated relative to `Cfg.WellTyped` (the static block stack-type
certificate plus typed call/builtin oracles), matching the verifier-bracketed
passes in `src/ir/optimize.c`.  Each pass is proved to preserve returned
values, traps/faults, termination/nontermination, and a fuel-step bound.
There are no proof placeholders or additional axioms.
-/

namespace Lore.Optimizer

open Lore.Semantics

/-! ## Typing lemmas for bodies -/

theorem dropPrefix?_some {p s rest : List Ty}
    (h : dropPrefix? p s = some rest) : s = p ++ rest := by
  induction p generalizing s with
  | nil =>
      simp only [dropPrefix?, Option.some.injEq] at h
      subst h
      simp
  | cons a as ih =>
      cases s with
      | nil => simp [dropPrefix?] at h
      | cons b bs =>
          simp only [dropPrefix?] at h
          split at h
          · rename_i heq
            have hab : a = b := by simpa using heq
            subst hab
            rw [ih h]
            rfl
          · simp at h

theorem dropPrefix?_length {p s rest : List Ty}
    (h : dropPrefix? p s = some rest) : rest.length + p.length = s.length := by
  have hs := dropPrefix?_some h
  subst hs
  simp [List.length_append]
  omega

theorem instrTy_run {cfg : Cfg} {ins : Instr} {s s' : List Ty}
    (ht : instrTy cfg ins s = some s')
    (hO : cfg.OraclesTyped)
    (hs : TypedVals stack s)
    (hl : TypedVals locals cfg.localTys)
    (hg : TypedVals globals cfg.globalTys) :
    ∃ stack' locals' globals',
      runInstr cfg ins (stack, locals, globals) =
        some (stack', locals', globals') ∧
      TypedVals stack' s' ∧
      TypedVals locals' cfg.localTys ∧
      TypedVals globals' cfg.globalTys := by
  rcases hO with ⟨hCall, hBuiltin⟩
  cases ins with
  | nop =>
      simp only [instrTy, Option.some.injEq] at ht
      subst ht
      exact ⟨stack, locals, globals, by simp [runInstr, stepInstr], hs, hl, hg⟩
  | label id =>
      simp only [instrTy, Option.some.injEq] at ht
      subst ht
      exact ⟨stack, locals, globals, by simp [runInstr, stepInstr], hs, hl, hg⟩
  | pushBool b =>
      simp only [instrTy, Option.some.injEq] at ht
      subst ht
      exact ⟨.bool b :: stack, locals, globals, by simp [runInstr, stepInstr],
        TypedVals.cons rfl hs, hl, hg⟩
  | pushI32 v =>
      simp only [instrTy, Option.some.injEq] at ht
      subst ht
      exact ⟨.i32 v :: stack, locals, globals, by simp [runInstr, stepInstr],
        TypedVals.cons rfl hs, hl, hg⟩
  | pushI64 v =>
      simp only [instrTy, Option.some.injEq] at ht
      subst ht
      exact ⟨.i64 v :: stack, locals, globals, by simp [runInstr, stepInstr],
        TypedVals.cons rfl hs, hl, hg⟩
  | pushU32 v =>
      simp only [instrTy, Option.some.injEq] at ht
      subst ht
      exact ⟨.u32 v :: stack, locals, globals, by simp [runInstr, stepInstr],
        TypedVals.cons rfl hs, hl, hg⟩
  | pushU64 v =>
      simp only [instrTy, Option.some.injEq] at ht
      subst ht
      exact ⟨.u64 v :: stack, locals, globals, by simp [runInstr, stepInstr],
        TypedVals.cons rfl hs, hl, hg⟩
  | loadLocal idx ty =>
      simp only [instrTy] at ht
      by_cases hidx : cfg.localTys[idx]? = some ty
      · simp only [hidx, if_true, Option.some.injEq] at ht
        subst ht
        obtain ⟨v, hvget, hvty⟩ := TypedVals.get?_val hl hidx
        exact ⟨v :: stack, locals, globals,
          by simp [runInstr, stepInstr, hvget],
          TypedVals.cons hvty hs, hl, hg⟩
      · simp [hidx] at ht
  | storeLocal idx ty =>
      simp only [instrTy] at ht
      by_cases hidx : cfg.localTys[idx]? = some ty
      · simp only [hidx, if_true] at ht
        cases s with
        | nil => simp at ht
        | cons t tail =>
            by_cases hty : t = ty
            · simp only [hty, if_true, Option.some.injEq] at ht
              subst ht
              obtain ⟨v, rest, hstack, hvty, hrest⟩ := TypedVals.cons_inv hs
              have hvty' : valTy v = ty := by rw [hvty, hty]
              obtain ⟨locals', hset, hl'⟩ := TypedVals.setAt_some hl hidx hvty'
              refine ⟨rest, locals', globals, ?_, hrest, hl', hg⟩
              simp [runInstr, stepInstr, hstack, hset]
            · simp [hty] at ht
      · simp [hidx] at ht
  | loadGlobal idx ty =>
      simp only [instrTy] at ht
      by_cases hidx : cfg.globalTys[idx]? = some ty
      · simp only [hidx, if_true, Option.some.injEq] at ht
        subst ht
        obtain ⟨v, hvget, hvty⟩ := TypedVals.get?_val hg hidx
        exact ⟨v :: stack, locals, globals,
          by simp [runInstr, stepInstr, hvget],
          TypedVals.cons hvty hs, hl, hg⟩
      · simp [hidx] at ht
  | storeGlobal idx ty =>
      simp only [instrTy] at ht
      by_cases hidx : cfg.globalTys[idx]? = some ty
      · simp only [hidx, if_true] at ht
        cases s with
        | nil => simp at ht
        | cons t tail =>
            by_cases hty : t = ty
            · simp only [hty, if_true, Option.some.injEq] at ht
              subst ht
              obtain ⟨v, rest, hstack, hvty, hrest⟩ := TypedVals.cons_inv hs
              have hvty' : valTy v = ty := by rw [hvty, hty]
              obtain ⟨globals', hset, hg'⟩ := TypedVals.setAt_some hg hidx hvty'
              refine ⟨rest, locals, globals', ?_, hrest, hl, hg'⟩
              simp [runInstr, stepInstr, hstack, hset]
            · simp [hty] at ht
      · simp [hidx] at ht
  | unary op ty =>
      simp only [instrTy] at ht
      cases s with
      | nil => simp at ht
      | cons t tail =>
          by_cases hty : t = ty
          · simp only [hty, if_true] at ht
            cases hr : unaryResult op ty with
            | none => simp [hr] at ht
            | some rty =>
                simp only [hr, Option.some.injEq] at ht
                subst ht
                obtain ⟨v, rest, hstack, hvty, hrest⟩ := TypedVals.cons_inv hs
                have hvty' : valTy v = ty := by rw [hvty, hty]
                obtain ⟨w, he, hwty⟩ := evalUnary_spec hvty' hr
                refine ⟨w :: rest, locals, globals, ?_,
                  TypedVals.cons hwty hrest, hl, hg⟩
                simp [runInstr, stepInstr, hstack, he]
          · simp [hty] at ht
  | binary op ty =>
      simp only [instrTy] at ht
      cases s with
      | nil => simp at ht
      | cons t1 s1 =>
          cases s1 with
          | nil => simp at ht
          | cons t2 tail =>
              by_cases hcond : t1 = ty ∧ t2 = ty
              · simp only [hcond, and_self, if_true, Option.some.injEq] at ht
                cases hr : binaryResult op ty with
                | none => simp [hr] at ht
                | some rty =>
                    simp only [hr, Option.some.injEq] at ht
                    subst ht
                    obtain ⟨v2, rest1, hstack1, hv2ty, hrest1⟩ := TypedVals.cons_inv hs
                    obtain ⟨v1, rest, hrestEq, hv1ty, hrest⟩ := TypedVals.cons_inv hrest1
                    have h1 : valTy v1 = ty := by rw [hv1ty, hcond.2]
                    have h2 : valTy v2 = ty := by rw [hv2ty, hcond.1]
                    have hstack : stack = v2 :: v1 :: rest := by rw [hstack1, hrestEq]
                    obtain ⟨w, he, hwty⟩ := evalBinary_spec h1 h2 hr
                    refine ⟨w :: rest, locals, globals, ?_,
                      TypedVals.cons hwty hrest, hl, hg⟩
                    simp [runInstr, stepInstr, hstack, he]
              · simp [hcond] at ht
  | cmp op ty =>
      simp only [instrTy] at ht
      cases s with
      | nil => simp at ht
      | cons t1 s1 =>
          cases s1 with
          | nil => simp at ht
          | cons t2 tail =>
              by_cases hcond : t1 = ty ∧ t2 = ty
              · simp only [hcond, and_self, if_true, Option.some.injEq] at ht
                cases hr : cmpResult op ty with
                | none => simp [hr] at ht
                | some rty =>
                    simp only [hr, Option.some.injEq] at ht
                    subst ht
                    obtain ⟨v2, rest1, hstack1, hv2ty, hrest1⟩ := TypedVals.cons_inv hs
                    obtain ⟨v1, rest, hrestEq, hv1ty, hrest⟩ := TypedVals.cons_inv hrest1
                    have h1 : valTy v1 = ty := by rw [hv1ty, hcond.2]
                    have h2 : valTy v2 = ty := by rw [hv2ty, hcond.1]
                    have hstack : stack = v2 :: v1 :: rest := by rw [hstack1, hrestEq]
                    obtain ⟨w, he, hwty⟩ := evalCmp_spec h1 h2 hr
                    refine ⟨w :: rest, locals, globals, ?_,
                      TypedVals.cons hwty hrest, hl, hg⟩
                    simp [runInstr, stepInstr, hstack, he]
              · simp [hcond] at ht
  | dup =>
      simp only [instrTy] at ht
      cases s with
      | nil => simp at ht
      | cons t tail =>
          simp only [Option.some.injEq] at ht
          subst ht
          obtain ⟨v, rest, hstack1, hvty, hrest⟩ := TypedVals.cons_inv hs
          refine ⟨v :: v :: rest, locals, globals, ?_,
            TypedVals.cons hvty (TypedVals.cons hvty hrest), hl, hg⟩
          simp [runInstr, stepInstr, hstack1]
  | pop =>
      simp only [instrTy] at ht
      cases s with
      | nil => simp at ht
      | cons t tail =>
          simp only [Option.some.injEq] at ht
          subst ht
          obtain ⟨v, rest, hstack1, _hvty, hrest⟩ := TypedVals.cons_inv hs
          refine ⟨rest, locals, globals, ?_, hrest, hl, hg⟩
          simp [runInstr, stepInstr, hstack1]
  | call f argTys retTy =>
      simp only [instrTy] at ht
      cases hdp : dropPrefix? argTys s with
      | none => simp [hdp] at ht
      | some tail =>
          simp only [hdp, Option.some.injEq] at ht
          subst ht
          have hseq : s = argTys ++ tail := dropPrefix?_some hdp
          have hs' : TypedVals stack (argTys ++ tail) := by rwa [hseq] at hs
          have hlen : argTys.length ≤ stack.length := by
            rw [TypedVals.length hs']
            simp only [List.length_append]
            omega
          obtain ⟨args, rest, hpop⟩ := popN_total argTys.length stack hlen
          obtain ⟨argsLen, stackEq⟩ := popN_spec hpop
          have hparts : TypedVals args argTys ∧ TypedVals rest tail := by
            apply TypedVals.append_inv (xs := args) (ys := rest)
              (ts1 := argTys) (ts2 := tail)
            · rwa [← stackEq]
            · exact argsLen
          have hresTy : valTy (cfg.callFn f argTys retTy args) = retTy :=
            hCall f argTys retTy args hparts.1
          refine ⟨cfg.callFn f argTys retTy args :: rest, locals, globals, ?_,
            TypedVals.cons hresTy hparts.2, hl, hg⟩
          simp [runInstr, stepInstr, Cfg.oracleProgram, hpop]
  | callBuiltin f argTys retTy =>
      simp only [instrTy] at ht
      cases hdp : dropPrefix? argTys s with
      | none => simp [hdp] at ht
      | some tail =>
          simp only [hdp, Option.some.injEq] at ht
          subst ht
          have hseq : s = argTys ++ tail := dropPrefix?_some hdp
          have hs' : TypedVals stack (argTys ++ tail) := by rwa [hseq] at hs
          have hlen : argTys.length ≤ stack.length := by
            rw [TypedVals.length hs']
            simp only [List.length_append]
            omega
          obtain ⟨args, rest, hpop⟩ := popN_total argTys.length stack hlen
          obtain ⟨argsLen, stackEq⟩ := popN_spec hpop
          have hparts : TypedVals args argTys ∧ TypedVals rest tail := by
            apply TypedVals.append_inv (xs := args) (ys := rest)
              (ts1 := argTys) (ts2 := tail)
            · rwa [← stackEq]
            · exact argsLen
          have hresTy : valTy (cfg.builtinFn f argTys retTy args) = retTy :=
            hBuiltin f argTys retTy args hparts.1
          refine ⟨cfg.builtinFn f argTys retTy args :: rest, locals, globals, ?_,
            TypedVals.cons hresTy hparts.2, hl, hg⟩
          simp [runInstr, stepInstr, Cfg.oracleProgram, hpop]
  | jmp target => simp [instrTy] at ht
  | jz target => simp [instrTy] at ht
  | jnz target => simp [instrTy] at ht
  | ret => simp [instrTy] at ht

theorem runBody_typed {cfg : Cfg} {body : List Instr} {s t : List Ty}
    (ht : typeBody cfg s body = some t)
    (hO : cfg.OraclesTyped)
    (hs : TypedVals stack s)
    (hl : TypedVals locals cfg.localTys)
    (hg : TypedVals globals cfg.globalTys) :
    ∃ stack' locals' globals',
      runBody cfg body (stack, locals, globals) =
        some (stack', locals', globals') ∧
      TypedVals stack' t ∧
      TypedVals locals' cfg.localTys ∧
      TypedVals globals' cfg.globalTys := by
  induction body generalizing s stack locals globals with
  | nil =>
      simp only [typeBody, Option.some.injEq] at ht
      subst ht
      exact ⟨stack, locals, globals, rfl, hs, hl, hg⟩
  | cons ins rest ih =>
      simp only [typeBody] at ht
      cases hi : instrTy cfg ins s with
      | none => simp [hi] at ht
      | some s' =>
          simp only [hi] at ht
          obtain ⟨stack', locals', globals', hrun, hs', hl', hg'⟩ :=
            instrTy_run hi hO hs hl hg
          obtain ⟨stack'', locals'', globals'', hrest, hs'', hl'', hg''⟩ :=
            ih ht hs' hl' hg'
          refine ⟨stack'', locals'', globals'', ?_, hs'', hl'', hg''⟩
          simp [runBody, hrun, hrest]


/-! ## Sequence and local-rewrite plumbing -/

theorem typeBody_append (cfg : Cfg) (s : List Ty) (a b : List Instr) :
    typeBody cfg s (a ++ b) =
      match typeBody cfg s a with
      | some mid => typeBody cfg mid b
      | none => none := by
  induction a generalizing s with
  | nil => rfl
  | cons ins rest ih =>
      simp only [List.cons_append, typeBody]
      cases h : instrTy cfg ins s with
      | none => simp [h]
      | some s' => simp [h, ih]

theorem runBody_append (cfg : Cfg) (a b : List Instr) (st : BodyState) :
    runBody cfg (a ++ b) st =
      match runBody cfg a st with
      | some st' => runBody cfg b st'
      | none => none := by
  induction a generalizing st with
  | nil => simp [runBody]
  | cons ins rest ih =>
      simp only [List.cons_append, runBody]
      cases h : runInstr cfg ins st with
      | none => simp [h]
      | some st' => simp [h, ih]

/-- Local typed semantic equivalence of two instruction sequences from stack
type `s`: both are well typed with the same result type and have the same
partial effect on every well-typed configuration. -/
def LocalEquiv (cfg : Cfg) (s : List Ty) (a b : List Instr) : Prop :=
  ∃ mid, typeBody cfg s a = some mid ∧ typeBody cfg s b = some mid ∧
    ∀ stack locals globals,
      TypedVals stack s →
      TypedVals locals cfg.localTys →
      TypedVals globals cfg.globalTys →
      runBody cfg a (stack, locals, globals) =
        runBody cfg b (stack, locals, globals)

theorem LocalEquiv.refl (cfg : Cfg) (s : List Ty) (a : List Instr)
    (ht : typeBody cfg s a = some mid) : LocalEquiv cfg s a a :=
  ⟨mid, ht, ht, fun _ _ _ _ _ _ => rfl⟩

theorem LocalEquiv.symm {cfg s a b} (h : LocalEquiv cfg s a b) :
    LocalEquiv cfg s b a := by
  rcases h with ⟨mid, ha, hb, he⟩
  exact ⟨mid, hb, ha, fun stack locals globals hs hl hg => (he stack locals globals hs hl hg).symm⟩

theorem LocalEquiv.trans {cfg s a b c} (h1 : LocalEquiv cfg s a b)
    (h2 : LocalEquiv cfg s b c) : LocalEquiv cfg s a c := by
  rcases h1 with ⟨m1, ha, hb, he1⟩
  rcases h2 with ⟨m2, hb', hc, he2⟩
  have hm : m1 = m2 := by
    have := hb.symm.trans hb'
    exact Option.some.inj this
  subst hm
  exact ⟨m1, ha, hc, fun stack locals globals hs hl hg =>
    (he1 stack locals globals hs hl hg).trans (he2 stack locals globals hs hl hg)⟩

theorem LocalEquiv.append_suffix {cfg s a b} (h : LocalEquiv cfg s a b)
    (rest : List Instr) :
    ∀ stack locals globals,
      TypedVals stack s →
      TypedVals locals cfg.localTys →
      TypedVals globals cfg.globalTys →
      runBody cfg (a ++ rest) (stack, locals, globals) =
        runBody cfg (b ++ rest) (stack, locals, globals) := by
  rcases h with ⟨_, _, _, he⟩
  intro stack locals globals hs hl hg
  rw [runBody_append, runBody_append]
  rw [he stack locals globals hs hl hg]

theorem instrTy_valPush (cfg : Cfg) (v : Val) (s : List Ty) :
    instrTy cfg (valPush v) s = some (valTy v :: s) := by
  cases v <;> rfl

theorem instrTy_nop (cfg : Cfg) (s : List Ty) :
    instrTy cfg .nop s = some s := rfl

theorem instrTy_pop (cfg : Cfg) (t : Ty) (tail : List Ty) :
    instrTy cfg .pop (t :: tail) = some tail := rfl

theorem typeBody_append_some_left {cfg s a b t}
    (h : typeBody cfg s (a ++ b) = some t) :
    ∃ mid, typeBody cfg s a = some mid ∧ typeBody cfg mid b = some t := by
  rw [typeBody_append] at h
  cases ha : typeBody cfg s a with
  | none => simp [ha] at h
  | some mid => simp [ha] at h; exact ⟨mid, rfl, h⟩

theorem typeBody_single {cfg s ins mid}
    (h : typeBody cfg s [ins] = some mid) : instrTy cfg ins s = some mid := by
  simp only [typeBody] at h
  cases hi : instrTy cfg ins s with
  | none => simp [hi] at h
  | some s' => simp [hi] at h; rw [h]


theorem nat_testBit_false_of_ge {w v i : Nat} (hv : v < 2 ^ w) (hi : w ≤ i) :
    v.testBit i = false := by
  have hge : 2 ^ w ≤ 2 ^ i := Nat.pow_le_pow_right (by decide) hi
  exact Nat.testBit_lt_two_pow (Nat.lt_of_lt_of_le hv hge)

theorem bv_and_allOnes (w : Nat) (v : BitVec w) : v &&& BitVec.allOnes w = v := by
  apply BitVec.eq_of_toNat_eq
  apply Nat.eq_of_testBit_eq
  intro i
  simp only [BitVec.toNat_and, BitVec.toNat_allOnes, BitVec.toNat_ofNat, BitVec.toNat_eq]
  simp only [Nat.testBit_and, Nat.testBit_two_pow_sub_one]
  by_cases h : i < w
  · simp [h]
  · simp only [h, decide_False, Bool.and_false, Bool.true_and]
    exact (nat_testBit_false_of_ge v.isLt (Nat.le_of_not_lt h)).symm

theorem bv_or_allOnes (w : Nat) (v : BitVec w) : v ||| BitVec.allOnes w = BitVec.allOnes w := by
  apply BitVec.eq_of_toNat_eq
  apply Nat.eq_of_testBit_eq
  intro i
  simp only [BitVec.toNat_or, BitVec.toNat_allOnes, BitVec.toNat_ofNat, BitVec.toNat_eq]
  simp only [Nat.testBit_or, Nat.testBit_two_pow_sub_one]
  by_cases h : i < w
  · simp [h]
  · simp only [h, decide_False, Bool.or_false]
    exact nat_testBit_false_of_ge v.isLt (Nat.le_of_not_lt h)

theorem bv_xor_allOnes (w : Nat) (v : BitVec w) : v ^^^ BitVec.allOnes w = ~~~v := by
  rw [BitVec.not_def]
  apply BitVec.eq_of_toNat_eq
  apply Nat.eq_of_testBit_eq
  intro i
  simp only [BitVec.toNat_xor, BitVec.toNat_allOnes, BitVec.toNat_ofNat]
  simp only [Nat.testBit_xor, Nat.testBit_two_pow_sub_one]
  by_cases h : i < w
  · simp [h, Bool.xor_comm]
  · have hf := nat_testBit_false_of_ge v.isLt (Nat.le_of_not_lt h)
    simp [h, hf, Bool.xor_comm]

theorem bv_or_zero (w : Nat) (v : BitVec w) : v ||| 0#w = v := by
  apply BitVec.eq_of_toNat_eq; apply Nat.eq_of_testBit_eq; intro i
  simp [Nat.testBit_or]

theorem bv_xor_zero (w : Nat) (v : BitVec w) : v ^^^ 0#w = v := by
  apply BitVec.eq_of_toNat_eq; apply Nat.eq_of_testBit_eq; intro i
  simp [Nat.testBit_xor]

theorem bv_and_zero (w : Nat) (v : BitVec w) : v &&& 0#w = 0#w := by
  apply BitVec.eq_of_toNat_eq; apply Nat.eq_of_testBit_eq; intro i
  simp [Nat.testBit_and]

theorem bv_shl_zero (w : Nat) (v : BitVec w) : v <<< 0 = v := by
  apply BitVec.eq_of_toNat_eq; apply Nat.eq_of_testBit_eq; intro i
  simp

theorem bv_shr_zero (w : Nat) (v : BitVec w) : v >>> 0 = v := by
  apply BitVec.eq_of_toNat_eq; apply Nat.eq_of_testBit_eq; intro i
  simp

theorem bv_udiv_one (w : Nat) (hw : w ≠ 0) (v : BitVec w) : v.udiv 1#w = v := by
  apply BitVec.eq_of_toNat_eq
  unfold BitVec.udiv
  simp only [BitVec.toNat_ofNatLt, BitVec.toNat_ofNat]
  rw [Nat.mod_eq_of_lt (Nat.one_lt_two_pow hw)]
  simp [Nat.div_one]

theorem bv_umod_one (w : Nat) (hw : w ≠ 0) (v : BitVec w) : v.umod 1#w = 0#w := by
  apply BitVec.eq_of_toNat_eq
  unfold BitVec.umod
  simp only [BitVec.toNat_ofNatLt, BitVec.toNat_ofNat]
  rw [Nat.mod_eq_of_lt (Nat.one_lt_two_pow hw)]
  simp [Nat.mod_one]

theorem bv_sub_self (w : Nat) (v : BitVec w) : v - v = 0#w := by
  apply BitVec.eq_of_toNat_eq; simp

theorem bv_xor_self (w : Nat) (v : BitVec w) : v ^^^ v = 0#w := by
  apply BitVec.eq_of_toNat_eq; apply Nat.eq_of_testBit_eq; intro i
  simp [Nat.testBit_xor]

theorem bv_and_self (w : Nat) (v : BitVec w) : v &&& v = v := by
  apply BitVec.eq_of_toNat_eq; apply Nat.eq_of_testBit_eq; intro i
  simp [Nat.testBit_and]

theorem bv_or_self (w : Nat) (v : BitVec w) : v ||| v = v := by
  apply BitVec.eq_of_toNat_eq; apply Nat.eq_of_testBit_eq; intro i
  simp [Nat.testBit_or]

theorem bv_mul_zero (w : Nat) (v : BitVec w) : v * 0#w = 0#w := by
  apply BitVec.eq_of_toNat_eq; simp

theorem bv_mod_one (w : Nat) (hw : w ≠ 0) (v : BitVec w) : v.umod 1#w = 0#w := bv_umod_one w hw v

theorem evalBinary_add_zero (ty : Ty) (x : Val) (hx : valTy x = ty)
    (hint : isIntTy ty = true) :
    evalBinary .add x (zeroVal ty) = some x := by
  cases ty <;> cases x <;> simp_all [evalBinary, bvBinary, zeroVal, valTy, isIntTy]

theorem evalBinary_sub_zero (ty : Ty) (x : Val) (hx : valTy x = ty)
    (hint : isIntTy ty = true) :
    evalBinary .sub x (zeroVal ty) = some x := by
  cases ty <;> cases x <;> simp_all [evalBinary, bvBinary, zeroVal, valTy, isIntTy]

theorem evalBinary_mul_one (ty : Ty) (x : Val) (hx : valTy x = ty)
    (hint : isIntTy ty = true) :
    evalBinary .mul x (oneVal ty) = some x := by
  cases ty <;> cases x <;> simp_all [evalBinary, bvBinary, oneVal, valTy, isIntTy,
    BitVec.mul_one]

theorem evalBinary_div_one (ty : Ty) (x : Val) (hx : valTy x = ty)
    (hint : isIntTy ty = true) :
    evalBinary .div x (oneVal ty) = some x := by
  cases ty <;> cases x <;> simp_all [evalBinary, bvBinary, oneVal, valTy, isIntTy]
  all_goals
    first
    | exact bv_udiv_one 32 (by decide) _
    | exact bv_udiv_one 64 (by decide) _

theorem evalBinary_or_zero (ty : Ty) (x : Val) (hx : valTy x = ty)
    (hint : isIntTy ty = true) :
    evalBinary .bitor x (zeroVal ty) = some x := by
  cases ty <;> cases x <;> simp_all [evalBinary, bvBinary, zeroVal, valTy, isIntTy]
  all_goals
    first
    | exact bv_or_zero 32 _
    | exact bv_or_zero 64 _

theorem evalBinary_xor_zero (ty : Ty) (x : Val) (hx : valTy x = ty)
    (hint : isIntTy ty = true) :
    evalBinary .bitxor x (zeroVal ty) = some x := by
  cases ty <;> cases x <;> simp_all [evalBinary, bvBinary, zeroVal, valTy, isIntTy]
  all_goals
    first
    | exact bv_xor_zero 32 _
    | exact bv_xor_zero 64 _

theorem evalBinary_shl_zero (ty : Ty) (x : Val) (hx : valTy x = ty)
    (hint : isIntTy ty = true) :
    evalBinary .shl x (zeroVal ty) = some x := by
  cases ty <;> cases x <;> simp_all [evalBinary, bvBinary, zeroVal, valTy, isIntTy]
  all_goals
    first
    | exact bv_shl_zero 32 _
    | exact bv_shl_zero 64 _

theorem evalBinary_shr_zero (ty : Ty) (x : Val) (hx : valTy x = ty)
    (hint : isIntTy ty = true) :
    evalBinary .shr x (zeroVal ty) = some x := by
  cases ty <;> cases x <;> simp_all [evalBinary, bvBinary, zeroVal, valTy, isIntTy]
  all_goals
    first
    | exact bv_shr_zero 32 _
    | exact bv_shr_zero 64 _

theorem evalBinary_and_ones (ty : Ty) (x : Val) (hx : valTy x = ty)
    (hint : isIntTy ty = true) :
    evalBinary .bitand x (onesVal ty) = some x := by
  cases ty <;> cases x <;> simp_all [evalBinary, bvBinary, onesVal, valTy, isIntTy]
  all_goals
    first
    | exact bv_and_allOnes 32 _
    | exact bv_and_allOnes 64 _

theorem evalBinary_mul_zero (ty : Ty) (x : Val) (hx : valTy x = ty)
    (hint : isIntTy ty = true) :
    evalBinary .mul x (zeroVal ty) = some (zeroVal ty) := by
  cases ty <;> cases x <;> simp_all [evalBinary, bvBinary, zeroVal, valTy, isIntTy]
  all_goals
    first
    | exact bv_mul_zero 32 _
    | exact bv_mul_zero 64 _

theorem evalBinary_and_zero (ty : Ty) (x : Val) (hx : valTy x = ty)
    (hint : isIntTy ty = true) :
    evalBinary .bitand x (zeroVal ty) = some (zeroVal ty) := by
  cases ty <;> cases x <;> simp_all [evalBinary, bvBinary, zeroVal, valTy, isIntTy]
  all_goals
    first
    | exact bv_and_zero 32 _
    | exact bv_and_zero 64 _

theorem evalBinary_or_ones (ty : Ty) (x : Val) (hx : valTy x = ty)
    (hint : isIntTy ty = true) :
    evalBinary .bitor x (onesVal ty) = some (onesVal ty) := by
  cases ty <;> cases x <;> simp_all [evalBinary, bvBinary, onesVal, valTy, isIntTy]
  all_goals
    first
    | exact bv_or_allOnes 32 _
    | exact bv_or_allOnes 64 _

theorem evalBinary_mod_one (ty : Ty) (x : Val) (hx : valTy x = ty)
    (hint : isIntTy ty = true) :
    evalBinary .mod x (oneVal ty) = some (zeroVal ty) := by
  cases ty <;> cases x <;> simp_all [evalBinary, bvBinary, oneVal, zeroVal, valTy, isIntTy]
  all_goals
    first
    | exact bv_umod_one 32 (by decide) _
    | exact bv_umod_one 64 (by decide) _

theorem evalBinary_xor_ones (ty : Ty) (x : Val) (hx : valTy x = ty)
    (hint : isIntTy ty = true) :
    evalBinary .bitxor x (onesVal ty) = evalUnary .bitnot x := by
  cases ty <;> cases x <;> simp_all [evalBinary, evalUnary, bvBinary, onesVal, valTy, isIntTy]
  all_goals
    first
    | exact bv_xor_allOnes 32 _
    | exact bv_xor_allOnes 64 _

theorem evalBinary_dup_and (ty : Ty) (x : Val) (hx : valTy x = ty)
    (hint : isIntTy ty = true) :
    evalBinary .bitand x x = some x := by
  cases ty <;> cases x <;> simp_all [evalBinary, bvBinary, valTy, isIntTy]
  all_goals
    first
    | exact bv_and_self 32 _
    | exact bv_and_self 64 _

theorem evalBinary_dup_or (ty : Ty) (x : Val) (hx : valTy x = ty)
    (hint : isIntTy ty = true) :
    evalBinary .bitor x x = some x := by
  cases ty <;> cases x <;> simp_all [evalBinary, bvBinary, valTy, isIntTy]
  all_goals
    first
    | exact bv_or_self 32 _
    | exact bv_or_self 64 _

theorem evalBinary_dup_sub (ty : Ty) (x : Val) (hx : valTy x = ty)
    (hint : isIntTy ty = true) :
    evalBinary .sub x x = some (zeroVal ty) := by
  cases ty <;> cases x <;> simp_all [evalBinary, bvBinary, zeroVal, valTy, isIntTy]
  all_goals
    first
    | exact bv_sub_self 32 _
    | exact bv_sub_self 64 _

theorem evalBinary_dup_xor (ty : Ty) (x : Val) (hx : valTy x = ty)
    (hint : isIntTy ty = true) :
    evalBinary .bitxor x x = some (zeroVal ty) := by
  cases ty <;> cases x <;> simp_all [evalBinary, bvBinary, zeroVal, valTy, isIntTy]
  all_goals
    first
    | exact bv_xor_self 32 _
    | exact bv_xor_self 64 _

theorem evalCmp_dup_true (op : CmpOp) (ty : Ty) (x : Val)
    (hx : valTy x = ty)
    (hop : op = .eq ∨ op = .le ∨ op = .ge)
    (hr : cmpResult op ty = some .bool) :
    evalCmp op x x = some (.bool true) := by
  rcases hop with rfl | rfl | rfl <;>
    cases ty <;> cases x <;> simp_all [evalCmp, valEq?, valLt?, valTy, cmpResult]

theorem evalCmp_dup_false (op : CmpOp) (ty : Ty) (x : Val)
    (hx : valTy x = ty)
    (hop : op = .ne ∨ op = .lt ∨ op = .gt)
    (hr : cmpResult op ty = some .bool) :
    evalCmp op x x = some (.bool false) := by
  rcases hop with rfl | rfl | rfl <;>
    cases ty <;> cases x <;> simp_all [evalCmp, valEq?, valLt?, valTy, cmpResult]


/-! ## Basic rule equivalence lemmas -/

theorem typeBody_cons (cfg : Cfg) (s : List Ty) (ins : Instr) (rest : List Instr) :
    typeBody cfg s (ins :: rest) =
      match instrTy cfg ins s with
      | some s' => typeBody cfg s' rest
      | none => none := rfl

theorem typeBody_nil (cfg : Cfg) (s : List Ty) : typeBody cfg s [] = some s := rfl

theorem runInstr_valPush (cfg : Cfg) (v : Val) (stack locals globals : List Val) :
    runInstr cfg (valPush v) (stack, locals, globals) =
      some (v :: stack, locals, globals) := by
  cases v <;> simp [valPush, runInstr, stepInstr]

theorem runInstr_nop (cfg : Cfg) (stack locals globals : List Val) :
    runInstr cfg .nop (stack, locals, globals) =
      some (stack, locals, globals) := rfl

theorem runInstr_pushBool (cfg : Cfg) (b : Bool) (stack locals globals : List Val) :
    runInstr cfg (.pushBool b) (stack, locals, globals) =
      some (.bool b :: stack, locals, globals) := by
  simp [runInstr, stepInstr]

theorem runInstr_unary_some {cfg : Cfg} {op : UnOp} {ty : Ty}
    {v w : Val} {stack locals globals : List Val}
    (he : evalUnary op v = some w) :
    runInstr cfg (.unary op ty) (v :: stack, locals, globals) =
      some (w :: stack, locals, globals) := by
  simp [runInstr, stepInstr, he]

theorem runInstr_binary_some {cfg : Cfg} {op : BinOp} {ty : Ty}
    {v1 v2 w : Val} {stack locals globals : List Val}
    (he : evalBinary op v1 v2 = some w) :
    runInstr cfg (.binary op ty) (v2 :: v1 :: stack, locals, globals) =
      some (w :: stack, locals, globals) := by
  simp [runInstr, stepInstr, he]

theorem runInstr_cmp_some {cfg : Cfg} {op : CmpOp} {ty : Ty}
    {v1 v2 w : Val} {stack locals globals : List Val}
    (he : evalCmp op v1 v2 = some w) :
    runInstr cfg (.cmp op ty) (v2 :: v1 :: stack, locals, globals) =
      some (w :: stack, locals, globals) := by
  simp [runInstr, stepInstr, he]

theorem runInstr_pop_some {cfg : Cfg} {v : Val}
    {stack locals globals : List Val} :
    runInstr cfg .pop (v :: stack, locals, globals) =
      some (stack, locals, globals) := by
  simp [runInstr, stepInstr]

theorem runInstr_dup_some {cfg : Cfg} {v : Val}
    {stack locals globals : List Val} :
    runInstr cfg .dup (v :: stack, locals, globals) =
      some (v :: v :: stack, locals, globals) := by
  simp [runInstr, stepInstr]

theorem constUnary_localEquiv {cfg : Cfg} {s : List Ty} {op : UnOp} {ty : Ty}
    {va w : Val} {mid : List Ty}
    (hcons : typeBody cfg s [valPush va, .unary op ty] = some mid)
    (he : evalUnary op va = some w)
    (hty : valTy va = ty)
    (hres : unaryResult op ty = some (valTy w)) :
    LocalEquiv cfg s [valPush va, .unary op ty] [valPush w, .nop] := by
  have hmid : valTy w :: s = mid := by
    simp only [typeBody, instrTy_valPush, hty] at hcons
    simp only [instrTy, hres] at hcons
    simpa using hcons
  subst hmid
  have hrepl : typeBody cfg s [valPush w, .nop] = some (valTy w :: s) := by
    rw [typeBody_cons, instrTy_valPush]
    dsimp only
    rw [typeBody_cons]
    rfl
  refine ⟨valTy w :: s, hcons, hrepl, ?_⟩
  intro stack locals globals _ _ _
  simp only [runBody, runInstr_valPush, runInstr_unary_some he, runInstr_nop]

theorem constBinary_localEquiv {cfg : Cfg} {s : List Ty} {op : BinOp} {ty : Ty}
    {va vb w : Val} {mid : List Ty}
    (hcons : typeBody cfg s [valPush va, valPush vb, .binary op ty] = some mid)
    (he : evalBinary op va vb = some w)
    (hta : valTy va = ty) (htb : valTy vb = ty)
    (hres : binaryResult op ty = some (valTy w)) :
    LocalEquiv cfg s [valPush va, valPush vb, .binary op ty]
      [valPush w, .nop, .nop] := by
  have hmid : valTy w :: s = mid := by
    simp only [typeBody, instrTy_valPush, hta] at hcons
    simp only [typeBody, instrTy_valPush, htb] at hcons
    simp only [instrTy, and_self, if_true, hres] at hcons
    simpa using hcons
  subst hmid
  have hrepl : typeBody cfg s [valPush w, .nop, .nop] = some (valTy w :: s) := by
    rw [typeBody_cons, instrTy_valPush]
    dsimp only
    rw [typeBody_cons]
    rw [instrTy_nop]
    dsimp only
    rw [typeBody_cons]
    rfl
  refine ⟨valTy w :: s, hcons, hrepl, ?_⟩
  intro stack locals globals _ _ _
  simp only [runBody, runInstr_valPush, runInstr_binary_some he, runInstr_nop]

theorem constCmp_localEquiv {cfg : Cfg} {s : List Ty} {op : CmpOp} {ty : Ty}
    {va vb w : Val} {mid : List Ty}
    (hcons : typeBody cfg s [valPush va, valPush vb, .cmp op ty] = some mid)
    (he : evalCmp op va vb = some w)
    (hta : valTy va = ty) (htb : valTy vb = ty)
    (hres : cmpResult op ty = some (valTy w)) :
    LocalEquiv cfg s [valPush va, valPush vb, .cmp op ty]
      [valPush w, .nop, .nop] := by
  have hmid : valTy w :: s = mid := by
    simp only [typeBody, instrTy_valPush, hta] at hcons
    simp only [typeBody, instrTy_valPush, htb] at hcons
    simp only [instrTy, and_self, if_true, hres] at hcons
    simpa using hcons
  subst hmid
  have hrepl : typeBody cfg s [valPush w, .nop, .nop] = some (valTy w :: s) := by
    rw [typeBody_cons, instrTy_valPush]
    dsimp only
    rw [typeBody_cons]
    rw [instrTy_nop]
    dsimp only
    rw [typeBody_cons]
    rfl
  refine ⟨valTy w :: s, hcons, hrepl, ?_⟩
  intro stack locals globals _ _ _
  simp only [runBody, runInstr_valPush, runInstr_cmp_some he, runInstr_nop]


theorem zeroVal_ty (ty : Ty) : valTy (zeroVal ty) = ty := by
  cases ty <;> rfl

theorem oneVal_ty (ty : Ty) : valTy (oneVal ty) = ty := by
  cases ty <;> rfl

theorem onesVal_ty (ty : Ty) : valTy (onesVal ty) = ty := by
  cases ty <;> rfl

theorem isZeroVal_val (ty : Ty) (v : Val) (h : isZeroVal ty v = true) :
    v = zeroVal ty ∧ valTy v = ty := by
  have hv : v = zeroVal ty := of_decide_eq_true h
  exact ⟨hv, by rw [hv]; exact zeroVal_ty ty⟩

theorem isOneVal_val (ty : Ty) (v : Val) (h : isOneVal ty v = true) :
    v = oneVal ty ∧ valTy v = ty := by
  have hv : v = oneVal ty := of_decide_eq_true h
  exact ⟨hv, by rw [hv]; exact oneVal_ty ty⟩

theorem isOnesVal_val (ty : Ty) (v : Val) (h : isOnesVal ty v = true) :
    v = onesVal ty ∧ valTy v = ty := by
  have hv : v = onesVal ty := of_decide_eq_true h
  exact ⟨hv, by rw [hv]; exact onesVal_ty ty⟩

theorem push_binary_typed_shape {cfg : Cfg} {s : List Ty} {v : Val}
    {op : BinOp} {ty : Ty} {mid : List Ty}
    (htyv : valTy v = ty)
    (hcons : typeBody cfg s [valPush v, .binary op ty] = some mid) :
    isIntTy ty = true ∧ ∃ tail, s = ty :: tail ∧ mid = s := by
  cases s with
  | nil =>
      simp only [typeBody, instrTy_valPush, htyv] at hcons
      simp [instrTy] at hcons
  | cons t tail =>
      by_cases ht : t = ty
      · subst t
        simp only [typeBody, instrTy_valPush, htyv] at hcons
        cases hb : binaryResult op ty with
        | none => simp [instrTy, hb] at hcons
        | some rty =>
            have hrty : rty = ty := binaryResult_result hb
            subst rty
            have hmid : ty :: tail = mid := by
              simpa [instrTy, hb] using hcons
            have hint : isIntTy ty = true := by
              cases ty <;> simp [isIntTy, binaryResult] at hb ⊢
            exact ⟨hint, tail, rfl, hmid.symm⟩
      · simp only [typeBody, instrTy_valPush, htyv] at hcons
        simp only [instrTy, true_and] at hcons
        rw [if_neg ht] at hcons
        simp at hcons

theorem push_binary_hcons_typed {cfg : Cfg} {s : List Ty} {v : Val}
    {op : BinOp} {ty : Ty} {mid : List Ty}
    (hcons : typeBody cfg s [valPush v, .binary op ty] = some mid) :
    valTy v = ty ∧ isIntTy ty = true ∧ ∃ tail, s = ty :: tail ∧ mid = s := by
  cases s with
  | nil =>
      simp only [typeBody, instrTy_valPush] at hcons
      simp [instrTy] at hcons
  | cons t tail =>
      simp only [typeBody, instrTy_valPush] at hcons
      simp only [instrTy] at hcons
      by_cases hv : valTy v = ty
      · simp only [hv, true_and] at hcons
        by_cases ht : t = ty
        · subst t
          cases hb : binaryResult op ty with
          | none => simp [hb] at hcons
          | some rty =>
              have hrty : rty = ty := binaryResult_result hb
              subst rty
              have hmid : ty :: tail = mid := by
                simpa [hb] using hcons
              have hint : isIntTy ty = true := by
                cases ty <;> simp [isIntTy, binaryResult] at hb ⊢
              exact ⟨hv, hint, tail, rfl, hmid.symm⟩
        · rw [if_neg ht] at hcons
          simp at hcons
      · have hcond : ¬ (valTy v = ty ∧ t = ty) := fun hc => hv hc.1
        rw [if_neg hcond] at hcons
        simp at hcons

theorem dup_binary_typed_shape {cfg : Cfg} {s : List Ty}
    {op : BinOp} {ty : Ty} {mid : List Ty}
    (hcons : typeBody cfg s [.dup, .binary op ty] = some mid) :
    isIntTy ty = true ∧ ∃ tail, s = ty :: tail ∧ mid = s := by
  cases s with
  | nil => simp [typeBody, instrTy] at hcons
  | cons t tail =>
      simp only [typeBody, instrTy] at hcons
      by_cases ht : t = ty
      · subst t
        cases hb : binaryResult op ty with
        | none => simp [hb] at hcons
        | some rty =>
            have hrty : rty = ty := binaryResult_result hb
            subst rty
            have hmid : ty :: tail = mid := by
              simpa [hb] using hcons
            have hint : isIntTy ty = true := by
              cases ty <;> simp [isIntTy, binaryResult] at hb ⊢
            exact ⟨hint, tail, rfl, hmid.symm⟩
      · have hcond : ¬ (t = ty ∧ t = ty) := fun hc => ht hc.1
        rw [if_neg hcond] at hcons
        simp at hcons

theorem dup_cmp_typed_shape {cfg : Cfg} {s : List Ty}
    {op : CmpOp} {ty : Ty} {mid : List Ty}
    (hcons : typeBody cfg s [.dup, .cmp op ty] = some mid) :
    ∃ tail, s = ty :: tail ∧ mid = .bool :: tail := by
  cases s with
  | nil => simp [typeBody, instrTy] at hcons
  | cons t tail =>
      simp only [typeBody, instrTy] at hcons
      by_cases ht : t = ty
      · subst t
        cases hc : cmpResult op ty with
        | none => simp [hc] at hcons
        | some rty =>
            have hrty : rty = .bool := cmpResult_bool hc
            subst rty
            have hmid : .bool :: tail = mid := by
              simpa [hc] using hcons
            exact ⟨tail, rfl, hmid.symm⟩
      · have hcond : ¬ (t = ty ∧ t = ty) := fun hc => ht hc.1
        rw [if_neg hcond] at hcons
        simp at hcons


theorem typeBody_nil' (cfg : Cfg) (s : List Ty) :
    typeBody cfg s [] = some s := rfl

theorem binary_remove_localEquiv {cfg : Cfg} {s : List Ty} {op : BinOp}
    {ty : Ty} {v : Val} {mid : List Ty}
    (hcons : typeBody cfg s [valPush v, .binary op ty] = some mid)
    (hsform : ∃ tail, s = ty :: tail)
    (hmid : mid = s)
    (heval : ∀ x : Val, valTy x = ty → evalBinary op x v = some x) :
    LocalEquiv cfg s [valPush v, .binary op ty] [] := by
  refine ⟨mid, hcons, ?_, ?_⟩
  · rw [hmid]; rfl
  · intro stack locals globals hs _ _
    rcases hsform with ⟨tail, rfl⟩
    obtain ⟨x, rest, hstack, hvty, _⟩ := TypedVals.cons_inv hs
    have he := heval x hvty
    simp [runBody, runInstr_valPush, runInstr_binary_some he, hstack]

theorem binary_to_const_localEquiv {cfg : Cfg} {s : List Ty} {op : BinOp}
    {ty : Ty} {v rv : Val} {mid : List Ty}
    (hcons : typeBody cfg s [valPush v, .binary op ty] = some mid)
    (hsform : ∃ tail, s = ty :: tail)
    (hmid : mid = s)
    (hrvty : valTy rv = ty)
    (heval : ∀ x : Val, valTy x = ty → evalBinary op x v = some rv) :
    LocalEquiv cfg s [valPush v, .binary op ty] [.pop, valPush rv] := by
  refine ⟨mid, hcons, ?_, ?_⟩
  · rw [hmid]
    rcases hsform with ⟨tail, rfl⟩
    rw [typeBody_cons]
    simp only [instrTy_pop]
    rw [typeBody_cons, instrTy_valPush, hrvty]
    rfl
  · intro stack locals globals hs _ _
    rcases hsform with ⟨tail, rfl⟩
    obtain ⟨x, rest, hstack, hvty, _⟩ := TypedVals.cons_inv hs
    have he := heval x hvty
    simp [runBody, runInstr_valPush, runInstr_binary_some he, runInstr_pop_some,
      hstack]

theorem binary_to_bitnot_localEquiv {cfg : Cfg} {s : List Ty} {op : BinOp}
    {ty : Ty} {v : Val} {mid : List Ty}
    (hcons : typeBody cfg s [valPush v, .binary op ty] = some mid)
    (hsform : ∃ tail, s = ty :: tail)
    (hmid : mid = s)
    (hres : unaryResult .bitnot ty = some ty)
    (heval : ∀ x : Val, valTy x = ty →
      evalBinary op x v = evalUnary .bitnot x) :
    LocalEquiv cfg s [valPush v, .binary op ty] [.unary .bitnot ty] := by
  refine ⟨mid, hcons, ?_, ?_⟩
  · rw [hmid]
    rcases hsform with ⟨tail, rfl⟩
    rw [typeBody_cons]
    simp only [instrTy, if_true, hres]
    rfl
  · intro stack locals globals hs _ _
    rcases hsform with ⟨tail, rfl⟩
    obtain ⟨x, rest, hstack, hvty, _⟩ := TypedVals.cons_inv hs
    obtain ⟨w, heu, _⟩ := evalUnary_spec hvty hres
    have heb : evalBinary op x v = some w := by
      rw [heval x hvty, heu]
    simp [runBody, runInstr_valPush, runInstr_binary_some heb,
      runInstr_unary_some heu, hstack]

theorem dup_binary_remove_localEquiv {cfg : Cfg} {s : List Ty} {op : BinOp}
    {ty : Ty} {mid : List Ty}
    (hcons : typeBody cfg s [.dup, .binary op ty] = some mid)
    (hsform : ∃ tail, s = ty :: tail)
    (hmid : mid = s)
    (heval : ∀ x : Val, valTy x = ty → evalBinary op x x = some x) :
    LocalEquiv cfg s [.dup, .binary op ty] [] := by
  refine ⟨mid, hcons, ?_, ?_⟩
  · rw [hmid]; rfl
  · intro stack locals globals hs _ _
    rcases hsform with ⟨tail, rfl⟩
    obtain ⟨x, rest, hstack, hvty, _⟩ := TypedVals.cons_inv hs
    have he := heval x hvty
    simp [runBody, runInstr_dup_some, runInstr_binary_some he, hstack]

theorem dup_binary_to_const_localEquiv {cfg : Cfg} {s : List Ty} {op : BinOp}
    {ty : Ty} {rv : Val} {mid : List Ty}
    (hcons : typeBody cfg s [.dup, .binary op ty] = some mid)
    (hsform : ∃ tail, s = ty :: tail)
    (hmid : mid = s)
    (hrvty : valTy rv = ty)
    (heval : ∀ x : Val, valTy x = ty → evalBinary op x x = some rv) :
    LocalEquiv cfg s [.dup, .binary op ty] [.pop, valPush rv] := by
  refine ⟨mid, hcons, ?_, ?_⟩
  · rw [hmid]
    rcases hsform with ⟨tail, rfl⟩
    rw [typeBody_cons]
    simp only [instrTy_pop]
    rw [typeBody_cons, instrTy_valPush, hrvty]
    rfl
  · intro stack locals globals hs _ _
    rcases hsform with ⟨tail, rfl⟩
    obtain ⟨x, rest, hstack, hvty, _⟩ := TypedVals.cons_inv hs
    have he := heval x hvty
    simp [runBody, runInstr_dup_some, runInstr_binary_some he, runInstr_pop_some,
      runInstr_valPush, hstack]

theorem dup_cmp_localEquiv {cfg : Cfg} {s : List Ty} {op : CmpOp} {ty : Ty}
    {b : Bool} {mid : List Ty}
    (hcons : typeBody cfg s [.dup, .cmp op ty] = some mid)
    (hshape : ∃ tail, s = ty :: tail ∧ mid = .bool :: tail)
    (heval : ∀ x : Val, valTy x = ty → evalCmp op x x = some (.bool b)) :
    LocalEquiv cfg s [.dup, .cmp op ty] [.pop, .pushBool b] := by
  rcases hshape with ⟨tail, rfl, rfl⟩
  refine ⟨.bool :: tail, hcons, ?_, ?_⟩
  · rw [typeBody_cons]
    simp only [instrTy_pop]
    rw [typeBody_cons]
    rfl
  · intro stack locals globals hs _ _
    obtain ⟨x, rest, hstack, hvty, _⟩ := TypedVals.cons_inv hs
    have he := heval x hvty
    simp [runBody, runInstr_dup_some, runInstr_cmp_some he, runInstr_pop_some,
      runInstr_pushBool, hstack]


theorem foldAlgebraicBinary_localEquiv {cfg : Cfg} {s : List Ty}
    {ty : Ty} {op : BinOp} {v : Val} {mid : List Ty} {repl : List Instr}
    (hfold : foldAlgebraicBinary ty op v = some repl)
    (hcons : typeBody cfg s [valPush v, .binary op ty] = some mid) :
    LocalEquiv cfg s [valPush v, .binary op ty] repl := by
  obtain ⟨htyv, hint, tail, hsEq, hmid⟩ := push_binary_hcons_typed hcons
  have hsform : ∃ t, s = ty :: t := ⟨tail, hsEq⟩
  cases op <;> simp only [foldAlgebraicBinary] at hfold
  · by_cases hc : isZeroVal ty v = true
    · rw [if_pos hc] at hfold
      have hrep : repl = [] := (Option.some.inj hfold).symm
      subst hrep
      have hv : v = zeroVal ty := (isZeroVal_val ty v hc).1
      subst v
      exact binary_remove_localEquiv hcons hsform hmid
        (fun x hx => evalBinary_add_zero ty x hx hint)
    · rw [if_neg hc] at hfold; simp at hfold
  · by_cases hc : isZeroVal ty v = true
    · rw [if_pos hc] at hfold
      have hrep : repl = [] := (Option.some.inj hfold).symm
      subst hrep
      have hv : v = zeroVal ty := (isZeroVal_val ty v hc).1
      subst v
      exact binary_remove_localEquiv hcons hsform hmid
        (fun x hx => evalBinary_sub_zero ty x hx hint)
    · rw [if_neg hc] at hfold; simp at hfold
  · by_cases hc : isOneVal ty v = true
    · rw [if_pos hc] at hfold
      have hrep : repl = [] := (Option.some.inj hfold).symm
      subst hrep
      have hv : v = oneVal ty := (isOneVal_val ty v hc).1
      subst v
      exact binary_remove_localEquiv hcons hsform hmid
        (fun x hx => evalBinary_mul_one ty x hx hint)
    · rw [if_neg hc] at hfold
      by_cases hc2 : isZeroVal ty v = true
      · rw [if_pos hc2] at hfold
        have hrep : repl = [.pop, valPush (zeroVal ty)] :=
          (Option.some.inj hfold).symm
        subst hrep
        have hv : v = zeroVal ty := (isZeroVal_val ty v hc2).1
        subst v
        exact binary_to_const_localEquiv hcons hsform hmid (zeroVal_ty ty)
          (fun x hx => evalBinary_mul_zero ty x hx hint)
      · rw [if_neg hc2] at hfold; simp at hfold
  · by_cases hc : isOneVal ty v = true
    · rw [if_pos hc] at hfold
      have hrep : repl = [] := (Option.some.inj hfold).symm
      subst hrep
      have hv : v = oneVal ty := (isOneVal_val ty v hc).1
      subst v
      exact binary_remove_localEquiv hcons hsform hmid
        (fun x hx => evalBinary_div_one ty x hx hint)
    · rw [if_neg hc] at hfold; simp at hfold
  · by_cases hc : isOneVal ty v = true
    · rw [if_pos hc] at hfold
      have hrep : repl = [.pop, valPush (zeroVal ty)] :=
        (Option.some.inj hfold).symm
      subst hrep
      have hv : v = oneVal ty := (isOneVal_val ty v hc).1
      subst v
      exact binary_to_const_localEquiv hcons hsform hmid (zeroVal_ty ty)
        (fun x hx => evalBinary_mod_one ty x hx hint)
    · rw [if_neg hc] at hfold; simp at hfold
  · by_cases hc : isOnesVal ty v = true
    · rw [if_pos hc] at hfold
      have hrep : repl = [] := (Option.some.inj hfold).symm
      subst hrep
      have hv : v = onesVal ty := (isOnesVal_val ty v hc).1
      subst v
      exact binary_remove_localEquiv hcons hsform hmid
        (fun x hx => evalBinary_and_ones ty x hx hint)
    · rw [if_neg hc] at hfold
      by_cases hc2 : isZeroVal ty v = true
      · rw [if_pos hc2] at hfold
        have hrep : repl = [.pop, valPush (zeroVal ty)] :=
          (Option.some.inj hfold).symm
        subst hrep
        have hv : v = zeroVal ty := (isZeroVal_val ty v hc2).1
        subst v
        exact binary_to_const_localEquiv hcons hsform hmid (zeroVal_ty ty)
          (fun x hx => evalBinary_and_zero ty x hx hint)
      · rw [if_neg hc2] at hfold; simp at hfold
  · by_cases hc : isZeroVal ty v = true
    · rw [if_pos hc] at hfold
      have hrep : repl = [] := (Option.some.inj hfold).symm
      subst hrep
      have hv : v = zeroVal ty := (isZeroVal_val ty v hc).1
      subst v
      exact binary_remove_localEquiv hcons hsform hmid
        (fun x hx => evalBinary_or_zero ty x hx hint)
    · rw [if_neg hc] at hfold
      by_cases hc2 : isOnesVal ty v = true
      · rw [if_pos hc2] at hfold
        have hrep : repl = [.pop, valPush (onesVal ty)] :=
          (Option.some.inj hfold).symm
        subst hrep
        have hv : v = onesVal ty := (isOnesVal_val ty v hc2).1
        subst v
        exact binary_to_const_localEquiv hcons hsform hmid (onesVal_ty ty)
          (fun x hx => evalBinary_or_ones ty x hx hint)
      · rw [if_neg hc2] at hfold; simp at hfold
  · by_cases hc : isZeroVal ty v = true
    · rw [if_pos hc] at hfold
      have hrep : repl = [] := (Option.some.inj hfold).symm
      subst hrep
      have hv : v = zeroVal ty := (isZeroVal_val ty v hc).1
      subst v
      exact binary_remove_localEquiv hcons hsform hmid
        (fun x hx => evalBinary_xor_zero ty x hx hint)
    · rw [if_neg hc] at hfold
      by_cases hc2 : isOnesVal ty v = true
      · rw [if_pos hc2] at hfold
        have hrep : repl = [.unary .bitnot ty] :=
          (Option.some.inj hfold).symm
        subst hrep
        have hres : unaryResult .bitnot ty = some ty := by
          cases ty <;> simp [isIntTy, unaryResult] at hint ⊢
        have hv : v = onesVal ty := (isOnesVal_val ty v hc2).1
        subst v
        exact binary_to_bitnot_localEquiv hcons hsform hmid hres
          (fun x hx => evalBinary_xor_ones ty x hx hint)
      · rw [if_neg hc2] at hfold; simp at hfold
  · by_cases hc : isZeroVal ty v = true
    · rw [if_pos hc] at hfold
      have hrep : repl = [] := (Option.some.inj hfold).symm
      subst hrep
      have hv : v = zeroVal ty := (isZeroVal_val ty v hc).1
      subst v
      exact binary_remove_localEquiv hcons hsform hmid
        (fun x hx => evalBinary_shl_zero ty x hx hint)
    · rw [if_neg hc] at hfold; simp at hfold
  · by_cases hc : isZeroVal ty v = true
    · rw [if_pos hc] at hfold
      have hrep : repl = [] := (Option.some.inj hfold).symm
      subst hrep
      have hv : v = zeroVal ty := (isZeroVal_val ty v hc).1
      subst v
      exact binary_remove_localEquiv hcons hsform hmid
        (fun x hx => evalBinary_shr_zero ty x hx hint)
    · rw [if_neg hc] at hfold; simp at hfold

theorem foldDup_shape {op : BinOp} {ty : Ty} {tail cons repl rest : List Instr}
    (h : foldDup op ty tail = some (cons, repl, rest)) :
    cons = [.dup, .binary op ty] ∧ rest = tail := by
  unfold foldDup at h
  by_cases hint : isIntTy ty = true
  · rw [if_pos hint] at h
    cases op <;> simp [Option.some.injEq, Prod.mk.injEq] at h
    all_goals
      first
      | rcases h with ⟨rfl, _, rfl⟩; exact ⟨rfl, rfl⟩
  · rw [if_neg hint] at h; simp at h

theorem foldDupCmp_shape {op : CmpOp} {ty : Ty} {tail cons repl rest : List Instr}
    (h : foldDupCmp op ty tail = some (cons, repl, rest)) :
    cons = [.dup, .cmp op ty] ∧ rest = tail := by
  unfold foldDupCmp at h
  by_cases hres : decide (cmpResult op ty = some .bool) = true
  · rw [if_pos hres] at h
    cases op <;> simp [Option.some.injEq, Prod.mk.injEq] at h
    all_goals
      first
      | rcases h with ⟨rfl, _, rfl⟩; exact ⟨rfl, rfl⟩
  · rw [if_neg hres] at h; simp at h

theorem foldDup_localEquiv {cfg : Cfg} {s : List Ty} {op : BinOp} {ty : Ty}
    {tail cons repl rest : List Instr} {mid : List Ty}
    (hfold : foldDup op ty tail = some (cons, repl, rest))
    (hcons : typeBody cfg s (cons ++ rest) = some mid) :
    cons = [.dup, .binary op ty] ∧ rest = tail ∧
      LocalEquiv cfg s cons repl := by
  unfold foldDup at hfold
  by_cases hint : isIntTy ty = true
  · rw [if_pos hint] at hfold
    cases op <;> simp [Option.some.injEq, Prod.mk.injEq] at hfold
    · rcases hfold with ⟨rfl, rfl, rfl⟩
      obtain ⟨midC, hc, _⟩ := typeBody_append_some_left hcons
      obtain ⟨_, tail', hsEq, hmid⟩ := dup_binary_typed_shape hc
      have hsub : LocalEquiv cfg s [.dup, .binary .sub ty]
          [.pop, valPush (zeroVal ty)] := by
        exact dup_binary_to_const_localEquiv hc ⟨tail', hsEq⟩ hmid (zeroVal_ty ty)
          (fun x hx => evalBinary_dup_sub ty x hx hint)
      exact ⟨rfl, rfl, hsub⟩
    · rcases hfold with ⟨rfl, rfl, rfl⟩
      obtain ⟨midC, hc, _⟩ := typeBody_append_some_left hcons
      obtain ⟨_, tail', hsEq, hmid⟩ := dup_binary_typed_shape hc
      exact ⟨rfl, rfl, dup_binary_remove_localEquiv hc ⟨tail', hsEq⟩ hmid
        (fun x hx => evalBinary_dup_and ty x hx hint)⟩
    · rcases hfold with ⟨rfl, rfl, rfl⟩
      obtain ⟨midC, hc, _⟩ := typeBody_append_some_left hcons
      obtain ⟨_, tail', hsEq, hmid⟩ := dup_binary_typed_shape hc
      exact ⟨rfl, rfl, dup_binary_remove_localEquiv hc ⟨tail', hsEq⟩ hmid
        (fun x hx => evalBinary_dup_or ty x hx hint)⟩
    · rcases hfold with ⟨rfl, rfl, rfl⟩
      obtain ⟨midC, hc, _⟩ := typeBody_append_some_left hcons
      obtain ⟨_, tail', hsEq, hmid⟩ := dup_binary_typed_shape hc
      exact ⟨rfl, rfl, dup_binary_to_const_localEquiv hc ⟨tail', hsEq⟩ hmid
        (zeroVal_ty ty) (fun x hx => evalBinary_dup_xor ty x hx hint)⟩
  · rw [if_neg hint] at hfold; simp at hfold

theorem foldDupCmp_localEquiv {cfg : Cfg} {s : List Ty} {op : CmpOp} {ty : Ty}
    {tail cons repl rest : List Instr} {mid : List Ty}
    (hfold : foldDupCmp op ty tail = some (cons, repl, rest))
    (hcons : typeBody cfg s (cons ++ rest) = some mid) :
    cons = [.dup, .cmp op ty] ∧ rest = tail ∧
      LocalEquiv cfg s cons repl := by
  unfold foldDupCmp at hfold
  by_cases hres : decide (cmpResult op ty = some .bool) = true
  · rw [if_pos hres] at hfold
    have hcr : cmpResult op ty = some .bool := of_decide_eq_true hres
    cases op <;> simp [Option.some.injEq, Prod.mk.injEq] at hfold
    · -- eq true
      rcases hfold with ⟨rfl, rfl, rfl⟩
      obtain ⟨midC, hc, _⟩ := typeBody_append_some_left hcons
      obtain ⟨tail', hsEq, hmid⟩ := dup_cmp_typed_shape hc
      have hle : LocalEquiv cfg s [.dup, .cmp .eq ty] [.pop, .pushBool true] := by
        exact dup_cmp_localEquiv hc ⟨tail', hsEq, hmid⟩
          (fun x hx => evalCmp_dup_true .eq ty x hx (Or.inl rfl) hcr)
      exact ⟨rfl, rfl, hle⟩
    · -- ne false
      rcases hfold with ⟨rfl, rfl, rfl⟩
      obtain ⟨midC, hc, _⟩ := typeBody_append_some_left hcons
      obtain ⟨tail', hsEq, hmid⟩ := dup_cmp_typed_shape hc
      exact ⟨rfl, rfl, dup_cmp_localEquiv hc ⟨tail', hsEq, hmid⟩
        (fun x hx => evalCmp_dup_false .ne ty x hx (Or.inl rfl) hcr)⟩
    · -- lt false
      rcases hfold with ⟨rfl, rfl, rfl⟩
      obtain ⟨midC, hc, _⟩ := typeBody_append_some_left hcons
      obtain ⟨tail', hsEq, hmid⟩ := dup_cmp_typed_shape hc
      exact ⟨rfl, rfl, dup_cmp_localEquiv hc ⟨tail', hsEq, hmid⟩
        (fun x hx => evalCmp_dup_false .lt ty x hx (Or.inr (Or.inl rfl)) hcr)⟩
    · -- le true
      rcases hfold with ⟨rfl, rfl, rfl⟩
      obtain ⟨midC, hc, _⟩ := typeBody_append_some_left hcons
      obtain ⟨tail', hsEq, hmid⟩ := dup_cmp_typed_shape hc
      exact ⟨rfl, rfl, dup_cmp_localEquiv hc ⟨tail', hsEq, hmid⟩
        (fun x hx => evalCmp_dup_true .le ty x hx (Or.inr (Or.inl rfl)) hcr)⟩
    · -- gt false
      rcases hfold with ⟨rfl, rfl, rfl⟩
      obtain ⟨midC, hc, _⟩ := typeBody_append_some_left hcons
      obtain ⟨tail', hsEq, hmid⟩ := dup_cmp_typed_shape hc
      exact ⟨rfl, rfl, dup_cmp_localEquiv hc ⟨tail', hsEq, hmid⟩
        (fun x hx => evalCmp_dup_false .gt ty x hx (Or.inr (Or.inr rfl)) hcr)⟩
    · -- ge true
      rcases hfold with ⟨rfl, rfl, rfl⟩
      obtain ⟨midC, hc, _⟩ := typeBody_append_some_left hcons
      obtain ⟨tail', hsEq, hmid⟩ := dup_cmp_typed_shape hc
      exact ⟨rfl, rfl, dup_cmp_localEquiv hc ⟨tail', hsEq, hmid⟩
        (fun x hx => evalCmp_dup_true .ge ty x hx (Or.inr (Or.inr rfl)) hcr)⟩
  · rw [if_neg hres] at hfold; simp at hfold

theorem pushVal?_some_eq {a : Instr} {v : Val}
    (h : pushVal? a = some v) : a = valPush v := by
  cases a <;> simp [pushVal?, valPush] at h ⊢
  all_goals (subst h; rfl)

theorem foldTwoHead_localEquiv {cfg : Cfg} {s : List Ty}
    {a b : Instr} {tail cons repl rest : List Instr} {mid : List Ty}
    (hhead : foldTwoHead a b tail = some (cons, repl, rest))
    (hcons : typeBody cfg s (a :: b :: tail) = some mid) :
    cons = [a, b] ∧ rest = tail ∧ LocalEquiv cfg s [a, b] repl := by
  unfold foldTwoHead at hhead
  cases hpa : pushVal? a with
  | some va =>
      have ha : a = valPush va := pushVal?_some_eq hpa
      subst ha
      cases b with
      | unary op ty =>
          simp only [hpa] at hhead
          cases he : evalUnary op va with
          | none => simp [he] at hhead
          | some w =>
              simp only [he] at hhead
              by_cases hcond : decide (valTy va = ty) = true ∧
                  decide (unaryResult op ty = some (valTy w)) = true
              · rcases hcond with ⟨h1, h2⟩
                have hty : valTy va = ty := of_decide_eq_true h1
                have hres : unaryResult op ty = some (valTy w) :=
                  of_decide_eq_true h2
                rw [if_pos ⟨h1, h2⟩] at hhead
                simp only [Option.some.injEq, Prod.mk.injEq] at hhead
                rcases hhead with ⟨hconsEq, hrepl, hrest⟩
                subst hrepl; subst hrest
                have hfull : typeBody cfg s
                    ([valPush va, .unary op ty] ++ tail) = some mid := by
                  simpa using hcons
                obtain ⟨midC, hc, _⟩ := typeBody_append_some_left hfull
                exact ⟨hconsEq.symm, rfl, constUnary_localEquiv hc he hty hres⟩
              · rw [if_neg hcond] at hhead
                simp at hhead
      | binary op ty =>
          simp only [hpa] at hhead
          cases hf : foldAlgebraicBinary ty op va with
          | none => simp [hf] at hhead
          | some repl0 =>
              simp only [hf] at hhead
              simp only [Option.some.injEq, Prod.mk.injEq] at hhead
              rcases hhead with ⟨hconsEq, hrepl, hrest⟩
              subst hrepl; subst hrest
              have hfull : typeBody cfg s
                  ([valPush va, .binary op ty] ++ tail) = some mid := by
                simpa using hcons
              obtain ⟨midC, hc, _⟩ := typeBody_append_some_left hfull
              exact ⟨hconsEq.symm, rfl, foldAlgebraicBinary_localEquiv hf hc⟩
      | _ =>
          cases va <;> simp [valPush, pushVal?] at hhead
  | none =>
      by_cases ha : a = .dup
      · subst ha
        simp only [hpa, if_pos rfl] at hhead
        cases b with
        | binary op ty =>
            simp only [hpa] at hhead
            have hfoldSome : foldDup op ty tail = some (cons, repl, rest) := by
              simpa [hpa] using hhead
            obtain ⟨hcEq, hrEq⟩ := foldDup_shape hfoldSome
            have hcons' : typeBody cfg s (cons ++ rest) = some mid := by
              rw [hcEq, hrEq]
              simpa using hcons
            obtain ⟨_, _, hle⟩ := foldDup_localEquiv hfoldSome hcons'
            refine ⟨hcEq, hrEq, ?_⟩
            simpa [hcEq] using hle
        | cmp op ty =>
            simp only [hpa] at hhead
            have hfoldSome : foldDupCmp op ty tail = some (cons, repl, rest) := by
              simpa [hpa] using hhead
            obtain ⟨hcEq, hrEq⟩ := foldDupCmp_shape hfoldSome
            have hcons' : typeBody cfg s (cons ++ rest) = some mid := by
              rw [hcEq, hrEq]
              simpa using hcons
            obtain ⟨_, _, hle⟩ := foldDupCmp_localEquiv hfoldSome hcons'
            refine ⟨hcEq, hrEq, ?_⟩
            simpa [hcEq] using hle
        | _ => simp [hpa] at hhead
      · simp [hpa, ha] at hhead

theorem pushVal?_valPush (v : Val) : pushVal? (valPush v) = some v := by
  cases v <;> rfl

theorem foldConst3_localEquiv {cfg : Cfg} {s : List Ty}
    {a b c : Instr} {rest cons repl rest' : List Instr} {mid : List Ty}
    (hfold : foldConst3 a b c rest = some (cons, repl, rest'))
    (hcons : typeBody cfg s (a :: b :: c :: rest) = some mid) :
    cons = [a, b, c] ∧ rest' = rest ∧ LocalEquiv cfg s [a, b, c] repl := by
  unfold foldConst3 at hfold
  cases hpa : pushVal? a with
  | none => simp [hpa] at hfold
  | some va =>
      have ha : a = valPush va := pushVal?_some_eq hpa
      subst ha
      cases hpb : pushVal? b with
      | none => simp [hpa, hpb] at hfold
      | some vb =>
          have hb : b = valPush vb := pushVal?_some_eq hpb
          subst hb
          cases c with
          | binary op ty =>
              simp only [hpa, hpb] at hfold
              cases he : evalBinary op va vb with
              | none => simp [he] at hfold
              | some w =>
                  simp only [he] at hfold
                  split at hfold
                  · rename_i hcond
                    rcases hcond with ⟨h1, h2, h3⟩
                    have hta : valTy va = ty := of_decide_eq_true h1
                    have htb : valTy vb = ty := of_decide_eq_true h2
                    have hres : binaryResult op ty = some (valTy w) :=
                      of_decide_eq_true h3
                    simp only [Option.some.injEq, Prod.mk.injEq] at hfold
                    rcases hfold with ⟨hconsEq, hrepl, hrest⟩
                    subst hrepl; subst hrest
                    have hfull : typeBody cfg s
                        ([valPush va, valPush vb, .binary op ty] ++ rest) =
                          some mid := by
                      simpa using hcons
                    obtain ⟨midC, hc, _⟩ := typeBody_append_some_left hfull
                    exact ⟨hconsEq.symm, rfl,
                      constBinary_localEquiv hc he hta htb hres⟩
                  · simp at hfold
          | cmp op ty =>
              simp only [hpa, hpb] at hfold
              cases he : evalCmp op va vb with
              | none => simp [he] at hfold
              | some w =>
                  simp only [he] at hfold
                  split at hfold
                  · rename_i hcond
                    rcases hcond with ⟨h1, h2, h3⟩
                    have hta : valTy va = ty := of_decide_eq_true h1
                    have htb : valTy vb = ty := of_decide_eq_true h2
                    have hres : cmpResult op ty = some (valTy w) :=
                      of_decide_eq_true h3
                    simp only [Option.some.injEq, Prod.mk.injEq] at hfold
                    rcases hfold with ⟨hconsEq, hrepl, hrest⟩
                    subst hrepl; subst hrest
                    have hfull : typeBody cfg s
                        ([valPush va, valPush vb, .cmp op ty] ++ rest) =
                          some mid := by
                      simpa using hcons
                    obtain ⟨midC, hc, _⟩ := typeBody_append_some_left hfull
                    exact ⟨hconsEq.symm, rfl,
                      constCmp_localEquiv hc he hta htb hres⟩
                  · simp at hfold
          | _ => simp [hpa, hpb] at hfold

theorem foldHead_localEquiv {cfg : Cfg} {s : List Ty}
    {xs cons repl rest : List Instr} {mid : List Ty}
    (hhead : foldHead xs = some (cons, repl, rest))
    (hcons : typeBody cfg s xs = some mid) :
    xs = cons ++ rest ∧ cons ≠ [] ∧ LocalEquiv cfg s cons repl := by
  cases xs with
  | nil => simp [foldHead] at hhead
  | cons h1 t1 =>
      cases t1 with
      | nil => simp [foldHead] at hhead
      | cons h2 t2 =>
          cases t2 with
          | nil =>
              simp only [foldHead] at hhead
              cases hh : foldTwoHead h1 h2 [] with
              | none => simp [hh] at hhead
              | some p =>
                  rcases p with ⟨c0, r0, rest0⟩
                  simp only [hh] at hhead
                  simp only [Option.some.injEq, Prod.mk.injEq] at hhead
                  rcases hhead with ⟨rfl, rfl, rfl⟩
                  obtain ⟨hcEq, hrEq, hle⟩ :=
                    foldTwoHead_localEquiv hh (by simpa using hcons)
                  rw [← hcEq] at hle
                  refine ⟨?_, ?_, hle⟩
                  · rw [hcEq, hrEq]; rfl
                  · rw [hcEq]; simp
          | cons h3 rest =>
              simp only [foldHead] at hhead
              cases hc : foldConst3 h1 h2 h3 rest with
              | none =>
                  simp only [hc] at hhead
                  cases hh : foldTwoHead h1 h2 (h3 :: rest) with
                  | none => simp [hh] at hhead
                  | some p =>
                      rcases p with ⟨c0, r0, rest0⟩
                      simp only [hh] at hhead
                      simp only [Option.some.injEq, Prod.mk.injEq] at hhead
                      rcases hhead with ⟨rfl, rfl, rfl⟩
                      obtain ⟨hcEq, hrEq, hle⟩ :=
                        foldTwoHead_localEquiv hh hcons
                      rw [← hcEq] at hle
                      refine ⟨?_, ?_, hle⟩
                      · rw [hcEq, hrEq]; rfl
                      · rw [hcEq]; simp
              | some p =>
                  rcases p with ⟨c0, r0, rest0⟩
                  simp only [hc] at hhead
                  simp only [Option.some.injEq, Prod.mk.injEq] at hhead
                  rcases hhead with ⟨rfl, rfl, rfl⟩
                  obtain ⟨hcEq, hrEq, hle⟩ :=
                    foldConst3_localEquiv hc hcons
                  rw [← hcEq] at hle
                  refine ⟨?_, ?_, hle⟩
                  · rw [hcEq, hrEq]; rfl
                  · rw [hcEq]; simp

theorem foldBodyAux_sound {cfg : Cfg} (hO : cfg.OraclesTyped) (n : Nat) :
    ∀ (xs : List Instr) (s mid : List Ty),
      xs.length ≤ n →
      typeBody cfg s xs = some mid →
      typeBody cfg s (foldBodyAux n xs) = some mid ∧
      (∀ stack locals globals,
        TypedVals stack s →
        TypedVals locals cfg.localTys →
        TypedVals globals cfg.globalTys →
        runBody cfg xs (stack, locals, globals) =
          runBody cfg (foldBodyAux n xs) (stack, locals, globals)) := by
  induction n with
  | zero =>
      intro xs s mid hlen htype
      have hnil : xs = [] := List.eq_nil_of_length_eq_zero (Nat.le_zero.mp hlen)
      subst hnil
      refine ⟨by simpa [foldBodyAux] using htype, ?_⟩
      intro stack locals globals _ _ _
      rfl
  | succ n ih =>
      intro xs s mid hlen htype
      cases xs with
      | nil =>
          refine ⟨by simpa [foldBodyAux] using htype, ?_⟩
          intro stack locals globals _ _ _
          rfl
      | cons x tl =>
          have hlen' : tl.length ≤ n := by simp at hlen; omega
          cases hh : foldHead (x :: tl) with
          | none =>
              have hF : foldBodyAux (n + 1) (x :: tl) =
                  x :: foldBodyAux n tl := by
                simp only [foldBodyAux, hh]
              rw [hF]
              simp only [typeBody] at htype ⊢
              cases hi : instrTy cfg x s with
              | none => simp [hi] at htype
              | some s' =>
                  simp only [hi] at htype ⊢
                  obtain ⟨htype', heff'⟩ := ih tl s' mid hlen' htype
                  refine ⟨htype', ?_⟩
                  intro stack locals globals hs hl hg
                  obtain ⟨stk, loc, glo, hrun, hs', hl', hg'⟩ :=
                    instrTy_run hi hO hs hl hg
                  simp only [runBody, hrun]
                  exact heff' stk loc glo hs' hl' hg'
          | some p =>
              rcases p with ⟨cons, repl, rest⟩
              have hF : foldBodyAux (n + 1) (x :: tl) =
                  repl ++ foldBodyAux n rest := by
                simp only [foldBodyAux, hh]
              rw [hF]
              obtain ⟨hxs, hne, hle⟩ := foldHead_localEquiv hh htype
              have hfull : typeBody cfg s (cons ++ rest) = some mid := by
                rwa [← hxs]
              obtain ⟨midC, hconsCons, hrestTy⟩ :=
                typeBody_append_some_left hfull
              have hlenRest : rest.length ≤ n := by
                have hlenEq : tl.length + 1 = cons.length + rest.length := by
                  have := congrArg List.length hxs
                  simpa using this
                have hpos : 0 < cons.length := by
                  cases cons with
                  | nil => contradiction
                  | cons _ _ => simp
                simp at hlen
                omega
              obtain ⟨htypeRest, heffRest⟩ := ih rest midC mid hlenRest hrestTy
              rcases hle with ⟨m2, hcons2, hrepl2, heffCons⟩
              have hmEq : m2 = midC := by
                have hsEq : some m2 = some midC := by
                  rw [← hcons2, hconsCons]
                exact Option.some.inj hsEq
              subst hmEq
              constructor
              · rw [typeBody_append]
                simp only [hrepl2, htypeRest]
              · intro stack locals globals hs hl hg
                obtain ⟨stack', locals', globals', hrunCons, hs', hl', hg'⟩ :=
                  runBody_typed hconsCons hO hs hl hg
                have heq := heffCons stack locals globals hs hl hg
                have hrunRepl : runBody cfg repl (stack, locals, globals) =
                    some (stack', locals', globals') := by
                  rw [← heq]
                  exact hrunCons
                rw [hxs, runBody_append, runBody_append, hrunCons, hrunRepl]
                exact heffRest stack' locals' globals' hs' hl' hg'

theorem foldBody_sound {cfg : Cfg} {xs : List Instr} {s mid : List Ty}
    (hO : cfg.OraclesTyped)
    (htype : typeBody cfg s xs = some mid) :
    typeBody cfg s (foldBody xs) = some mid ∧
    (∀ stack locals globals,
      TypedVals stack s →
      TypedVals locals cfg.localTys →
      TypedVals globals cfg.globalTys →
      runBody cfg xs (stack, locals, globals) =
        runBody cfg (foldBody xs) (stack, locals, globals)) := by
  unfold foldBody
  exact foldBodyAux_sound hO xs.length xs s mid (Nat.le_refl _) htype

theorem setAt_get? {α : Type} : ∀ (l l' : List α) (i : Nat) (v : α) (j : Nat),
    setAt l i v = some l' →
    l'[j]? = if j = i then some v else l[j]?
  | [], l', _, _, _, h => by simp [setAt] at h
  | _ :: xs, l', 0, v, j, h => by
      simp only [setAt, Option.some.injEq] at h
      subst h
      cases j <;> simp
  | x :: xs, l', i + 1, v, j, h => by
      simp only [setAt] at h
      cases hs : setAt xs i v with
      | none => simp [hs] at h
      | some xs' =>
          simp only [hs, Option.some.injEq] at h
          subst h
          cases j with
          | zero => simp
          | succ j =>
              simp only [List.getElem?_cons_succ, Nat.succ_eq_add_one,
                Nat.succ_ne_zero, if_false]
              rw [setAt_get? xs xs' i v j hs]
              by_cases hj : j = i <;> simp [hj, Nat.succ_eq_add_one]

theorem killStackTarget_some {xs : List (Option Nat)} {d k s : Nat}
    (h : (killStackTarget xs d)[k]? = some (some s)) :
    xs[k]? = some (some s) ∧ s ≠ d := by
  induction xs generalizing k with
  | nil => simp [killStackTarget] at h
  | cons f rest ih =>
      cases f with
      | none =>
          cases k with
          | zero => simp [killStackTarget] at h
          | succ k =>
              simp only [killStackTarget, List.getElem?_cons_succ] at h
              have h' := ih h
              simp [h'.1, h'.2]
      | some t =>
          cases k with
          | zero =>
              simp [killStackTarget] at h
              by_cases htd : t = d
              · simp [htd] at h
              · have hts : t = s := by simpa [htd] using h
                exact ⟨by simp [hts], by rw [← hts]; exact htd⟩
          | succ k =>
              simp only [killStackTarget, List.getElem?_cons_succ] at h
              have h' := ih h
              simp [h'.1, h'.2]

theorem killAliasTarget_some {aliases : Nat → Option Nat} {d j s : Nat}
    (h : killAliasTarget aliases d j = some s) :
    aliases j = some s ∧ s ≠ d := by
  unfold killAliasTarget at h
  cases ha : aliases j with
  | none => simp [ha] at h
  | some t =>
      simp only [ha] at h
      by_cases htd : t = d
      · simp [htd] at h
      · have hts : t = s := by simpa [htd] using h
        exact ⟨by simp [hts], by rw [← hts]; exact htd⟩

theorem dropFacts_get? : ∀ (n : Nat) (xs : List (Option Nat)) (k : Nat),
    (dropFacts n xs)[k]? = xs[k + n]?
  | 0, xs, k => by simp [dropFacts]
  | n + 1, [], k => by simp [dropFacts]
  | n + 1, x :: xs, 0 => by
      simp only [dropFacts]
      rw [dropFacts_get? n xs 0]
      simp only [Nat.zero_add, List.getElem?_cons_succ]
  | n + 1, x :: xs, k + 1 => by
      simp only [dropFacts]
      rw [dropFacts_get? n xs (k + 1)]
      have harg : k + 1 + (n + 1) = (k + 1 + n) + 1 := by omega
      rw [harg, List.getElem?_cons_succ]

theorem get?_append_right {α : Type} {a b : List α} {n k : Nat}
    (hlen : a.length = n) : (a ++ b)[n + k]? = b[k]? := by
  rw [List.getElem?_append_right]
  · congr 1
    omega
  · omega

def AliasTypeInv (cfg : Cfg) (aliases : AliasMap) : Prop :=
  ∀ (i src : Nat) (ty : Ty), aliases i = some src → cfg.localTys[i]? = some ty →
    cfg.localTys[src]? = some ty

def AliasInv (cfg : Cfg) (aliases : AliasMap) (facts : List (Option Nat))
    (stack locals : List Val) : Prop :=
  AliasTypeInv cfg aliases ∧
  (∀ (i src : Nat) (v : Val), aliases i = some src → locals[i]? = some v →
    locals[src]? = some v) ∧
  facts.length ≤ stack.length ∧
  (∀ (k src : Nat) (v : Val), facts[k]? = some (some src) → stack[k]? = some v →
    locals[src]? = some v)

theorem aliasTypeInv_initial (cfg : Cfg) :
    AliasTypeInv cfg (fun i => some i) := by
  intro i src ty h hlocal
  have hs : i = src := Option.some.inj h
  rw [← hs]
  exact hlocal

theorem aliasInv_initial (cfg : Cfg) (stack locals : List Val) :
    AliasInv cfg (fun i => some i) [] stack locals := by
  refine ⟨aliasTypeInv_initial cfg, ?_, by simp, ?_⟩
  · intro i src v h hv
    have hs : i = src := Option.some.inj h
    rw [← hs]
    exact hv
  · intro k src v h
    simp at h

theorem aliasStep_typing {cfg : Cfg} {ins : Instr} {s s' : List Ty}
    {aliases : AliasMap} {facts : List (Option Nat)}
    (hstep : instrTy cfg ins s = some s')
    (hty : AliasTypeInv cfg aliases) :
    instrTy cfg (aliasStep cfg aliases facts ins).2.2 s = some s' := by
  cases ins with
  | nop => simp [aliasStep, hstep]
  | label id => simp [aliasStep, hstep]
  | pushBool b => simp [aliasStep, hstep]
  | pushI32 v => simp [aliasStep, hstep]
  | pushI64 v => simp [aliasStep, hstep]
  | pushU32 v => simp [aliasStep, hstep]
  | pushU64 v => simp [aliasStep, hstep]
  | loadLocal idx ty =>
      simp only [aliasStep]
      cases ha : aliases idx with
      | none => simp only [ha]; exact hstep
      | some src =>
          by_cases hc : src ≠ idx ∧ cfg.localTys[src]? = some ty
          · simp only [ha, if_pos hc]
            by_cases hidx : cfg.localTys[idx]? = some ty
            · simp only [instrTy, hidx, if_true, Option.some.injEq] at hstep
              subst hstep
              have hsrc : cfg.localTys[src]? = some ty := hty idx src ty ha hidx
              simp [instrTy, hsrc]
            · simp [instrTy, hidx] at hstep
          · simp only [ha, if_neg hc]
            exact hstep
  | storeLocal idx ty =>
      cases facts <;> simp [aliasStep, hstep]
  | loadGlobal idx ty => simp [aliasStep, hstep]
  | storeGlobal idx ty =>
      cases facts <;> simp [aliasStep, hstep]
  | unary op ty =>
      cases facts <;> simp [aliasStep, hstep]
  | binary op ty =>
      cases facts with
      | nil => simp [aliasStep, hstep]
      | cons f r => cases r <;> simp [aliasStep, hstep]
  | cmp op ty =>
      cases facts with
      | nil => simp [aliasStep, hstep]
      | cons f r => cases r <;> simp [aliasStep, hstep]
  | dup =>
      cases facts <;> simp [aliasStep, hstep]
  | pop =>
      cases facts <;> simp [aliasStep, hstep]
  | call f argTys retTy => simp [aliasStep, hstep]
  | callBuiltin f argTys retTy => simp [aliasStep, hstep]
  | jmp target => simp [instrTy] at hstep
  | jz target => simp [instrTy] at hstep
  | jnz target => simp [instrTy] at hstep
  | ret => simp [instrTy] at hstep

theorem dropFacts_length : ∀ (n : Nat) (xs : List (Option Nat)),
    (dropFacts n xs).length = xs.length - min n xs.length
  | 0, xs => by simp [dropFacts]
  | n + 1, [] => by simp [dropFacts]
  | n + 1, x :: xs => by
      simp only [dropFacts, List.length_cons]
      rw [dropFacts_length n xs]
      have hmin : min (n + 1) (xs.length + 1) = min n xs.length + 1 := by
        omega
      rw [hmin]
      omega

theorem aliasInv_push_none {cfg : Cfg} {aliases : AliasMap}
    {facts : List (Option Nat)} {stack locals : List Val} {v : Val}
    (hinv : AliasInv cfg aliases facts stack locals) :
    AliasInv cfg aliases (none :: facts) (v :: stack) locals := by
  rcases hinv with ⟨hty, hval, hlen, hfact⟩
  refine ⟨hty, hval, ?_, ?_⟩
  · simp only [List.length_cons]
    omega
  · intro k src w hf hs
    cases k with
    | zero => simp at hf
    | succ k =>
        simp only [List.getElem?_cons_succ] at hf hs
        exact hfact k src w hf hs

theorem aliasInv_push_some {cfg : Cfg} {aliases : AliasMap}
    {facts : List (Option Nat)} {stack locals : List Val} {v : Val}
    {src : Nat} (hinv : AliasInv cfg aliases facts stack locals)
    (hval : locals[src]? = some v) :
    AliasInv cfg aliases (some src :: facts) (v :: stack) locals := by
  rcases hinv with ⟨hty, hvalInv, hlen, hfact⟩
  refine ⟨hty, hvalInv, ?_, ?_⟩
  · simp only [List.length_cons]
    omega
  · intro k s w hf hs
    cases k with
    | zero =>
        simp only [List.getElem?_cons_zero, Option.some.injEq] at hf
        simp only [List.getElem?_cons_zero, Option.some.injEq] at hs
        subst hf; subst hs
        exact hval
    | succ k =>
        simp only [List.getElem?_cons_succ] at hf hs
        exact hfact k s w hf hs

theorem aliasInv_after_pop {cfg : Cfg} {aliases : AliasMap}
    {facts : List (Option Nat)} {stack locals : List Val} {v : Val}
    {rest : List Val}
    (hinv : AliasInv cfg aliases facts stack locals)
    (hstack : stack = v :: rest) :
    AliasInv cfg aliases (match facts with | [] => [] | _ :: r => r) rest locals := by
  rw [hstack] at hinv
  rcases hinv with ⟨hty, hval, hlen, hfact⟩
  refine ⟨hty, hval, ?_, ?_⟩
  · cases facts with
    | nil => simp
    | cons f r =>
        simp only [List.length_cons] at hlen
        simp
        omega
  · intro k src w hf hs
    cases facts with
    | nil => simp at hf
    | cons f r =>
        simp only [List.getElem?_cons_succ] at hf
        have hs' : (v :: rest)[k + 1]? = some w := by
          simp only [List.getElem?_cons_succ]
          exact hs
        exact hfact (k + 1) src w (by simpa using hf) hs'

theorem aliasInv_after_call {cfg : Cfg} {aliases : AliasMap}
    {facts : List (Option Nat)} {locals : List Val} {args rest : List Val}
    {result : Val} {stack : List Val}
    (hinv : AliasInv cfg aliases facts stack locals)
    (hstack : stack = args ++ rest) :
    AliasInv cfg aliases (none :: dropFacts args.length facts)
      (result :: rest) locals := by
  rcases hinv with ⟨hty, hval, hlen, hfact⟩
  refine ⟨hty, hval, ?_, ?_⟩
  · simp only [List.length_cons]
    rw [dropFacts_length]
    rw [hstack, List.length_append] at hlen
    omega
  · intro k src w hf hs
    cases k with
    | zero => simp at hf
    | succ k =>
        simp only [List.getElem?_cons_succ] at hf hs
        rw [dropFacts_get?] at hf
        have hk : rest[k]? = stack[args.length + k]? := by
          rw [hstack]
          exact (get?_append_right (a := args) (b := rest) rfl).symm
        have hsOld : stack[args.length + k]? = some w := by
          rw [← hk]
          exact hs
        exact hfact (args.length + k) src w
          (by simpa [Nat.add_comm] using hf) hsOld

theorem aliasInv_dup_known {cfg : Cfg} {aliases : AliasMap}
    {stack locals : List Val} {v : Val}
    {f : Option Nat} {restFacts : List (Option Nat)} {rest : List Val}
    (hinv : AliasInv cfg aliases (f :: restFacts) stack locals)
    (hstack : stack = v :: rest) :
    AliasInv cfg aliases (f :: f :: restFacts) (v :: v :: rest) locals := by
  rw [hstack] at hinv
  rcases hinv with ⟨hty, hval, hlen, hfact⟩
  refine ⟨hty, hval, ?_, ?_⟩
  · simp only [List.length_cons] at hlen ⊢
    omega
  · intro k src w hf hs
    cases k with
    | zero =>
        simp only [List.getElem?_cons_zero] at hf hs
        exact hfact 0 src w (by simp [Option.some.inj hf])
          (by simp [Option.some.inj hs])
    | succ k =>
        cases k with
        | zero =>
            simp only [List.getElem?_cons_succ, List.getElem?_cons_zero] at hf hs
            exact hfact 0 src w (by simp [Option.some.inj hf])
              (by simp [Option.some.inj hs])
        | succ k =>
            simp only [List.getElem?_cons_succ] at hf hs
            exact hfact (k + 1) src w (by simpa using hf) (by simpa using hs)

theorem instrTy_unary_elim {cfg : Cfg} {op : UnOp} {ty : Ty} {s s' : List Ty}
    (h : instrTy cfg (.unary op ty) s = some s') :
    ∃ tail rty, s = ty :: tail ∧ unaryResult op ty = some rty ∧ s' = rty :: tail := by
  cases s with
  | nil => simp [instrTy] at h
  | cons t tail =>
      simp only [instrTy] at h
      by_cases ht : t = ty
      · subst t
        rw [if_pos rfl] at h
        cases hr : unaryResult op ty with
        | none => simp [hr] at h
        | some rty =>
            simp only [hr, Option.some.injEq] at h
            exact ⟨tail, rty, rfl, rfl, h.symm⟩
      · rw [if_neg ht] at h; simp at h

theorem instrTy_binary_elim {cfg : Cfg} {op : BinOp} {ty : Ty} {s s' : List Ty}
    (h : instrTy cfg (.binary op ty) s = some s') :
    ∃ tail rty, s = ty :: ty :: tail ∧ binaryResult op ty = some rty ∧
      s' = rty :: tail := by
  cases s with
  | nil => simp [instrTy] at h
  | cons t1 s1 =>
      cases s1 with
      | nil => simp [instrTy] at h
      | cons t2 tail =>
          simp only [instrTy] at h
          by_cases hcond : t1 = ty ∧ t2 = ty
          · obtain ⟨ht1, ht2⟩ := hcond
            subst t1; subst t2
            rw [if_pos ⟨rfl, rfl⟩] at h
            cases hr : binaryResult op ty with
            | none => simp [hr] at h
            | some rty =>
                simp only [hr, Option.some.injEq] at h
                exact ⟨tail, rty, rfl, rfl, h.symm⟩
          · rw [if_neg hcond] at h; simp at h

theorem instrTy_cmp_elim {cfg : Cfg} {op : CmpOp} {ty : Ty} {s s' : List Ty}
    (h : instrTy cfg (.cmp op ty) s = some s') :
    ∃ tail rty, s = ty :: ty :: tail ∧ cmpResult op ty = some rty ∧
      s' = rty :: tail := by
  cases s with
  | nil => simp [instrTy] at h
  | cons t1 s1 =>
      cases s1 with
      | nil => simp [instrTy] at h
      | cons t2 tail =>
          simp only [instrTy] at h
          by_cases hcond : t1 = ty ∧ t2 = ty
          · obtain ⟨ht1, ht2⟩ := hcond
            subst t1; subst t2
            rw [if_pos ⟨rfl, rfl⟩] at h
            cases hr : cmpResult op ty with
            | none => simp [hr] at h
            | some rty =>
                simp only [hr, Option.some.injEq] at h
                exact ⟨tail, rty, rfl, rfl, h.symm⟩
          · rw [if_neg hcond] at h; simp at h

theorem instrTy_pop_elim {cfg : Cfg} {s s' : List Ty}
    (h : instrTy cfg .pop s = some s') :
    ∃ t tail, s = t :: tail ∧ s' = tail := by
  cases s with
  | nil => simp [instrTy] at h
  | cons t tail =>
      simp only [instrTy, Option.some.injEq] at h
      exact ⟨t, tail, rfl, h.symm⟩

theorem instrTy_dup_elim {cfg : Cfg} {s s' : List Ty}
    (h : instrTy cfg .dup s = some s') :
    ∃ t tail, s = t :: tail ∧ s' = t :: t :: tail := by
  cases s with
  | nil => simp [instrTy] at h
  | cons t tail =>
      simp only [instrTy, Option.some.injEq] at h
      exact ⟨t, tail, rfl, h.symm⟩

theorem instrTy_storeLocal_elim {cfg : Cfg} {idx : Nat} {ty : Ty}
    {s s' : List Ty}
    (h : instrTy cfg (.storeLocal idx ty) s = some s') :
    cfg.localTys[idx]? = some ty ∧ ∃ tail, s = ty :: tail ∧ s' = tail := by
  simp only [instrTy] at h
  by_cases hidx : cfg.localTys[idx]? = some ty
  · rw [if_pos hidx] at h
    cases s with
    | nil => simp at h
    | cons t tail =>
        by_cases ht : t = ty
        · subst t
          simp only [if_true, Option.some.injEq] at h
          exact ⟨hidx, tail, rfl, h.symm⟩
        · simp [ht] at h
  · rw [if_neg hidx] at h; simp at h

theorem instrTy_storeGlobal_elim {cfg : Cfg} {idx : Nat} {ty : Ty}
    {s s' : List Ty}
    (h : instrTy cfg (.storeGlobal idx ty) s = some s') :
    cfg.globalTys[idx]? = some ty ∧ ∃ tail, s = ty :: tail ∧ s' = tail := by
  simp only [instrTy] at h
  by_cases hidx : cfg.globalTys[idx]? = some ty
  · rw [if_pos hidx] at h
    cases s with
    | nil => simp at h
    | cons t tail =>
        by_cases ht : t = ty
        · subst t
          simp only [if_true, Option.some.injEq] at h
          exact ⟨hidx, tail, rfl, h.symm⟩
        · simp [ht] at h
  · rw [if_neg hidx] at h; simp at h

theorem instrTy_loadLocal_elim {cfg : Cfg} {idx : Nat} {ty : Ty}
    {s s' : List Ty}
    (h : instrTy cfg (.loadLocal idx ty) s = some s') :
    cfg.localTys[idx]? = some ty ∧ s' = ty :: s := by
  simp only [instrTy] at h
  by_cases hidx : cfg.localTys[idx]? = some ty
  · rw [if_pos hidx] at h
    exact ⟨hidx, (Option.some.inj h).symm⟩
  · rw [if_neg hidx] at h; simp at h

theorem instrTy_loadGlobal_elim {cfg : Cfg} {idx : Nat} {ty : Ty}
    {s s' : List Ty}
    (h : instrTy cfg (.loadGlobal idx ty) s = some s') :
    cfg.globalTys[idx]? = some ty ∧ s' = ty :: s := by
  simp only [instrTy] at h
  by_cases hidx : cfg.globalTys[idx]? = some ty
  · rw [if_pos hidx] at h
    exact ⟨hidx, (Option.some.inj h).symm⟩
  · rw [if_neg hidx] at h; simp at h

theorem instrTy_call_elim {cfg : Cfg} {f : Nat} {argTys : List Ty} {retTy : Ty}
    {s s' : List Ty}
    (h : instrTy cfg (.call f argTys retTy) s = some s') :
    ∃ tail, dropPrefix? argTys s = some tail ∧ s' = retTy :: tail := by
  simp only [instrTy] at h
  cases hp : dropPrefix? argTys s with
  | none => simp [hp] at h
  | some tail =>
      simp only [hp, Option.some.injEq] at h
      exact ⟨tail, rfl, h.symm⟩

theorem instrTy_callBuiltin_elim {cfg : Cfg} {f : Nat} {argTys : List Ty} {retTy : Ty}
    {s s' : List Ty}
    (h : instrTy cfg (.callBuiltin f argTys retTy) s = some s') :
    ∃ tail, dropPrefix? argTys s = some tail ∧ s' = retTy :: tail := by
  simp only [instrTy] at h
  cases hp : dropPrefix? argTys s with
  | none => simp [hp] at h
  | some tail =>
      simp only [hp, Option.some.injEq] at h
      exact ⟨tail, rfl, h.symm⟩

theorem killStackTarget_length (xs : List (Option Nat)) (d : Nat) :
    (killStackTarget xs d).length = xs.length := by
  induction xs with
  | nil => rfl
  | cons f rest ih => cases f <;> simp [killStackTarget, ih]

theorem aliasType_store {cfg : Cfg} {aliases : AliasMap} {idx : Nat}
    {ty : Ty} {src : Nat}
    (hty : AliasTypeInv cfg aliases)
    (hidx : cfg.localTys[idx]? = some ty)
    (hsrc : cfg.localTys[src]? = some ty) :
    AliasTypeInv cfg (setAlias (killAliasTarget aliases idx) idx (some src)) := by
  intro i dst tyi hai hlocal
  unfold setAlias at hai
  by_cases hi : i = idx
  · rw [if_pos hi] at hai
    have hsd : src = dst := Option.some.inj hai
    subst dst
    have htyEq : ty = tyi := by
      have h' : cfg.localTys[idx]? = some tyi := by rwa [hi] at hlocal
      rw [hidx] at h'
      exact Option.some.inj h'
    subst tyi
    exact hsrc
  · rw [if_neg hi] at hai
    obtain ⟨ha, _⟩ := killAliasTarget_some hai
    exact hty i dst tyi ha hlocal

theorem aliasVal_after_setAlias {aliases : AliasMap} {locals locals' : List Val}
    {w : Val} {idx src : Nat}
    (hinvVal : ∀ (i s : Nat) (v : Val), aliases i = some s →
      locals[i]? = some v → locals[s]? = some v)
    (hset : setAt locals idx w = some locals')
    (hsrcval : src = idx ∨ locals[src]? = some w) :
    ∀ (i s : Nat) (v : Val),
      setAlias (killAliasTarget aliases idx) idx (some src) i = some s →
      locals'[i]? = some v → locals'[s]? = some v := by
  intro i s v hai hv
  unfold setAlias at hai
  have hli := setAt_get? locals locals' idx w i hset
  by_cases hi : i = idx
  · rw [if_pos hi] at hai
    have hss : s = src := (Option.some.inj hai).symm
    subst s
    rw [if_pos hi] at hli
    rw [hli] at hv
    have hvEq : w = v := Option.some.inj hv
    subst v
    rcases hsrcval with hsrcidx | hsrcold
    · subst hsrcidx
      rw [← hi]
      exact hli
    · by_cases hsrcidx : src = idx
      · subst hsrcidx
        rw [← hi]
        exact hli
      · rw [setAt_get? locals locals' idx w src hset]
        simp only [if_neg hsrcidx]
        exact hsrcold
  · rw [if_neg hi] at hai
    rw [if_neg hi] at hli
    rw [hli] at hv
    obtain ⟨ha, hsne⟩ := killAliasTarget_some hai
    have hvals : locals[s]? = some v := hinvVal i s v ha hv
    rw [setAt_get? locals locals' idx w s hset]
    simp only [if_neg hsne]
    exact hvals

theorem aliasStep_instr_of_not_load {cfg : Cfg} {ins : Instr}
    {aliases : AliasMap} {facts : List (Option Nat)}
    (h : ∀ (idx : Nat) (ty : Ty), ins ≠ .loadLocal idx ty) :
    (aliasStep cfg aliases facts ins).2.2 = ins := by
  cases ins with
  | loadLocal idx ty => exact absurd rfl (h idx ty)
  | nop => rfl
  | label id => rfl
  | pushBool b => rfl
  | pushI32 v => rfl
  | pushI64 v => rfl
  | pushU32 v => rfl
  | pushU64 v => rfl
  | storeLocal idx ty =>
      unfold aliasStep
      cases facts with
      | nil => rfl
      | cons fact rest =>
          cases fact with
          | none => rfl
          | some src =>
              by_cases hc : src ≠ idx ∧ cfg.localTys[src]? = some ty ∧
                  cfg.localTys[idx]? = some ty <;> simp [hc]
  | loadGlobal idx ty => rfl
  | storeGlobal idx ty =>
      unfold aliasStep
      cases facts <;> rfl
  | unary op ty =>
      unfold aliasStep
      cases facts <;> rfl
  | binary op ty =>
      unfold aliasStep
      cases facts with
      | nil => rfl
      | cons f r => cases r <;> rfl
  | cmp op ty =>
      unfold aliasStep
      cases facts with
      | nil => rfl
      | cons f r => cases r <;> rfl
  | dup =>
      unfold aliasStep
      cases facts <;> rfl
  | pop =>
      unfold aliasStep
      cases facts <;> rfl
  | jmp target => rfl
  | jz target => rfl
  | jnz target => rfl
  | call f argTys retTy => rfl
  | callBuiltin f argTys retTy => rfl
  | ret => rfl

theorem aliasStep_sound {cfg : Cfg} {ins : Instr} {s s' : List Ty}
    {aliases : AliasMap} {facts : List (Option Nat)}
    {stack locals globals : List Val}
    (hstep : instrTy cfg ins s = some s')
    (hinv : AliasInv cfg aliases facts stack locals)
    (hs : TypedVals stack s)
    (hl : TypedVals locals cfg.localTys)
    (hg : TypedVals globals cfg.globalTys) :
    ∃ stack' locals' globals',
      runInstr cfg ins (stack, locals, globals) = some (stack', locals', globals') ∧
      runInstr cfg (aliasStep cfg aliases facts ins).2.2
        (stack, locals, globals) = some (stack', locals', globals') ∧
      AliasInv cfg (aliasStep cfg aliases facts ins).1
        (aliasStep cfg aliases facts ins).2.1 stack' locals' := by
  cases ins with
  | nop =>
      have hins : (aliasStep cfg aliases facts .nop).2.2 = .nop :=
        aliasStep_instr_of_not_load (by intro _ _ h; cases h)
      refine ⟨stack, locals, globals, by simp [runInstr, stepInstr], ?_, ?_⟩
      · rw [hins]; simp [runInstr, stepInstr]
      · simpa [aliasStep] using hinv
  | label id =>
      have hins : (aliasStep cfg aliases facts (.label id)).2.2 = .label id :=
        aliasStep_instr_of_not_load (by intro _ _ h; cases h)
      refine ⟨stack, locals, globals, by simp [runInstr, stepInstr], ?_, ?_⟩
      · rw [hins]; simp [runInstr, stepInstr]
      · simpa [aliasStep] using hinv
  | pushBool b =>
      have hins : (aliasStep cfg aliases facts (.pushBool b)).2.2 = .pushBool b :=
        aliasStep_instr_of_not_load (by intro _ _ h; cases h)
      refine ⟨.bool b :: stack, locals, globals, by simp [runInstr, stepInstr], ?_, ?_⟩
      · rw [hins]; simp [runInstr, stepInstr]
      · have hI := aliasInv_push_none (v := .bool b) hinv
        simpa [aliasStep] using hI
  | pushI32 v =>
      have hins : (aliasStep cfg aliases facts (.pushI32 v)).2.2 = .pushI32 v :=
        aliasStep_instr_of_not_load (by intro _ _ h; cases h)
      refine ⟨.i32 v :: stack, locals, globals, by simp [runInstr, stepInstr], ?_, ?_⟩
      · rw [hins]; simp [runInstr, stepInstr]
      · have hI := aliasInv_push_none (v := .i32 v) hinv
        simpa [aliasStep] using hI
  | pushI64 v =>
      have hins : (aliasStep cfg aliases facts (.pushI64 v)).2.2 = .pushI64 v :=
        aliasStep_instr_of_not_load (by intro _ _ h; cases h)
      refine ⟨.i64 v :: stack, locals, globals, by simp [runInstr, stepInstr], ?_, ?_⟩
      · rw [hins]; simp [runInstr, stepInstr]
      · have hI := aliasInv_push_none (v := .i64 v) hinv
        simpa [aliasStep] using hI
  | pushU32 v =>
      have hins : (aliasStep cfg aliases facts (.pushU32 v)).2.2 = .pushU32 v :=
        aliasStep_instr_of_not_load (by intro _ _ h; cases h)
      refine ⟨.u32 v :: stack, locals, globals, by simp [runInstr, stepInstr], ?_, ?_⟩
      · rw [hins]; simp [runInstr, stepInstr]
      · have hI := aliasInv_push_none (v := .u32 v) hinv
        simpa [aliasStep] using hI
  | pushU64 v =>
      have hins : (aliasStep cfg aliases facts (.pushU64 v)).2.2 = .pushU64 v :=
        aliasStep_instr_of_not_load (by intro _ _ h; cases h)
      refine ⟨.u64 v :: stack, locals, globals, by simp [runInstr, stepInstr], ?_, ?_⟩
      · rw [hins]; simp [runInstr, stepInstr]
      · have hI := aliasInv_push_none (v := .u64 v) hinv
        simpa [aliasStep] using hI
  | loadLocal idx ty =>
      obtain ⟨hidx, hEq⟩ := instrTy_loadLocal_elim hstep
      obtain ⟨v, hv, hvty⟩ := TypedVals.get?_val hl hidx
      have hrunSrc : runInstr cfg (.loadLocal idx ty) (stack, locals, globals) =
          some (v :: stack, locals, globals) := by
        simp [runInstr, stepInstr, hv]
      simp only [aliasStep]
      cases ha : aliases idx with
      | none =>
          refine ⟨v :: stack, locals, globals, hrunSrc, ?_, ?_⟩
          · simp [ha, runInstr, stepInstr, hv]
          · have hI := aliasInv_push_none (v := v) hinv
            simpa [ha] using hI
      | some src =>
          by_cases hc : src ≠ idx ∧ cfg.localTys[src]? = some ty
          · have hsrcVal : locals[src]? = some v := hinv.2.1 idx src v ha hv
            refine ⟨v :: stack, locals, globals, hrunSrc, ?_, ?_⟩
            · simp [ha, hc, runInstr, stepInstr, hsrcVal]
            · have hI := aliasInv_push_some (src := src) hinv hsrcVal
              simpa [ha, hc] using hI
          · refine ⟨v :: stack, locals, globals, hrunSrc, ?_, ?_⟩
            · simp [ha, hc, runInstr, stepInstr, hv]
            · have hI := aliasInv_push_some (src := idx) hinv hv
              simpa [ha, hc] using hI
  | storeLocal idx ty =>
      obtain ⟨hidx, tail, hsEq, hs'⟩ := instrTy_storeLocal_elim hstep
      rw [hsEq] at hs
      obtain ⟨w, rest, hstack, hwty, hrest⟩ := TypedVals.cons_inv hs
      obtain ⟨locals', hset, hl'⟩ := TypedVals.setAt_some hl hidx hwty
      have hrunSrc : runInstr cfg (.storeLocal idx ty) (stack, locals, globals) =
          some (rest, locals', globals) := by
        simp [runInstr, stepInstr, hstack, hset]
      have hins : (aliasStep cfg aliases facts (.storeLocal idx ty)).2.2 =
          .storeLocal idx ty := aliasStep_instr_of_not_load (by intro _ _ h; cases h)
      rcases hinv with ⟨htyA, hvalA, hlenA, hfactA⟩
      cases facts with
      | nil =>
          refine ⟨rest, locals', globals, hrunSrc, ?_, ?_⟩
          · rw [hins]; exact hrunSrc
          · have hI : AliasInv cfg
                (setAlias (killAliasTarget aliases idx) idx (some idx)) [] rest locals' := by
              refine ⟨aliasType_store htyA hidx hidx, ?_, by simp, ?_⟩
              · exact aliasVal_after_setAlias hvalA hset (Or.inl rfl)
              · intro k src v hf; simp at hf
            simpa [aliasStep] using hI
      | cons fact restFacts =>
          cases fact with
          | none =>
              refine ⟨rest, locals', globals, hrunSrc, ?_, ?_⟩
              · rw [hins]; exact hrunSrc
              · have hI : AliasInv cfg
                    (setAlias (killAliasTarget aliases idx) idx (some idx))
                    (killStackTarget restFacts idx) rest locals' := by
                  refine ⟨aliasType_store htyA hidx hidx, ?_, ?_, ?_⟩
                  · exact aliasVal_after_setAlias hvalA hset (Or.inl rfl)
                  · rw [killStackTarget_length]
                    simp only [List.length_cons] at hlenA
                    rw [hstack] at hlenA
                    simp only [List.length_cons] at hlenA
                    omega
                  · intro k src v hf hv
                    obtain ⟨hfOld, hsrcne⟩ := killStackTarget_some hf
                    have hfFull : (none :: restFacts)[k + 1]? = some (some src) := by
                      simpa using hfOld
                    have hvFull : (w :: rest)[k + 1]? = some v := by
                      simpa using hv
                    have hvalOld : locals[src]? = some v :=
                      hfactA (k + 1) src v hfFull (by rw [hstack]; exact hvFull)
                    rw [setAt_get? locals locals' idx w src hset]
                    simp only [if_neg hsrcne]
                    exact hvalOld
                simpa [aliasStep] using hI
          | some src =>
              by_cases hcond : src ≠ idx ∧ cfg.localTys[src]? = some ty ∧
                  cfg.localTys[idx]? = some ty
              · have hsrcty : cfg.localTys[src]? = some ty := hcond.2.1
                have hsrcval : locals[src]? = some w := by
                  exact hfactA 0 src w (by simp) (by simp [hstack])
                refine ⟨rest, locals', globals, hrunSrc, ?_, ?_⟩
                · rw [hins]; exact hrunSrc
                · have hI : AliasInv cfg
                      (setAlias (killAliasTarget aliases idx) idx (some src))
                      (killStackTarget restFacts idx) rest locals' := by
                    refine ⟨aliasType_store htyA hidx hsrcty, ?_, ?_, ?_⟩
                    · exact aliasVal_after_setAlias hvalA hset (Or.inr hsrcval)
                    · rw [killStackTarget_length]
                      simp only [List.length_cons] at hlenA
                      rw [hstack] at hlenA
                      simp only [List.length_cons] at hlenA
                      omega
                    · intro k s2 v hf hv
                      obtain ⟨hfOld, hs2ne⟩ := killStackTarget_some hf
                      have hfFull : (some src :: restFacts)[k + 1]? = some (some s2) := by
                        simpa using hfOld
                      have hvFull : (w :: rest)[k + 1]? = some v := by
                        simpa using hv
                      have hvalOld : locals[s2]? = some v :=
                        hfactA (k + 1) s2 v hfFull (by rw [hstack]; exact hvFull)
                      rw [setAt_get? locals locals' idx w s2 hset]
                      simp only [if_neg hs2ne]
                      exact hvalOld
                  have heq : aliasStep cfg aliases (some src :: restFacts)
                      (.storeLocal idx ty) =
                      (setAlias (killAliasTarget aliases idx) idx (some src),
                       killStackTarget restFacts idx, .storeLocal idx ty) := by
                    simp [aliasStep, if_pos hcond]
                  rw [heq]
                  exact hI
              · refine ⟨rest, locals', globals, hrunSrc, ?_, ?_⟩
                · rw [hins]; exact hrunSrc
                · have hI : AliasInv cfg
                      (setAlias (killAliasTarget aliases idx) idx (some idx))
                      (killStackTarget restFacts idx) rest locals' := by
                    refine ⟨aliasType_store htyA hidx hidx, ?_, ?_, ?_⟩
                    · exact aliasVal_after_setAlias hvalA hset (Or.inl rfl)
                    · rw [killStackTarget_length]
                      simp only [List.length_cons] at hlenA
                      rw [hstack] at hlenA
                      simp only [List.length_cons] at hlenA
                      omega
                    · intro k s2 v hf hv
                      obtain ⟨hfOld, hs2ne⟩ := killStackTarget_some hf
                      have hfFull : (some src :: restFacts)[k + 1]? = some (some s2) := by
                        simpa using hfOld
                      have hvFull : (w :: rest)[k + 1]? = some v := by
                        simpa using hv
                      have hvalOld : locals[s2]? = some v :=
                        hfactA (k + 1) s2 v hfFull (by rw [hstack]; exact hvFull)
                      rw [setAt_get? locals locals' idx w s2 hset]
                      simp only [if_neg hs2ne]
                      exact hvalOld
                  have heq : aliasStep cfg aliases (some src :: restFacts)
                      (.storeLocal idx ty) =
                      (setAlias (killAliasTarget aliases idx) idx (some idx),
                       killStackTarget restFacts idx, .storeLocal idx ty) := by
                    simp [aliasStep, if_neg hcond]
                  rw [heq]
                  exact hI
  | loadGlobal idx ty =>
      obtain ⟨hidx, hEq⟩ := instrTy_loadGlobal_elim hstep
      obtain ⟨v, hv, hvty⟩ := TypedVals.get?_val hg hidx
      have hrunSrc : runInstr cfg (.loadGlobal idx ty) (stack, locals, globals) =
          some (v :: stack, locals, globals) := by
        simp [runInstr, stepInstr, hv]
      have hins : (aliasStep cfg aliases facts (.loadGlobal idx ty)).2.2 =
          .loadGlobal idx ty := aliasStep_instr_of_not_load (by intro _ _ h; cases h)
      refine ⟨v :: stack, locals, globals, hrunSrc, ?_, ?_⟩
      · rw [hins]; exact hrunSrc
      · have hI := aliasInv_push_none (v := v) hinv
        simpa [aliasStep] using hI
  | storeGlobal idx ty =>
      obtain ⟨hidx, tail, hsEq, hs'⟩ := instrTy_storeGlobal_elim hstep
      rw [hsEq] at hs
      obtain ⟨w, rest, hstack, hwty, hrest⟩ := TypedVals.cons_inv hs
      obtain ⟨globals', hset, hg'⟩ := TypedVals.setAt_some hg hidx hwty
      have hrunSrc : runInstr cfg (.storeGlobal idx ty) (stack, locals, globals) =
          some (rest, locals, globals') := by
        simp [runInstr, stepInstr, hstack, hset]
      have hins : (aliasStep cfg aliases facts (.storeGlobal idx ty)).2.2 =
          .storeGlobal idx ty := aliasStep_instr_of_not_load (by intro _ _ h; cases h)
      refine ⟨rest, locals, globals', hrunSrc, ?_, ?_⟩
      · rw [hins]; exact hrunSrc
      · have hI := aliasInv_after_pop hinv hstack
        cases facts <;> simpa [aliasStep] using hI
  | unary op ty =>
      obtain ⟨tail, rty, hsEq, hres, hs'⟩ := instrTy_unary_elim hstep
      rw [hsEq] at hs
      obtain ⟨v, rest, hstack, hvty, hrest⟩ := TypedVals.cons_inv hs
      obtain ⟨w, he, hwty⟩ := evalUnary_spec hvty hres
      have hrunSrc : runInstr cfg (.unary op ty) (stack, locals, globals) =
          some (w :: rest, locals, globals) := by
        simp [runInstr, stepInstr, hstack, he]
      have hins : (aliasStep cfg aliases facts (.unary op ty)).2.2 =
          .unary op ty := aliasStep_instr_of_not_load (by intro _ _ h; cases h)
      refine ⟨w :: rest, locals, globals, hrunSrc, ?_, ?_⟩
      · rw [hins]; exact hrunSrc
      · have hI1 := aliasInv_after_pop hinv hstack
        have hI := aliasInv_push_none (v := w) hI1
        cases facts <;> simpa [aliasStep] using hI
  | binary op ty =>
      obtain ⟨tail, rty, hsEq, hres, hs'⟩ := instrTy_binary_elim hstep
      rw [hsEq] at hs
      obtain ⟨v2, rest1, hstack1, hv2ty, hrest1⟩ := TypedVals.cons_inv hs
      obtain ⟨v1, rest, hrestEq, hv1ty, hrest⟩ := TypedVals.cons_inv hrest1
      have hstack : stack = v2 :: v1 :: rest := by rw [hstack1, hrestEq]
      have hrty : rty = ty := binaryResult_result hres
      subst rty
      obtain ⟨w, he, hwty⟩ := evalBinary_spec hv1ty hv2ty hres
      have hrunSrc : runInstr cfg (.binary op ty) (stack, locals, globals) =
          some (w :: rest, locals, globals) := by
        simp [runInstr, stepInstr, hstack, he]
      have hins : (aliasStep cfg aliases facts (.binary op ty)).2.2 =
          .binary op ty := aliasStep_instr_of_not_load (by intro _ _ h; cases h)
      refine ⟨w :: rest, locals, globals, hrunSrc, ?_, ?_⟩
      · rw [hins]; exact hrunSrc
      · have hI1 := aliasInv_after_pop hinv hstack
        have hI2 := aliasInv_after_pop hI1 rfl
        have hI := aliasInv_push_none (v := w) hI2
        cases facts with
        | nil => simpa [aliasStep] using hI
        | cons f rf =>
            cases rf <;> simpa [aliasStep] using hI
  | cmp op ty =>
      obtain ⟨tail, rty, hsEq, hres, hs'⟩ := instrTy_cmp_elim hstep
      rw [hsEq] at hs
      obtain ⟨v2, rest1, hstack1, hv2ty, hrest1⟩ := TypedVals.cons_inv hs
      obtain ⟨v1, rest, hrestEq, hv1ty, hrest⟩ := TypedVals.cons_inv hrest1
      have hstack : stack = v2 :: v1 :: rest := by rw [hstack1, hrestEq]
      obtain ⟨w, he, hwty⟩ := evalCmp_spec hv1ty hv2ty hres
      have hrunSrc : runInstr cfg (.cmp op ty) (stack, locals, globals) =
          some (w :: rest, locals, globals) := by
        simp [runInstr, stepInstr, hstack, he]
      have hins : (aliasStep cfg aliases facts (.cmp op ty)).2.2 =
          .cmp op ty := aliasStep_instr_of_not_load (by intro _ _ h; cases h)
      refine ⟨w :: rest, locals, globals, hrunSrc, ?_, ?_⟩
      · rw [hins]; exact hrunSrc
      · have hI1 := aliasInv_after_pop hinv hstack
        have hI2 := aliasInv_after_pop hI1 rfl
        have hI := aliasInv_push_none (v := w) hI2
        cases facts with
        | nil => simpa [aliasStep] using hI
        | cons f rf =>
            cases rf <;> simpa [aliasStep] using hI
  | dup =>
      obtain ⟨t, tail, hsEq, hs'⟩ := instrTy_dup_elim hstep
      rw [hsEq] at hs
      obtain ⟨v, rest, hstack, hvty, hrest⟩ := TypedVals.cons_inv hs
      have hrunSrc : runInstr cfg .dup (stack, locals, globals) =
          some (v :: v :: rest, locals, globals) := by
        simp [runInstr, stepInstr, hstack]
      have hins : (aliasStep cfg aliases facts .dup).2.2 = .dup :=
        aliasStep_instr_of_not_load (by intro _ _ h; cases h)
      refine ⟨v :: v :: rest, locals, globals, hrunSrc, ?_, ?_⟩
      · rw [hins]; exact hrunSrc
      · cases facts with
        | nil =>
            have hI := aliasInv_push_none (v := v) hinv
            simpa [aliasStep, hstack] using hI
        | cons f rf =>
            have hI := aliasInv_dup_known (f := f) (restFacts := rf) hinv hstack
            simpa [aliasStep] using hI
  | pop =>
      obtain ⟨t, tail, hsEq, hs'⟩ := instrTy_pop_elim hstep
      rw [hsEq] at hs
      obtain ⟨v, rest, hstack, hvty, hrest⟩ := TypedVals.cons_inv hs
      have hrunSrc : runInstr cfg .pop (stack, locals, globals) =
          some (rest, locals, globals) := by
        simp [runInstr, stepInstr, hstack]
      have hins : (aliasStep cfg aliases facts .pop).2.2 = .pop :=
        aliasStep_instr_of_not_load (by intro _ _ h; cases h)
      refine ⟨rest, locals, globals, hrunSrc, ?_, ?_⟩
      · rw [hins]; exact hrunSrc
      · have hI := aliasInv_after_pop hinv hstack
        cases facts <;> simpa [aliasStep] using hI
  | call f argTys retTy =>
      obtain ⟨tail, hdp, hsout⟩ := instrTy_call_elim hstep
      have hseq : s = argTys ++ tail := dropPrefix?_some hdp
      have hs'typed : TypedVals stack (argTys ++ tail) := by rwa [hseq] at hs
      have hlen : argTys.length ≤ stack.length := by
        rw [TypedVals.length hs'typed]
        simp only [List.length_append]
        omega
      obtain ⟨args, rest, hpop⟩ := popN_total argTys.length stack hlen
      obtain ⟨argsLen, hstackEq⟩ := popN_spec hpop
      have hrunSrc : runInstr cfg (.call f argTys retTy) (stack, locals, globals) =
          some (cfg.callFn f argTys retTy args :: rest, locals, globals) := by
        simp [runInstr, stepInstr, Cfg.oracleProgram, hpop]
      have hins : (aliasStep cfg aliases facts (.call f argTys retTy)).2.2 =
          .call f argTys retTy := aliasStep_instr_of_not_load (by intro _ _ h; cases h)
      refine ⟨cfg.callFn f argTys retTy args :: rest, locals, globals,
        hrunSrc, ?_, ?_⟩
      · rw [hins]; exact hrunSrc
      · have hI := aliasInv_after_call (result := cfg.callFn f argTys retTy args)
          hinv hstackEq
        rw [argsLen] at hI
        simpa [aliasStep] using hI
  | callBuiltin f argTys retTy =>
      obtain ⟨tail, hdp, hsout⟩ := instrTy_callBuiltin_elim hstep
      have hseq : s = argTys ++ tail := dropPrefix?_some hdp
      have hs'typed : TypedVals stack (argTys ++ tail) := by rwa [hseq] at hs
      have hlen : argTys.length ≤ stack.length := by
        rw [TypedVals.length hs'typed]
        simp only [List.length_append]
        omega
      obtain ⟨args, rest, hpop⟩ := popN_total argTys.length stack hlen
      obtain ⟨argsLen, hstackEq⟩ := popN_spec hpop
      have hrunSrc : runInstr cfg (.callBuiltin f argTys retTy)
          (stack, locals, globals) =
          some (cfg.builtinFn f argTys retTy args :: rest, locals, globals) := by
        simp [runInstr, stepInstr, Cfg.oracleProgram, hpop]
      have hins : (aliasStep cfg aliases facts (.callBuiltin f argTys retTy)).2.2 =
          .callBuiltin f argTys retTy := aliasStep_instr_of_not_load (by intro _ _ h; cases h)
      refine ⟨cfg.builtinFn f argTys retTy args :: rest, locals, globals,
        hrunSrc, ?_, ?_⟩
      · rw [hins]; exact hrunSrc
      · have hI := aliasInv_after_call (result := cfg.builtinFn f argTys retTy args)
          hinv hstackEq
        rw [argsLen] at hI
        simpa [aliasStep] using hI
  | jmp target => simp [instrTy] at hstep
  | jz target => simp [instrTy] at hstep
  | jnz target => simp [instrTy] at hstep
  | ret => simp [instrTy] at hstep

theorem copyPropBodyAux_sound {cfg : Cfg} (hO : cfg.OraclesTyped) :
    ∀ (body : List Instr) (aliases : AliasMap) (facts : List (Option Nat))
      (s mid : List Ty) (stack locals globals : List Val),
      typeBody cfg s body = some mid →
      AliasInv cfg aliases facts stack locals →
      TypedVals stack s →
      TypedVals locals cfg.localTys →
      TypedVals globals cfg.globalTys →
      typeBody cfg s (copyPropBodyAux cfg aliases facts body) = some mid ∧
      runBody cfg body (stack, locals, globals) =
        runBody cfg (copyPropBodyAux cfg aliases facts body) (stack, locals, globals) := by
  intro body
  induction body with
  | nil =>
      intro aliases facts s mid stack locals globals htype hinv hs hl hg
      simp only [typeBody, Option.some.injEq] at htype
      subst htype
      refine ⟨rfl, rfl⟩
  | cons ins rest ih =>
      intro aliases facts s mid stack locals globals htype hinv hs hl hg
      simp only [typeBody] at htype
      cases hi : instrTy cfg ins s with
      | none => simp [hi] at htype
      | some s1 =>
          simp only [hi] at htype
          have hi' := aliasStep_typing (facts := facts) hi hinv.1
          obtain ⟨stack1, locals1, globals1, hrunSrc, hrunTgt, hinv1⟩ :=
            aliasStep_sound hi hinv hs hl hg
          obtain ⟨stk1, loc1, glo1, hrun1, hs1, hl1, hg1⟩ :=
            instrTy_run hi hO hs hl hg
          have hsame : (stk1, loc1, glo1) = (stack1, locals1, globals1) :=
            Option.some.inj (hrun1.symm.trans hrunSrc)
          cases hsame
          obtain ⟨htypeRest, heffRest⟩ :=
            ih (aliasStep cfg aliases facts ins).1
              (aliasStep cfg aliases facts ins).2.1 s1 mid
              stack1 locals1 globals1 htype hinv1 hs1 hl1 hg1
          unfold copyPropBodyAux
          refine ⟨?_, ?_⟩
          · change typeBody cfg s
                ((aliasStep cfg aliases facts ins).2.2 ::
                  copyPropBodyAux cfg (aliasStep cfg aliases facts ins).1
                    (aliasStep cfg aliases facts ins).2.1 rest) = some mid
            rw [typeBody_cons, hi']
            exact htypeRest
          · simp only [runBody]
            rw [hrunSrc, hrunTgt]
            exact heffRest

def dummyVal : Ty → Val
  | .bool => .bool false
  | .i32 => .i32 0
  | .i64 => .i64 0
  | .u32 => .u32 0
  | .u64 => .u64 0

def dummyVals : List Ty → List Val
  | [] => []
  | t :: ts => dummyVal t :: dummyVals ts

theorem dummyVals_typed : ∀ (ts : List Ty), TypedVals (dummyVals ts) ts
  | [] => TypedVals.nil
  | t :: ts => TypedVals.cons (by cases t <;> rfl) (dummyVals_typed ts)

theorem copyPropBody_sound {cfg : Cfg} {body : List Instr} {s mid : List Ty}
    (hO : cfg.OraclesTyped)
    (htype : typeBody cfg s body = some mid) :
    typeBody cfg s (copyPropBody cfg body) = some mid ∧
    (∀ stack locals globals,
      TypedVals stack s →
      TypedVals locals cfg.localTys →
      TypedVals globals cfg.globalTys →
      runBody cfg body (stack, locals, globals) =
        runBody cfg (copyPropBody cfg body) (stack, locals, globals)) := by
  unfold copyPropBody
  have h0 := copyPropBodyAux_sound hO body (fun i => some i) [] s mid
    (dummyVals s) (dummyVals cfg.localTys) (dummyVals cfg.globalTys)
    htype (aliasInv_initial cfg (dummyVals s) (dummyVals cfg.localTys))
    (dummyVals_typed s) (dummyVals_typed cfg.localTys)
    (dummyVals_typed cfg.globalTys)
  constructor
  · exact h0.1
  · intro stack locals globals hs hl hg
    exact (copyPropBodyAux_sound hO body (fun i => some i) [] s mid
      stack locals globals htype (aliasInv_initial cfg stack locals)
      hs hl hg).2

theorem typeBody_one (cfg : Cfg) (ins : Instr) (s : List Ty) :
    typeBody cfg s [ins] =
      (match instrTy cfg ins s with
       | some s' => some s'
       | none => none) := rfl

theorem pureProducer_pop_localEquiv {cfg : Cfg} {a : Instr} {s mid : List Ty}
    (hprod : isPureProducer a = true)
    (htype : typeBody cfg s [a, .pop] = some mid) :
    LocalEquiv cfg s [a, .pop] [] := by
  cases a with
  | pushBool b =>
      have hmid : mid = s := by
        simp only [typeBody, instrTy, Option.some.injEq] at htype
        exact htype.symm
      subst mid
      refine ⟨s, htype, rfl, ?_⟩
      intro stack locals globals _ _ _
      simp [runBody, runInstr, stepInstr]
  | pushI32 v =>
      have hmid : mid = s := by
        simp only [typeBody, instrTy, Option.some.injEq] at htype
        exact htype.symm
      subst mid
      refine ⟨s, htype, rfl, ?_⟩
      intro stack locals globals _ _ _
      simp [runBody, runInstr, stepInstr]
  | pushI64 v =>
      have hmid : mid = s := by
        simp only [typeBody, instrTy, Option.some.injEq] at htype
        exact htype.symm
      subst mid
      refine ⟨s, htype, rfl, ?_⟩
      intro stack locals globals _ _ _
      simp [runBody, runInstr, stepInstr]
  | pushU32 v =>
      have hmid : mid = s := by
        simp only [typeBody, instrTy, Option.some.injEq] at htype
        exact htype.symm
      subst mid
      refine ⟨s, htype, rfl, ?_⟩
      intro stack locals globals _ _ _
      simp [runBody, runInstr, stepInstr]
  | pushU64 v =>
      have hmid : mid = s := by
        simp only [typeBody, instrTy, Option.some.injEq] at htype
        exact htype.symm
      subst mid
      refine ⟨s, htype, rfl, ?_⟩
      intro stack locals globals _ _ _
      simp [runBody, runInstr, stepInstr]
  | loadLocal idx ty =>
      have hsrc := htype
      rw [show ([.loadLocal idx ty, .pop] : List Instr) =
          [.loadLocal idx ty] ++ [.pop] from rfl] at htype
      obtain ⟨m1, hsingle, hpopTy⟩ := typeBody_append_some_left htype
      have hA : instrTy cfg (.loadLocal idx ty) s = some m1 := typeBody_single hsingle
      obtain ⟨hidx, hm1⟩ := instrTy_loadLocal_elim hA
      have hmid : mid = s := by
        rw [hm1] at hpopTy
        have hpopEval : typeBody cfg (ty :: s) [.pop] = some s := by
          simp [typeBody, instrTy]
        rw [hpopEval] at hpopTy
        exact (Option.some.inj hpopTy).symm
      subst mid
      refine ⟨s, hsrc, rfl, ?_⟩
      intro stack locals globals _ hl _
      obtain ⟨v, hv, _⟩ := TypedVals.get?_val hl hidx
      simp [runBody, runInstr, stepInstr, hv]
  | loadGlobal idx ty =>
      have hsrc := htype
      rw [show ([.loadGlobal idx ty, .pop] : List Instr) =
          [.loadGlobal idx ty] ++ [.pop] from rfl] at htype
      obtain ⟨m1, hsingle, hpopTy⟩ := typeBody_append_some_left htype
      have hA : instrTy cfg (.loadGlobal idx ty) s = some m1 := typeBody_single hsingle
      obtain ⟨hidx, hm1⟩ := instrTy_loadGlobal_elim hA
      have hmid : mid = s := by
        rw [hm1] at hpopTy
        have hpopEval : typeBody cfg (ty :: s) [.pop] = some s := by
          simp [typeBody, instrTy]
        rw [hpopEval] at hpopTy
        exact (Option.some.inj hpopTy).symm
      subst mid
      refine ⟨s, hsrc, rfl, ?_⟩
      intro stack locals globals _ _ hg
      obtain ⟨v, hv, _⟩ := TypedVals.get?_val hg hidx
      simp [runBody, runInstr, stepInstr, hv]
  | dup =>
      have hsrc := htype
      rw [show ([.dup, .pop] : List Instr) = [.dup] ++ [.pop] from rfl] at htype
      obtain ⟨m1, hsingle, hpopTy⟩ := typeBody_append_some_left htype
      have hA : instrTy cfg .dup s = some m1 := typeBody_single hsingle
      obtain ⟨t, tail, hsEq, hm1⟩ := instrTy_dup_elim hA
      have hmid : mid = s := by
        rw [hm1] at hpopTy
        have hpopEval : typeBody cfg (t :: t :: tail) [.pop] = some (t :: tail) := by
          simp [typeBody, instrTy]
        rw [hpopEval] at hpopTy
        have hmt : mid = t :: tail := (Option.some.inj hpopTy).symm
        rw [hmt, hsEq]
      subst mid
      refine ⟨s, hsrc, rfl, ?_⟩
      intro stack locals globals hs _ _
      rw [hsEq] at hs
      obtain ⟨v, rest, hstack, hvty, hrest⟩ := TypedVals.cons_inv hs
      rw [hstack]
      simp [runBody, runInstr, stepInstr]
  | storeLocal idx ty => simp [isPureProducer] at hprod
  | storeGlobal idx ty => simp [isPureProducer] at hprod
  | unary op ty => simp [isPureProducer] at hprod
  | binary op ty => simp [isPureProducer] at hprod
  | cmp op ty => simp [isPureProducer] at hprod
  | pop => simp [isPureProducer] at hprod
  | jmp target => simp [isPureProducer] at hprod
  | jz target => simp [isPureProducer] at hprod
  | jnz target => simp [isPureProducer] at hprod
  | call f argTys retTy => simp [isPureProducer] at hprod
  | callBuiltin f argTys retTy => simp [isPureProducer] at hprod
  | ret => simp [isPureProducer] at hprod
  | nop => simp [isPureProducer] at hprod
  | label id => simp [isPureProducer] at hprod

theorem deadPureBody_sound {cfg : Cfg} (hO : cfg.OraclesTyped) :
    ∀ (n : Nat) (body : List Instr) (s mid : List Ty),
      body.length ≤ n →
      typeBody cfg s body = some mid →
      typeBody cfg s (deadPureBody body) = some mid ∧
      (∀ stack locals globals,
        TypedVals stack s →
        TypedVals locals cfg.localTys →
        TypedVals globals cfg.globalTys →
        runBody cfg body (stack, locals, globals) =
          runBody cfg (deadPureBody body) (stack, locals, globals)) := by
  intro n
  induction n with
  | zero =>
      intro body s mid hlen htype
      have hnil : body = [] := List.eq_nil_of_length_eq_zero (Nat.le_zero.mp hlen)
      subst hnil
      refine ⟨by simpa [deadPureBody] using htype, ?_⟩
      intro stack locals globals _ _ _
      rfl
  | succ n ih =>
      intro body s mid hlen htype
      cases body with
      | nil =>
          refine ⟨by simpa [deadPureBody] using htype, ?_⟩
          intro stack locals globals _ _ _
          rfl
      | cons a rest =>
          cases rest with
          | nil =>
              refine ⟨by simpa [deadPureBody] using htype, ?_⟩
              intro stack locals globals _ _ _
              rfl
          | cons b rest2 =>
              have hlen' : rest2.length + 1 ≤ n := by simp at hlen; omega
              have hlenRest2 : rest2.length ≤ n := by omega
              have hlenTail : (b :: rest2).length ≤ n := by simp; omega
              unfold deadPureBody
              by_cases hc : (isPureProducer a && decide (b = .pop)) = true
              · rw [if_pos hc]
                have hprod : isPureProducer a = true := by
                  cases ha : isPureProducer a <;> simp [ha] at hc ⊢
                have hb : b = .pop := by
                  have hdec : decide (b = .pop) = true := by
                    cases hd : decide (b = .pop) <;> simp [hprod, hd] at hc ⊢
                  exact of_decide_eq_true hdec
                subst hb
                have hsplit : typeBody cfg s ([a, .pop] ++ rest2) = some mid := by
                  simpa using htype
                obtain ⟨midP, hpairTy, hrestTy⟩ := typeBody_append_some_left hsplit
                obtain ⟨midQ, hpairSrc, hpairDst, hpairEff⟩ :=
                  pureProducer_pop_localEquiv hprod hpairTy
                have hmEq : midQ = midP := by
                  have hsEq : some midQ = some midP := by
                    rw [← hpairSrc, hpairTy]
                  exact Option.some.inj hsEq
                subst midQ
                have hmidP_eq : s = midP := by
                  simpa [typeBody] using hpairDst
                have hmidP : midP = s := hmidP_eq.symm
                subst midP
                obtain ⟨htypeRest, heffRest⟩ :=
                  ih rest2 s mid hlenRest2 hrestTy
                refine ⟨htypeRest, ?_⟩
                intro stack locals globals hs hl hg
                have hpairEq := hpairEff stack locals globals hs hl hg
                change runBody cfg ([a, .pop] ++ rest2) (stack, locals, globals) =
                  runBody cfg (deadPureBody rest2) (stack, locals, globals)
                rw [runBody_append, hpairEq]
                simp only [runBody]
                exact heffRest stack locals globals hs hl hg
              · rw [if_neg hc]
                simp only [typeBody] at htype
                cases hi : instrTy cfg a s with
                | none => simp [hi] at htype
                | some sA =>
                    simp only [hi] at htype
                    obtain ⟨htypeTail, heffTail⟩ :=
                      ih (b :: rest2) sA mid hlenTail htype
                    constructor
                    · simp only [typeBody]
                      rw [hi]
                      exact htypeTail
                    · intro stack locals globals hs hl hg
                      obtain ⟨stk, loc, glo, hrunA, hsA, hlA, hgA⟩ :=
                        instrTy_run (cfg := cfg) (ins := a) (s := s) (s' := sA)
                          hi hO hs hl hg
                      change runBody cfg (a :: b :: rest2)
                          (stack, locals, globals) =
                        runBody cfg (a :: deadPureBody (b :: rest2))
                          (stack, locals, globals)
                      simp only [runBody, hrunA]
                      exact heffTail stk loc glo hsA hlA hgA

def LocalsAgree (idx : Nat) (l1 l2 : List Val) : Prop :=
  l1.length = l2.length ∧ ∀ j : Nat, j ≠ idx → l1[j]? = l2[j]?

theorem LocalsAgree.refl (idx : Nat) (l : List Val) : LocalsAgree idx l l :=
  ⟨rfl, fun _ _ => rfl⟩

theorem setAt_length : ∀ {l : List α} {i : Nat} {v : α} {l' : List α},
    setAt l i v = some l' → l'.length = l.length
  | [], _, _, _, h => by simp [setAt] at h
  | _ :: _, 0, _, l', h => by
      simp only [setAt, Option.some.injEq] at h
      subst h; rfl
  | _ :: xs, i + 1, v, l', h => by
      simp only [setAt] at h
      cases hs : setAt xs i v with
      | none => simp [hs] at h
      | some xs' =>
          simp only [hs, Option.some.injEq] at h
          subst h
          have := setAt_length hs
          simp [this]

theorem setAt_exists : ∀ {l : List α} {i : Nat} {v : α},
    i < l.length → ∃ l', setAt l i v = some l'
  | [], i, _, h => by exact False.elim (Nat.not_lt_zero i h)
  | _ :: _, 0, v, _ => ⟨v :: _, rfl⟩
  | x :: xs, i + 1, v, h => by
      have h' : i < xs.length := by simp at h; omega
      obtain ⟨xs', hxs⟩ := setAt_exists (l := xs) (i := i) (v := v) h'
      exact ⟨x :: xs', by simp [setAt, hxs]⟩

theorem LocalsAgree.setAt_same {idx i : Nat} {l1 l2 l1' l2' : List Val} {w : Val}
    (h : LocalsAgree idx l1 l2) (hne : i ≠ idx)
    (hs1 : setAt l1 i w = some l1') (hs2 : setAt l2 i w = some l2') :
    LocalsAgree idx l1' l2' := by
  rcases h with ⟨hlen, hagree⟩
  refine ⟨by rw [setAt_length hs1, setAt_length hs2, hlen], ?_⟩
  intro j hj
  have h1 := setAt_get? l1 l1' i w j hs1
  have h2 := setAt_get? l2 l2' i w j hs2
  rw [h1, h2]
  by_cases hji : j = i
  · simp [hji]
  · simp only [hji, if_false]
    exact hagree j hj

theorem LocalsAgree.setAt_only_left {idx : Nat} {l1 l2 l1' : List Val} {w : Val}
    (h : LocalsAgree idx l1 l2)
    (hs : setAt l1 idx w = some l1') :
    LocalsAgree idx l1' l2 := by
  rcases h with ⟨hlen, hagree⟩
  refine ⟨by rw [setAt_length hs, hlen], ?_⟩
  intro j hj
  rw [setAt_get? l1 l1' idx w j hs]
  simp only [hj, if_false]
  exact hagree j hj

theorem LocalsAgree.setAt_same_left {idx : Nat} {l1 l2 l1' : List Val} {w : Val}
    (h : LocalsAgree idx l1 l2)
    (hs : setAt l1 idx w = some l1') :
    LocalsAgree idx l1' l2 := LocalsAgree.setAt_only_left h hs

theorem runInstr_nolocal_some {cfg : Cfg} {ins : Instr}
    {stack l1 l2 globals stack' l1' globals' : List Val}
    (hnl : (∀ i ty, ins ≠ .loadLocal i ty) ∧ (∀ i ty, ins ≠ .storeLocal i ty))
    (hrun : runInstr cfg ins (stack, l1, globals) = some (stack', l1', globals')) :
    l1' = l1 ∧ runInstr cfg ins (stack, l2, globals) = some (stack', l2, globals') := by
  rcases hnl with ⟨hnlLoad, hnlStore⟩
  cases ins with
  | loadLocal i ty => exact absurd rfl (hnlLoad i ty)
  | storeLocal i ty => exact absurd rfl (hnlStore i ty)
  | nop =>
      simp only [runInstr, stepInstr, Option.some.injEq, Prod.mk.injEq] at hrun ⊢
      simpa [and_assoc, and_left_comm, and_comm, eq_comm] using hrun
  | label id =>
      simp only [runInstr, stepInstr, Option.some.injEq, Prod.mk.injEq] at hrun ⊢
      simpa [and_assoc, and_left_comm, and_comm, eq_comm] using hrun
  | pushBool b =>
      simp only [runInstr, stepInstr, Option.some.injEq, Prod.mk.injEq] at hrun ⊢
      simpa [and_assoc, and_left_comm, and_comm, eq_comm] using hrun
  | pushI32 v =>
      simp only [runInstr, stepInstr, Option.some.injEq, Prod.mk.injEq] at hrun ⊢
      simpa [and_assoc, and_left_comm, and_comm, eq_comm] using hrun
  | pushI64 v =>
      simp only [runInstr, stepInstr, Option.some.injEq, Prod.mk.injEq] at hrun ⊢
      simpa [and_assoc, and_left_comm, and_comm, eq_comm] using hrun
  | pushU32 v =>
      simp only [runInstr, stepInstr, Option.some.injEq, Prod.mk.injEq] at hrun ⊢
      simpa [and_assoc, and_left_comm, and_comm, eq_comm] using hrun
  | pushU64 v =>
      simp only [runInstr, stepInstr, Option.some.injEq, Prod.mk.injEq] at hrun ⊢
      simpa [and_assoc, and_left_comm, and_comm, eq_comm] using hrun
  | loadGlobal i ty =>
      simp only [runInstr, stepInstr] at hrun ⊢
      cases hg : globals[i]? with
      | none => simp [hg] at hrun
      | some v =>
          simp only [hg, Option.some.injEq, Prod.mk.injEq] at hrun ⊢
          simpa [and_assoc, and_left_comm, and_comm, eq_comm] using hrun
  | storeGlobal i ty =>
      simp only [runInstr, stepInstr] at hrun ⊢
      cases hst : stack with
      | nil => simp [hst] at hrun
      | cons v rest =>
          simp only [hst] at hrun ⊢
          cases hset : setAt globals i v with
          | none => simp [hset] at hrun
          | some g' =>
              simp only [hset, Option.some.injEq, Prod.mk.injEq] at hrun ⊢
              simpa [and_assoc, and_left_comm, and_comm, eq_comm] using hrun
  | unary op ty =>
      simp only [runInstr, stepInstr] at hrun ⊢
      cases hst : stack with
      | nil => simp [hst] at hrun
      | cons v rest =>
          simp only [hst] at hrun ⊢
          cases he : evalUnary op v with
          | none => simp [he] at hrun
          | some w =>
              simp only [he, Option.some.injEq, Prod.mk.injEq] at hrun ⊢
              simpa [and_assoc, and_left_comm, and_comm, eq_comm] using hrun
  | binary op ty =>
      simp only [runInstr, stepInstr] at hrun ⊢
      cases hst : stack with
      | nil => simp [hst] at hrun
      | cons v2 r1 =>
          cases r1 with
          | nil => simp [hst] at hrun
          | cons v1 rest =>
              simp only [hst] at hrun ⊢
              cases he : evalBinary op v1 v2 with
              | none => simp [he] at hrun
              | some w =>
                  simp only [he, Option.some.injEq, Prod.mk.injEq] at hrun ⊢
                  simpa [and_assoc, and_left_comm, and_comm, eq_comm] using hrun
  | cmp op ty =>
      simp only [runInstr, stepInstr] at hrun ⊢
      cases hst : stack with
      | nil => simp [hst] at hrun
      | cons v2 r1 =>
          cases r1 with
          | nil => simp [hst] at hrun
          | cons v1 rest =>
              simp only [hst] at hrun ⊢
              cases he : evalCmp op v1 v2 with
              | none => simp [he] at hrun
              | some w =>
                  simp only [he, Option.some.injEq, Prod.mk.injEq] at hrun ⊢
                  simpa [and_assoc, and_left_comm, and_comm, eq_comm] using hrun
  | dup =>
      simp only [runInstr, stepInstr] at hrun ⊢
      cases hst : stack with
      | nil => simp [hst] at hrun
      | cons v rest =>
          simp only [hst, Option.some.injEq, Prod.mk.injEq] at hrun ⊢
          simpa [and_assoc, and_left_comm, and_comm, eq_comm] using hrun
  | pop =>
      simp only [runInstr, stepInstr] at hrun ⊢
      cases hst : stack with
      | nil => simp [hst] at hrun
      | cons v rest =>
          simp only [hst, Option.some.injEq, Prod.mk.injEq] at hrun ⊢
          simpa [and_assoc, and_left_comm, and_comm, eq_comm] using hrun
  | call f argTys retTy =>
      simp only [runInstr, stepInstr] at hrun ⊢
      cases hp : popN argTys.length stack with
      | none => simp [hp] at hrun
      | some p =>
          rcases p with ⟨args, rest⟩
          simp only [hp, Option.some.injEq, Prod.mk.injEq] at hrun ⊢
          simpa [and_assoc, and_left_comm, and_comm, eq_comm] using hrun
  | callBuiltin f argTys retTy =>
      simp only [runInstr, stepInstr] at hrun ⊢
      cases hp : popN argTys.length stack with
      | none => simp [hp] at hrun
      | some p =>
          rcases p with ⟨args, rest⟩
          simp only [hp, Option.some.injEq, Prod.mk.injEq] at hrun ⊢
          simpa [and_assoc, and_left_comm, and_comm, eq_comm] using hrun
  | jmp target =>
      simp only [runInstr, stepInstr, Option.some.injEq, Prod.mk.injEq] at hrun ⊢
      simpa [and_assoc, and_left_comm, and_comm, eq_comm] using hrun
  | jz target =>
      simp only [runInstr, stepInstr] at hrun ⊢
      cases hst : stack with
      | nil => simp [hst] at hrun
      | cons v rest =>
          cases v with
          | bool b =>
              simp only [hst, Option.some.injEq, Prod.mk.injEq] at hrun ⊢
              simpa [and_assoc, and_left_comm, and_comm, eq_comm] using hrun
          | _ => simp [hst] at hrun
  | jnz target =>
      simp only [runInstr, stepInstr] at hrun ⊢
      cases hst : stack with
      | nil => simp [hst] at hrun
      | cons v rest =>
          cases v with
          | bool b =>
              simp only [hst, Option.some.injEq, Prod.mk.injEq] at hrun ⊢
              simpa [and_assoc, and_left_comm, and_comm, eq_comm] using hrun
          | _ => simp [hst] at hrun
  | ret =>
      simp only [runInstr, stepInstr] at hrun ⊢
      cases hst : stack with
      | nil => simp [hst] at hrun
      | cons v rest =>
          cases rest with
          | nil =>
              simp only [hst, Option.some.injEq] at hrun
          | cons _ _ => simp [hst] at hrun

def storePopInstr (idx : Nat) : Instr → Instr
  | .storeLocal i ty => if i = idx then .pop else .storeLocal i ty
  | ins => ins

theorem storesToPop_cons (idx : Nat) (ins : Instr) (rest : List Instr) :
    storesToPop idx (ins :: rest) =
      storePopInstr idx ins :: storesToPop idx rest := by
  cases ins with
  | storeLocal i ty =>
      by_cases hi : i = idx <;> simp [storesToPop, storePopInstr, hi]
  | _ => rfl

theorem storesToPop_typing {cfg : Cfg} (idx : Nat) :
    ∀ (body : List Instr) (s mid : List Ty),
      typeBody cfg s body = some mid →
      typeBody cfg s (storesToPop idx body) = some mid := by
  intro body
  induction body with
  | nil =>
      intro s mid h
      simpa [storesToPop] using h
  | cons ins rest ih =>
      intro s mid h
      rw [storesToPop_cons, typeBody_cons]
      rw [typeBody_cons] at h
      cases hi : instrTy cfg ins s with
      | none => simp [hi] at h
      | some s1 =>
          simp only [hi] at h
          have ht := ih s1 mid h
          have hity : instrTy cfg (storePopInstr idx ins) s = some s1 := by
            cases ins with
            | storeLocal i ty =>
                by_cases hix : i = idx
                · subst hix
                  obtain ⟨hidx, tail, hsEq, hs'⟩ := instrTy_storeLocal_elim hi
                  simp only [storePopInstr, if_pos rfl, hsEq, hs']
                  rfl
                · simp only [storePopInstr, if_neg hix]
                  exact hi
            | _ => simpa [storePopInstr] using hi
          rw [hity]
          exact ht

theorem storePop_step_nonlocal {cfg : Cfg} (hO : cfg.OraclesTyped) {idx : Nat}
    {ins : Instr} {s s' : List Ty} {stack l1 l2 globals : List Val}
    (hstep : instrTy cfg ins s = some s')
    (hs : TypedVals stack s)
    (hl1 : TypedVals l1 cfg.localTys)
    (hg : TypedVals globals cfg.globalTys)
    (hagree : LocalsAgree idx l1 l2)
    (hnotload : ∀ i ty, ins ≠ .loadLocal i ty)
    (hnotstore : ∀ i ty, ins ≠ .storeLocal i ty) :
    ∃ stack' l1' l2' globals',
      runInstr cfg ins (stack, l1, globals) = some (stack', l1', globals') ∧
      runInstr cfg (storePopInstr idx ins) (stack, l2, globals) =
        some (stack', l2', globals') ∧
      LocalsAgree idx l1' l2' := by
  obtain ⟨stk, l1', glo, hrun, hs', hl1', hg'⟩ :=
    instrTy_run hstep hO hs hl1 hg
  have hnl : (∀ i ty, ins ≠ .loadLocal i ty) ∧
      (∀ i ty, ins ≠ .storeLocal i ty) := ⟨hnotload, hnotstore⟩
  obtain ⟨hlEq, hrun2⟩ := runInstr_nolocal_some hnl hrun
  refine ⟨stk, l1', l2, glo, hrun, ?_, ?_⟩
  · have hsi : storePopInstr idx ins = ins := by
      cases ins with
      | storeLocal i ty => exact absurd rfl (hnotstore i ty)
      | _ => rfl
    rw [hsi]
    exact hrun2
  · rw [hlEq]
    exact hagree

theorem storePop_step {cfg : Cfg} (hO : cfg.OraclesTyped) {idx : Nat}
    {ins : Instr} {s s' : List Ty} {stack l1 l2 globals : List Val}
    (hstep : instrTy cfg ins s = some s')
    (hs : TypedVals stack s)
    (hl1 : TypedVals l1 cfg.localTys)
    (hg : TypedVals globals cfg.globalTys)
    (hagree : LocalsAgree idx l1 l2)
    (hnoLoad : ∀ ty : Ty, ins ≠ .loadLocal idx ty) :
    ∃ stack' l1' l2' globals',
      runInstr cfg ins (stack, l1, globals) = some (stack', l1', globals') ∧
      runInstr cfg (storePopInstr idx ins) (stack, l2, globals) =
        some (stack', l2', globals') ∧
      LocalsAgree idx l1' l2' := by
  cases ins with
  | storeLocal i ty =>
      by_cases hix : i = idx
      · subst hix
        obtain ⟨hidx, tail, hsEq, hs'⟩ := instrTy_storeLocal_elim hstep
        rw [hsEq] at hs
        obtain ⟨w, rest, hstack, hwty, hrest⟩ := TypedVals.cons_inv hs
        obtain ⟨l1', hset, hl1'⟩ := TypedVals.setAt_some hl1 hidx hwty
        refine ⟨rest, l1', l2, globals, ?_, ?_, ?_⟩
        · simp [runInstr, stepInstr, hstack, hset]
        · simp [storePopInstr, runInstr, stepInstr, hstack]
        · exact LocalsAgree.setAt_only_left hagree hset
      · obtain ⟨hidx, tail, hsEq, hs'⟩ := instrTy_storeLocal_elim hstep
        rw [hsEq] at hs
        obtain ⟨w, rest, hstack, hwty, hrest⟩ := TypedVals.cons_inv hs
        obtain ⟨l1', hset1, hl1'⟩ := TypedVals.setAt_some hl1 hidx hwty
        have hlen : l1.length = l2.length := hagree.1
        have hlen1 : l1.length = cfg.localTys.length := TypedVals.length hl1
        have hltTy : i < cfg.localTys.length := by
          by_cases hge : cfg.localTys.length ≤ i
          · have hnone : cfg.localTys[i]? = none :=
              List.getElem?_eq_none_iff.mpr hge
            rw [hnone] at hidx
            simp at hidx
          · omega
        have hltL1 : i < l1.length := by omega
        have hltL2 : i < l2.length := by omega
        obtain ⟨l2', hset2⟩ := setAt_exists (l := l2) (i := i) (v := w) hltL2
        refine ⟨rest, l1', l2', globals, ?_, ?_, ?_⟩
        · simp [runInstr, stepInstr, hstack, hset1]
        · simp [storePopInstr, hix, runInstr, stepInstr, hstack, hset2]
        · exact LocalsAgree.setAt_same hagree hix hset1 hset2
  | loadLocal i ty =>
      by_cases hix : i = idx
      · subst hix
        exact absurd rfl (hnoLoad ty)
      · obtain ⟨hidx, hs'⟩ := instrTy_loadLocal_elim hstep
        obtain ⟨v, hv1, hvty⟩ := TypedVals.get?_val hl1 hidx
        have hvEq : l1[i]? = l2[i]? := hagree.2 i hix
        have hv2 : l2[i]? = some v := by rw [← hvEq]; exact hv1
        refine ⟨v :: stack, l1, l2, globals, ?_, ?_, ?_⟩
        · simp [runInstr, stepInstr, hv1]
        · simp [storePopInstr, hix, runInstr, stepInstr, hv2]
        · exact hagree
  | nop =>
      exact storePop_step_nonlocal hO hstep hs hl1 hg hagree
        (by intro _ _ h; cases h) (by intro _ _ h; cases h)
  | label lid =>
      exact storePop_step_nonlocal hO hstep hs hl1 hg hagree
        (by intro _ _ h; cases h) (by intro _ _ h; cases h)
  | pushBool b =>
      exact storePop_step_nonlocal hO hstep hs hl1 hg hagree
        (by intro _ _ h; cases h) (by intro _ _ h; cases h)
  | pushI32 v =>
      exact storePop_step_nonlocal hO hstep hs hl1 hg hagree
        (by intro _ _ h; cases h) (by intro _ _ h; cases h)
  | pushI64 v =>
      exact storePop_step_nonlocal hO hstep hs hl1 hg hagree
        (by intro _ _ h; cases h) (by intro _ _ h; cases h)
  | pushU32 v =>
      exact storePop_step_nonlocal hO hstep hs hl1 hg hagree
        (by intro _ _ h; cases h) (by intro _ _ h; cases h)
  | pushU64 v =>
      exact storePop_step_nonlocal hO hstep hs hl1 hg hagree
        (by intro _ _ h; cases h) (by intro _ _ h; cases h)
  | loadGlobal gi gty =>
      exact storePop_step_nonlocal hO hstep hs hl1 hg hagree
        (by intro _ _ h; cases h) (by intro _ _ h; cases h)
  | storeGlobal si sty =>
      exact storePop_step_nonlocal hO hstep hs hl1 hg hagree
        (by intro _ _ h; cases h) (by intro _ _ h; cases h)
  | unary op uty =>
      exact storePop_step_nonlocal hO hstep hs hl1 hg hagree
        (by intro _ _ h; cases h) (by intro _ _ h; cases h)
  | binary bop bty =>
      exact storePop_step_nonlocal hO hstep hs hl1 hg hagree
        (by intro _ _ h; cases h) (by intro _ _ h; cases h)
  | cmp cop cty =>
      exact storePop_step_nonlocal hO hstep hs hl1 hg hagree
        (by intro _ _ h; cases h) (by intro _ _ h; cases h)
  | dup =>
      exact storePop_step_nonlocal hO hstep hs hl1 hg hagree
        (by intro _ _ h; cases h) (by intro _ _ h; cases h)
  | pop =>
      exact storePop_step_nonlocal hO hstep hs hl1 hg hagree
        (by intro _ _ h; cases h) (by intro _ _ h; cases h)
  | jmp jt =>
      exact storePop_step_nonlocal hO hstep hs hl1 hg hagree
        (by intro _ _ h; cases h) (by intro _ _ h; cases h)
  | jz jzt =>
      exact storePop_step_nonlocal hO hstep hs hl1 hg hagree
        (by intro _ _ h; cases h) (by intro _ _ h; cases h)
  | jnz jnzt =>
      exact storePop_step_nonlocal hO hstep hs hl1 hg hagree
        (by intro _ _ h; cases h) (by intro _ _ h; cases h)
  | call cf cargs cret =>
      exact storePop_step_nonlocal hO hstep hs hl1 hg hagree
        (by intro _ _ h; cases h) (by intro _ _ h; cases h)
  | callBuiltin bf bargs bret =>
      exact storePop_step_nonlocal hO hstep hs hl1 hg hagree
        (by intro _ _ h; cases h) (by intro _ _ h; cases h)
  | ret =>
      exact storePop_step_nonlocal hO hstep hs hl1 hg hagree
        (by intro _ _ h; cases h) (by intro _ _ h; cases h)

theorem bodyLoads_false_noLoad {idx : Nat} {ins : Instr} {rest : List Instr}
    (h : bodyLoads idx (ins :: rest) = false) :
    (∀ ty : Ty, ins ≠ .loadLocal idx ty) ∧ bodyLoads idx rest = false := by
  constructor
  · intro ty hins
    subst hins
    simp [bodyLoads] at h
  · cases ins with
    | loadLocal i ty =>
        simp only [bodyLoads] at h
        by_cases hi : i = idx
        · simp [hi] at h
        · simpa [hi] using h
    | _ => simpa [bodyLoads] using h

theorem storesToPop_runBody {cfg : Cfg} (hO : cfg.OraclesTyped) (idx : Nat) :
    ∀ (n : Nat) (body : List Instr) (s mid : List Ty),
      body.length ≤ n →
      bodyLoads idx body = false →
      typeBody cfg s body = some mid →
      (∀ stack l1 l2 globals,
        TypedVals stack s →
        TypedVals l1 cfg.localTys →
        TypedVals globals cfg.globalTys →
        LocalsAgree idx l1 l2 →
        ∃ stack' l1' l2' globals',
          runBody cfg body (stack, l1, globals) = some (stack', l1', globals') ∧
          runBody cfg (storesToPop idx body) (stack, l2, globals) =
            some (stack', l2', globals') ∧
          LocalsAgree idx l1' l2') := by
  intro n
  induction n with
  | zero =>
      intro body s mid hlen hload htype
      have hnil : body = [] := List.eq_nil_of_length_eq_zero (Nat.le_zero.mp hlen)
      subst hnil
      intro stack l1 l2 globals _ _ _ hagree
      exact ⟨stack, l1, l2, globals, rfl, rfl, hagree⟩
  | succ n ih =>
      intro body s mid hlen hload htype
      cases body with
      | nil =>
          intro stack l1 l2 globals _ _ _ hagree
          exact ⟨stack, l1, l2, globals, rfl, rfl, hagree⟩
      | cons ins rest =>
          have hlenRest : rest.length ≤ n := by simp at hlen; omega
          simp only [typeBody] at htype
          cases hi : instrTy cfg ins s with
          | none => simp [hi] at htype
          | some s1 =>
              simp only [hi] at htype
              obtain ⟨hnoLoad, hloadRest⟩ := bodyLoads_false_noLoad hload
              intro stack l1 l2 globals hs hl1 hg hagree
              obtain ⟨stack1, l1', l2', globals', hrun1, hrun2, ha1⟩ :=
                storePop_step hO hi hs hl1 hg hagree hnoLoad
              obtain ⟨stk, loc, glo, hrunSrc, hs1, hl1typed, hg1⟩ :=
                instrTy_run hi hO hs hl1 hg
              have hsame : (stk, loc, glo) = (stack1, l1', globals') :=
                Option.some.inj (hrunSrc.symm.trans hrun1)
              cases hsame
              obtain ⟨stack2, l1'', l2'', globals'', hrest1, hrest2, ha2⟩ :=
                ih rest s1 mid hlenRest hloadRest htype
                  stack1 l1' l2' globals' hs1 hl1typed hg1 ha1
              refine ⟨stack2, l1'', l2'', globals'', ?_, ?_, ha2⟩
              · rw [runBody]
                simp only [hrun1, runBody]
                exact hrest1
              · rw [storesToPop_cons, runBody]
                simp only [hrun2, runBody]
                exact hrest2

theorem lookupBlock_spec {blocks : List Block} {id i : Nat} {b : Block}
    (h : lookupBlock blocks id = some (i, b)) :
    blocks[i]? = some b ∧ b.label = id := by
  induction blocks generalizing i with
  | nil => simp [lookupBlock] at h
  | cons x xs ih =>
      unfold lookupBlock at h
      by_cases hx : x.label = id
      · simp only [hx, if_true, Option.some.injEq, Prod.mk.injEq] at h
        rcases h with ⟨rfl, rfl⟩
        exact ⟨by simp, hx⟩
      · simp only [hx, if_false] at h
        cases hl : lookupBlock xs id with
        | none => simp [hl] at h
        | some p =>
            rcases p with ⟨j, y⟩
            simp only [hl, Option.some.injEq, Prod.mk.injEq] at h
            rcases h with ⟨hij, hyb⟩
            subst hij
            subst hyb
            obtain ⟨hget, hlabel⟩ := ih hl
            exact ⟨by simpa using hget, hlabel⟩

theorem lookupBlock_finds {blocks : List Block} {k : Nat} {b : Block}
    (h : blocks[k]? = some b) :
    ∃ i b', lookupBlock blocks b.label = some (i, b') := by
  induction k generalizing blocks with
  | zero =>
      cases blocks with
      | nil => simp at h
      | cons x xs =>
          simp only [List.getElem?_cons_zero, Option.some.injEq] at h
          subst h
          exact ⟨0, x, by simp [lookupBlock]⟩
  | succ k ih =>
      cases blocks with
      | nil => simp at h
      | cons x xs =>
          simp only [List.getElem?_cons_succ] at h
          obtain ⟨i, b', hl⟩ := ih h
          by_cases hx : x.label = b.label
          · exact ⟨0, x, by simp [lookupBlock, hx]⟩
          · refine ⟨i + 1, b', ?_⟩
            simp [lookupBlock, hx, hl]

theorem findBlock?_spec {cfg : Cfg} {l : Nat} {b : Block}
    (h : findBlock? cfg l = some b) :
    ∃ i, lookupBlock cfg.blocks l = some (i, b) := by
  unfold findBlock? at h
  cases hl : lookupBlock cfg.blocks l with
  | none => simp [hl] at h
  | some p =>
      rcases p with ⟨i, b'⟩
      simp only [hl, Option.some.injEq] at h
      subst h
      exact ⟨i, rfl⟩

theorem lookupBlock_next {blocks : List Block} (huniq : BlocksLabelsUnique blocks)
    {label : Nat} {idx : Nat} {b nb : Block}
    (hcur : lookupBlock blocks label = some (idx, b))
    (hnext : blocks[idx + 1]? = some nb) :
    lookupBlock blocks nb.label = some (idx + 1, nb) := by
  obtain ⟨hget, _⟩ := lookupBlock_spec hcur
  have hbnext : ∃ i b', lookupBlock blocks nb.label = some (i, b') :=
    lookupBlock_finds hnext
  rcases hbnext with ⟨i, b', hl⟩
  obtain ⟨hget', hlabel'⟩ := lookupBlock_spec hl
  have hidx : i = idx + 1 := huniq i (idx + 1) b' nb hget' hnext (by
    rw [hlabel'])
  subst hidx
  have hbEq : b' = nb := by
    rw [hget'] at hnext
    exact Option.some.inj hnext
  subst hbEq
  exact hl

def ConfigTyped (cfg : Cfg) (label : Nat) (stack locals globals : List Val) : Prop :=
  ∃ idx b, lookupBlock cfg.blocks label = some (idx, b) ∧
    TypedVals stack b.inTy ∧
    TypedVals locals cfg.localTys ∧
    TypedVals globals cfg.globalTys

theorem lookupBlock_mapBodies (f : List Instr → List Instr) :
    ∀ (blocks : List Block) (id : Nat),
      lookupBlock (blocks.map (fun b => { b with body := f b.body })) id =
        (match lookupBlock blocks id with
         | some (i, b) => some (i, { b with body := f b.body })
         | none => none)
  | [], _ => rfl
  | b :: bs, id => by
      by_cases h : b.label = id
      · simp [lookupBlock, h]
      · simp only [List.map_cons, lookupBlock, h, if_false]
        rw [lookupBlock_mapBodies f bs id]
        cases lookupBlock bs id <;> rfl

theorem runInstr_mapBodies (f : List Instr → List Instr) (cfg : Cfg)
    (ins : Instr) (st : BodyState) :
    runInstr (mapBodiesCfg f cfg) ins st = runInstr cfg ins st := rfl

theorem runBody_mapBodies (f : List Instr → List Instr) (cfg : Cfg)
    (body : List Instr) (st : BodyState) :
    runBody (mapBodiesCfg f cfg) body st = runBody cfg body st := by
  induction body generalizing st with
  | nil => rfl
  | cons ins rest ih =>
      simp only [runBody]
      rw [runInstr_mapBodies]
      cases runInstr cfg ins st with
      | none => rfl
      | some st' => exact ih st'

theorem findBlock?_mapBodies (f : List Instr → List Instr) (cfg : Cfg) (id : Nat) :
    findBlock? (mapBodiesCfg f cfg) id =
      (findBlock? cfg id).map (fun b => { b with body := f b.body }) := by
  unfold findBlock? mapBodiesCfg
  rw [lookupBlock_mapBodies]
  cases lookupBlock cfg.blocks id <;> rfl

theorem fallBlock?_mapBodies (f : List Instr → List Instr) (cfg : Cfg) (id : Nat) :
    fallBlock? (mapBodiesCfg f cfg) id =
      (fallBlock? cfg id).map (fun b => { b with body := f b.body }) := by
  unfold fallBlock? mapBodiesCfg
  rw [lookupBlock_mapBodies]
  cases lookupBlock cfg.blocks id with
  | none => rfl
  | some p =>
      rcases p with ⟨i, b⟩
      dsimp only
      have hget := List.getElem?_map (f := fun b : Block => { b with body := f b.body })
        (l := cfg.blocks) (n := i + 1)
      exact hget

theorem fallBlock?_mapBodies_label (f : List Instr → List Instr) (cfg : Cfg) (id : Nat) :
    (fallBlock? (mapBodiesCfg f cfg) id).map (fun b => b.label) =
      (fallBlock? cfg id).map (fun b => b.label) := by
  rw [fallBlock?_mapBodies]
  cases fallBlock? cfg id <;> rfl

theorem applyTerm_mapBodies (f : List Instr → List Instr) (cfg : Cfg)
    (label : Nat) (term : Term) (stack locals globals : List Val) :
    applyTerm (mapBodiesCfg f cfg) label term stack locals globals =
      applyTerm cfg label term stack locals globals := by
  have hf := fallBlock?_mapBodies f cfg label
  cases term with
  | ret => rfl
  | jmp t => rfl
  | fall =>
      simp only [applyTerm]
      rw [hf]
      cases fallBlock? cfg label <;> rfl
  | jz t =>
      simp only [applyTerm]
      rw [hf]
      cases stack with
      | nil => rfl
      | cons v rest =>
          cases v with
          | bool b =>
              cases b
              · rfl
              · simp only [if_true]
                cases fallBlock? cfg label <;> rfl
          | _ => rfl
  | jnz t =>
      simp only [applyTerm]
      rw [hf]
      cases stack with
      | nil => rfl
      | cons v rest =>
          cases v with
          | bool b =>
              cases b
              · simp only [Bool.false_eq_true, if_false]
                cases fallBlock? cfg label <;> rfl
              · rfl
          | _ => rfl

def BodyPassSound (cfg : Cfg) (f : List Instr → List Instr) : Prop :=
  ∀ (b : Block), b ∈ cfg.blocks → ∀ (outTy : List Ty),
    typeBody cfg b.inTy b.body = some outTy →
    typeBody cfg b.inTy (f b.body) = some outTy ∧
    (∀ stack locals globals,
      TypedVals stack b.inTy →
      TypedVals locals cfg.localTys →
      TypedVals globals cfg.globalTys →
      runBody cfg b.body (stack, locals, globals) =
        runBody cfg (f b.body) (stack, locals, globals))

theorem macroStep_mapBodies {cfg : Cfg} {f : List Instr → List Instr}
    {label : Nat} {stack locals globals : List Val}
    (hpass : BodyPassSound cfg f)
    (hWT : cfg.WellTyped)
    (hc : ConfigTyped cfg label stack locals globals) :
    macroStep (mapBodiesCfg f cfg) label stack locals globals =
      macroStep cfg label stack locals globals := by
  rcases hc with ⟨idx, b, hlook, hs, hl, hg⟩
  obtain ⟨hget, _⟩ := lookupBlock_spec hlook
  have hmem : b ∈ cfg.blocks := List.getElem?_mem hget
  obtain ⟨outTy, htype, hterm⟩ := hWT.2.2.1 b hmem
  obtain ⟨_, heff⟩ := hpass b hmem outTy htype
  have hlookF : lookupBlock (mapBodiesCfg f cfg).blocks label =
      some (idx, { b with body := f b.body }) := by
    unfold mapBodiesCfg
    rw [lookupBlock_mapBodies]
    simp [hlook]
  have hrun : runBody (mapBodiesCfg f cfg) (f b.body) (stack, locals, globals) =
      runBody cfg b.body (stack, locals, globals) := by
    rw [runBody_mapBodies]
    exact (heff stack locals globals hs hl hg).symm
  unfold macroStep
  rw [hlookF, hlook]
  simp only
  rw [hrun]
  cases hrb : runBody cfg b.body (stack, locals, globals) with
  | none => simp [hrb]
  | some st =>
      rcases st with ⟨s', l', g'⟩
      simp only [hrb, applyTerm_mapBodies]

theorem macroStep_typed {cfg : Cfg} (hWT : cfg.WellTyped)
    {label : Nat} {stack locals globals : List Val}
    (hc : ConfigTyped cfg label stack locals globals) :
    match macroStep cfg label stack locals globals with
    | .done (.returned v) => valTy v = cfg.retTy
    | .done .trapped => True
    | .done .fault => False
    | .next l s lo g => ConfigTyped cfg l s lo g := by
  rcases hWT with ⟨hO, hentry, hbwf, huniq⟩
  rcases hc with ⟨idx, b, hlook, hs, hl, hg⟩
  obtain ⟨hget, hlabel⟩ := lookupBlock_spec hlook
  have hmem : b ∈ cfg.blocks := List.getElem?_mem hget
  obtain ⟨outTy, hbody, hterm⟩ := hbwf b hmem
  obtain ⟨stack', locals', globals', hrun, hs', hl', hg'⟩ :=
    runBody_typed hbody hO hs hl hg
  unfold macroStep
  rw [hlook]
  simp only [hrun]
  cases ht : b.term with
  | ret =>
      unfold TermTyped at hterm
      rw [ht] at hterm
      simp only at hterm
      subst outTy
      obtain ⟨v, hstackEq, hvty⟩ := TypedVals.singleton hs'
      rw [hstackEq]
      simp [applyTerm]
      exact hvty
  | jmp target =>
      unfold TermTyped at hterm
      rw [ht] at hterm
      simp only at hterm
      rcases hterm with ⟨tb, hfind, hinTy⟩
      obtain ⟨i2, hlook2⟩ := findBlock?_spec hfind
      simp [applyTerm]
      refine ⟨i2, tb, hlook2, ?_, hl', hg'⟩
      rw [hinTy]
      exact hs'
  | fall =>
      unfold TermTyped at hterm
      rw [ht] at hterm
      simp only at hterm
      rcases hterm with ⟨nb, hfall, hinTy⟩
      have hfallL : fallBlock? cfg label = some nb := by rwa [hlabel] at hfall
      have hfallIdx : cfg.blocks[idx + 1]? = some nb := by
        unfold fallBlock? at hfallL
        rw [hlook] at hfallL
        simpa using hfallL
      have hlookNext := lookupBlock_next huniq hlook hfallIdx
      simp [applyTerm, hfallL]
      refine ⟨idx + 1, nb, hlookNext, ?_, hl', hg'⟩
      rw [hinTy]
      exact hs' 
  | jz target =>
      unfold TermTyped at hterm
      rw [ht] at hterm
      simp only at hterm
      rcases hterm with ⟨tail, houtEq, ⟨tb, hfind, htin⟩, ⟨nb, hfall, hnin⟩⟩
      subst houtEq
      obtain ⟨v, rest, hstackEq, hvty, hrest⟩ := TypedVals.cons_inv hs'
      obtain ⟨bv, hvbool⟩ := valTy_bool_inv hvty
      subst hvbool
      have hfallL : fallBlock? cfg label = some nb := by rwa [hlabel] at hfall
      have hfallIdx : cfg.blocks[idx + 1]? = some nb := by
        unfold fallBlock? at hfallL
        rw [hlook] at hfallL
        simpa using hfallL
      have hlookNext := lookupBlock_next huniq hlook hfallIdx
      obtain ⟨i2, hlook2⟩ := findBlock?_spec hfind
      rw [hstackEq]
      cases bv <;> simp [applyTerm, hfallL]
      · refine ⟨i2, tb, hlook2, ?_, hl', hg'⟩
        rw [htin]; exact hrest
      · refine ⟨idx + 1, nb, hlookNext, ?_, hl', hg'⟩
        rw [hnin]; exact hrest
  | jnz target =>
      unfold TermTyped at hterm
      rw [ht] at hterm
      simp only at hterm
      rcases hterm with ⟨tail, houtEq, ⟨tb, hfind, htin⟩, ⟨nb, hfall, hnin⟩⟩
      subst houtEq
      obtain ⟨v, rest, hstackEq, hvty, hrest⟩ := TypedVals.cons_inv hs'
      obtain ⟨bv, hvbool⟩ := valTy_bool_inv hvty
      subst hvbool
      have hfallL : fallBlock? cfg label = some nb := by rwa [hlabel] at hfall
      have hfallIdx : cfg.blocks[idx + 1]? = some nb := by
        unfold fallBlock? at hfallL
        rw [hlook] at hfallL
        simpa using hfallL
      have hlookNext := lookupBlock_next huniq hlook hfallIdx
      obtain ⟨i2, hlook2⟩ := findBlock?_spec hfind
      rw [hstackEq]
      cases bv <;> simp [applyTerm, hfallL]
      · refine ⟨idx + 1, nb, hlookNext, ?_, hl', hg'⟩
        rw [hnin]; exact hrest
      · refine ⟨i2, tb, hlook2, ?_, hl', hg'⟩
        rw [htin]; exact hrest

theorem fold_bodyPass (cfg : Cfg) (hWT : cfg.WellTyped) :
    BodyPassSound cfg foldBody := by
  intro b hmem outTy htype
  have h := foldBody_sound (cfg := cfg) hWT.1 htype
  exact ⟨h.1, h.2⟩

theorem copyProp_bodyPass (cfg : Cfg) (hWT : cfg.WellTyped) :
    BodyPassSound cfg (copyPropBody cfg) := by
  intro b hmem outTy htype
  have h := copyPropBody_sound (cfg := cfg) hWT.1 htype
  exact ⟨h.1, h.2⟩

theorem deadPure_bodyPass (cfg : Cfg) (hWT : cfg.WellTyped) :
    BodyPassSound cfg deadPureBody := by
  intro b hmem outTy htype
  have h := deadPureBody_sound (cfg := cfg) hWT.1 b.body.length b.body b.inTy outTy (Nat.le_refl _) htype
  exact ⟨h.1, h.2⟩

theorem observeFuel_mapBodies {cfg : Cfg} {f : List Instr → List Instr}
    (hpass : BodyPassSound cfg f) (hWT : cfg.WellTyped) :
    ∀ (fuel : Nat) (label : Nat) (stack locals globals : List Val),
      ConfigTyped cfg label stack locals globals →
      observeFuel (mapBodiesCfg f cfg) fuel label stack locals globals =
        observeFuel cfg fuel label stack locals globals := by
  intro fuel
  induction fuel with
  | zero =>
      intro label stack locals globals hc
      rfl
  | succ n ih =>
      intro label stack locals globals hc
      have hstep := macroStep_mapBodies hpass hWT hc
      cases hres : macroStep cfg label stack locals globals with
      | done o =>
          simp [observeFuel, hstep, hres]
      | next l s lo g =>
          have hc' : ConfigTyped cfg l s lo g := by
            have ht := macroStep_typed hWT hc
            rw [hres] at ht
            exact ht
          simp only [observeFuel]
          rw [hstep, hres]
          exact ih l s lo g hc'

theorem observeFuel_foldCfg (cfg : Cfg) (hWT : cfg.WellTyped) :
    ∀ (fuel label : Nat) (stack locals globals : List Val),
      ConfigTyped cfg label stack locals globals →
      observeFuel (foldCfg cfg) fuel label stack locals globals =
        observeFuel cfg fuel label stack locals globals :=
  observeFuel_mapBodies (fold_bodyPass cfg hWT) hWT

theorem observeFuel_copyPropCfg (cfg : Cfg) (hWT : cfg.WellTyped) :
    ∀ (fuel label : Nat) (stack locals globals : List Val),
      ConfigTyped cfg label stack locals globals →
      observeFuel (copyPropCfg cfg) fuel label stack locals globals =
        observeFuel cfg fuel label stack locals globals :=
  observeFuel_mapBodies (copyProp_bodyPass cfg hWT) hWT

theorem observeFuel_deadPureCfg (cfg : Cfg) (hWT : cfg.WellTyped) :
    ∀ (fuel label : Nat) (stack locals globals : List Val),
      ConfigTyped cfg label stack locals globals →
      observeFuel (deadPureCfg cfg) fuel label stack locals globals =
        observeFuel cfg fuel label stack locals globals :=
  observeFuel_mapBodies (deadPure_bodyPass cfg hWT) hWT

inductive MacroRel (idx : Nat) : MacroResult → MacroResult → Prop where
  | done {o : Outcome} : MacroRel idx (.done o) (.done o)
  | next {label : Nat} {stack l1 l2 globals : List Val} :
      LocalsAgree idx l1 l2 →
      MacroRel idx (.next label stack l1 globals) (.next label stack l2 globals)

theorem applyTerm_agree (idx : Nat) (cfg : Cfg) (label : Nat) (term : Term)
    (stack l1 l2 globals : List Val) (h : LocalsAgree idx l1 l2) :
    MacroRel idx (applyTerm cfg label term stack l1 globals)
      (applyTerm cfg label term stack l2 globals) := by
  cases term with
  | ret =>
      unfold applyTerm
      cases stack with
      | nil => exact MacroRel.done
      | cons v rest =>
          cases rest with
          | nil => exact MacroRel.done
          | cons _ _ => exact MacroRel.done
  | jmp target => exact MacroRel.next h
  | fall =>
      unfold applyTerm
      cases fallBlock? cfg label with
      | none => exact MacroRel.done
      | some nb => exact MacroRel.next h
  | jz target =>
      unfold applyTerm
      cases stack with
      | nil => exact MacroRel.done
      | cons v rest =>
          cases v with
          | bool b =>
              cases b
              · exact MacroRel.next h
              · cases fallBlock? cfg label with
                | none => exact MacroRel.done
                | some nb => exact MacroRel.next h
          | _ => exact MacroRel.done
  | jnz target =>
      unfold applyTerm
      cases stack with
      | nil => exact MacroRel.done
      | cons v rest =>
          cases v with
          | bool b =>
              cases b
              · cases fallBlock? cfg label with
                | none => exact MacroRel.done
                | some nb => exact MacroRel.next h
              · exact MacroRel.next h
          | _ => exact MacroRel.done

theorem cfgLoads_false {idx : Nat} {cfg : Cfg}
    (h : cfgLoads idx cfg = false) :
    ∀ b ∈ cfg.blocks, bodyLoads idx b.body = false := by
  unfold cfgLoads at h
  have H : ∀ (blocks : List Block),
      blocks.any (fun b => bodyLoads idx b.body) = false →
      ∀ b ∈ blocks, bodyLoads idx b.body = false := by
    intro blocks
    induction blocks with
    | nil => intro _ b hb; simp at hb
    | cons x xs ih =>
        intro hbAny
        rw [List.any_cons] at hbAny
        have hxFalse : bodyLoads idx x.body = false := by
          cases hb : bodyLoads idx x.body <;> simp_all
        have hxsFalse : xs.any (fun b : Block => bodyLoads idx b.body) = false := by
          cases hb : xs.any (fun b : Block => bodyLoads idx b.body) <;> simp_all
        intro b hb
        rcases List.mem_cons.mp hb with rfl | hb'
        · exact hxFalse
        · exact ih hxsFalse b hb'
  exact H cfg.blocks h

theorem macroStep_elimUnusedStore {cfg : Cfg} {idx : Nat}
    (hWT : cfg.WellTyped) (hloads : cfgLoads idx cfg = false)
    {label : Nat} {stack l1 l2 globals : List Val}
    (hc : ConfigTyped cfg label stack l1 globals)
    (hagree : LocalsAgree idx l1 l2) :
    MacroRel idx (macroStep cfg label stack l1 globals)
      (macroStep (elimUnusedStoreCfg idx cfg) label stack l2 globals) := by
  rcases hc with ⟨idxB, b, hlook, hs, hl1, hg⟩
  obtain ⟨hget, hlabel⟩ := lookupBlock_spec hlook
  have hmem : b ∈ cfg.blocks := List.getElem?_mem hget
  have hloadB := cfgLoads_false hloads b hmem
  obtain ⟨outTy, hbody, hterm⟩ := hWT.2.2.1 b hmem
  obtain ⟨stack', l1', l2', globals', hrun1, hrun2, ha'⟩ :=
    storesToPop_runBody hWT.1 idx b.body.length b.body b.inTy outTy
      (Nat.le_refl _) hloadB hbody stack l1 l2 globals hs hl1 hg hagree
  have hlookF : lookupBlock (elimUnusedStoreCfg idx cfg).blocks label =
      some (idxB, { b with body := elimUnusedStoreBody idx b.body }) := by
    unfold elimUnusedStoreCfg mapBodiesCfg
    rw [lookupBlock_mapBodies]
    simp [hlook]
  have hstep1 : macroStep cfg label stack l1 globals =
      applyTerm cfg label b.term stack' l1' globals' := by
    unfold macroStep
    rw [hlook]
    simp only [hrun1]
  have hrun2' : runBody (elimUnusedStoreCfg idx cfg)
      (elimUnusedStoreBody idx b.body) (stack, l2, globals) =
      some (stack', l2', globals') := by
    unfold elimUnusedStoreCfg
    rw [runBody_mapBodies]
    simpa [elimUnusedStoreBody] using hrun2
  have hstep2 : macroStep (elimUnusedStoreCfg idx cfg) label stack l2 globals =
      applyTerm cfg label b.term stack' l2' globals' := by
    unfold macroStep
    rw [hlookF]
    simp only [hrun2']
    change applyTerm (mapBodiesCfg (elimUnusedStoreBody idx) cfg) label b.term
      stack' l2' globals' = applyTerm cfg label b.term stack' l2' globals'
    exact applyTerm_mapBodies (elimUnusedStoreBody idx) cfg label b.term
      stack' l2' globals'
  rw [hstep1, hstep2]
  exact applyTerm_agree idx cfg label b.term stack' l1' l2' globals' ha'

theorem observeFuel_elimUnusedStore {cfg : Cfg} {idx : Nat}
    (hWT : cfg.WellTyped) (hloads : cfgLoads idx cfg = false) :
    ∀ (fuel : Nat) (label : Nat) (stack l1 l2 globals : List Val),
      ConfigTyped cfg label stack l1 globals →
      LocalsAgree idx l1 l2 →
      observeFuel (elimUnusedStoreCfg idx cfg) fuel label stack l2 globals =
        observeFuel cfg fuel label stack l1 globals := by
  intro fuel
  induction fuel with
  | zero =>
      intro label stack l1 l2 globals hc hagree
      rfl
  | succ n ih =>
      intro label stack l1 l2 globals hc hagree
      have hrel := macroStep_elimUnusedStore hWT hloads hc hagree
      generalize hsrc : macroStep cfg label stack l1 globals = r1 at hrel
      generalize htgt : macroStep (elimUnusedStoreCfg idx cfg) label stack l2 globals = r2 at hrel
      cases hrel with
      | done =>
          simp [observeFuel, hsrc, htgt]
      | @next l s l1' l2' g hagree' =>
          have hc' : ConfigTyped cfg l s l1' g := by
            have ht := macroStep_typed hWT hc
            rwa [hsrc] at ht
          simp only [observeFuel]
          rw [hsrc, htgt]
          exact ih l s l1' l2' g hc' hagree'

def mapBlocksCfg (f : Block → Block) (cfg : Cfg) : Cfg :=
  { cfg with blocks := cfg.blocks.map f }

theorem lookupBlock_mapBlock (f : Block → Block)
    (hf : ∀ b, (f b).label = b.label) :
    ∀ (blocks : List Block) (id : Nat),
      lookupBlock (blocks.map f) id =
        (match lookupBlock blocks id with
         | some (i, b) => some (i, f b)
         | none => none)
  | [], _ => rfl
  | b :: bs, id => by
      by_cases h : b.label = id
      · have hfid : (f b).label = id := by rw [hf b]; exact h
        simp [lookupBlock, h, hfid]
      · have hfid : ¬ ((f b).label = id) := by rw [hf b]; exact h
        simp only [List.map_cons, lookupBlock, h, hfid, if_false]
        rw [lookupBlock_mapBlock f hf bs id]
        cases lookupBlock bs id <;> rfl

theorem fallBlock?_mapBlock (f : Block → Block)
    (hf : ∀ b, (f b).label = b.label) (cfg : Cfg) (id : Nat) :
    fallBlock? (mapBlocksCfg f cfg) id = (fallBlock? cfg id).map f := by
  unfold fallBlock? mapBlocksCfg
  rw [lookupBlock_mapBlock f hf]
  cases lookupBlock cfg.blocks id with
  | none => rfl
  | some p =>
      rcases p with ⟨i, b⟩
      dsimp only
      have hget := List.getElem?_map (f := f) (l := cfg.blocks) (n := i + 1)
      exact hget

theorem applyTerm_mapBlock (f : Block → Block)
    (hf : ∀ b, (f b).label = b.label) (cfg : Cfg)
    (label : Nat) (term : Term) (stack locals globals : List Val) :
    applyTerm (mapBlocksCfg f cfg) label term stack locals globals =
      applyTerm cfg label term stack locals globals := by
  have hfall := fallBlock?_mapBlock f hf cfg label
  cases term with
  | ret => rfl
  | jmp t =>
      simp only [applyTerm]
  | fall =>
      simp only [applyTerm]
      rw [hfall]
      cases fallBlock? cfg label with
      | none => rfl
      | some nb => simp [hf nb]
  | jz t =>
      simp only [applyTerm]
      rw [hfall]
      cases stack with
      | nil => rfl
      | cons v rest =>
          cases v with
          | bool b =>
              cases b
              · rfl
              · simp only [if_true]
                cases fallBlock? cfg label with
                | none => rfl
                | some nb => simp [hf nb]
          | _ => rfl
  | jnz t =>
      simp only [applyTerm]
      rw [hfall]
      cases stack with
      | nil => rfl
      | cons v rest =>
          cases v with
          | bool b =>
              cases b
              · simp only [Bool.false_eq_true, if_false]
                cases fallBlock? cfg label with
                | none => rfl
                | some nb => simp [hf nb]
              · rfl
          | _ => rfl

theorem init?_last?_append : ∀ (l : List Instr) (pre : List Instr) (x : Instr),
    init? l = some pre → last? l = some x → l = pre ++ [x]
  | [], _, _, hi, _ => by simp [init?] at hi
  | [a], pre, x, hi, hl => by
      simp only [init?, Option.some.injEq] at hi
      subst hi
      simp only [last?, Option.some.injEq] at hl
      subst hl
      rfl
  | a :: b :: rest, pre, x, hi, hl => by
      simp only [init?, last?] at hi hl
      cases hp : init? (b :: rest) with
      | none => simp [hp] at hi
      | some ys =>
          simp only [hp, Option.some.injEq] at hi
          subst hi
          have htail := init?_last?_append (b :: rest) ys x hp hl
          simp [htail]

theorem typeBody_unary_not_bool {cfg : Cfg} {s outTy : List Ty}
    (h : typeBody cfg s [.unary .not .bool] = some outTy) :
    ∃ tail, s = .bool :: tail ∧ outTy = s := by
  rw [typeBody_cons] at h
  cases hi : instrTy cfg (.unary .not .bool) s with
  | none => simp [hi] at h
  | some s1 =>
      simp only [hi, typeBody, Option.some.injEq] at h
      subst h
      cases s with
      | nil => simp [instrTy] at hi
      | cons t tail =>
          simp only [instrTy] at hi
          by_cases ht : t = .bool
          · subst ht
            simp only [if_true, unaryResult, Option.some.injEq] at hi
            exact ⟨tail, rfl, hi.symm⟩
          · simp [ht] at hi

theorem typeBody_pushBool {cfg : Cfg} {s outTy : List Ty} {c : Bool}
    (h : typeBody cfg s [.pushBool c] = some outTy) :
    outTy = .bool :: s := by
  rw [typeBody_cons] at h
  simp only [instrTy, typeBody, Option.some.injEq] at h
  exact h.symm

theorem branchCleanupBlock_label (b : Block) :
    (branchCleanupBlock b).label = b.label := by
  unfold branchCleanupBlock
  repeat (split)
  all_goals (first | rfl | (cases b.term <;> rfl))

theorem branchCleanupBlock_inTy (b : Block) :
    (branchCleanupBlock b).inTy = b.inTy := by
  unfold branchCleanupBlock
  repeat (split)
  all_goals (first | rfl | (cases b.term <;> rfl))

theorem runInstr_mapBlocksCfg (f : Block → Block) (cfg : Cfg)
    (ins : Instr) (st : BodyState) :
    runInstr (mapBlocksCfg f cfg) ins st = runInstr cfg ins st := rfl

theorem runBody_mapBlocksCfg (f : Block → Block) (cfg : Cfg)
    (body : List Instr) (st : BodyState) :
    runBody (mapBlocksCfg f cfg) body st = runBody cfg body st := by
  induction body generalizing st with
  | nil => rfl
  | cons ins rest ih =>
      simp only [runBody]
      rw [runInstr_mapBlocksCfg]
      cases runInstr cfg ins st with
      | none => rfl
      | some st' => exact ih st'

def evalBlock (cfg : Cfg) (label : Nat) (b : Block)
    (stack locals globals : List Val) : MacroResult :=
  match runBody cfg b.body (stack, locals, globals) with
  | none => .done .fault
  | some (stack', locals', globals') =>
      applyTerm cfg label b.term stack' locals' globals'

theorem macroStep_eq_evalBlock (cfg : Cfg) (label : Nat)
    (stack locals globals : List Val) :
    macroStep cfg label stack locals globals =
      match lookupBlock cfg.blocks label with
      | none => .done .fault
      | some (_, b) => evalBlock cfg label b stack locals globals := rfl

theorem evalBlock_mapBlocks (f : Block → Block)
    (hf : ∀ b, (f b).label = b.label) (cfg : Cfg) (label : Nat)
    (b : Block) (stack locals globals : List Val) :
    evalBlock (mapBlocksCfg f cfg) label (f b) stack locals globals =
      match runBody cfg (f b).body (stack, locals, globals) with
      | none => .done .fault
      | some (stack', locals', globals') =>
          applyTerm cfg label (f b).term stack' locals' globals' := by
  unfold evalBlock
  rw [runBody_mapBlocksCfg]
  have hap := applyTerm_mapBlock f hf cfg label (f b).term
  -- applyTerm equality holds for arbitrary stack' locals' globals'; use cases
  cases runBody cfg (f b).body (stack, locals, globals) with
  | none => rfl
  | some st =>
      rcases st with ⟨s', l', g'⟩
      simp only [hap]

theorem exists_init_of_last : ∀ (l : List Instr) (x : Instr),
    last? l = some x → ∃ pre, init? l = some pre ∧ l = pre ++ [x]
  | [], _, h => by simp [last?] at h
  | [a], x, h => by
      simp only [last?, Option.some.injEq] at h
      subst h
      exact ⟨[], rfl, rfl⟩
  | a :: b :: rest, x, h => by
      simp only [last?] at h
      obtain ⟨pre, hinit, heq⟩ := exists_init_of_last (b :: rest) x h
      exact ⟨a :: pre, by simp [init?, hinit], by simp [heq]⟩

theorem branchCleanupBlock_not_jz {b : Block} {pre : List Instr} {t : Nat}
    (hpre : init? b.body = some pre)
    (hlast : last? b.body = some (.unary .not .bool))
    (hterm : b.term = .jz t) :
    branchCleanupBlock b = { b with body := pre, term := .jnz t } := by
  unfold branchCleanupBlock
  simp [hpre, hlast, hterm]

theorem branchCleanupBlock_not_jnz {b : Block} {pre : List Instr} {t : Nat}
    (hpre : init? b.body = some pre)
    (hlast : last? b.body = some (.unary .not .bool))
    (hterm : b.term = .jnz t) :
    branchCleanupBlock b = { b with body := pre, term := .jz t } := by
  unfold branchCleanupBlock
  simp [hpre, hlast, hterm]

theorem branchCleanupBlock_push_jz {b : Block} {pre : List Instr} {c : Bool} {t : Nat}
    (hpre : init? b.body = some pre)
    (hlast : last? b.body = some (.pushBool c))
    (hterm : b.term = .jz t) :
    branchCleanupBlock b =
      { b with body := pre, term := if c then .fall else .jmp t } := by
  unfold branchCleanupBlock
  simp [hpre, hlast, hterm]

theorem branchCleanupBlock_push_jnz {b : Block} {pre : List Instr} {c : Bool} {t : Nat}
    (hpre : init? b.body = some pre)
    (hlast : last? b.body = some (.pushBool c))
    (hterm : b.term = .jnz t) :
    branchCleanupBlock b =
      { b with body := pre, term := if c then .jmp t else .fall } := by
  unfold branchCleanupBlock
  simp [hpre, hlast, hterm]

theorem branchCleanupBlock_self_unary {b : Block} {pre : List Instr}
    (hpre : init? b.body = some pre)
    (hlast : last? b.body = some (.unary .not .bool))
    (hterm : b.term = .ret ∨ ∃ t, b.term = .fall ∨ b.term = .jmp t) :
    branchCleanupBlock b = b := by
  unfold branchCleanupBlock
  simp only [hpre, hlast]
  rcases hterm with h | ⟨t, h | h⟩ <;> simp [h]

theorem branchCleanupBlock_self_push {b : Block} {pre : List Instr} {c : Bool}
    (hpre : init? b.body = some pre)
    (hlast : last? b.body = some (.pushBool c))
    (hterm : b.term = .ret ∨ ∃ t, b.term = .fall ∨ b.term = .jmp t) :
    branchCleanupBlock b = b := by
  unfold branchCleanupBlock
  simp only [hpre, hlast]
  rcases hterm with h | ⟨t, h | h⟩ <;> simp [h]

theorem branchCleanupBlock_self {b : Block}
    (hnot : last? b.body ≠ some (.unary .not .bool))
    (hpush : ∀ c : Bool, last? b.body ≠ some (.pushBool c)) :
    branchCleanupBlock b = b := by
  unfold branchCleanupBlock
  cases hpre : init? b.body with
  | none => rfl
  | some pre =>
      cases hlast : last? b.body with
      | none => rfl
      | some ins =>
          cases ins with
          | unary op ty =>
              cases op <;> cases ty <;>
                first
                | rfl
                | exact absurd hlast hnot
          | pushBool c => exact absurd hlast (hpush c)
          | _ => rfl

theorem evalBlock_branchCleanup {cfg : Cfg} {b : Block}
    {stack locals globals : List Val}
    (hWT : cfg.WellTyped) (hbT : BlockWellTyped cfg b)
    (hs : TypedVals stack b.inTy)
    (hl : TypedVals locals cfg.localTys)
    (hg : TypedVals globals cfg.globalTys) :
    evalBlock (branchCleanupCfg cfg) b.label (branchCleanupBlock b)
        stack locals globals =
      evalBlock cfg b.label b stack locals globals := by
  have hO := hWT.1
  obtain ⟨outTy, hbody, hterm⟩ := hbT
  change evalBlock (mapBlocksCfg branchCleanupBlock cfg) b.label
      (branchCleanupBlock b) stack locals globals =
    evalBlock cfg b.label b stack locals globals
  rw [evalBlock_mapBlocks branchCleanupBlock branchCleanupBlock_label cfg b.label b
    stack locals globals]
  unfold evalBlock
  by_cases hnot : last? b.body = some (.unary .not .bool)
  · obtain ⟨pre, hpre, hbodyEq⟩ := exists_init_of_last b.body (.unary .not .bool) hnot
    obtain ⟨midP, hpreTy, hlastTy⟩ :=
      typeBody_append_some_left (a := pre) (b := [.unary .not .bool])
        (by rw [← hbodyEq]; exact hbody)
    obtain ⟨tail, hmidForm, houtForm⟩ := typeBody_unary_not_bool hlastTy
    have hpreOut : typeBody cfg b.inTy pre = some outTy := by
      rw [houtForm]; exact hpreTy
    obtain ⟨stackM, lM, gM, hrunPre, hsM, hlM, hgM⟩ :=
      runBody_typed hpreOut hO hs hl hg
    rw [houtForm, hmidForm] at hsM
    obtain ⟨v, rest, hstackM, hvty, hrest⟩ := TypedVals.cons_inv hsM
    obtain ⟨bv, hvbool⟩ := valTy_bool_inv hvty
    subst hvbool
    cases ht : b.term with
    | jz t =>
        rw [branchCleanupBlock_not_jz hpre hnot ht]
        simp only
        rw [hbodyEq, runBody_append, hrunPre]
        simp only
        simp only [runBody, runInstr, stepInstr, hstackM, hvty]
        cases bv <;> simp [applyTerm, evalUnary]
    | jnz t =>
        rw [branchCleanupBlock_not_jnz hpre hnot ht]
        simp only
        rw [hbodyEq, runBody_append, hrunPre]
        simp only
        simp only [runBody, runInstr, stepInstr, hstackM, hvty]
        cases bv <;> simp [applyTerm, evalUnary]
    | ret =>
        have hbc := branchCleanupBlock_self_unary hpre hnot (Or.inl ht)
        rw [hbc, ht]
    | fall =>
        have hbc := branchCleanupBlock_self_unary hpre hnot (Or.inr ⟨0, Or.inl ht⟩)
        rw [hbc, ht]
    | jmp t =>
        have hbc := branchCleanupBlock_self_unary hpre hnot (Or.inr ⟨t, Or.inr ht⟩)
        rw [hbc, ht]
  · by_cases hpush : ∃ c : Bool, last? b.body = some (.pushBool c)
    · rcases hpush with ⟨c, hlastPush⟩
      obtain ⟨pre, hpre, hbodyEq⟩ := exists_init_of_last b.body (.pushBool c) hlastPush
      obtain ⟨midP, hpreTy, hlastTy⟩ :=
        typeBody_append_some_left (a := pre) (b := [.pushBool c])
          (by rw [← hbodyEq]; exact hbody)
      have hpushType := typeBody_pushBool hlastTy
      obtain ⟨stackM, lM, gM, hrunPre, hsM, hlM, hgM⟩ :=
        runBody_typed hpreTy hO hs hl hg
      cases ht : b.term with
      | jz t =>
          rw [branchCleanupBlock_push_jz hpre hlastPush ht]
          simp only
          rw [hbodyEq, runBody_append, hrunPre]
          simp only
          simp only [runBody, runInstr, stepInstr]
          cases c <;> simp [applyTerm]
      | jnz t =>
          rw [branchCleanupBlock_push_jnz hpre hlastPush ht]
          simp only
          rw [hbodyEq, runBody_append, hrunPre]
          simp only
          simp only [runBody, runInstr, stepInstr]
          cases c <;> simp [applyTerm]
      | ret =>
          have hbc := branchCleanupBlock_self_push hpre hlastPush (Or.inl ht)
          rw [hbc, ht]
      | fall =>
          have hbc := branchCleanupBlock_self_push hpre hlastPush (Or.inr ⟨0, Or.inl ht⟩)
          rw [hbc, ht]
      | jmp t =>
          have hbc := branchCleanupBlock_self_push hpre hlastPush (Or.inr ⟨t, Or.inr ht⟩)
          rw [hbc, ht]
    · have hlastNotPush : ∀ c : Bool, last? b.body ≠ some (.pushBool c) :=
        fun c hc => hpush ⟨c, hc⟩
      have hbc := branchCleanupBlock_self hnot hlastNotPush
      rw [hbc]

theorem configTyped_mapBlocks_iff {cfg : Cfg} (f : Block → Block)
    (hlabel : ∀ b, (f b).label = b.label)
    (hinTy : ∀ b, (f b).inTy = b.inTy)
    (label : Nat) (stack locals globals : List Val) :
    ConfigTyped (mapBlocksCfg f cfg) label stack locals globals ↔
      ConfigTyped cfg label stack locals globals := by
  constructor
  · intro hc
    rcases hc with ⟨idx, b', hlook, hs, hl, hg⟩
    unfold mapBlocksCfg at hlook
    rw [lookupBlock_mapBlock f hlabel] at hlook
    cases hlb : lookupBlock cfg.blocks label with
    | none => simp [hlb] at hlook
    | some p =>
        rcases p with ⟨i, b⟩
        simp only [hlb, Option.some.injEq, Prod.mk.injEq] at hlook
        rcases hlook with ⟨rfl, rfl⟩
        refine ⟨i, b, hlb, ?_, hl, hg⟩
        rwa [hinTy b] at hs
  · intro hc
    rcases hc with ⟨idx, b, hlook, hs, hl, hg⟩
    refine ⟨idx, f b, ?_, ?_, hl, hg⟩
    · unfold mapBlocksCfg
      rw [lookupBlock_mapBlock f hlabel]
      simp [hlook]
    · rwa [hinTy b]

theorem macroStep_branchCleanup (cfg : Cfg) (hWT : cfg.WellTyped)
    {label : Nat} {stack locals globals : List Val}
    (hc : ConfigTyped cfg label stack locals globals) :
    macroStep (branchCleanupCfg cfg) label stack locals globals =
      macroStep cfg label stack locals globals := by
  rcases hc with ⟨idx, b, hlook, hs, hl, hg⟩
  obtain ⟨hget, hlabel⟩ := lookupBlock_spec hlook
  have hmem : b ∈ cfg.blocks := List.getElem?_mem hget
  have hbT : BlockWellTyped cfg b := hWT.2.2.1 b hmem
  have hlookF : lookupBlock (branchCleanupCfg cfg).blocks label =
      some (idx, branchCleanupBlock b) := by
    change lookupBlock (cfg.blocks.map branchCleanupBlock) label =
      some (idx, branchCleanupBlock b)
    rw [lookupBlock_mapBlock branchCleanupBlock branchCleanupBlock_label]
    simp [hlook]
  rw [macroStep_eq_evalBlock, macroStep_eq_evalBlock]
  rw [hlookF, hlook]
  simp only
  rw [← hlabel]
  exact evalBlock_branchCleanup hWT hbT hs hl hg

theorem observeFuel_branchCleanup (cfg : Cfg) (hWT : cfg.WellTyped) :
    ∀ (fuel : Nat) (label : Nat) (stack locals globals : List Val),
      ConfigTyped cfg label stack locals globals →
      observeFuel (branchCleanupCfg cfg) fuel label stack locals globals =
        observeFuel cfg fuel label stack locals globals := by
  intro fuel
  induction fuel with
  | zero => intro label stack locals globals hc; rfl
  | succ n ih =>
      intro label stack locals globals hc
      have hstep := macroStep_branchCleanup cfg hWT hc
      cases hres : macroStep cfg label stack locals globals with
      | done o => simp [observeFuel, hstep, hres]
      | next l s lo g =>
          have hc' : ConfigTyped cfg l s lo g := by
            have ht := macroStep_typed hWT hc
            rw [hres] at ht
            exact ht
          simp only [observeFuel]
          rw [hstep, hres]
          exact ih l s lo g hc'

theorem flowBlock_label (cfg : Cfg) (b : Block) :
    (flowBlock cfg b).label = b.label := by
  unfold flowBlock
  cases b.term with
  | jmp t =>
      by_cases h : (fallBlock? cfg b.label).map Block.label = some t <;> simp [h]
  | jz t =>
      by_cases h : (fallBlock? cfg b.label).map Block.label = some t <;> simp [h]
  | jnz t =>
      by_cases h : (fallBlock? cfg b.label).map Block.label = some t <;> simp [h]
  | _ => simp

theorem flowBlock_inTy (cfg : Cfg) (b : Block) :
    (flowBlock cfg b).inTy = b.inTy := by
  unfold flowBlock
  cases b.term with
  | jmp t =>
      by_cases h : (fallBlock? cfg b.label).map Block.label = some t <;> simp [h]
  | jz t =>
      by_cases h : (fallBlock? cfg b.label).map Block.label = some t <;> simp [h]
  | jnz t =>
      by_cases h : (fallBlock? cfg b.label).map Block.label = some t <;> simp [h]
  | _ => simp

theorem flowBlock_jmp_eq {cfg : Cfg} {b : Block} {t : Nat}
    (hterm : b.term = .jmp t)
    (hnext : (fallBlock? cfg b.label).map Block.label = some t) :
    flowBlock cfg b = { b with term := .fall } := by
  unfold flowBlock
  simp [hterm, hnext]

theorem flowBlock_jz_eq {cfg : Cfg} {b : Block} {t : Nat}
    (hterm : b.term = .jz t)
    (hnext : (fallBlock? cfg b.label).map Block.label = some t) :
    flowBlock cfg b = { b with body := b.body ++ [.pop], term := .fall } := by
  unfold flowBlock
  simp [hterm, hnext]

theorem flowBlock_jnz_eq {cfg : Cfg} {b : Block} {t : Nat}
    (hterm : b.term = .jnz t)
    (hnext : (fallBlock? cfg b.label).map Block.label = some t) :
    flowBlock cfg b = { b with body := b.body ++ [.pop], term := .fall } := by
  unfold flowBlock
  simp [hterm, hnext]

theorem evalBlock_flowCleanup {cfg : Cfg} {b : Block}
    {stack locals globals : List Val}
    (hWT : cfg.WellTyped) (hbT : BlockWellTyped cfg b)
    (hs : TypedVals stack b.inTy)
    (hl : TypedVals locals cfg.localTys)
    (hg : TypedVals globals cfg.globalTys) :
    evalBlock (flowCleanupCfg cfg) b.label (flowBlock cfg b)
        stack locals globals =
      evalBlock cfg b.label b stack locals globals := by
  have hO := hWT.1
  obtain ⟨outTy, hbody, hterm⟩ := hbT
  change evalBlock (mapBlocksCfg (flowBlock cfg) cfg) b.label
      (flowBlock cfg b) stack locals globals =
    evalBlock cfg b.label b stack locals globals
  rw [evalBlock_mapBlocks (flowBlock cfg) (flowBlock_label cfg) cfg b.label b
    stack locals globals]
  unfold evalBlock
  cases ht : b.term with
  | ret =>
      have hfb : flowBlock cfg b = b := by unfold flowBlock; simp [ht]
      rw [hfb, ht]
  | fall =>
      have hfb : flowBlock cfg b = b := by unfold flowBlock; simp [ht]
      rw [hfb, ht]
  | jmp t =>
      by_cases hnext : (fallBlock? cfg b.label).map Block.label = some t
      · rw [flowBlock_jmp_eq ht hnext]
        simp only
        cases hrb : runBody cfg b.body (stack, locals, globals) with
        | none => rfl
        | some st =>
            rcases st with ⟨s', l', g'⟩
            simp only
            have hfall : ∃ nb, fallBlock? cfg b.label = some nb ∧ nb.label = t := by
              cases hf : fallBlock? cfg b.label with
              | none => simp [hf] at hnext
              | some nb =>
                  have hn : nb.label = t := by simpa [hf] using hnext
                  exact ⟨nb, rfl, hn⟩
            rcases hfall with ⟨nb, hf, hlabel⟩
            simp [applyTerm, hf, hlabel]
      · have hfb : flowBlock cfg b = b := by
          unfold flowBlock; simp [ht, hnext]
        simp [hfb, ht]
  | jz t =>
      by_cases hnext : (fallBlock? cfg b.label).map Block.label = some t
      · have htermTy := hterm
        unfold TermTyped at htermTy
        rw [ht] at htermTy
        simp only at htermTy
        rcases htermTy with ⟨tail, houtEq, _, _⟩
        rw [houtEq] at hbody
        obtain ⟨sM, lM, gM, hrunBody, hsM, hlM, hgM⟩ :=
          runBody_typed hbody hO hs hl hg
        obtain ⟨v, rest, hstack, hvty, hrest⟩ := TypedVals.cons_inv hsM
        rw [flowBlock_jz_eq ht hnext]
        simp only
        rw [runBody_append]
        simp only [hrunBody, runBody, runInstr, stepInstr, hstack, hvty]
        have hfall : ∃ nb, fallBlock? cfg b.label = some nb ∧ nb.label = t := by
          cases hf : fallBlock? cfg b.label with
          | none => simp [hf] at hnext
          | some nb =>
              have hn : nb.label = t := by simpa [hf] using hnext
              exact ⟨nb, rfl, hn⟩
        rcases hfall with ⟨nb, hf, hlabel⟩
        obtain ⟨bv, hvbool⟩ := valTy_bool_inv hvty
        subst hvbool
        cases bv <;> simp [applyTerm, hf, hlabel]
      · have hfb : flowBlock cfg b = b := by
          unfold flowBlock; simp [ht, hnext]
        simp [hfb, ht]
  | jnz t =>
      by_cases hnext : (fallBlock? cfg b.label).map Block.label = some t
      · have htermTy := hterm
        unfold TermTyped at htermTy
        rw [ht] at htermTy
        simp only at htermTy
        rcases htermTy with ⟨tail, houtEq, _, _⟩
        rw [houtEq] at hbody
        obtain ⟨sM, lM, gM, hrunBody, hsM, hlM, hgM⟩ :=
          runBody_typed hbody hO hs hl hg
        obtain ⟨v, rest, hstack, hvty, hrest⟩ := TypedVals.cons_inv hsM
        rw [flowBlock_jnz_eq ht hnext]
        simp only
        rw [runBody_append]
        simp only [hrunBody, runBody, runInstr, stepInstr, hstack, hvty]
        have hfall : ∃ nb, fallBlock? cfg b.label = some nb ∧ nb.label = t := by
          cases hf : fallBlock? cfg b.label with
          | none => simp [hf] at hnext
          | some nb =>
              have hn : nb.label = t := by simpa [hf] using hnext
              exact ⟨nb, rfl, hn⟩
        rcases hfall with ⟨nb, hf, hlabel⟩
        obtain ⟨bv, hvbool⟩ := valTy_bool_inv hvty
        subst hvbool
        cases bv <;> simp [applyTerm, hf, hlabel]
      · have hfb : flowBlock cfg b = b := by
          unfold flowBlock; simp [ht, hnext]
        simp [hfb, ht]

theorem macroStep_flowCleanup (cfg : Cfg) (hWT : cfg.WellTyped)
    {label : Nat} {stack locals globals : List Val}
    (hc : ConfigTyped cfg label stack locals globals) :
    macroStep (flowCleanupCfg cfg) label stack locals globals =
      macroStep cfg label stack locals globals := by
  rcases hc with ⟨idx, b, hlook, hs, hl, hg⟩
  obtain ⟨hget, hlabel⟩ := lookupBlock_spec hlook
  have hmem : b ∈ cfg.blocks := List.getElem?_mem hget
  have hbT : BlockWellTyped cfg b := hWT.2.2.1 b hmem
  have hlookF : lookupBlock (flowCleanupCfg cfg).blocks label =
      some (idx, flowBlock cfg b) := by
    change lookupBlock (cfg.blocks.map (flowBlock cfg)) label =
      some (idx, flowBlock cfg b)
    rw [lookupBlock_mapBlock (flowBlock cfg) (flowBlock_label cfg)]
    simp [hlook]
  rw [macroStep_eq_evalBlock, macroStep_eq_evalBlock]
  rw [hlookF, hlook]
  simp only
  rw [← hlabel]
  exact evalBlock_flowCleanup hWT hbT hs hl hg

theorem observeFuel_flowCleanup (cfg : Cfg) (hWT : cfg.WellTyped) :
    ∀ (fuel : Nat) (label : Nat) (stack locals globals : List Val),
      ConfigTyped cfg label stack locals globals →
      observeFuel (flowCleanupCfg cfg) fuel label stack locals globals =
        observeFuel cfg fuel label stack locals globals := by
  intro fuel
  induction fuel with
  | zero => intro label stack locals globals hc; rfl
  | succ n ih =>
      intro label stack locals globals hc
      have hstep := macroStep_flowCleanup cfg hWT hc
      cases hres : macroStep cfg label stack locals globals with
      | done o => simp [observeFuel, hstep, hres]
      | next l s lo g =>
          have hc' : ConfigTyped cfg l s lo g := by
            have ht := macroStep_typed hWT hc
            rw [hres] at ht
            exact ht
          simp only [observeFuel]
          rw [hstep, hres]
          exact ih l s lo g hc'

theorem deadBlockTransform_label (d : Nat) (b : Block) :
    (deadBlockTransform d b).label = b.label := by
  unfold deadBlockTransform
  split <;> rfl

theorem deadBlockTransform_inTy (d : Nat) (b : Block) :
    (deadBlockTransform d b).inTy = b.inTy := by
  unfold deadBlockTransform
  split <;> rfl

theorem findBlock?_mapBlock (f : Block → Block)
    (hf : ∀ b, (f b).label = b.label) (cfg : Cfg) (id : Nat) :
    findBlock? (mapBlocksCfg f cfg) id = (findBlock? cfg id).map f := by
  unfold findBlock? mapBlocksCfg
  rw [lookupBlock_mapBlock f hf]
  cases lookupBlock cfg.blocks id <;> rfl

theorem findBlock?_deleteBlock_ne {cfg : Cfg} {d l : Nat} (hl : l ≠ d) :
    findBlock? (deleteBlock cfg d) l = findBlock? cfg l := by
  change findBlock? (mapBlocksCfg (deadBlockTransform d) cfg) l = _
  rw [findBlock?_mapBlock (deadBlockTransform d) (deadBlockTransform_label d)]
  cases hfind : findBlock? cfg l with
  | none => rfl
  | some b =>
      obtain ⟨i, hlook⟩ := findBlock?_spec hfind
      obtain ⟨_, hlabel⟩ := lookupBlock_spec hlook
      have hfb : deadBlockTransform d b = b := by
        unfold deadBlockTransform
        simp [hlabel, hl]
      simp [hfb]

theorem fallBlock?_deleteBlock (cfg : Cfg) (d l : Nat) :
    fallBlock? (deleteBlock cfg d) l =
      (fallBlock? cfg l).map (deadBlockTransform d) := by
  change fallBlock? (mapBlocksCfg (deadBlockTransform d) cfg) l = _
  exact fallBlock?_mapBlock (deadBlockTransform d) (deadBlockTransform_label d) cfg l

theorem edge_deleteBlock_iff {cfg : Cfg} {d l l' : Nat} (hl : l ≠ d) :
    Edge (deleteBlock cfg d) l l' ↔ Edge cfg l l' := by
  constructor
  · intro he
    cases he with
    | jmp hfind hterm =>
        rw [findBlock?_deleteBlock_ne hl] at hfind
        exact Edge.jmp hfind hterm
    | fall hfind hfall =>
        rw [findBlock?_deleteBlock_ne hl] at hfind
        rename_i b nb
        rw [fallBlock?_deleteBlock] at hfall
        cases hf : fallBlock? cfg l with
        | none => simp [hf] at hfall
        | some nb0 =>
            rw [hf] at hfall
            change some (deadBlockTransform d nb0) = some nb at hfall
            have hnb : deadBlockTransform d nb0 = nb := Option.some.inj hfall
            have hlab : nb.label = nb0.label := by
              rw [← hnb]
              exact deadBlockTransform_label d nb0
            rw [hlab]
            exact Edge.fall hfind hf
    | jzTarget hfind hterm =>
        rw [findBlock?_deleteBlock_ne hl] at hfind
        exact Edge.jzTarget hfind hterm
    | jzFall hfind hterm hfall =>
        rw [findBlock?_deleteBlock_ne hl] at hfind
        rename_i b nb target
        rw [fallBlock?_deleteBlock] at hfall
        cases hf : fallBlock? cfg l with
        | none => simp [hf] at hfall
        | some nb0 =>
            rw [hf] at hfall
            change some (deadBlockTransform d nb0) = some nb at hfall
            have hnb : deadBlockTransform d nb0 = nb := Option.some.inj hfall
            have hlab : nb.label = nb0.label := by
              rw [← hnb]
              exact deadBlockTransform_label d nb0
            rw [hlab]
            exact Edge.jzFall hfind hterm hf
    | jnzTarget hfind hterm =>
        rw [findBlock?_deleteBlock_ne hl] at hfind
        exact Edge.jnzTarget hfind hterm
    | jnzFall hfind hterm hfall =>
        rw [findBlock?_deleteBlock_ne hl] at hfind
        rename_i b nb target
        rw [fallBlock?_deleteBlock] at hfall
        cases hf : fallBlock? cfg l with
        | none => simp [hf] at hfall
        | some nb0 =>
            rw [hf] at hfall
            change some (deadBlockTransform d nb0) = some nb at hfall
            have hnb : deadBlockTransform d nb0 = nb := Option.some.inj hfall
            have hlab : nb.label = nb0.label := by
              rw [← hnb]
              exact deadBlockTransform_label d nb0
            rw [hlab]
            exact Edge.jnzFall hfind hterm hf
  · intro he
    cases he with
    | jmp hfind hterm =>
        have hfind' := hfind
        rw [← findBlock?_deleteBlock_ne hl] at hfind'
        exact Edge.jmp hfind' hterm
    | fall hfind hfall =>
        rename_i b0 nb0
        have hfind' := hfind
        rw [← findBlock?_deleteBlock_ne hl] at hfind'
        cases hf : fallBlock? cfg l with
        | none => rw [hf] at hfall; simp at hfall
        | some nb =>
            have hfall' : fallBlock? (deleteBlock cfg d) l =
                some (deadBlockTransform d nb) := by
              rw [fallBlock?_deleteBlock, hf]; rfl
            have hnb : nb = nb0 := Option.some.inj (hf.symm.trans hfall)
            have hEdge := Edge.fall hfind' hfall'
            rw [deadBlockTransform_label, hnb] at hEdge
            exact hEdge
    | jzTarget hfind hterm =>
        have hfind' := hfind
        rw [← findBlock?_deleteBlock_ne hl] at hfind'
        exact Edge.jzTarget hfind' hterm
    | jzFall hfind hterm hfall =>
        rename_i b0 nb0 t0
        have hfind' := hfind
        rw [← findBlock?_deleteBlock_ne hl] at hfind'
        cases hf : fallBlock? cfg l with
        | none => rw [hf] at hfall; simp at hfall
        | some nb =>
            have hfall' : fallBlock? (deleteBlock cfg d) l =
                some (deadBlockTransform d nb) := by
              rw [fallBlock?_deleteBlock, hf]; rfl
            have hnb : nb = nb0 := Option.some.inj (hf.symm.trans hfall)
            have hEdge := Edge.jzFall hfind' hterm hfall'
            rw [deadBlockTransform_label, hnb] at hEdge
            exact hEdge
    | jnzTarget hfind hterm =>
        have hfind' := hfind
        rw [← findBlock?_deleteBlock_ne hl] at hfind'
        exact Edge.jnzTarget hfind' hterm
    | jnzFall hfind hterm hfall =>
        rename_i b0 nb0 t0
        have hfind' := hfind
        rw [← findBlock?_deleteBlock_ne hl] at hfind'
        cases hf : fallBlock? cfg l with
        | none => rw [hf] at hfall; simp at hfall
        | some nb =>
            have hfall' : fallBlock? (deleteBlock cfg d) l =
                some (deadBlockTransform d nb) := by
              rw [fallBlock?_deleteBlock, hf]; rfl
            have hnb : nb = nb0 := Option.some.inj (hf.symm.trans hfall)
            have hEdge := Edge.jnzFall hfind' hterm hfall'
            rw [deadBlockTransform_label, hnb] at hEdge
            exact hEdge

theorem reachable_deleteBlock_iff {cfg : Cfg} {d l : Nat}
    (hd : ¬ Reachable cfg d) :
    Reachable (deleteBlock cfg d) l ↔ Reachable cfg l := by
  constructor
  · intro hr
    induction hr with
    | entry => exact Reachable.entry
    | @step l l' hprev hedge ih =>
        have hlne : l ≠ d := fun h => hd (h ▸ ih)
        have hedgeCfg : Edge cfg l l' := (edge_deleteBlock_iff hlne).mp hedge
        exact Reachable.step ih hedgeCfg
  · intro hr
    induction hr with
    | entry => exact Reachable.entry
    | @step l l' hprev hedge ih =>
        have hlne : l ≠ d := fun h => hd (h ▸ hprev)
        have hedge' : Edge (deleteBlock cfg d) l l' := (edge_deleteBlock_iff hlne).mpr hedge
        exact Reachable.step ih hedge'

theorem macroStep_deleteBlock_ne (cfg : Cfg) (hWT : cfg.WellTyped)
    {d label : Nat} {stack locals globals : List Val}
    (hc : ConfigTyped cfg label stack locals globals) (hl : label ≠ d) :
    macroStep (deleteBlock cfg d) label stack locals globals =
      macroStep cfg label stack locals globals := by
  rcases hc with ⟨idx, b, hlook, hs, hloc, hg⟩
  obtain ⟨hget, hlabel⟩ := lookupBlock_spec hlook
  have hbne : b.label ≠ d := by rw [hlabel]; exact hl
  have hfb : deadBlockTransform d b = b := by
    unfold deadBlockTransform; simp [hbne]
  change macroStep (mapBlocksCfg (deadBlockTransform d) cfg) label
      stack locals globals =
    macroStep cfg label stack locals globals
  rw [macroStep_eq_evalBlock, macroStep_eq_evalBlock]
  have hlookF : lookupBlock
      (mapBlocksCfg (deadBlockTransform d) cfg).blocks label =
      some (idx, deadBlockTransform d b) := by
    unfold mapBlocksCfg
    rw [lookupBlock_mapBlock (deadBlockTransform d) (deadBlockTransform_label d)]
    simp [hlook]
  rw [hlookF, hlook]
  simp only
  rw [hfb]
  have hev := evalBlock_mapBlocks (deadBlockTransform d) (deadBlockTransform_label d)
    cfg label b stack locals globals
  rw [hfb] at hev
  exact hev

theorem macroStep_next_edge {cfg : Cfg} {label stack locals globals l s lo g}
    (h : macroStep cfg label stack locals globals = .next l s lo g) :
    Edge cfg label l := by
  unfold macroStep at h
  cases hlook : lookupBlock cfg.blocks label with
  | none => simp [hlook] at h
  | some p =>
      rcases p with ⟨idx, b⟩
      have hfind : findBlock? cfg label = some b := by
        unfold findBlock?; rw [hlook]
      simp only [hlook] at h
      cases hrun : runBody cfg b.body (stack, locals, globals) with
      | none => simp [hrun] at h
      | some st =>
          rcases st with ⟨stk, loc, glo⟩
          simp only [hrun] at h
          cases ht : b.term with
          | ret =>
              rw [ht] at h
              simp only [applyTerm] at h
              cases stk with
              | nil => simp at h
              | cons v rest =>
                  cases rest with
                  | nil => simp at h
                  | cons _ _ => simp at h
          | jmp t =>
              rw [ht] at h
              simp only [applyTerm] at h
              cases h
              exact Edge.jmp hfind ht
          | fall =>
              rw [ht] at h
              simp only [applyTerm] at h
              cases hfall : fallBlock? cfg label with
              | none => simp [hfall] at h
              | some nb =>
                  rw [hfall] at h
                  simp only at h
                  cases h
                  exact Edge.fall hfind hfall
          | jz t =>
              rw [ht] at h
              simp only [applyTerm] at h
              cases stk with
              | nil => simp at h
              | cons v rest =>
                  cases v with
                  | bool bv =>
                      cases bv
                      · simp only [if_false] at h
                        cases h
                        exact Edge.jzTarget hfind ht
                      · simp only [if_true] at h
                        cases hfall : fallBlock? cfg label with
                        | none => simp [hfall] at h
                        | some nb =>
                            rw [hfall] at h
                            simp only at h
                            cases h
                            exact Edge.jzFall hfind ht hfall
                  | _ => simp at h
          | jnz t =>
              rw [ht] at h
              simp only [applyTerm] at h
              cases stk with
              | nil => simp at h
              | cons v rest =>
                  cases v with
                  | bool bv =>
                      cases bv
                      · simp only [Bool.false_eq_true, if_false] at h
                        cases hfall : fallBlock? cfg label with
                        | none => simp [hfall] at h
                        | some nb =>
                            rw [hfall] at h
                            simp only at h
                            cases h
                            exact Edge.jnzFall hfind ht hfall
                      · simp only [if_true] at h
                        cases h
                        exact Edge.jnzTarget hfind ht
                  | _ => simp at h

theorem observeFuel_deleteBlock (cfg : Cfg) (hWT : cfg.WellTyped)
    {d : Nat} (hd : ¬ Reachable cfg d) :
    ∀ (fuel : Nat) (label : Nat) (stack locals globals : List Val),
      Reachable cfg label →
      ConfigTyped cfg label stack locals globals →
      observeFuel (deleteBlock cfg d) fuel label stack locals globals =
        observeFuel cfg fuel label stack locals globals := by
  intro fuel
  induction fuel with
  | zero => intro label stack locals globals hr hc; rfl
  | succ n ih =>
      intro label stack locals globals hr hc
      have hne : label ≠ d := fun h => hd (h ▸ hr)
      have hstep := macroStep_deleteBlock_ne cfg hWT hc hne
      cases hres : macroStep cfg label stack locals globals with
      | done o => simp [observeFuel, hstep, hres]
      | next l s lo g =>
          have hc' : ConfigTyped cfg l s lo g := by
            have ht := macroStep_typed hWT hc
            rw [hres] at ht
            exact ht
          have hreach : Reachable cfg l :=
            Reachable.step hr (macroStep_next_edge hres)
          simp only [observeFuel]
          rw [hstep, hres]
          exact ih l s lo g hreach hc'

theorem instrTy_mapBlocksCfg (f : Block → Block) (cfg : Cfg)
    (ins : Instr) (s : List Ty) :
    instrTy (mapBlocksCfg f cfg) ins s = instrTy cfg ins s := by
  cases ins <;> simp [instrTy, mapBlocksCfg]

theorem typeBody_mapBlocksCfg (f : Block → Block) (cfg : Cfg) :
    ∀ (body : List Instr) (s : List Ty),
      typeBody (mapBlocksCfg f cfg) s body = typeBody cfg s body := by
  intro body
  induction body with
  | nil => intro s; rfl
  | cons ins rest ih =>
      intro s
      simp only [typeBody]
      rw [instrTy_mapBlocksCfg]
      cases instrTy cfg ins s with
      | none => rfl
      | some s' => exact ih s'

theorem termTyped_ret {cfg : Cfg} {b : Block} {outTy : List Ty}
    (hb : b.term = .ret) (ht : TermTyped cfg b outTy) :
    outTy = [cfg.retTy] := by
  simpa [TermTyped, hb] using ht

theorem termTyped_jmp {cfg : Cfg} {b : Block} {outTy : List Ty} {target : Nat}
    (hb : b.term = .jmp target) (ht : TermTyped cfg b outTy) :
    ∃ tb, findBlock? cfg target = some tb ∧ tb.inTy = outTy := by
  simpa [TermTyped, hb] using ht

theorem termTyped_fall {cfg : Cfg} {b : Block} {outTy : List Ty}
    (hb : b.term = .fall) (ht : TermTyped cfg b outTy) :
    ∃ nb, fallBlock? cfg b.label = some nb ∧ nb.inTy = outTy := by
  simpa [TermTyped, hb] using ht

theorem termTyped_jz {cfg : Cfg} {b : Block} {outTy : List Ty} {target : Nat}
    (hb : b.term = .jz target) (ht : TermTyped cfg b outTy) :
    ∃ tail, outTy = .bool :: tail ∧
      (∃ tb, findBlock? cfg target = some tb ∧ tb.inTy = tail) ∧
      (∃ nb, fallBlock? cfg b.label = some nb ∧ nb.inTy = tail) := by
  simpa [TermTyped, hb] using ht

theorem termTyped_jnz {cfg : Cfg} {b : Block} {outTy : List Ty} {target : Nat}
    (hb : b.term = .jnz target) (ht : TermTyped cfg b outTy) :
    ∃ tail, outTy = .bool :: tail ∧
      (∃ tb, findBlock? cfg target = some tb ∧ tb.inTy = tail) ∧
      (∃ nb, fallBlock? cfg b.label = some nb ∧ nb.inTy = tail) := by
  simpa [TermTyped, hb] using ht

theorem termTyped_mapBlocks_sameTerm {cfg : Cfg} {f : Block → Block} {b : Block}
    {outTy : List Ty}
    (hlabel : ∀ b, (f b).label = b.label)
    (hinTy : ∀ b, (f b).inTy = b.inTy)
    (hterm : (f b).term = b.term)
    (ht : TermTyped cfg b outTy) :
    TermTyped (mapBlocksCfg f cfg) (f b) outTy := by
  cases hb : b.term with
  | ret =>
      unfold TermTyped
      rw [hterm]
      simpa [hb] using termTyped_ret hb ht
  | jmp target =>
      unfold TermTyped
      rw [hterm]
      rcases termTyped_jmp hb ht with ⟨tb, hfind, htb⟩
      have : ∃ tb', findBlock? (mapBlocksCfg f cfg) target = some tb' ∧ tb'.inTy = outTy := by
        refine ⟨f tb, ?_, by rw [hinTy]; exact htb⟩
        rw [findBlock?_mapBlock f hlabel cfg target]; simp [hfind]
      simpa [hb] using this
  | fall =>
      unfold TermTyped
      rw [hterm]
      rcases termTyped_fall hb ht with ⟨nb, hfall, hnb⟩
      have : ∃ nb', fallBlock? (mapBlocksCfg f cfg) b.label = some nb' ∧ nb'.inTy = outTy := by
        refine ⟨f nb, ?_, by rw [hinTy]; exact hnb⟩
        rw [fallBlock?_mapBlock f hlabel cfg b.label]; simp [hfall]
      simpa [hb, hlabel b] using this
  | jz target =>
      unfold TermTyped
      rw [hterm]
      rcases termTyped_jz hb ht with ⟨tail, hout, ⟨tb, hfind, htb⟩, ⟨nb, hfall, hnb⟩⟩
      have htarget := findBlock?_mapBlock f hlabel cfg target
      have hfall' := fallBlock?_mapBlock f hlabel cfg b.label
      have : ∃ tail', outTy = .bool :: tail' ∧
          (∃ tb', findBlock? (mapBlocksCfg f cfg) target = some tb' ∧ tb'.inTy = tail') ∧
          (∃ nb', fallBlock? (mapBlocksCfg f cfg) b.label = some nb' ∧ nb'.inTy = tail') := by
        refine ⟨tail, hout, ?_, ?_⟩
        · refine ⟨f tb, ?_, by rw [hinTy]; exact htb⟩
          rw [htarget]; simp [hfind]
        · refine ⟨f nb, ?_, by rw [hinTy]; exact hnb⟩
          rw [hfall']; simp [hfall]
      simpa [hb, hlabel b] using this
  | jnz target =>
      unfold TermTyped
      rw [hterm]
      rcases termTyped_jnz hb ht with ⟨tail, hout, ⟨tb, hfind, htb⟩, ⟨nb, hfall, hnb⟩⟩
      have htarget := findBlock?_mapBlock f hlabel cfg target
      have hfall' := fallBlock?_mapBlock f hlabel cfg b.label
      have : ∃ tail', outTy = .bool :: tail' ∧
          (∃ tb', findBlock? (mapBlocksCfg f cfg) target = some tb' ∧ tb'.inTy = tail') ∧
          (∃ nb', fallBlock? (mapBlocksCfg f cfg) b.label = some nb' ∧ nb'.inTy = tail') := by
        refine ⟨tail, hout, ?_, ?_⟩
        · refine ⟨f tb, ?_, by rw [hinTy]; exact htb⟩
          rw [htarget]; simp [hfind]
        · refine ⟨f nb, ?_, by rw [hinTy]; exact hnb⟩
          rw [hfall']; simp [hfall]
      simpa [hb, hlabel b] using this

theorem wellTyped_mapBlocks (cfg : Cfg) (f : Block → Block)
    (hlabel : ∀ b, (f b).label = b.label)
    (hinTy : ∀ b, (f b).inTy = b.inTy)
    (hWT : cfg.WellTyped)
    (hblock : ∀ b ∈ cfg.blocks, BlockWellTyped cfg b →
      BlockWellTyped (mapBlocksCfg f cfg) (f b)) :
    (mapBlocksCfg f cfg).WellTyped := by
  rcases hWT with ⟨hO, hentry, hbwf, huniq⟩
  refine ⟨?_, ?_, ?_, ?_⟩
  · exact hO
  · cases hfind : findBlock? cfg cfg.entry with
    | none => simp [hfind] at hentry
    | some b =>
        change findBlock? (mapBlocksCfg f cfg) cfg.entry ≠ none
        rw [findBlock?_mapBlock f hlabel cfg cfg.entry, hfind]
        simp
  · intro b' hb'
    rcases List.mem_map.mp hb' with ⟨b, hb, rfl⟩
    exact hblock b hb (hbwf b hb)
  · intro i j bi bj hi hj hlab
    have hi' : (cfg.blocks[i]?).map f = some bi := by
      rw [← List.getElem?_map]; exact hi
    have hj' : (cfg.blocks[j]?).map f = some bj := by
      rw [← List.getElem?_map]; exact hj
    cases hbi : cfg.blocks[i]? with
    | none => simp [hbi] at hi'
    | some bi0 =>
        rw [hbi] at hi'
        change some (f bi0) = some bi at hi'
        have hbiEq : f bi0 = bi := Option.some.inj hi'
        cases hbj : cfg.blocks[j]? with
        | none => simp [hbj] at hj'
        | some bj0 =>
            rw [hbj] at hj'
            change some (f bj0) = some bj at hj'
            have hbjEq : f bj0 = bj := Option.some.inj hj'
            have hlab' : bi0.label = bj0.label := by
              calc bi0.label = (f bi0).label := (hlabel bi0).symm
                _ = bi.label := by rw [hbiEq]
                _ = bj.label := hlab
                _ = (f bj0).label := by rw [hbjEq]
                _ = bj0.label := hlabel bj0
            exact huniq i j bi0 bj0 hbi hbj hlab'

def BodyTypingPreserves (cfg : Cfg) (f : List Instr → List Instr) : Prop :=
  ∀ b ∈ cfg.blocks, ∀ outTy,
    typeBody cfg b.inTy b.body = some outTy →
    typeBody cfg b.inTy (f b.body) = some outTy

theorem wellTyped_mapBodies (cfg : Cfg) (f : List Instr → List Instr)
    (hWT : cfg.WellTyped) (htypePres : BodyTypingPreserves cfg f) :
    (mapBodiesCfg f cfg).WellTyped := by
  let g : Block → Block := fun b => { b with body := f b.body }
  have hlabel : ∀ b, (g b).label = b.label := fun _ => rfl
  have hinTy : ∀ b, (g b).inTy = b.inTy := fun _ => rfl
  have hterm : ∀ b, (g b).term = b.term := fun _ => rfl
  have hcfg : mapBodiesCfg f cfg = mapBlocksCfg g cfg := rfl
  rw [hcfg]
  apply wellTyped_mapBlocks cfg g hlabel hinTy hWT
  intro b hb hbT
  obtain ⟨outTy, hbody, htermTy⟩ := hbT
  refine ⟨outTy, ?_, ?_⟩
  · rw [typeBody_mapBlocksCfg]
    exact htypePres b hb outTy hbody
  · exact termTyped_mapBlocks_sameTerm hlabel hinTy (hterm b) htermTy

theorem findBlock?_mapBlocks_typed (cfg : Cfg) (f : Block → Block)
    (hlabel : ∀ b, (f b).label = b.label)
    (hinTy : ∀ b, (f b).inTy = b.inTy)
    {target : Nat} {tb : Block}
    (h : findBlock? cfg target = some tb) :
    ∃ tb', findBlock? (mapBlocksCfg f cfg) target = some tb' ∧
      tb'.inTy = tb.inTy := by
  refine ⟨f tb, ?_, by rw [hinTy]⟩
  rw [findBlock?_mapBlock f hlabel cfg target, h]
  rfl

theorem fallBlock?_mapBlocks_typed (cfg : Cfg) (f : Block → Block)
    (hlabel : ∀ b, (f b).label = b.label)
    (hinTy : ∀ b, (f b).inTy = b.inTy)
    {b : Block} {nb : Block}
    (h : fallBlock? cfg b.label = some nb) :
    ∃ nb', fallBlock? (mapBlocksCfg f cfg) b.label = some nb' ∧
      nb'.inTy = nb.inTy := by
  refine ⟨f nb, ?_, by rw [hinTy]⟩
  rw [fallBlock?_mapBlock f hlabel cfg b.label, h]
  rfl

theorem blockWellTyped_branchCleanup (cfg : Cfg) {b : Block}
    (hb : BlockWellTyped cfg b) :
    BlockWellTyped (mapBlocksCfg branchCleanupBlock cfg) (branchCleanupBlock b) := by
  have hlabel := branchCleanupBlock_label
  have hinTy := branchCleanupBlock_inTy
  obtain ⟨outTy, hbody, hterm⟩ := hb
  by_cases hnot : last? b.body = some (.unary .not .bool)
  · obtain ⟨pre, hpre, hbodyEq⟩ := exists_init_of_last b.body (.unary .not .bool) hnot
    obtain ⟨midP, hpreTy, hlastTy⟩ :=
      typeBody_append_some_left (a := pre) (b := [.unary .not .bool])
        (by rw [← hbodyEq]; exact hbody)
    obtain ⟨tail, hmidForm, houtForm⟩ := typeBody_unary_not_bool hlastTy
    have hpreOut : typeBody cfg b.inTy pre = some outTy := by
      rw [houtForm]; exact hpreTy
    cases ht : b.term with
    | jz t =>
        rw [branchCleanupBlock_not_jz hpre hnot ht]
        refine ⟨outTy, ?_, ?_⟩
        · rw [typeBody_mapBlocksCfg]; exact hpreOut
        · rcases termTyped_jz ht hterm with
            ⟨tail2, hout2, ⟨tb, hfind, htb⟩, ⟨nb, hfall, hnb⟩⟩
          obtain ⟨tb', hfind', htb'⟩ :=
            findBlock?_mapBlocks_typed cfg branchCleanupBlock hlabel hinTy hfind
          obtain ⟨nb', hfall', hnb'⟩ :=
            fallBlock?_mapBlocks_typed cfg branchCleanupBlock hlabel hinTy hfall
          exact ⟨tail2, hout2,
            ⟨tb', hfind', by rw [htb', htb]⟩,
            ⟨nb', hfall', by rw [hnb', hnb]⟩⟩
    | jnz t =>
        rw [branchCleanupBlock_not_jnz hpre hnot ht]
        refine ⟨outTy, ?_, ?_⟩
        · rw [typeBody_mapBlocksCfg]; exact hpreOut
        · rcases termTyped_jnz ht hterm with
            ⟨tail2, hout2, ⟨tb, hfind, htb⟩, ⟨nb, hfall, hnb⟩⟩
          obtain ⟨tb', hfind', htb'⟩ :=
            findBlock?_mapBlocks_typed cfg branchCleanupBlock hlabel hinTy hfind
          obtain ⟨nb', hfall', hnb'⟩ :=
            fallBlock?_mapBlocks_typed cfg branchCleanupBlock hlabel hinTy hfall
          exact ⟨tail2, hout2,
            ⟨tb', hfind', by rw [htb', htb]⟩,
            ⟨nb', hfall', by rw [hnb', hnb]⟩⟩
    | ret =>
        have hbc := branchCleanupBlock_self_unary hpre hnot (Or.inl ht)
        have htermB : (branchCleanupBlock b).term = b.term := by rw [hbc]
        refine ⟨outTy, ?_, ?_⟩
        · rw [typeBody_mapBlocksCfg]; simpa [hbc] using hbody
        · have ht' := termTyped_mapBlocks_sameTerm hlabel hinTy htermB hterm
          simpa [hbc] using ht'
    | fall =>
        have hbc := branchCleanupBlock_self_unary hpre hnot (Or.inr ⟨0, Or.inl ht⟩)
        have htermB : (branchCleanupBlock b).term = b.term := by rw [hbc]
        refine ⟨outTy, ?_, ?_⟩
        · rw [typeBody_mapBlocksCfg]; simpa [hbc] using hbody
        · have ht' := termTyped_mapBlocks_sameTerm hlabel hinTy htermB hterm
          simpa [hbc] using ht'
    | jmp t =>
        have hbc := branchCleanupBlock_self_unary hpre hnot (Or.inr ⟨t, Or.inr ht⟩)
        have htermB : (branchCleanupBlock b).term = b.term := by rw [hbc]
        refine ⟨outTy, ?_, ?_⟩
        · rw [typeBody_mapBlocksCfg]; simpa [hbc] using hbody
        · have ht' := termTyped_mapBlocks_sameTerm hlabel hinTy htermB hterm
          simpa [hbc] using ht'
  · by_cases hpush : ∃ c : Bool, last? b.body = some (.pushBool c)
    · rcases hpush with ⟨c, hlastPush⟩
      obtain ⟨pre, hpre, hbodyEq⟩ := exists_init_of_last b.body (.pushBool c) hlastPush
      obtain ⟨midP, hpreTy, hlastTy⟩ :=
        typeBody_append_some_left (a := pre) (b := [.pushBool c])
          (by rw [← hbodyEq]; exact hbody)
      have hpushType := typeBody_pushBool hlastTy
      cases ht : b.term with
      | jz t =>
          rw [branchCleanupBlock_push_jz hpre hlastPush ht]
          refine ⟨midP, ?_, ?_⟩
          · rw [typeBody_mapBlocksCfg]; exact hpreTy
          · rcases termTyped_jz ht hterm with
              ⟨tail2, hout2, ⟨tb, hfind, htb⟩, ⟨nb, hfall, hnb⟩⟩
            have hmidEq : midP = tail2 := by
              injection hpushType.symm.trans hout2
            have hfindT : findBlock? (mapBlocksCfg branchCleanupBlock cfg) t =
                some (branchCleanupBlock tb) := by
              rw [findBlock?_mapBlock branchCleanupBlock hlabel cfg t]
              simp [hfind]
            have hfallT : fallBlock? (mapBlocksCfg branchCleanupBlock cfg) b.label =
                some (branchCleanupBlock nb) := by
              rw [fallBlock?_mapBlock branchCleanupBlock hlabel cfg b.label]
              simp [hfall]
            cases c
            · simp only [Bool.false_eq_true, if_false]
              refine ⟨branchCleanupBlock tb, hfindT, ?_⟩
              rw [hinTy, htb]
              exact hmidEq.symm
            · simp only [if_true]
              refine ⟨branchCleanupBlock nb, hfallT, ?_⟩
              rw [hinTy, hnb]
              exact hmidEq.symm
      | jnz t =>
          rw [branchCleanupBlock_push_jnz hpre hlastPush ht]
          refine ⟨midP, ?_, ?_⟩
          · rw [typeBody_mapBlocksCfg]; exact hpreTy
          · rcases termTyped_jnz ht hterm with
              ⟨tail2, hout2, ⟨tb, hfind, htb⟩, ⟨nb, hfall, hnb⟩⟩
            have hmidEq : midP = tail2 := by
              injection hpushType.symm.trans hout2
            have hfindT : findBlock? (mapBlocksCfg branchCleanupBlock cfg) t =
                some (branchCleanupBlock tb) := by
              rw [findBlock?_mapBlock branchCleanupBlock hlabel cfg t]
              simp [hfind]
            have hfallT : fallBlock? (mapBlocksCfg branchCleanupBlock cfg) b.label =
                some (branchCleanupBlock nb) := by
              rw [fallBlock?_mapBlock branchCleanupBlock hlabel cfg b.label]
              simp [hfall]
            cases c
            · simp only [Bool.false_eq_true, if_false]
              refine ⟨branchCleanupBlock nb, hfallT, ?_⟩
              rw [hinTy, hnb]
              exact hmidEq.symm
            · simp only [if_true]
              refine ⟨branchCleanupBlock tb, hfindT, ?_⟩
              rw [hinTy, htb]
              exact hmidEq.symm
      | ret =>
          have hbc := branchCleanupBlock_self_push hpre hlastPush (Or.inl ht)
          have htermB : (branchCleanupBlock b).term = b.term := by rw [hbc]
          refine ⟨outTy, ?_, ?_⟩
          · rw [typeBody_mapBlocksCfg]; simpa [hbc] using hbody
          · have ht' := termTyped_mapBlocks_sameTerm hlabel hinTy htermB hterm
            simpa [hbc] using ht'
      | fall =>
          have hbc := branchCleanupBlock_self_push hpre hlastPush (Or.inr ⟨0, Or.inl ht⟩)
          have htermB : (branchCleanupBlock b).term = b.term := by rw [hbc]
          refine ⟨outTy, ?_, ?_⟩
          · rw [typeBody_mapBlocksCfg]; simpa [hbc] using hbody
          · have ht' := termTyped_mapBlocks_sameTerm hlabel hinTy htermB hterm
            simpa [hbc] using ht'
      | jmp t =>
          have hbc := branchCleanupBlock_self_push hpre hlastPush (Or.inr ⟨t, Or.inr ht⟩)
          have htermB : (branchCleanupBlock b).term = b.term := by rw [hbc]
          refine ⟨outTy, ?_, ?_⟩
          · rw [typeBody_mapBlocksCfg]; simpa [hbc] using hbody
          · have ht' := termTyped_mapBlocks_sameTerm hlabel hinTy htermB hterm
            simpa [hbc] using ht'
    · have hlastNotPush : ∀ c : Bool, last? b.body ≠ some (.pushBool c) :=
        fun c hc => hpush ⟨c, hc⟩
      have hbc := branchCleanupBlock_self hnot hlastNotPush
      have htermB : (branchCleanupBlock b).term = b.term := by rw [hbc]
      refine ⟨outTy, ?_, ?_⟩
      · rw [typeBody_mapBlocksCfg]; simpa [hbc] using hbody
      · have ht' := termTyped_mapBlocks_sameTerm hlabel hinTy htermB hterm
        simpa [hbc] using ht'
theorem wellTyped_branchCleanup (cfg : Cfg) (hWT : cfg.WellTyped) :
    (branchCleanupCfg cfg).WellTyped := by
  change (mapBlocksCfg branchCleanupBlock cfg).WellTyped
  apply wellTyped_mapBlocks cfg branchCleanupBlock branchCleanupBlock_label
    branchCleanupBlock_inTy hWT
  intro b hb hbT
  exact blockWellTyped_branchCleanup cfg hbT

theorem findBlock?_of_mem {cfg : Cfg}
    (huniq : ∀ (i j : Nat) (bi bj : Block),
      cfg.blocks[i]? = some bi → cfg.blocks[j]? = some bj →
      bi.label = bj.label → i = j)
    {b : Block} (hb : b ∈ cfg.blocks) :
    findBlock? cfg b.label = some b := by
  obtain ⟨i, hi⟩ := List.mem_iff_getElem?.mp hb
  obtain ⟨j, b', hlook⟩ := lookupBlock_finds hi
  obtain ⟨hget', hlabel'⟩ := lookupBlock_spec hlook
  have hji : j = i := huniq j i b' b hget' hi (by rw [hlabel'])
  subst hji
  have hbeq : b' = b := by
    rw [hget'] at hi
    exact Option.some.inj hi
  subst hbeq
  unfold findBlock?
  rw [hlook]

theorem fallBlock_eq_findBlock {cfg : Cfg}
    (huniq : ∀ (i j : Nat) (bi bj : Block),
      cfg.blocks[i]? = some bi → cfg.blocks[j]? = some bj →
      bi.label = bj.label → i = j)
    {l target : Nat} {nb tb : Block}
    (hfind : findBlock? cfg target = some tb)
    (hfall : fallBlock? cfg l = some nb)
    (hlab : nb.label = target) : nb = tb := by
  obtain ⟨i, hlookF⟩ := findBlock?_spec hfind
  obtain ⟨hgetTb, hlabelTb⟩ := lookupBlock_spec hlookF
  have hmem : nb ∈ cfg.blocks := by
    unfold fallBlock? at hfall
    cases hlookL : lookupBlock cfg.blocks l with
    | none => simp [hlookL] at hfall
    | some p =>
        rcases p with ⟨idx0, b0⟩
        rw [hlookL] at hfall
        simp only at hfall
        exact List.getElem?_mem hfall
  obtain ⟨j, hj⟩ := List.mem_iff_getElem?.mp hmem
  have hji : i = j := huniq i j tb nb hgetTb hj (by rw [hlabelTb, hlab])
  subst hji
  rw [hgetTb] at hj
  exact (Option.some.inj hj).symm

theorem blockWellTyped_flowCleanup (cfg : Cfg)
    (huniq : ∀ (i j : Nat) (bi bj : Block),
      cfg.blocks[i]? = some bi → cfg.blocks[j]? = some bj →
      bi.label = bj.label → i = j)
    {b : Block} (hb : BlockWellTyped cfg b) :
    BlockWellTyped (mapBlocksCfg (flowBlock cfg) cfg) (flowBlock cfg b) := by
  have hlabel := flowBlock_label cfg
  have hinTy := flowBlock_inTy cfg
  obtain ⟨outTy, hbody, hterm⟩ := hb
  cases ht : b.term with
  | ret =>
      have hfb : flowBlock cfg b = b := by unfold flowBlock; simp [ht]
      have htermB : (flowBlock cfg b).term = b.term := by rw [hfb]
      refine ⟨outTy, ?_, ?_⟩
      · rw [typeBody_mapBlocksCfg]; simpa [hfb] using hbody
      · have ht' := termTyped_mapBlocks_sameTerm hlabel hinTy htermB hterm
        simpa [hfb] using ht'
  | fall =>
      have hfb : flowBlock cfg b = b := by unfold flowBlock; simp [ht]
      have htermB : (flowBlock cfg b).term = b.term := by rw [hfb]
      refine ⟨outTy, ?_, ?_⟩
      · rw [typeBody_mapBlocksCfg]; simpa [hfb] using hbody
      · have ht' := termTyped_mapBlocks_sameTerm hlabel hinTy htermB hterm
        simpa [hfb] using ht'
  | jmp t =>
      by_cases hnext : (fallBlock? cfg b.label).map Block.label = some t
      · rw [flowBlock_jmp_eq ht hnext]
        refine ⟨outTy, ?_, ?_⟩
        · rw [typeBody_mapBlocksCfg]; exact hbody
        · rcases termTyped_jmp ht hterm with ⟨tb, hfind, htb⟩
          have hfallSome : ∃ nb, fallBlock? cfg b.label = some nb ∧ nb.label = t := by
            cases hf : fallBlock? cfg b.label with
            | none => simp [hf] at hnext
            | some nb =>
                have hn : nb.label = t := by simpa [hf] using hnext
                exact ⟨nb, rfl, hn⟩
          rcases hfallSome with ⟨nb, hfall, hlab⟩
          have hnbEq : nb = tb := fallBlock_eq_findBlock huniq hfind hfall hlab
          subst hnbEq
          refine ⟨flowBlock cfg nb, ?_, ?_⟩
          · rw [fallBlock?_mapBlock (flowBlock cfg) hlabel cfg b.label, hfall]
            rfl
          · rw [hinTy]; exact htb
      · have hfb : flowBlock cfg b = b := by unfold flowBlock; simp [ht, hnext]
        have htermB : (flowBlock cfg b).term = b.term := by rw [hfb]
        refine ⟨outTy, ?_, ?_⟩
        · rw [typeBody_mapBlocksCfg]; simpa [hfb] using hbody
        · have ht' := termTyped_mapBlocks_sameTerm hlabel hinTy htermB hterm
          simpa [hfb] using ht'
  | jz t =>
      by_cases hnext : (fallBlock? cfg b.label).map Block.label = some t
      · rw [flowBlock_jz_eq ht hnext]
        rcases termTyped_jz ht hterm with
          ⟨tail, houtEq, _, ⟨nb, hfall, hnb⟩⟩
        rw [houtEq] at hbody
        have hbody' : typeBody cfg b.inTy (b.body ++ [.pop]) = some tail := by
          rw [typeBody_append, hbody]
          rfl
        refine ⟨tail, ?_, ?_⟩
        · rw [typeBody_mapBlocksCfg]; exact hbody'
        · have hfallSome : ∃ nb0, fallBlock? cfg b.label = some nb0 ∧ nb0.label = t := by
            cases hf : fallBlock? cfg b.label with
            | none => simp [hf] at hnext
            | some nb0 =>
                have hn : nb0.label = t := by simpa [hf] using hnext
                exact ⟨nb0, rfl, hn⟩
          rcases hfallSome with ⟨nb0, hfall0, hlab0⟩
          have hnbEq : nb = nb0 :=
            Option.some.inj (hfall.symm.trans hfall0)
          refine ⟨flowBlock cfg nb0, ?_, ?_⟩
          · rw [fallBlock?_mapBlock (flowBlock cfg) hlabel cfg b.label, hfall0]
            rfl
          · rw [hinTy, ← hnbEq]; exact hnb
      · have hfb : flowBlock cfg b = b := by unfold flowBlock; simp [ht, hnext]
        have htermB : (flowBlock cfg b).term = b.term := by rw [hfb]
        refine ⟨outTy, ?_, ?_⟩
        · rw [typeBody_mapBlocksCfg]; simpa [hfb] using hbody
        · have ht' := termTyped_mapBlocks_sameTerm hlabel hinTy htermB hterm
          simpa [hfb] using ht'
  | jnz t =>
      by_cases hnext : (fallBlock? cfg b.label).map Block.label = some t
      · rw [flowBlock_jnz_eq ht hnext]
        rcases termTyped_jnz ht hterm with
          ⟨tail, houtEq, _, ⟨nb, hfall, hnb⟩⟩
        rw [houtEq] at hbody
        have hbody' : typeBody cfg b.inTy (b.body ++ [.pop]) = some tail := by
          rw [typeBody_append, hbody]
          rfl
        refine ⟨tail, ?_, ?_⟩
        · rw [typeBody_mapBlocksCfg]; exact hbody'
        · have hfallSome : ∃ nb0, fallBlock? cfg b.label = some nb0 ∧ nb0.label = t := by
            cases hf : fallBlock? cfg b.label with
            | none => simp [hf] at hnext
            | some nb0 =>
                have hn : nb0.label = t := by simpa [hf] using hnext
                exact ⟨nb0, rfl, hn⟩
          rcases hfallSome with ⟨nb0, hfall0, hlab0⟩
          have hnbEq : nb = nb0 :=
            Option.some.inj (hfall.symm.trans hfall0)
          refine ⟨flowBlock cfg nb0, ?_, ?_⟩
          · rw [fallBlock?_mapBlock (flowBlock cfg) hlabel cfg b.label, hfall0]
            rfl
          · rw [hinTy, ← hnbEq]; exact hnb
      · have hfb : flowBlock cfg b = b := by unfold flowBlock; simp [ht, hnext]
        have htermB : (flowBlock cfg b).term = b.term := by rw [hfb]
        refine ⟨outTy, ?_, ?_⟩
        · rw [typeBody_mapBlocksCfg]; simpa [hfb] using hbody
        · have ht' := termTyped_mapBlocks_sameTerm hlabel hinTy htermB hterm
          simpa [hfb] using ht'

theorem wellTyped_flowCleanup (cfg : Cfg) (hWT : cfg.WellTyped) :
    (flowCleanupCfg cfg).WellTyped := by
  change (mapBlocksCfg (flowBlock cfg) cfg).WellTyped
  apply wellTyped_mapBlocks cfg (flowBlock cfg) (flowBlock_label cfg)
    (flowBlock_inTy cfg) hWT
  intro b hb hbT
  exact blockWellTyped_flowCleanup cfg hWT.2.2.2 hbT

theorem blockWellTyped_deadBlock (cfg : Cfg)
    (huniq : ∀ (i j : Nat) (bi bj : Block),
      cfg.blocks[i]? = some bi → cfg.blocks[j]? = some bj →
      bi.label = bj.label → i = j)
    {d : Nat} {b : Block} (hmem : b ∈ cfg.blocks)
    (hb : BlockWellTyped cfg b) :
    BlockWellTyped (mapBlocksCfg (deadBlockTransform d) cfg)
      (deadBlockTransform d b) := by
  by_cases hbd : b.label = d
  · have hfb : deadBlockTransform d b = { b with body := [], term := .jmp b.label } := by
      unfold deadBlockTransform; simp [hbd]
    rw [hfb]
    refine ⟨b.inTy, ?_, ?_⟩
    · rw [typeBody_mapBlocksCfg]
      rfl
    · have hfindSrc : findBlock? cfg b.label = some b := findBlock?_of_mem huniq hmem
      have hfindT : findBlock? (mapBlocksCfg (deadBlockTransform d) cfg) b.label =
          some (deadBlockTransform d b) := by
        rw [findBlock?_mapBlock (deadBlockTransform d) (deadBlockTransform_label d),
          hfindSrc]
        rfl
      refine ⟨deadBlockTransform d b, hfindT, ?_⟩
      rw [deadBlockTransform_inTy]
  · have hfb : deadBlockTransform d b = b := by
      unfold deadBlockTransform; simp [hbd]
    have htermB : (deadBlockTransform d b).term = b.term := by rw [hfb]
    obtain ⟨outTy, hbody, hterm⟩ := hb
    refine ⟨outTy, ?_, ?_⟩
    · rw [typeBody_mapBlocksCfg, hfb]; exact hbody
    · have ht' := termTyped_mapBlocks_sameTerm (f := deadBlockTransform d)
        (deadBlockTransform_label d) (deadBlockTransform_inTy d) htermB hterm
      simpa [hfb] using ht'

theorem wellTyped_deleteBlock (cfg : Cfg) (hWT : cfg.WellTyped) (d : Nat) :
    (deleteBlock cfg d).WellTyped := by
  change (mapBlocksCfg (deadBlockTransform d) cfg).WellTyped
  apply wellTyped_mapBlocks cfg (deadBlockTransform d) (deadBlockTransform_label d)
    (deadBlockTransform_inTy d) hWT
  intro b hb hbT
  exact blockWellTyped_deadBlock cfg hWT.2.2.2 hb hbT

theorem wellTyped_foldCfg (cfg : Cfg) (hWT : cfg.WellTyped) :
    (foldCfg cfg).WellTyped := by
  change (mapBodiesCfg foldBody cfg).WellTyped
  apply wellTyped_mapBodies cfg foldBody hWT
  intro b hb outTy hbody
  exact (foldBody_sound (cfg := cfg) hWT.1 hbody).1

theorem wellTyped_copyPropCfg (cfg : Cfg) (hWT : cfg.WellTyped) :
    (copyPropCfg cfg).WellTyped := by
  change (mapBodiesCfg (copyPropBody cfg) cfg).WellTyped
  apply wellTyped_mapBodies cfg (copyPropBody cfg) hWT
  intro b hb outTy hbody
  exact (copyPropBody_sound (cfg := cfg) hWT.1 hbody).1

theorem wellTyped_deadPureCfg (cfg : Cfg) (hWT : cfg.WellTyped) :
    (deadPureCfg cfg).WellTyped := by
  change (mapBodiesCfg deadPureBody cfg).WellTyped
  apply wellTyped_mapBodies cfg deadPureBody hWT
  intro b hb outTy hbody
  exact (deadPureBody_sound (cfg := cfg) hWT.1 b.body.length b.body b.inTy outTy
    (Nat.le_refl _) hbody).1

theorem wellTyped_elimUnusedStoreCfg (cfg : Cfg) (idx : Nat)
    (hWT : cfg.WellTyped) :
    (elimUnusedStoreCfg idx cfg).WellTyped := by
  change (mapBodiesCfg (elimUnusedStoreBody idx) cfg).WellTyped
  apply wellTyped_mapBodies cfg (elimUnusedStoreBody idx) hWT
  intro b hb outTy hbody
  exact storesToPop_typing idx b.body b.inTy outTy hbody

def bodyBlock (f : List Instr → List Instr) (b : Block) : Block :=
  { b with body := f b.body }

theorem bodyBlock_label (f : List Instr → List Instr) (b : Block) :
    (bodyBlock f b).label = b.label := rfl

theorem bodyBlock_inTy (f : List Instr → List Instr) (b : Block) :
    (bodyBlock f b).inTy = b.inTy := rfl

inductive OptStep : Cfg → Cfg → Prop where
  | fold (cfg : Cfg) : OptStep cfg (foldCfg cfg)
  | copyProp (cfg : Cfg) : OptStep cfg (copyPropCfg cfg)
  | deadPure (cfg : Cfg) : OptStep cfg (deadPureCfg cfg)
  | elimUnusedStore (cfg : Cfg) (idx : Nat) (hloads : cfgLoads idx cfg = false) :
      OptStep cfg (elimUnusedStoreCfg idx cfg)
  | branchCleanup (cfg : Cfg) : OptStep cfg (branchCleanupCfg cfg)
  | flowCleanup (cfg : Cfg) : OptStep cfg (flowCleanupCfg cfg)
  | deadBlock (cfg : Cfg) (d : Nat) (hd : ¬ Reachable cfg d) :
      OptStep cfg (deleteBlock cfg d)

theorem optStep_entry {P Q : Cfg} (h : OptStep P Q) : Q.entry = P.entry := by
  cases h <;> rfl

theorem optStep_configTyped_iff {P Q : Cfg} (h : OptStep P Q)
    (label : Nat) (stack locals globals : List Val) :
    ConfigTyped Q label stack locals globals ↔
      ConfigTyped P label stack locals globals := by
  cases h with
  | fold =>
      change ConfigTyped (mapBlocksCfg (bodyBlock foldBody) P) label
        stack locals globals ↔ ConfigTyped P label stack locals globals
      exact configTyped_mapBlocks_iff (bodyBlock foldBody)
        (bodyBlock_label foldBody) (bodyBlock_inTy foldBody) label
        stack locals globals
  | copyProp =>
      change ConfigTyped (mapBlocksCfg (bodyBlock (copyPropBody P)) P) label
        stack locals globals ↔ ConfigTyped P label stack locals globals
      exact configTyped_mapBlocks_iff (bodyBlock (copyPropBody P))
        (bodyBlock_label _) (bodyBlock_inTy _) label stack locals globals
  | deadPure =>
      change ConfigTyped (mapBlocksCfg (bodyBlock deadPureBody) P) label
        stack locals globals ↔ ConfigTyped P label stack locals globals
      exact configTyped_mapBlocks_iff (bodyBlock deadPureBody)
        (bodyBlock_label _) (bodyBlock_inTy _) label stack locals globals
  | elimUnusedStore idx hloads =>
      change ConfigTyped (mapBlocksCfg (bodyBlock (elimUnusedStoreBody idx)) P)
        label stack locals globals ↔ ConfigTyped P label stack locals globals
      exact configTyped_mapBlocks_iff (bodyBlock (elimUnusedStoreBody idx))
        (bodyBlock_label _) (bodyBlock_inTy _) label stack locals globals
  | branchCleanup =>
      change ConfigTyped (mapBlocksCfg branchCleanupBlock P) label
        stack locals globals ↔ ConfigTyped P label stack locals globals
      exact configTyped_mapBlocks_iff branchCleanupBlock
        branchCleanupBlock_label branchCleanupBlock_inTy label stack locals globals
  | flowCleanup =>
      change ConfigTyped (mapBlocksCfg (flowBlock P) P) label
        stack locals globals ↔ ConfigTyped P label stack locals globals
      exact configTyped_mapBlocks_iff (flowBlock P)
        (flowBlock_label P) (flowBlock_inTy P) label stack locals globals
  | deadBlock d hd =>
      change ConfigTyped (mapBlocksCfg (deadBlockTransform d) P) label
        stack locals globals ↔ ConfigTyped P label stack locals globals
      exact configTyped_mapBlocks_iff (deadBlockTransform d)
        (deadBlockTransform_label d) (deadBlockTransform_inTy d) label
        stack locals globals

theorem optStep_wellTyped {P Q : Cfg} (h : OptStep P Q) (hWT : P.WellTyped) :
    Q.WellTyped := by
  cases h with
  | fold => exact wellTyped_foldCfg P hWT
  | copyProp => exact wellTyped_copyPropCfg P hWT
  | deadPure => exact wellTyped_deadPureCfg P hWT
  | elimUnusedStore idx hloads => exact wellTyped_elimUnusedStoreCfg P idx hWT
  | branchCleanup => exact wellTyped_branchCleanup P hWT
  | flowCleanup => exact wellTyped_flowCleanup P hWT
  | deadBlock d hd => exact wellTyped_deleteBlock P hWT d

theorem optStep_observes {P Q : Cfg} (h : OptStep P Q) (hWT : P.WellTyped) :
    ∀ (fuel : Nat) (stack locals globals : List Val),
      ConfigTyped P P.entry stack locals globals →
      observeFuel Q fuel Q.entry stack locals globals =
        observeFuel P fuel P.entry stack locals globals := by
  intro fuel stack locals globals hc
  cases h with
  | fold =>
      exact observeFuel_foldCfg P hWT fuel P.entry stack locals globals hc
  | copyProp =>
      exact observeFuel_copyPropCfg P hWT fuel P.entry stack locals globals hc
  | deadPure =>
      exact observeFuel_deadPureCfg P hWT fuel P.entry stack locals globals hc
  | elimUnusedStore idx hloads =>
      exact observeFuel_elimUnusedStore hWT hloads fuel P.entry stack locals
        locals globals hc (LocalsAgree.refl idx locals)
  | branchCleanup =>
      exact observeFuel_branchCleanup P hWT fuel P.entry stack locals globals hc
  | flowCleanup =>
      exact observeFuel_flowCleanup P hWT fuel P.entry stack locals globals hc
  | deadBlock d hd =>
      exact observeFuel_deleteBlock P hWT hd fuel P.entry stack locals globals
        Reachable.entry hc

theorem star_entry {P Q : Cfg} (h : Star OptStep P Q) : Q.entry = P.entry := by
  induction h with
  | refl => rfl
  | @step x y z hstep hrest ih =>
      rw [ih, optStep_entry hstep]

theorem star_wellTyped {P Q : Cfg} (h : Star OptStep P Q) (hWT : P.WellTyped) :
    Q.WellTyped := by
  induction h with
  | refl => exact hWT
  | @step x y z hstep hrest ih =>
      exact ih (optStep_wellTyped hstep hWT)

theorem star_observes {P Q : Cfg} (h : Star OptStep P Q) (hWT : P.WellTyped) :
    ∀ (fuel : Nat) (stack locals globals : List Val),
      ConfigTyped P P.entry stack locals globals →
      observeFuel Q fuel Q.entry stack locals globals =
        observeFuel P fuel P.entry stack locals globals := by
  induction h with
  | refl => intro fuel stack locals globals hc; rfl
  | @step x y z hstep hrest ih =>
      intro fuel stack locals globals hc
      have hWTy := optStep_wellTyped hstep hWT
      have hcy : ConfigTyped y y.entry stack locals globals := by
        rw [optStep_entry hstep]
        exact (optStep_configTyped_iff hstep x.entry stack locals globals).mpr hc
      have hobs := optStep_observes hstep hWT fuel stack locals globals hc
      have hrestObs := ih hWTy fuel stack locals globals hcy
      rw [hrestObs, hobs]

/-- Observational equality preserves halting with every outcome (returned
value, trap, or fault) within every fuel/step bound. -/
theorem star_haltsWithin_iff {P Q : Cfg} (h : Star OptStep P Q)
    (hWT : P.WellTyped) (fuel : Nat) (stack locals globals : List Val)
    (hc : ConfigTyped P P.entry stack locals globals) (o : Outcome) :
    HaltsWithin Q fuel Q.entry stack locals globals o ↔
      HaltsWithin P fuel P.entry stack locals globals o := by
  unfold HaltsWithin
  rw [star_observes h hWT fuel stack locals globals hc]

/-- Observational equality preserves divergence (nontermination): the
transformed program never halts for any fuel iff the source program never does. -/
theorem star_diverges_iff {P Q : Cfg} (h : Star OptStep P Q)
    (hWT : P.WellTyped) (stack locals globals : List Val)
    (hc : ConfigTyped P P.entry stack locals globals) :
    (∀ fuel : Nat, observeFuel Q fuel Q.entry stack locals globals = none) ↔
      (∀ fuel : Nat, observeFuel P fuel P.entry stack locals globals = none) := by
  constructor <;> intro hdiv fuel
  · rw [← star_observes h hWT fuel stack locals globals hc]
    exact hdiv fuel
  · rw [star_observes h hWT fuel stack locals globals hc]
    exact hdiv fuel

end Lore.Optimizer
