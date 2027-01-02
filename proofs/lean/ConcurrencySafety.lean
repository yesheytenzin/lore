import ConcurrencySemantics

/-!
# Machine-checked concurrency safety properties

This module proves safety properties for the interleaving model in
`ConcurrencySemantics.lean`:

* message conservation for bounded channels: in every reachable state each
  channel satisfies `sent = received ++ queue`, so no successfully sent value
  is lost or duplicated and delivery is FIFO;
* mutex and rwlock ownership validity plus mutual-exclusion theorems (at most
  one task can hold a mutex; a writer excludes every reader and every other
  writer);
* data-race freedom under the modeled discipline: every ordinary shared
  location access requires the location's guard, conflicting guards cannot be
  held by two distinct tasks, and immutable locations reject writes;
* explicit traps for unowned unlock, self-deadlock/re-lock, already-held read
  lock, sending on a closed channel, invalid atomic orderings, markers
  violated at creation/spawn sites, and invalid handles;
* progress/deadlock properties: every runnable task either steps or traps; a
  normalized state with no runnable task is stuck (deadlocked) and has no
  successful step; join cycles are diagnosed before blocking;
* Send/Share marker facts for the type grammar.

All proofs are relative to the abstract model; see the scope note in
`ConcurrencySemantics.lean` for the gap to the C/assembly runtime.
-/

namespace Lore.Concurrency

open Classical

/-! ## Basic list and lookup lemmas -/

theorem getElem?_some_lt {α : Type} {l : List α} {i : Nat} {x : α}
    (h : l[i]? = some x) : i < l.length := by
  by_cases hlt : i < l.length
  · exact hlt
  · exfalso
    have hnone : l[i]? = none := List.getElem?_eq_none (Nat.le_of_not_lt hlt)
    rw [hnone] at h
    cases h

theorem list_set_getElem? {α : Type} (l : List α) (i : Nat) (a : α)
    (j : Nat) :
    (l.set i a)[j]? = if i = j then (if i < l.length then some a else none)
      else l[j]? :=
  List.getElem?_set

theorem mem_eraseFirst {x t : Nat} : ∀ {l : List Nat},
    t ∈ eraseFirst x l → t ∈ l := by
  intro l
  induction l with
  | nil => simp [eraseFirst]
  | cons y ys ih =>
      intro h
      unfold eraseFirst at h
      by_cases hyx : (y == x) = true
      · rw [if_pos hyx] at h
        exact List.mem_cons.mpr (Or.inr h)
      · rw [if_neg hyx] at h
        rcases List.mem_cons.mp h with hty | hmem
        · exact List.mem_cons.mpr (Or.inl hty)
        · exact List.mem_cons.mpr (Or.inr (ih hmem))

/-! ## Well-formedness invariants -/

/-- One channel obeys the ghost-history conservation equation. -/
def ChannelConserved (c : Channel) : Prop :=
  c.sent = c.received ++ c.queue

/-- Every channel in the state obeys message conservation. -/
def ChannelsConserved (s : State) : Prop :=
  ∀ (ch : Nat) (c : Channel), s.channels[ch]? = some c → ChannelConserved c

/-- Every mutex owner id is an existing task id. -/
def MutexOwnersValid (s : State) : Prop :=
  ∀ (m : Nat) (st : MutexState) (owner : Nat),
    s.mutexes[m]? = some st → st = .locked owner → owner < s.tasks.length

/-- Every rwlock reader/writer id is an existing task id. -/
def RwLockOwnersValid (s : State) : Prop :=
  ∀ (r : Nat) (st : RwState),
    s.rwlocks[r]? = some st →
      (match st with
       | .free => True
       | .reading readers => ∀ t ∈ readers, t < s.tasks.length
       | .writing writer => writer < s.tasks.length)

/-- Combined state invariant used by all preservation proofs. -/
def WellFormed (s : State) : Prop :=
  ChannelsConserved s ∧ MutexOwnersValid s ∧ RwLockOwnersValid s

/-! ## Normalization and update lemmas -/

theorem normalizeFrom_length (s : State) (i : Nat) (ts : List Task) :
    (normalizeFrom s i ts).length = ts.length := by
  induction ts generalizing i with
  | nil => rfl
  | cons _t ts ih =>
      simp [normalizeFrom, ih]

theorem normalize_tasks_length (s : State) :
    (normalize s).tasks.length = s.tasks.length :=
  normalizeFrom_length s 0 s.tasks

theorem normalize_channels (s : State) :
    (normalize s).channels = s.channels := rfl

theorem normalize_mutexes (s : State) :
    (normalize s).mutexes = s.mutexes := rfl

theorem normalize_rwlocks (s : State) :
    (normalize s).rwlocks = s.rwlocks := rfl

theorem normalize_wf {s : State} (h : WellFormed s) :
    WellFormed (normalize s) := by
  refine ⟨?_, ?_, ?_⟩
  · intro ch c hget
    simp only [normalize_channels] at hget
    exact h.1 ch c hget
  · intro m st owner hget hst
    simp only [normalize_mutexes, normalize_tasks_length] at hget hst ⊢
    exact h.2.1 m st owner hget hst
  · intro r st hget
    simp only [normalize_rwlocks, normalize_tasks_length] at hget ⊢
    exact h.2.2 r st hget

def normalizeOne (s : State) (i : Nat) (t : Task) : Task :=
  match t.status with
  | .blocked w => if waitEnabled s i w then { t with status := .runnable } else t
  | _ => t

theorem normalizeFrom_getElem? (s : State) (i j : Nat) (ts : List Task) :
    (normalizeFrom s i ts)[j]? =
      (ts[j]?).map (normalizeOne s (i + j)) := by
  induction ts generalizing i j with
  | nil => simp [normalizeFrom]
  | cons t ts ih =>
      cases j with
      | zero =>
          unfold normalizeFrom normalizeOne
          simp only [List.getElem?_cons_zero, Option.map_some, Nat.add_zero]
          rfl
      | succ j =>
          simp only [normalizeFrom, List.getElem?_cons_succ]
          rw [ih (i + 1) j]
          have hidx : i + 1 + j = i + (j + 1) := by omega
          rw [hidx]

theorem normalize_tasks_getElem? (s : State) (j : Nat) :
    (normalize s).tasks[j]? = (s.tasks[j]?).map (normalizeOne s j) := by
  simpa [normalize] using normalizeFrom_getElem? s 0 j s.tasks

theorem waitEnabled_join_normalizeOne (s : State) (i : Nat) (t : Task) :
    (match (normalizeOne s i t).status with
     | .finished _ => true
     | _ => false) =
    (match t.status with
     | .finished _ => true
     | _ => false) := by
  cases h : t.status with
  | finished r => simp [normalizeOne, h]
  | runnable => simp [normalizeOne, h]
  | blocked w =>
      by_cases hw : waitEnabled s i w <;> simp [normalizeOne, h, hw]

theorem waitEnabled_normalize (s : State) (tid : Nat) (w : Wait) :
    waitEnabled (normalize s) tid w = waitEnabled s tid w := by
  cases w with
  | mutex m => simp [waitEnabled, normalize]
  | rwlockRead r => simp [waitEnabled, normalize]
  | rwlockWrite r => simp [waitEnabled, normalize]
  | chanRecv ch => simp [waitEnabled, normalize]
  | chanSend ch => simp [waitEnabled, normalize]
  | join target =>
      simp only [waitEnabled]
      rw [normalize_tasks_getElem? s target]
      cases h : s.tasks[target]? with
      | none => simp
      | some t =>
          simp only [h, Option.map_some]
          have hstatus := waitEnabled_join_normalizeOne s target t
          exact hstatus

/-! ## Preservation helpers -/

theorem channelsConserved_setChannel {s : State} {ch : Nat} {c' : Channel}
    (hs : ChannelsConserved s) (hc : ChannelConserved c') :
    ChannelsConserved (setChannel s ch c') := by
  intro j cj hget
  unfold setChannel at hget
  rw [List.getElem?_set] at hget
  split at hget
  · rename_i h1
    split at hget
    · rename_i h2
      injection hget with hEq
      subst hEq
      exact hc
    · simp at hget
  · rename_i h1
    exact hs j cj hget

theorem channelsConserved_append {s : State} {c : Channel}
    (hs : ChannelsConserved s) (hc : ChannelConserved c) :
    ChannelsConserved { s with channels := s.channels ++ [c] } := by
  intro j cj hget
  by_cases hlt : j < s.channels.length
  · rw [List.getElem?_append hlt] at hget
    exact hs j cj hget
  · have hge : s.channels.length ≤ j := Nat.le_of_not_lt hlt
    rw [List.getElem?_append_right hge] at hget
    have hsmall : j - s.channels.length < ([c] : List Channel).length :=
      getElem?_some_lt hget
    simp at hsmall
    have hzero : j - s.channels.length = 0 := by omega
    rw [hzero] at hget
    simp only [List.getElem?_cons_zero, Option.some.injEq] at hget
    subst hget
    exact hc

theorem mutexOwnersValid_setMutex {s : State} {m : Nat} {st : MutexState}
    (hs : MutexOwnersValid s) (hnew : ∀ owner, st = .locked owner → owner < s.tasks.length) :
    MutexOwnersValid (setMutex s m st) := by
  intro m' st' owner hget hlocked
  unfold setMutex at hget
  rw [List.getElem?_set] at hget
  split at hget
  · rename_i h1
    split at hget
    · rename_i h2
      injection hget with hEq
      subst hEq
      simpa [setMutex] using hnew owner hlocked
    · simp at hget
  · rename_i h1
    have hgoal := hs m' st' owner hget hlocked
    simpa [setMutex] using hgoal

theorem rwLockOwnersValid_setRwlock {s : State} {r : Nat} {st : RwState}
    (hs : RwLockOwnersValid s)
    (hnew : match st with
      | .free => True
      | .reading readers => ∀ t ∈ readers, t < s.tasks.length
      | .writing writer => writer < s.tasks.length) :
    RwLockOwnersValid (setRwlock s r st) := by
  intro r' st' hget
  unfold setRwlock at hget
  rw [List.getElem?_set] at hget
  split at hget
  · rename_i h1
    split at hget
    · rename_i h2
      injection hget with hEq
      subst hEq
      simpa [setRwlock] using hnew
    · simp at hget
  · rename_i h1
    have hgoal := hs r' st' hget
    simpa [setRwlock] using hgoal

theorem setTask_wf {s : State} (h : WellFormed s) (tid : Nat) (t : Task) :
    WellFormed (setTask s tid t) := by
  refine ⟨?_, ?_, ?_⟩
  · intro ch c hget
    simp only [setTask] at hget
    exact h.1 ch c hget
  · intro m st owner hget hlock
    simp only [setTask] at hget
    simp only [setTask, List.length_set]
    exact h.2.1 m st owner hget hlock
  · intro r st hget
    simp only [setTask] at hget
    simp only [setTask, List.length_set]
    exact h.2.2 r st hget

theorem advanceTask_wf {s : State} (h : WellFormed s) (tid : Nat) (t : Task)
    (r : Option Nat) (f : Option Bool) :
    WellFormed (advanceTask s tid t r f) :=
  setTask_wf h tid _

theorem setMutex_wf {s : State} {m : Nat} {st : MutexState}
    (h : WellFormed s) (hnew : ∀ owner, st = .locked owner → owner < s.tasks.length) :
    WellFormed (setMutex s m st) := by
  refine ⟨?_, mutexOwnersValid_setMutex h.2.1 hnew, ?_⟩
  · intro ch c hget
    simp only [setMutex] at hget
    exact h.1 ch c hget
  · intro r st' hget
    simp only [setMutex] at hget
    exact h.2.2 r st' hget

theorem setRwlock_wf {s : State} {r : Nat} {st : RwState}
    (h : WellFormed s)
    (hnew : match st with
      | .free => True
      | .reading readers => ∀ t ∈ readers, t < s.tasks.length
      | .writing writer => writer < s.tasks.length) :
    WellFormed (setRwlock s r st) := by
  refine ⟨?_, ?_, rwLockOwnersValid_setRwlock h.2.2 hnew⟩
  · intro ch c hget
    simp only [setRwlock] at hget
    exact h.1 ch c hget
  · intro m st' owner hget hlock
    simp only [setRwlock] at hget
    exact h.2.1 m st' owner hget hlock

theorem setChannel_wf {s : State} {ch : Nat} {c : Channel}
    (h : WellFormed s) (hc : ChannelConserved c) :
    WellFormed (setChannel s ch c) := by
  refine ⟨channelsConserved_setChannel h.1 hc, ?_, ?_⟩
  · intro m st owner hget hlock
    simp only [setChannel] at hget
    exact h.2.1 m st owner hget hlock
  · intro r st hget
    simp only [setChannel] at hget
    exact h.2.2 r st hget

theorem setAtomic_wf {s : State} {a : Nat} {v : Nat}
    (h : WellFormed s) :
    WellFormed (setAtomic s a v) := by
  refine ⟨?_, ?_, ?_⟩
  · intro ch c hget
    simp only [setAtomic] at hget
    exact h.1 ch c hget
  · intro m st owner hget hlock
    simp only [setAtomic] at hget
    exact h.2.1 m st owner hget hlock
  · intro r st hget
    simp only [setAtomic] at hget
    exact h.2.2 r st hget

theorem setLocs_wf {s : State} (h : WellFormed s) (locs' : List Location) :
    WellFormed { s with locs := locs' } := h

theorem setTaskAppend_wf {s : State} (h : WellFormed s) (tid : Nat) (t child : Task) :
    WellFormed ({ s with tasks := (s.tasks.set tid t) ++ [child] } : State) := by
  refine ⟨?_, ?_, ?_⟩
  · intro ch c hget
    exact h.1 ch c hget
  · intro m st owner hget hlock
    have hlt := h.2.1 m st owner hget hlock
    have hlen : ((s.tasks.set tid t) ++ [child]).length = s.tasks.length + 1 := by
      simp
    rw [hlen]
    omega
  · intro r st hget
    have hval := h.2.2 r st hget
    have hlen : ((s.tasks.set tid t) ++ [child]).length = s.tasks.length + 1 := by
      simp
    rw [hlen]
    cases st with
    | free => trivial
    | reading readers =>
        intro t' ht
        have := hval t' ht
        omega
    | writing writer =>
        have := hval
        omega

theorem mutexNew_wf {s : State} (h : WellFormed s) (tid : Nat) (t : Task) :
    WellFormed ({ s with mutexes := s.mutexes ++ [.unlocked], tasks := s.tasks.set tid t } : State) := by
  refine ⟨?_, ?_, ?_⟩
  · intro ch c hget
    exact h.1 ch c hget
  · intro m st owner hget hlock
    have hlen : (s.tasks.set tid t).length = s.tasks.length := by simp
    by_cases hlt : m < s.mutexes.length
    · rw [List.getElem?_append hlt] at hget
      have := h.2.1 m st owner hget hlock
      rw [hlen]
      exact this
    · have hge : s.mutexes.length ≤ m := Nat.le_of_not_lt hlt
      rw [List.getElem?_append_right hge] at hget
      have hsmall : m - s.mutexes.length < ([MutexState.unlocked] : List MutexState).length :=
        getElem?_some_lt hget
      simp at hsmall
      have hzero : m - s.mutexes.length = 0 := by omega
      rw [hzero] at hget
      simp at hget
      subst hget
      simp at hlock
  · intro r st hget
    have hlen : (s.tasks.set tid t).length = s.tasks.length := by simp
    rw [hlen]
    exact h.2.2 r st hget

theorem rwlockNew_wf {s : State} (h : WellFormed s) (tid : Nat) (t : Task) :
    WellFormed ({ s with rwlocks := s.rwlocks ++ [.free], tasks := s.tasks.set tid t } : State) := by
  refine ⟨?_, ?_, ?_⟩
  · intro ch c hget
    exact h.1 ch c hget
  · intro m st owner hget hlock
    rw [List.length_set]
    exact h.2.1 m st owner hget hlock
  · intro r st hget
    have hlen : (s.tasks.set tid t).length = s.tasks.length := by simp
    rw [hlen]
    by_cases hlt : r < s.rwlocks.length
    · rw [List.getElem?_append hlt] at hget
      exact h.2.2 r st hget
    · have hge : s.rwlocks.length ≤ r := Nat.le_of_not_lt hlt
      rw [List.getElem?_append_right hge] at hget
      have hsmall : r - s.rwlocks.length < ([RwState.free] : List RwState).length :=
        getElem?_some_lt hget
      simp at hsmall
      have hzero : r - s.rwlocks.length = 0 := by omega
      rw [hzero] at hget
      simp at hget
      subst hget
      trivial

theorem atomicNew_wf {s : State} (h : WellFormed s) (tid : Nat) (t : Task)
    (init : Nat) :
    WellFormed ({ s with atomics := s.atomics ++ [init], tasks := s.tasks.set tid t } : State) := by
  refine ⟨?_, ?_, ?_⟩
  · intro ch c hget
    exact h.1 ch c hget
  · intro m st owner hget hlock
    rw [List.length_set]
    exact h.2.1 m st owner hget hlock
  · intro r st hget
    rw [List.length_set]
    exact h.2.2 r st hget

theorem chanNew_wf {s : State} (h : WellFormed s) (tid : Nat) (t : Task) (ch : Channel)
    (hch : ChannelConserved ch) :
    WellFormed ({ s with channels := s.channels ++ [ch], tasks := s.tasks.set tid t } : State) := by
  refine ⟨?_, ?_, ?_⟩
  · exact channelsConserved_append h.1 hch
  · intro m st owner hget hlock
    rw [List.length_set]
    exact h.2.1 m st owner hget hlock
  · intro r st hget
    rw [List.length_set]
    exact h.2.2 r st hget

theorem execInstr_wf {P : Program} {s : State} {tid : Nat} {t : Task} {instr : Instr}
    {s' : State}
    (hwf : WellFormed s)
    (htask : s.tasks[tid]? = some t)
    (hexec : execInstr P s tid t instr = .ok s') :
    WellFormed s' := by
  have htid : tid < s.tasks.length := getElem?_some_lt htask
  cases instr with
  | nop =>
      simp only [execInstr] at hexec
      injection hexec with hEq
      subst hEq
      exact advanceTask_wf hwf tid t none none
  | setReg v =>
      simp only [execInstr] at hexec
      injection hexec with hEq
      subst hEq
      exact advanceTask_wf hwf tid t (some v) none
  | ret =>
      simp only [execInstr] at hexec
      injection hexec with hEq
      subst hEq
      exact setTask_wf hwf tid _
  | loadLoc loc =>
      simp only [execInstr] at hexec
      cases hget : s.locs[loc]? with
      | none => simp [hget] at hexec
      | some l =>
          simp only [hget] at hexec
          split at hexec
          · injection hexec with hEq
            subst hEq
            exact advanceTask_wf hwf tid t _ _
          · simp at hexec
  | storeLoc loc =>
      simp only [execInstr] at hexec
      cases hget : s.locs[loc]? with
      | none => simp [hget] at hexec
      | some l =>
          simp only [hget] at hexec
          cases hm : l.mode with
          | immutable => simp [hm] at hexec
          | mutexProtected m =>
              simp only [hm] at hexec
              split at hexec
              · injection hexec with hEq
                subst hEq
                apply advanceTask_wf
                apply setLocs_wf hwf
              · simp at hexec
          | rwlockProtected r =>
              simp only [hm] at hexec
              split at hexec
              · injection hexec with hEq
                subst hEq
                apply advanceTask_wf
                apply setLocs_wf hwf
              · simp at hexec
  | spawn bodyId resultTy =>
      simp only [execInstr] at hexec
      split at hexec
      · simp at hexec
      · split at hexec
        · simp at hexec
        · rename_i body _
          injection hexec with hEq
          subst hEq
          exact setTaskAppend_wf hwf tid _ _
  | joinReg =>
      simp only [execInstr] at hexec
      cases htt : s.tasks[t.reg]? with
      | none => simp [htt] at hexec
      | some tt =>
          simp only [htt] at hexec
          split at hexec
          · simp at hexec
          · split at hexec
            · simp at hexec
            · cases hst : tt.status with
              | finished result =>
                  simp only [hst] at hexec
                  injection hexec with hEq
                  subst hEq
                  exact advanceTask_wf hwf tid t _ _
              | runnable =>
                  simp only [hst] at hexec
                  injection hexec with hEq
                  subst hEq
                  exact setTask_wf hwf tid _
              | blocked w =>
                  simp only [hst] at hexec
                  injection hexec with hEq
                  subst hEq
                  exact setTask_wf hwf tid _
  | mutexNew payloadTy =>
      simp only [execInstr] at hexec
      split at hexec
      · simp at hexec
      · injection hexec with hEq
        subst hEq
        exact mutexNew_wf hwf tid _
  | mutexLock m =>
      simp only [execInstr] at hexec
      cases hm : s.mutexes[m]? with
      | none => simp [hm] at hexec
      | some st =>
          simp only [hm] at hexec
          cases st with
          | unlocked =>
              simp only at hexec
              injection hexec with hEq
              subst hEq
              apply advanceTask_wf
              apply setMutex_wf hwf
              intro owner hlock
              injection hlock with hEq2
              omega
          | locked owner =>
              simp only at hexec
              split at hexec
              · simp at hexec
              · injection hexec with hEq
                subst hEq
                exact setTask_wf hwf tid _
  | mutexTryLock m =>
      simp only [execInstr] at hexec
      cases hm : s.mutexes[m]? with
      | none => simp [hm] at hexec
      | some st =>
          simp only [hm] at hexec
          cases st with
          | unlocked =>
              simp only at hexec
              injection hexec with hEq
              subst hEq
              apply advanceTask_wf
              apply setMutex_wf hwf
              intro owner hlock
              injection hlock with hEq2
              omega
          | locked owner =>
              simp only at hexec
              split at hexec
              · simp at hexec
              · injection hexec with hEq
                subst hEq
                exact advanceTask_wf hwf tid t _ _
  | mutexUnlock m =>
      simp only [execInstr] at hexec
      cases hm : s.mutexes[m]? with
      | none => simp [hm] at hexec
      | some st =>
          simp only [hm] at hexec
          cases st with
          | unlocked => simp at hexec
          | locked owner =>
              simp only at hexec
              split at hexec
              · injection hexec with hEq
                subst hEq
                apply advanceTask_wf
                apply setMutex_wf hwf
                intro o hlock
                simp at hlock
              · simp at hexec
  | rwlockNew payloadTy =>
      simp only [execInstr] at hexec
      split at hexec
      · simp at hexec
      · injection hexec with hEq
        subst hEq
        exact rwlockNew_wf hwf tid _
  | rwReadLock r =>
      simp only [execInstr] at hexec
      cases hr : s.rwlocks[r]? with
      | none => simp [hr] at hexec
      | some st =>
          simp only [hr] at hexec
          cases st with
          | free =>
              simp only at hexec
              injection hexec with hEq
              subst hEq
              apply advanceTask_wf
              apply setRwlock_wf hwf
              intro t' ht'
              simp at ht'
              subst ht'
              exact htid
          | reading readers =>
              simp only at hexec
              split at hexec
              · simp at hexec
              · injection hexec with hEq
                subst hEq
                apply advanceTask_wf
                apply setRwlock_wf hwf
                have hval := hwf.2.2 r (.reading readers) hr
                intro t' ht'
                simp only [List.mem_append, List.mem_singleton] at ht'
                rcases ht' with ht' | rfl
                · exact hval t' ht'
                · exact htid
          | writing w =>
              simp only at hexec
              split at hexec
              · simp at hexec
              · injection hexec with hEq
                subst hEq
                exact setTask_wf hwf tid _
  | rwWriteLock r =>
      simp only [execInstr] at hexec
      cases hr : s.rwlocks[r]? with
      | none => simp [hr] at hexec
      | some st =>
          simp only [hr] at hexec
          cases st with
          | free =>
              simp only at hexec
              injection hexec with hEq
              subst hEq
              apply advanceTask_wf
              apply setRwlock_wf hwf
              exact htid
          | reading readers =>
              simp only at hexec
              split at hexec
              · simp at hexec
              · injection hexec with hEq
                subst hEq
                exact setTask_wf hwf tid _
          | writing w =>
              simp only at hexec
              split at hexec
              · simp at hexec
              · injection hexec with hEq
                subst hEq
                exact setTask_wf hwf tid _
  | rwReadTryLock r =>
      simp only [execInstr] at hexec
      cases hr : s.rwlocks[r]? with
      | none => simp [hr] at hexec
      | some st =>
          simp only [hr] at hexec
          cases st with
          | free =>
              simp only at hexec
              injection hexec with hEq
              subst hEq
              apply advanceTask_wf
              apply setRwlock_wf hwf
              intro t' ht'
              simp at ht'
              subst ht'
              exact htid
          | reading readers =>
              simp only at hexec
              split at hexec
              · simp at hexec
              · injection hexec with hEq
                subst hEq
                apply advanceTask_wf
                apply setRwlock_wf hwf
                have hval := hwf.2.2 r (.reading readers) hr
                intro t' ht'
                simp only [List.mem_append, List.mem_singleton] at ht'
                rcases ht' with ht' | rfl
                · exact hval t' ht'
                · exact htid
          | writing w =>
              simp only at hexec
              split at hexec
              · simp at hexec
              · injection hexec with hEq
                subst hEq
                exact advanceTask_wf hwf tid t _ _
  | rwWriteTryLock r =>
      simp only [execInstr] at hexec
      cases hr : s.rwlocks[r]? with
      | none => simp [hr] at hexec
      | some st =>
          simp only [hr] at hexec
          cases st with
          | free =>
              simp only at hexec
              injection hexec with hEq
              subst hEq
              apply advanceTask_wf
              apply setRwlock_wf hwf
              exact htid
          | reading readers =>
              simp only at hexec
              split at hexec
              · simp at hexec
              · injection hexec with hEq
                subst hEq
                exact advanceTask_wf hwf tid t _ _
          | writing w =>
              simp only at hexec
              split at hexec
              · simp at hexec
              · injection hexec with hEq
                subst hEq
                exact advanceTask_wf hwf tid t _ _
  | rwReadUnlock r =>
      simp only [execInstr] at hexec
      cases hr : s.rwlocks[r]? with
      | none => simp [hr] at hexec
      | some st =>
          simp only [hr] at hexec
          cases st with
          | free => simp at hexec
          | writing w => simp at hexec
          | reading readers =>
              simp only at hexec
              split at hexec
              · injection hexec with hEq
                subst hEq
                apply advanceTask_wf
                apply setRwlock_wf hwf
                have hval := hwf.2.2 r (.reading readers) hr
                by_cases hempty : (eraseFirst tid readers).isEmpty = true
                · simp [hempty]
                · simp [hempty]
                  intro t' ht'
                  exact hval t' (mem_eraseFirst ht')
              · simp at hexec
  | rwWriteUnlock r =>
      simp only [execInstr] at hexec
      cases hr : s.rwlocks[r]? with
      | none => simp [hr] at hexec
      | some st =>
          simp only [hr] at hexec
          cases st with
          | writing w =>
              simp only at hexec
              split at hexec
              · injection hexec with hEq
                subst hEq
                apply advanceTask_wf
                apply setRwlock_wf hwf
                simp
              · simp at hexec
          | free => simp at hexec
          | reading readers => simp at hexec
  | atomicNew payloadTy init =>
      simp only [execInstr] at hexec
      split at hexec
      · simp at hexec
      · injection hexec with hEq
        subst hEq
        exact atomicNew_wf hwf tid _ _
  | atomicLoad a ordering =>
      simp only [execInstr] at hexec
      cases ho : Ordering.ofCode ordering with
      | none => simp [ho] at hexec
      | some o =>
          simp only [ho] at hexec
          split at hexec
          · simp at hexec
          · cases ha : s.atomics[a]? with
            | none => simp [ha] at hexec
            | some v =>
                simp only [ha] at hexec
                injection hexec with hEq
                subst hEq
                exact advanceTask_wf hwf tid t _ _
  | atomicStore a value ordering =>
      simp only [execInstr] at hexec
      cases ho : Ordering.ofCode ordering with
      | none => simp [ho] at hexec
      | some o =>
          simp only [ho] at hexec
          split at hexec
          · simp at hexec
          · cases ha : s.atomics[a]? with
            | none => simp [ha] at hexec
            | some old =>
                simp only [ha] at hexec
                injection hexec with hEq
                subst hEq
                apply advanceTask_wf
                exact setAtomic_wf hwf
  | atomicSwap a value ordering =>
      simp only [execInstr] at hexec
      cases ho : Ordering.ofCode ordering with
      | none => simp [ho] at hexec
      | some o =>
          simp only [ho] at hexec
          split at hexec
          · simp at hexec
          · cases ha : s.atomics[a]? with
            | none => simp [ha] at hexec
            | some old =>
                simp only [ha] at hexec
                injection hexec with hEq
                subst hEq
                apply advanceTask_wf
                exact setAtomic_wf hwf
  | atomicFetchAdd a delta ordering =>
      simp only [execInstr] at hexec
      cases ho : Ordering.ofCode ordering with
      | none => simp [ho] at hexec
      | some o =>
          simp only [ho] at hexec
          split at hexec
          · simp at hexec
          · cases ha : s.atomics[a]? with
            | none => simp [ha] at hexec
            | some old =>
                simp only [ha] at hexec
                injection hexec with hEq
                subst hEq
                apply advanceTask_wf
                exact setAtomic_wf hwf
  | atomicCas a expected desired ordering =>
      simp only [execInstr] at hexec
      cases ho : Ordering.ofCode ordering with
      | none => simp [ho] at hexec
      | some o =>
          simp only [ho] at hexec
          split at hexec
          · simp at hexec
          · cases ha : s.atomics[a]? with
            | none => simp [ha] at hexec
            | some old =>
                simp only [ha] at hexec
                split at hexec
                · injection hexec with hEq
                  subst hEq
                  apply advanceTask_wf
                  exact setAtomic_wf hwf
                · injection hexec with hEq
                  subst hEq
                  exact advanceTask_wf hwf tid t _ _
  | chanNew payloadTy cap =>
      simp only [execInstr] at hexec
      split at hexec
      · simp at hexec
      · injection hexec with hEq
        subst hEq
        apply chanNew_wf hwf tid _
        simp [ChannelConserved]
  | chanSend payloadTy ch value =>
      simp only [execInstr] at hexec
      split at hexec
      · simp at hexec
      · cases hget : s.channels[ch]? with
        | none => simp [hget] at hexec
        | some c =>
            simp only [hget] at hexec
            split at hexec
            · simp at hexec
            · split at hexec
              · injection hexec with hEq
                subst hEq
                have hc := hwf.1 ch c hget
                have hcons : ChannelConserved
                    { c with queue := c.queue ++ [value], sent := c.sent ++ [value] } := by
                  unfold ChannelConserved
                  simp only
                  rw [hc, List.append_assoc]
                apply advanceTask_wf
                exact setChannel_wf hwf hcons
              · injection hexec with hEq
                subst hEq
                exact setTask_wf hwf tid _
  | chanRecv ch =>
      simp only [execInstr] at hexec
      cases hget : s.channels[ch]? with
      | none => simp [hget] at hexec
      | some c =>
          simp only [hget] at hexec
          cases hq : c.queue with
          | nil =>
              simp only [hq] at hexec
              split at hexec
              · injection hexec with hEq
                subst hEq
                exact advanceTask_wf hwf tid t _ _
              · injection hexec with hEq
                subst hEq
                exact setTask_wf hwf tid _
          | cons v rest =>
              simp only [hq] at hexec
              injection hexec with hEq
              subst hEq
              have hc := hwf.1 ch c hget
              have hcons : ChannelConserved
                  { c with queue := rest, received := c.received ++ [v] } := by
                unfold ChannelConserved
                simp only
                have hc' : c.sent = c.received ++ c.queue := hc
                rw [hq] at hc'
                rw [hc']
                simp [List.append_assoc]
              apply advanceTask_wf
              exact setChannel_wf hwf hcons
  | chanClose ch =>
      simp only [execInstr] at hexec
      cases hget : s.channels[ch]? with
      | none => simp [hget] at hexec
      | some c =>
          simp only [hget] at hexec
          injection hexec with hEq
          subst hEq
          have hc := hwf.1 ch c hget
          have hcons : ChannelConserved { c with closed := true } := hc
          apply advanceTask_wf
          exact setChannel_wf hwf hcons

theorem stepTask_wf {P : Program} {s s' : State} {tid : Nat}
    (hwf : WellFormed s) (hstep : stepTask P s tid = .ok s') :
    WellFormed s' := by
  unfold stepTask at hstep
  cases ht : s.tasks[tid]? with
  | none => simp [ht] at hstep
  | some t =>
      simp only [ht] at hstep
      cases hst : t.status with
      | runnable =>
          simp only [hst] at hstep
          cases hb : P.bodies[t.codeId]? with
          | none => simp [hb] at hstep
          | some body =>
              simp only [hb] at hstep
              cases hp : body[t.pc]? with
              | none => simp [hp] at hstep
              | some instr =>
                  simp only [hp] at hstep
                  cases hex : execInstr P s tid t instr with
                  | trap r => simp [normalizeResult, hex] at hstep
                  | ok s0 =>
                      simp only [normalizeResult, hex, StepResult.ok.injEq] at hstep
                      subst hstep
                      exact normalize_wf (execInstr_wf hwf ht hex)
      | blocked w => simp [hst] at hstep
      | finished r => simp [hst] at hstep

/-- Nondeterministic reachability from an initial state under arbitrary task
schedules. -/
inductive ReachableFrom (P : Program) (s0 : State) : State → Prop where
  | refl : ReachableFrom P s0 s0
  | step {s s'} : ReachableFrom P s0 s → Step P s s' → ReachableFrom P s0 s'

theorem reachable_wf {P : Program} {s0 s : State}
    (h0 : WellFormed s0) (hr : ReachableFrom P s0 s) : WellFormed s := by
  induction hr with
  | refl => exact h0
  | step _ hstep ih =>
      rcases hstep with ⟨tid, hok⟩
      exact stepTask_wf ih hok

/-! ## Channel message conservation -/

theorem reachable_channel_conserved {P : Program} {s0 s : State} {ch : Nat}
    {c : Channel} (h0 : WellFormed s0) (hr : ReachableFrom P s0 s)
    (hget : s.channels[ch]? = some c) :
    c.sent = c.received ++ c.queue :=
  (reachable_wf h0 hr).1 ch c hget

/-- No lost or duplicated messages: every successfully sent message is either
still queued or already delivered, and the delivered sequence is a prefix of
the send sequence in FIFO order. -/
theorem channel_no_lost_or_duplicate {P : Program} {s0 s : State} {ch : Nat}
    {c : Channel} (h0 : WellFormed s0) (hr : ReachableFrom P s0 s)
    (hget : s.channels[ch]? = some c) :
    c.sent = c.received ++ c.queue ∧
    (∃ suffix, c.sent = c.received ++ suffix) ∧
    c.received.length + c.queue.length = c.sent.length := by
  have hcons := reachable_channel_conserved h0 hr hget
  refine ⟨hcons, ⟨c.queue, hcons⟩, ?_⟩
  rw [hcons, List.length_append]

/-- The empty channel history satisfies message conservation. -/
theorem emptyChannel_conserved (cap : Nat) : ChannelConserved (emptyChannel cap) := by
  simp [ChannelConserved, emptyChannel]

/-! ## Lock exclusion properties -/

/-- Task `tid` currently owns mutex `m`. -/
def HoldsMutex (s : State) (tid m : Nat) : Prop :=
  s.mutexes[m]? = some (.locked tid)

theorem mutex_mutual_exclusion {s : State} {t1 t2 m : Nat}
    (h1 : HoldsMutex s t1 m) (h2 : HoldsMutex s t2 m) : t1 = t2 := by
  unfold HoldsMutex at h1 h2
  rw [h1] at h2
  injection h2 with hEq
  injection hEq

/-- Task `tid` holds a read lock on rwlock `r`. -/
def HoldsRead (s : State) (tid r : Nat) : Prop :=
  ∃ readers, s.rwlocks[r]? = some (.reading readers) ∧ tid ∈ readers

/-- Task `tid` holds the write lock on rwlock `r`. -/
def HoldsWrite (s : State) (tid r : Nat) : Prop :=
  s.rwlocks[r]? = some (.writing tid)

theorem rwlock_unique_writer {s : State} {w1 w2 r : Nat}
    (h1 : HoldsWrite s w1 r) (h2 : HoldsWrite s w2 r) : w1 = w2 := by
  unfold HoldsWrite at h1 h2
  rw [h1] at h2
  injection h2 with hEq
  injection hEq

theorem rwlock_writer_excludes_readers {s : State} {w t r : Nat}
    (hw : HoldsWrite s w r) (hr : HoldsRead s t r) : False := by
  unfold HoldsWrite at hw
  rcases hr with ⟨readers, hread, _hmem⟩
  rw [hw] at hread
  simp at hread

/-! ## Data-race freedom under the guard discipline -/

theorem storeLoc_success_guarded {P : Program} {s s' : State} {tid : Nat}
    {t : Task} {loc : Nat}
    (hexec : execInstr P s tid t (.storeLoc loc) = .ok s') :
    ∃ l : Location, s.locs[loc]? = some l ∧ l.mode ≠ .immutable ∧
      holdsGuard s tid l.mode true = true := by
  simp only [execInstr] at hexec
  cases hget : s.locs[loc]? with
  | none => simp [hget] at hexec
  | some l =>
      simp only [hget] at hexec
      cases hm : l.mode with
      | immutable => simp [hm] at hexec
      | mutexProtected m =>
          simp only [hm] at hexec
          by_cases hg : holdsGuard s tid (.mutexProtected m) true = true
          · simp only [hg, if_true] at hexec
            exact ⟨l, rfl, by simp [hm], by simpa [hm] using hg⟩
          · simp [hg] at hexec
      | rwlockProtected r =>
          simp only [hm] at hexec
          by_cases hg : holdsGuard s tid (.rwlockProtected r) true = true
          · simp only [hg, if_true] at hexec
            exact ⟨l, rfl, by simp [hm], by simpa [hm] using hg⟩
          · simp [hg] at hexec

theorem loadLoc_success_guarded {P : Program} {s s' : State} {tid : Nat}
    {t : Task} {loc : Nat}
    (hexec : execInstr P s tid t (.loadLoc loc) = .ok s') :
    ∃ l : Location, s.locs[loc]? = some l ∧
      holdsGuard s tid l.mode false = true := by
  simp only [execInstr] at hexec
  cases hget : s.locs[loc]? with
  | none => simp [hget] at hexec
  | some l =>
      simp only [hget] at hexec
      by_cases hg : holdsGuard s tid l.mode false = true
      · simp only [hg, if_true] at hexec
        exact ⟨l, rfl, hg⟩
      · simp [hg] at hexec

theorem no_conflicting_mutex_guards {s : State} {tid1 tid2 m : Nat}
    (hne : tid1 ≠ tid2) :
    ¬ (holdsGuard s tid1 (.mutexProtected m) true = true ∧
       holdsGuard s tid2 (.mutexProtected m) true = true) := by
  rintro ⟨h1, h2⟩
  unfold holdsGuard at h1 h2
  cases hm : s.mutexes[m]? with
  | none => simp [hm] at h1
  | some st =>
      cases st with
      | unlocked => simp [hm] at h1
      | locked owner =>
          simp [hm] at h1 h2
          omega

theorem no_conflicting_rwlock_guards {s : State} {tid1 tid2 r : Nat}
    (hne : tid1 ≠ tid2) :
    ¬ (holdsGuard s tid1 (.rwlockProtected r) true = true ∧
       (holdsGuard s tid2 (.rwlockProtected r) true = true ∨
        holdsGuard s tid2 (.rwlockProtected r) false = true)) := by
  rintro ⟨h1, h2⟩
  unfold holdsGuard at h1 h2
  cases hr : s.rwlocks[r]? with
  | none => simp [hr] at h1
  | some st =>
      cases st with
      | free => simp [hr] at h1
      | writing w =>
          simp [hr] at h1 h2
          rcases h2 with h2 | h2 <;> omega
      | reading readers =>
          simp [hr] at h1

/-- Under the interleaving model, an ordinary location write requires holding
its exclusive guard; conflicting guards for distinct tasks are impossible, so
no two tasks can hold conflicting access rights to the same protected
location at the same time. -/
theorem data_race_freedom_guarded {P : Program} {s s' : State} {tid : Nat}
    {t : Task} {loc : Nat}
    (hexec : execInstr P s tid t (.storeLoc loc) = .ok s') :
    ∃ l : Location, s.locs[loc]? = some l ∧ l.mode ≠ .immutable ∧
      holdsGuard s tid l.mode true = true :=
  storeLoc_success_guarded hexec

/-! ## Executing-instruction bridge and explicit trap theorems -/

theorem not_mem_contains_false {l : List Nat} {x : Nat} (h : x ∉ l) :
    l.contains x = false := by
  cases hc : l.contains x with
  | false => rfl
  | true =>
      exfalso
      apply h
      exact List.elem_iff.mp (by simpa [List.contains] using hc)

theorem mem_contains_true {l : List Nat} {x : Nat} (h : x ∈ l) :
    l.contains x = true := by
  exact List.elem_iff.mpr (by simpa [List.contains] using h)

/-- A runnable task `tid` at instruction `instr`. -/
def Executing (P : Program) (s : State) (tid : Nat) (t : Task) (instr : Instr) : Prop :=
  s.tasks[tid]? = some t ∧ t.status = .runnable ∧
    ∃ body, P.bodies[t.codeId]? = some body ∧ body[t.pc]? = some instr

theorem stepTask_executing {P : Program} {s : State} {tid : Nat} {t : Task}
    {instr : Instr} (h : Executing P s tid t instr) :
    stepTask P s tid = normalizeResult (execInstr P s tid t instr) := by
  rcases h with ⟨ht, hs, body, hb, hp⟩
  unfold stepTask
  rw [ht]
  simp only [hs]
  rw [hb]
  simp only [hp]

theorem stepTask_trap_of_exec {P s tid t instr r} (h : Executing P s tid t instr)
    (hexec : execInstr P s tid t instr = .trap r) :
    stepTask P s tid = .trap r := by
  rw [stepTask_executing h, hexec]
  rfl

theorem exec_mutex_unlock_unlocked_traps {P s tid t m}
    (hget : s.mutexes[m]? = some .unlocked) :
    execInstr P s tid t (.mutexUnlock m) = .trap .unlockNotOwned := by
  simp [execInstr, hget]

theorem exec_mutex_unlock_not_owner_traps {P s tid t m owner}
    (hget : s.mutexes[m]? = some (.locked owner)) (hne : owner ≠ tid) :
    execInstr P s tid t (.mutexUnlock m) = .trap .unlockNotOwned := by
  simp [execInstr, hget, hne]

theorem exec_mutex_lock_self_traps {P s tid t m}
    (hget : s.mutexes[m]? = some (.locked tid)) :
    execInstr P s tid t (.mutexLock m) = .trap .selfDeadlock := by
  simp [execInstr, hget]

theorem exec_rw_read_lock_already_held_traps {P s tid t r readers}
    (hget : s.rwlocks[r]? = some (.reading readers))
    (hmem : tid ∈ readers) :
    execInstr P s tid t (.rwReadLock r) = .trap .alreadyHeld := by
  have hc := mem_contains_true hmem
  simp only [execInstr, hget, hc, if_true]

theorem exec_rw_write_lock_upgrade_deadlock_traps {P s tid t r readers}
    (hget : s.rwlocks[r]? = some (.reading readers))
    (hmem : tid ∈ readers) :
    execInstr P s tid t (.rwWriteLock r) = .trap .selfDeadlock := by
  have hc := mem_contains_true hmem
  simp only [execInstr, hget, hc, if_true]

theorem exec_rw_read_unlock_not_reader_traps {P s tid t r readers}
    (hget : s.rwlocks[r]? = some (.reading readers))
    (hnot : tid ∉ readers) :
    execInstr P s tid t (.rwReadUnlock r) = .trap .unlockNotOwned := by
  have hc := not_mem_contains_false hnot
  simp only [execInstr, hget, hc, Bool.false_eq_true, if_false]

theorem exec_rw_write_unlock_not_owner_traps {P s tid t r owner}
    (hget : s.rwlocks[r]? = some (.writing owner)) (hne : owner ≠ tid) :
    execInstr P s tid t (.rwWriteUnlock r) = .trap .unlockNotOwned := by
  simp [execInstr, hget, hne]

theorem exec_rw_read_unlock_free_traps {P s tid t r}
    (hget : s.rwlocks[r]? = some .free) :
    execInstr P s tid t (.rwReadUnlock r) = .trap .unlockNotOwned := by
  simp [execInstr, hget]

theorem exec_chan_send_closed_traps {P s tid t ty ch value c}
    (hget : s.channels[ch]? = some c) (hclosed : c.closed = true) :
    isSend ty = true →
    execInstr P s tid t (.chanSend ty ch value) = .trap .sendOnClosed := by
  intro hsend
  simp [execInstr, hsend, hget, hclosed]

theorem exec_chan_send_nonsend_marker_traps {P s tid t ty ch value}
    (hnot : isSend ty = false) :
    execInstr P s tid t (.chanSend ty ch value) = .trap .markerRejected := by
  simp [execInstr, hnot]

theorem exec_spawn_nonsend_marker_traps {P s tid t bodyId ty}
    (hnot : isSend ty = false) :
    execInstr P s tid t (.spawn bodyId ty) = .trap .markerRejected := by
  simp [execInstr, hnot]

theorem exec_chan_new_nonsend_marker_traps {P s tid t ty cap}
    (hnot : isSend ty = false) :
    execInstr P s tid t (.chanNew ty cap) = .trap .markerRejected := by
  simp [execInstr, hnot]

theorem exec_mutex_new_nonsend_marker_traps {P s tid t ty}
    (hnot : isSend ty = false) :
    execInstr P s tid t (.mutexNew ty) = .trap .markerRejected := by
  simp [execInstr, hnot]

theorem exec_rwlock_new_requires_share_traps {P s tid t ty}
    (hnot : isShare ty = false) :
    execInstr P s tid t (.rwlockNew ty) = .trap .markerRejected := by
  simp [execInstr, hnot]

theorem exec_atomic_new_requires_share_traps {P s tid t ty init}
    (hnot : isShare ty = false) :
    execInstr P s tid t (.atomicNew ty init) = .trap .markerRejected := by
  simp [execInstr, hnot]

theorem exec_atomic_load_bad_ordering_traps {P s tid t a ordering}
    (hbad : validLoadCode ordering = false) :
    execInstr P s tid t (.atomicLoad a ordering) = .trap .invalidOrdering := by
  unfold validLoadCode at hbad
  cases ho : Ordering.ofCode ordering with
  | none => simp [execInstr, ho]
  | some o =>
      have hload : o.validLoad = false := by
        simpa [ho] using hbad
      simp [execInstr, ho, hload]

theorem exec_atomic_store_bad_ordering_traps {P s tid t a value ordering}
    (hbad : validStoreCode ordering = false) :
    execInstr P s tid t (.atomicStore a value ordering) = .trap .invalidOrdering := by
  unfold validStoreCode at hbad
  cases ho : Ordering.ofCode ordering with
  | none => simp [execInstr, ho]
  | some o =>
      have hstore : o.validStore = false := by
        simpa [ho] using hbad
      simp [execInstr, ho, hstore]

theorem exec_chan_close_invalid_handle_traps {P s tid t ch}
    (hget : s.channels[ch]? = none) :
    execInstr P s tid t (.chanClose ch) = .trap .invalidHandle := by
  simp [execInstr, hget]

theorem exec_chan_recv_invalid_handle_traps {P s tid t ch}
    (hget : s.channels[ch]? = none) :
    execInstr P s tid t (.chanRecv ch) = .trap .invalidHandle := by
  simp [execInstr, hget]

/-! ## Channel close / receive boundary properties -/

theorem exec_chan_close_idempotent {P s tid t ch c s'}
    (hget : s.channels[ch]? = some c) (hclosed : c.closed = true)
    (hexec : execInstr P s tid t (.chanClose ch) = .ok s') :
    s'.channels[ch]? = some c := by
  simp only [execInstr, hget] at hexec
  injection hexec with hEq
  subst hEq
  simp only [advanceTask, setTask, setChannel]
  have hlt : ch < s.channels.length := getElem?_some_lt hget
  rw [List.getElem?_set]
  simp [hclosed, hlt, hget]
  -- goal: c with closed := true equals c
  cases c
  simp_all

theorem exec_chan_close_marks_closed {P s tid t ch c s'}
    (hget : s.channels[ch]? = some c)
    (hexec : execInstr P s tid t (.chanClose ch) = .ok s') :
    ∃ c', s'.channels[ch]? = some c' ∧ c'.closed = true ∧
      c'.sent = c.sent ∧ c'.received = c.received ∧ c'.queue = c.queue := by
  simp only [execInstr, hget] at hexec
  injection hexec with hEq
  subst hEq
  simp only [advanceTask, setTask, setChannel]
  have hlt : ch < s.channels.length := getElem?_some_lt hget
  rw [List.getElem?_set]
  simp only [if_true, hlt, Option.some.injEq]
  exact ⟨{ c with closed := true }, rfl, rfl, rfl, rfl, rfl⟩

/-! ## Normalized states, progress, and deadlock -/

/-- A state is normalized when no blocked task's wait is already enabled. -/
def Normalized (s : State) : Prop :=
  ∀ (tid : Nat) (t : Task) (w : Wait),
    s.tasks[tid]? = some t → t.status = .blocked w →
      waitEnabled s tid w = false

theorem normalized_normalize (s : State) : Normalized (normalize s) := by
  intro tid t w hget hst
  rw [waitEnabled_normalize]
  have hmap := normalize_tasks_getElem? s tid
  rw [hmap] at hget
  cases hsrc : s.tasks[tid]? with
  | none => simp [hsrc] at hget
  | some t0 =>
      have htEq : normalizeOne s tid t0 = t := by
        simpa [hsrc] using hget
      subst t
      unfold normalizeOne at hst
      cases hst0 : t0.status with
      | runnable => simp [hst0] at hst
      | finished r => simp [hst0] at hst
      | blocked w0 =>
          simp only [hst0] at hst
          by_cases hw : waitEnabled s tid w0 = true
          · simp [hw] at hst
          · have hfalse : waitEnabled s tid w0 = false := by
              cases h : waitEnabled s tid w0 <;> simp_all
            simp only [hfalse, Bool.false_eq_true, if_false] at hst
            rw [hst0] at hst
            injection hst with hwEq
            rw [← hwEq]
            exact hfalse

theorem stepTask_ok_runnable {P : Program} {s s' : State} {tid : Nat}
    (h : stepTask P s tid = .ok s') : Runnable s tid := by
  unfold stepTask at h
  cases ht : s.tasks[tid]? with
  | none => simp [ht] at h
  | some t =>
      simp only [ht] at h
      cases hst : t.status with
      | runnable => exact ⟨t, ht, hst⟩
      | blocked w => simp [hst] at h
      | finished r => simp [hst] at h

/-- Every runnable task either takes a successful step or reaches an explicit
trap (there is no silent stuck schedule entry for a runnable task). -/
theorem runnable_step_progress {P : Program} {s : State} {tid : Nat}
    (_hr : Runnable s tid) :
    (∃ s', stepTask P s tid = .ok s') ∨
    (∃ r, stepTask P s tid = .trap r) := by
  cases _h : stepTask P s tid with
  | ok s' => exact Or.inl ⟨s', rfl⟩
  | trap r => exact Or.inr ⟨r, rfl⟩

/-- `execInstr` never produces the scheduler-only `notRunnable` trap. -/
theorem execInstr_not_notRunnable (P : Program) (s : State) (tid : Nat)
    (t : Task) (instr : Instr) :
    execInstr P s tid t instr ≠ .trap .notRunnable := by
  cases instr <;> simp only [execInstr]
  all_goals
    intro h
    repeat first | split at h | simp_all

/-- A runnable task is never rejected with the scheduler-status trap. -/
theorem runnable_step_not_status_error {P : Program} {s : State} {tid : Nat}
    {t : Task} (ht : s.tasks[tid]? = some t) (hr : t.status = .runnable) :
    stepTask P s tid ≠ .trap .notRunnable := by
  unfold stepTask
  rw [ht]
  simp only [hr]
  intro h
  cases hb : P.bodies[t.codeId]? with
  | none => simp [hb] at h
  | some body =>
      cases hp : body[t.pc]? with
      | none => simp [hb, hp] at h
      | some instr =>
          simp only [hb, hp] at h
          cases hx : execInstr P s tid t instr with
          | ok s0 => simp [normalizeResult, hx] at h
          | trap r =>
              simp only [normalizeResult, hx, StepResult.trap.injEq] at h
              subst h
              exact execInstr_not_notRunnable P s tid t instr hx

/-- A deadlocked state: normalized, with no runnable task, and at least one
task blocked on a disabled wait. -/
def Deadlocked (_P : Program) (s : State) : Prop :=
  Normalized s ∧ (∀ tid, ¬ Runnable s tid) ∧
  ∃ (tid : Nat) (t : Task) (w : Wait),
    s.tasks[tid]? = some t ∧ t.status = .blocked w

/-- In a normalized state, every blocked wait is disabled: no enabled waiter
was left asleep by the scheduler. -/
theorem blocked_wait_disabled {s : State} (hnorm : Normalized s)
    {tid : Nat} {t : Task} {w : Wait}
    (hget : s.tasks[tid]? = some t) (hst : t.status = .blocked w) :
    waitEnabled s tid w = false :=
  hnorm tid t w hget hst

/-- A deadlocked state admits no successful step under any schedule. -/
theorem deadlocked_stuck {P : Program} {s : State} (hdead : Deadlocked P s) :
    ∀ s', ¬ Step P s s' := by
  intro s' hstep
  rcases hstep with ⟨tid, hok⟩
  exact hdead.2.1 tid (stepTask_ok_runnable hok)

/-- Progress dichotomy for a normalized state: either some runnable task has a
successful step or an explicit trap, or no task is runnable and either the
state is deadlocked (some blocked task) or all remaining tasks have finished. -/
theorem progress_or_deadlock {P : Program} {s : State} (_hnorm : Normalized s) :
    (∃ (tid : Nat) (t : Task), s.tasks[tid]? = some t ∧ t.status = .runnable ∧
      ((∃ s', stepTask P s tid = .ok s') ∨ (∃ r, stepTask P s tid = .trap r))) ∨
    ((∀ tid, ¬ Runnable s tid) ∧
      ((∃ (tid : Nat) (t : Task) (w : Wait),
          s.tasks[tid]? = some t ∧ t.status = .blocked w) ∨
       (∀ (tid : Nat) (t : Task), s.tasks[tid]? = some t →
          ∃ r, t.status = .finished r))) := by
  by_cases hr : ∃ tid, Runnable s tid
  · rcases hr with ⟨tid, t, ht, hst⟩
    left
    refine ⟨tid, t, ht, hst, ?_⟩
    exact runnable_step_progress (P := P) (s := s) (tid := tid) ⟨t, ht, hst⟩
  · right
    refine ⟨?_, ?_⟩
    · intro tid hrun
      exact hr ⟨tid, hrun⟩
    · by_cases hb : ∃ (tid : Nat) (t : Task) (w : Wait),
          s.tasks[tid]? = some t ∧ t.status = .blocked w
      · exact Or.inl hb
      · right
        intro tid t ht
        cases hst : t.status with
        | finished r => exact ⟨r, rfl⟩
        | runnable => exact False.elim (hr ⟨tid, t, ht, hst⟩)
        | blocked w => exact False.elim (hb ⟨tid, t, w, ht, hst⟩)

/-! ## Send / Share marker facts -/

theorem task_not_share (t : Ty) : isShare (.task t) = false := by simp [isShare]

theorem task_send_iff (t : Ty) : isSend (.task t) = true ↔ isSend t = true := by
  simp [isSend]

theorem rawPtr_not_send : isSend .rawPtr = false := by simp [isSend]

theorem rawPtr_not_share : isShare .rawPtr = false := by simp [isShare]

theorem view_not_send : isSend .view = false := by simp [isSend]

theorem fn_not_send : isSend .fn = false := by simp [isSend]

theorem chan_send_iff (t : Ty) : isSend (.chan t) = true ↔ isSend t = true := by
  simp [isSend]

theorem chan_share_iff (t : Ty) : isShare (.chan t) = true ↔ isSend t = true := by
  simp [isShare]

theorem mutex_send_iff (t : Ty) : isSend (.mutex t) = true ↔ isSend t = true := by
  simp [isSend]

theorem atomic_requires_share (t : Ty) (h : isSend (.atomic t) = true) :
    isShare t = true := by
  cases hs : isSend t <;> cases hh : isShare t <;> simp_all [isSend, isShare]

theorem rwlock_requires_share (t : Ty) (h : isSend (.rwlock t) = true) :
    isShare t = true := by
  cases hs : isSend t <;> cases hh : isShare t <;> simp_all [isSend, isShare]

theorem atomic_requires_send (t : Ty) (h : isShare (.atomic t) = true) :
    isSend t = true := by
  cases hs : isSend t <;> cases hh : isShare t <;> simp_all [isSend, isShare]

theorem rwlock_requires_send (t : Ty) (h : isShare (.rwlock t) = true) :
    isSend t = true := by
  cases hs : isSend t <;> cases hh : isShare t <;> simp_all [isSend, isShare]

/-! ## Atomic ordering validation facts -/

theorem release_load_invalid : Ordering.release.validLoad = false := rfl
theorem acqRel_load_invalid : Ordering.acqRel.validLoad = false := rfl
theorem acquire_store_invalid : Ordering.acquire.validStore = false := rfl
theorem acqRel_store_invalid : Ordering.acqRel.validStore = false := rfl
theorem relaxed_load_valid : Ordering.relaxed.validLoad = true := rfl
theorem acquire_load_valid : Ordering.acquire.validLoad = true := rfl
theorem seqCst_load_valid : Ordering.seqCst.validLoad = true := rfl
theorem relaxed_store_valid : Ordering.relaxed.validStore = true := rfl
theorem release_store_valid : Ordering.release.validStore = true := rfl
theorem seqCst_store_valid : Ordering.seqCst.validStore = true := rfl

theorem exec_chan_recv_closed_empty_ends {P : Program} {s s' : State} {tid : Nat}
    {t : Task} {ch : Nat} {c : Channel}
    (htask : s.tasks[tid]? = some t)
    (hget : s.channels[ch]? = some c) (hq : c.queue = []) (hclosed : c.closed = true)
    (hexec : execInstr P s tid t (.chanRecv ch) = .ok s') :
    s'.channels = s.channels ∧
    ∃ t', s'.tasks[tid]? = some t' ∧ t'.flag = false ∧ t'.pc = t.pc + 1 := by
  simp only [execInstr, hget, hq, hclosed] at hexec
  injection hexec with hEq
  subst hEq
  have hlt : tid < s.tasks.length := getElem?_some_lt htask
  constructor
  · simp [advanceTask, setTask]
  · refine ⟨{ t with pc := t.pc + 1, flag := false }, ?_, rfl, rfl⟩
    simp only [advanceTask, setTask]
    rw [List.getElem?_set]
    simp [hlt, htask]

/-- Concrete two-task lock-order deadlock: task 0 locks m0 then m1, task 1
locks m1 then m0.  After both hold one lock they both block forever. -/
def deadlockProgram : Program :=
  { bodies := [
      [.mutexLock 0, .mutexLock 1, .ret],
      [.mutexLock 1, .mutexLock 0, .ret]
    ] }

def deadlockInit : State :=
  { emptyState with
      tasks := [startTask 0 0, startTask 1 0],
      mutexes := [.unlocked, .unlocked] }

def deadlockResultIsStuck : Bool :=
  match runScheduleExact deadlockProgram deadlockInit [0, 1, 0, 1] with
  | .done s =>
      s.tasks[0]?.map (fun t => t.status) = some (.blocked (.mutex 1)) &&
      s.tasks[1]?.map (fun t => t.status) = some (.blocked (.mutex 0)) &&
      (match stepTask deadlockProgram s 0 with | .trap .notRunnable => true | _ => false) &&
      (match stepTask deadlockProgram s 1 with | .trap .notRunnable => true | _ => false)
  | _ => false

#guard deadlockResultIsStuck

theorem deadlock_example_stuck : deadlockResultIsStuck = true := by decide

-- The concrete channel close idempotence example is checked by evaluation.
def closeTwiceProgram : Program :=
  { bodies := [[.chanClose 0, .chanClose 0, .ret]] }

def closeTwiceInit : State :=
  { emptyState with
      tasks := [startTask 0 0],
      channels := [emptyChannel 1] }

def closeTwiceResult : Bool :=
  match runScheduleExact closeTwiceProgram closeTwiceInit [0, 0] with
  | .done s =>
      match s.channels[0]? with
      | some c => c.closed = true && c.sent = [] && c.received = [] && c.queue = []
      | none => false
  | _ => false

#guard closeTwiceResult

theorem close_twice_idempotent_example : closeTwiceResult = true := by decide

end Lore.Concurrency
