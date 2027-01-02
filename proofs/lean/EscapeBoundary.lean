/-!
# Formal `unchecked` / raw-pointer / FFI escape boundary model

This module models the audited escape-hatch contract for Lore's safe core:

* escape kinds (`unchecked` blocks, raw-pointer operations, `extern "C"`/FFI
  calls, inline assembly);
* audit sites with explicit reasons, obligations, and optional waivers;
* primitive audit records distinguishing safe runtime primitives from
  non-safe escape primitives; and
* a small call graph of ordinary safe nodes and explicit escape-surface nodes.

The executable checker `checkProgram` enforces:

1. every declared escape site is audited, has a nonempty reason, and either
   has a proved obligation or a valid approved waiver for that exact site;
2. every non-safe primitive call is audited, occurs only in an explicit escape
   node, and is backed by an authorized escape site of the matching kind;
3. safe nodes cannot directly call non-safe primitives.

The proved theorems state that accepted programs only invoke audited non-safe
primitives through authorized audited escape sites, that safe paths never call
non-safe primitives, and that an invalid waiver or unaudited site can never
authorize a call.  This is a model of the boundary contract, not a refinement
of `lang audit`/`lang verify` or of the C/FFI/runtime implementation.
-/

namespace Lore.Escape

/-- Kinds of escape surfaces that can leave the safe core. -/
inductive EscapeKind where
  | uncheckedBlock
  | rawPointer
  | externCall
  | inlineAsm
  deriving DecidableEq, Repr, Inhabited

/-- Status of the safety obligation attached to an escape site. -/
inductive ObligationState where
  | proved
  | unproved
  | failed
  deriving DecidableEq, Repr, Inhabited

/-- A waiver names the exact site it applies to and must carry a nonempty
justification and approval. -/
structure Waiver where
  site : Nat
  justification : String
  approved : Bool
  deriving DecidableEq, Repr, Inhabited

/-- A recorded escape site. -/
structure EscapeSite where
  id : Nat
  kind : EscapeKind
  reason : String
  audited : Bool
  obligation : ObligationState
  waiver : Option Waiver
  deriving DecidableEq, Repr, Inhabited

def ObligationState.discharged : ObligationState → Bool
  | .proved => true
  | .unproved => false
  | .failed => false

def Waiver.validFor (w : Waiver) (siteId : Nat) : Bool :=
  (w.site == siteId) && w.approved && w.justification != ""

def siteObligationClear (s : EscapeSite) : Bool :=
  s.obligation.discharged ||
    match s.waiver with
    | some w => w.validFor s.id
    | none => false

def siteAuthorized (s : EscapeSite) : Bool :=
  s.audited && s.reason != "" && siteObligationClear s

/-- An auditable primitive: `kind = none` is an ordinary safe primitive,
`kind = some k` is a non-safe boundary primitive. -/
structure Primitive where
  id : Nat
  kind : Option EscapeKind
  audited : Bool
  reason : String
  deriving DecidableEq, Repr, Inhabited

def primitiveAudited (p : Primitive) : Bool :=
  p.audited && p.reason != ""

def findPrim : List Primitive → Nat → Option Primitive
  | [], _ => none
  | p :: ps, id => if p.id == id then some p else findPrim ps id

def findSite : List EscapeSite → Nat → Option EscapeSite
  | [], _ => none
  | s :: ss, id => if s.id == id then some s else findSite ss id

/-- A call target is either another program node or a runtime/FFI primitive. -/
inductive Callee where
  | node (id : Nat)
  | prim (id : Nat)
  deriving DecidableEq, Repr, Inhabited

/-- An ordinary safe node or an explicit escape-surface node. -/
structure Node where
  id : Nat
  isEscape : Bool
  site? : Option Nat
  calls : List Callee
  deriving DecidableEq, Repr, Inhabited

structure Program where
  entry : Nat
  nodes : List Node
  sites : List EscapeSite
  prims : List Primitive
  deriving DecidableEq, Repr, Inhabited

def findNode : List Node → Nat → Option Node
  | [], _ => none
  | n :: ns, id => if n.id == id then some n else findNode ns id

def escapeSiteOk (pr : Program) (n : Node) : Bool :=
  if n.isEscape then
    match n.site? with
    | none => false
    | some sid =>
        match findSite pr.sites sid with
        | none => false
        | some s => siteAuthorized s
  else true

def callOk (pr : Program) (n : Node) : Callee → Bool
  | .node tid => (findNode pr.nodes tid).isSome
  | .prim pid =>
      match findPrim pr.prims pid with
      | none => false
      | some p =>
          if primitiveAudited p then
            match p.kind with
            | none => true
            | some k =>
                if n.isEscape then
                  match n.site? with
                  | none => false
                  | some sid =>
                      match findSite pr.sites sid with
                      | none => false
                      | some s => (s.kind == k) && siteAuthorized s
                else false
          else false

def nodeOk (pr : Program) (n : Node) : Bool :=
  escapeSiteOk pr n && n.calls.all (callOk pr n)

def checkProgram (pr : Program) : Bool :=
  (findNode pr.nodes pr.entry).isSome &&
  pr.sites.all siteAuthorized &&
  pr.nodes.all (nodeOk pr)

/-! ## Boundary theorems -/

theorem waiver_requires_approval_and_justification {w : Waiver} {siteId : Nat}
    (h : w.validFor siteId = true) :
    w.site = siteId ∧ w.approved = true ∧ w.justification ≠ "" := by
  unfold Waiver.validFor at h
  simp only [Bool.and_eq_true, beq_iff_eq, bne_iff_ne] at h
  exact ⟨h.1.1, h.1.2, h.2⟩

theorem unaudited_site_never_authorized {s : EscapeSite}
    (h : s.audited = false) : siteAuthorized s = false := by
  simp [siteAuthorized, h]

theorem failed_or_unproved_without_valid_waiver_not_authorized
    {s : EscapeSite} (hobl : s.obligation = .unproved ∨ s.obligation = .failed)
    (hw : ∀ w, s.waiver = some w → w.validFor s.id = false) :
    siteAuthorized s = false := by
  unfold siteAuthorized siteObligationClear
  rcases hobl with h | h <;> simp only [h, ObligationState.discharged, Bool.false_or]
  · cases hwv : s.waiver with
    | none => simp
    | some w => simp [hw w hwv]
  · cases hwv : s.waiver with
    | none => simp
    | some w => simp [hw w hwv]

theorem checkProgram_all_sites_authorized {pr : Program}
    (h : checkProgram pr = true) : ∀ s ∈ pr.sites, siteAuthorized s = true := by
  unfold checkProgram at h
  simp only [Bool.and_eq_true, List.all_eq_true] at h
  exact h.1.2

theorem checkProgram_all_nodes_ok {pr : Program}
    (h : checkProgram pr = true) : ∀ n ∈ pr.nodes, nodeOk pr n = true := by
  unfold checkProgram at h
  simp only [Bool.and_eq_true, List.all_eq_true] at h
  exact h.2

theorem callOk_node_target_exists {pr : Program} {n : Node} {tid : Nat}
    (h : callOk pr n (.node tid) = true) :
    (findNode pr.nodes tid).isSome = true := by
  simpa [callOk] using h

theorem callOk_unsafe_primitive_has_authorized_site {pr : Program} {n : Node}
    {pid : Nat} {p : Primitive} {k : EscapeKind}
    (h : callOk pr n (.prim pid) = true)
    (hp : findPrim pr.prims pid = some p) (hk : p.kind = some k) :
    p.audited = true ∧ p.reason ≠ "" ∧ n.isEscape = true ∧
      ∃ sid s, n.site? = some sid ∧ findSite pr.sites sid = some s ∧
        s.kind = k ∧ siteAuthorized s = true := by
  simp only [callOk] at h
  rw [hp] at h
  by_cases ha : p.audited = true
  · by_cases hr : (p.reason != "") = true
    · have hreason : p.reason ≠ "" := by simpa using hr
      have hpa : primitiveAudited p = true := by
        simp [primitiveAudited, ha, hr]
      simp only [hpa, if_true, hk] at h
      by_cases he : n.isEscape = true
      · simp only [he, if_true] at h
        cases hs : n.site? with
        | none => simp [hs] at h
        | some sid =>
            cases hfs : findSite pr.sites sid with
            | none => simp [hs, hfs] at h
            | some s =>
                simp only [hs, hfs, Bool.and_eq_true, beq_iff_eq] at h
                exact ⟨ha, hreason, he, sid, s, rfl, hfs, h.1, h.2⟩
      · have hefalse : n.isEscape = false := by
          cases n.isEscape <;> simp_all
        simp [hefalse] at h
    · have hpa : primitiveAudited p = false := by
        simp [primitiveAudited, hr]
      simp [hpa] at h
  · have hpa : primitiveAudited p = false := by
      simp [primitiveAudited, ha]
    simp [hpa] at h

theorem checkProgram_unsafe_call_backed_by_audited_site
    {pr : Program} {n : Node} (hacc : checkProgram pr = true)
    (hn : n ∈ pr.nodes)
    {pid : Nat} {p : Primitive} {k : EscapeKind}
    (hmem : Callee.prim pid ∈ n.calls)
    (hp : findPrim pr.prims pid = some p) (hk : p.kind = some k) :
    p.audited = true ∧ p.reason ≠ "" ∧ n.isEscape = true ∧
      ∃ sid s, n.site? = some sid ∧ findSite pr.sites sid = some s ∧
        s.kind = k ∧ siteAuthorized s = true := by
  have hall := checkProgram_all_nodes_ok hacc n hn
  unfold nodeOk at hall
  simp only [Bool.and_eq_true, List.all_eq_true] at hall
  have hc := hall.2 (.prim pid) hmem
  exact callOk_unsafe_primitive_has_authorized_site hc hp hk

theorem safe_node_never_calls_unsafe_primitive
    {pr : Program} {n : Node} (hacc : checkProgram pr = true)
    (hn : n ∈ pr.nodes) (hsafe : n.isEscape = false)
    {pid : Nat} {p : Primitive} {k : EscapeKind}
    (hmem : Callee.prim pid ∈ n.calls)
    (hp : findPrim pr.prims pid = some p) (hk : p.kind = some k) :
    False := by
  obtain ⟨_, _, hesc, _⟩ :=
    checkProgram_unsafe_call_backed_by_audited_site hacc hn hmem hp hk
  rw [hsafe] at hesc
  exact Bool.noConfusion hesc

theorem checkProgram_rejects_unaudited_unsafe_primitive_call
    {pr : Program} {n : Node} (hn : n ∈ pr.nodes)
    {pid : Nat} {p : Primitive} {k : EscapeKind}
    (hmem : Callee.prim pid ∈ n.calls)
    (hp : findPrim pr.prims pid = some p) (hk : p.kind = some k)
    (hunaud : primitiveAudited p = false) :
    checkProgram pr = false := by
  by_cases hacc : checkProgram pr = true
  · obtain ⟨ha, hr, _, _⟩ :=
      checkProgram_unsafe_call_backed_by_audited_site hacc hn hmem hp hk
    have hpa : primitiveAudited p = true := by simp [primitiveAudited, ha, hr]
    rw [hpa] at hunaud
    exact Bool.noConfusion hunaud
  · exact Bool.eq_false_iff.mpr hacc

/-! ## Executable checks -/

private def goodProgram : Program :=
  { entry := 1
    sites := [
      { id := 10, kind := .rawPointer, reason := "audited raw write",
        audited := true, obligation := .proved, waiver := none }
    ]
    prims := [
      { id := 100, kind := some .rawPointer, audited := true,
        reason := "checked raw store wrapper" },
      { id := 200, kind := none, audited := true, reason := "safe print" }
    ]
    nodes := [
      { id := 1, isEscape := false, site? := none,
        calls := [.node 2, .prim 200] },
      { id := 2, isEscape := true, site? := some 10,
        calls := [.prim 100] }
    ] }

private def unauditedPrimProgram : Program :=
  { goodProgram with
    prims := [
      { id := 100, kind := some .rawPointer, audited := false,
        reason := "unreviewed raw store" },
      { id := 200, kind := none, audited := true, reason := "safe print" }
    ] }

private def safeDirectRawProgram : Program :=
  { goodProgram with
    nodes := [
      { id := 1, isEscape := false, site? := none,
        calls := [.prim 100] },
      { id := 2, isEscape := true, site? := some 10, calls := [] }
    ] }

private def badWaiverProgram : Program :=
  { goodProgram with
    sites := [
      { id := 10, kind := .rawPointer, reason := "audited raw write",
        audited := true, obligation := .unproved,
        waiver := some ({ site := 10, justification := "", approved := true } : Waiver) }
    ] }

private def goodWaiverProgram : Program :=
  { goodProgram with
    sites := [
      { id := 10, kind := .rawPointer, reason := "audited raw write",
        audited := true, obligation := .unproved,
        waiver := some ({ site := 10, justification := "reviewed invariant", approved := true } : Waiver) }
    ] }

#guard checkProgram goodProgram
#guard checkProgram goodWaiverProgram
#guard !checkProgram unauditedPrimProgram
#guard !checkProgram safeDirectRawProgram
#guard !checkProgram badWaiverProgram
#guard siteAuthorized goodProgram.sites[0]!
#guard !siteAuthorized badWaiverProgram.sites[0]!
private theorem waiverSample : (Waiver.mk 3 "ok" true).validFor 3 = true := by
  decide

#guard (Waiver.mk 3 "ok" true).validFor 3
#guard !(Waiver.mk 3 "" true).validFor 3
#guard !(Waiver.mk 4 "ok" true).validFor 3

end Lore.Escape
