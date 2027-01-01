/-
  SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
  SPDX-License-Identifier: GPL-3.0-or-later

  Formal model of the direct-lane fallback replay fixed in commit 0f9b188.

  Scope (honest abstraction boundary): this file does NOT verify the C++
  codebase. It models exactly the fragment of BronzeCore/policy semantics
  that caused `oo`/`dd`/`aa` to stay literal, and proves the checkpoint /
  restore replay steps the key exactly once:

    * a syllable is its raw key list; `feed` appends one key;
    * for a doubled Telex key c ∈ {o, d, a}, two presses transform
      (`oo -> ô`, `dd -> đ`, `aa -> â`) and a third press is
      repeat-to-undo, back to the literal pair — this is the
      BRONZECORE_SAME_KEY behaviour in bronzecore.c `transform()`;
    * `clone`/`restore` model `td_context_clone`/`td_context_restore`:
      copying the context value out before stepping and assigning it back
      before the fallback replay.

  Proved:
    * `replayFixed_eq_feed` — replaying from the checkpoint is *the same
      single step* as stepping once, for every context and key;
    * `doubled_bug` — without restore, the replayed doubled key undoes
      the transform (the reported bug, reproduced in the model);
    * `doubled_fix` — with restore, `oo`/`dd`/`aa` transform correctly and
      match the original direct-lane plan's shown text;
    * concrete `decide` instances for 'o', 'd', 'a';
    * `triple_press_bug` — the observed three-press symptom on the buggy
      build: first key already injected into the app, second key rejected
      and replayed into a cleared composition, third key transforms with
      the second, giving `oô`;
    * `fix_surrounding_visible` — with the Surrounding re-anchor the
      replayed second key replaces the injected first key (`oo -> ô`).

  The Surrounding re-anchor (`migrateDirectContext`) and all other lanes
  are covered by the C++ policy/smoke tests, not by this model.
-/

namespace TrongDong

/-- Composition context, reduced to the raw keys of the current syllable. -/
structure Ctx where
  raw : List Char
deriving DecidableEq, Repr

/-- Telex doubled keys: `oo`, `dd`, `aa`. -/
def isDoubled : Char → Bool
  | 'o' => true
  | 'd' => true
  | 'a' => true
  | _ => false

/-- The transformed letter for a doubled key. -/
def transformed : Char → Char
  | 'o' => 'ô'
  | 'd' => 'đ'
  | 'a' => 'â'
  | c => c

/-- What the user sees for a syllable: two equal doubled presses transform,
    a third identical press undoes the transform (repeat-to-undo). -/
def shown : Ctx → List Char
  | ⟨[x, y]⟩ => if x = y ∧ isDoubled x then [transformed x] else [x, y]
  | ⟨[x, y, z]⟩ => if x = y ∧ y = z ∧ isDoubled x then [x, y] else [x, y, z]
  | ⟨l⟩ => l

/-- One policy step: feed one key into the core. -/
def feed (c : Ctx) (k : Char) : Ctx := ⟨c.raw ++ [k]⟩

/-- `td_context_clone`: snapshot the context value before stepping. -/
def clone (c : Ctx) : Ctx := c

/-- `td_context_restore`: assign the snapshot back over the stepped context. -/
def restore (_current checkpoint : Ctx) : Ctx := checkpoint

/-- Direct-lane plan for one key. -/
def directPlan (ctx : Ctx) (k : Char) : Ctx := feed ctx k

/-- Buggy replay (pre-fix): step the key, then step it again for fallback. -/
def replayBuggy (ctx : Ctx) (k : Char) : Ctx := feed (directPlan ctx k) k

/-- Fixed replay: restore the pre-plan checkpoint, then step once. -/
def replayFixed (ctx : Ctx) (k : Char) : Ctx :=
  feed (restore (directPlan ctx k) (clone ctx)) k

/-- Checkpoint/restore is the identity on the pre-step context. -/
theorem restore_clone (ctx current : Ctx) : restore current (clone ctx) = ctx := rfl

/-- The fix steps the key exactly once, for every context and key:
    the fallback replay produces precisely the single-step state. -/
theorem replayFixed_eq_feed (ctx : Ctx) (k : Char) :
    replayFixed ctx k = feed ctx k := rfl

/-- Corollary: the fixed replay's shown text equals the original plan's. -/
theorem replayFixed_shown (ctx : Ctx) (k : Char) :
    shown (replayFixed ctx k) = shown (directPlan ctx k) := rfl

/-- The reported bug, in the model: replaying a doubled key without
    restoring feeds it a second time, which undoes the transform and
    leaves the literal pair (`oo`, `dd`, `aa`). -/
theorem doubled_bug (c : Char) (hc : isDoubled c = true) :
    shown (replayBuggy ⟨[c]⟩ c) = [c, c] := by
  unfold replayBuggy directPlan feed shown
  simp [hc]

/-- The fix: replaying a doubled key from the checkpoint transforms it,
    exactly as the original direct-lane plan did. -/
theorem doubled_fix (c : Char) (hc : isDoubled c = true) :
    shown (replayFixed ⟨[c]⟩ c) = [transformed c] ∧
    shown (replayFixed ⟨[c]⟩ c) = shown (directPlan ⟨[c]⟩ c) := by
  constructor
  · unfold replayFixed directPlan restore clone feed shown
    simp [hc]
  · exact replayFixed_shown _ _

/-- Concrete instances for `oo`, `dd`, `aa` (buggy replay stays literal,
    fixed replay transforms, and the two differ). -/
theorem oo_bug : shown (replayBuggy ⟨['o']⟩ 'o') = ['o', 'o'] := by decide
theorem oo_fix : shown (replayFixed ⟨['o']⟩ 'o') = ['ô'] := by decide
theorem oo_bug_ne_fix :
    shown (replayBuggy ⟨['o']⟩ 'o') ≠ shown (replayFixed ⟨['o']⟩ 'o') := by decide

theorem dd_bug : shown (replayBuggy ⟨['d']⟩ 'd') = ['d', 'd'] := by decide
theorem dd_fix : shown (replayFixed ⟨['d']⟩ 'd') = ['đ'] := by decide
theorem dd_bug_ne_fix :
    shown (replayBuggy ⟨['d']⟩ 'd') ≠ shown (replayFixed ⟨['d']⟩ 'd') := by decide

theorem aa_bug : shown (replayBuggy ⟨['a']⟩ 'a') = ['a', 'a'] := by decide
theorem aa_fix : shown (replayFixed ⟨['a']⟩ 'a') = ['â'] := by decide
theorem aa_bug_ne_fix :
    shown (replayBuggy ⟨['a']⟩ 'a') ≠ shown (replayFixed ⟨['a']⟩ 'a') := by decide

/-- Preedit-lane visible text: already-committed app text plus the shown
    composition. -/
def visible (app : List Char) (core : Ctx) : List Char := app ++ shown core

/-- Pre-fix replay through a Preedit fallback: `step()` clears the
    direct-lane context, so the replayed key starts a fresh composition. -/
def replayClear (_ctx : Ctx) (k : Char) : Ctx := feed ⟨[]⟩ k

/-- Observed triple-press symptom on the buggy build: the first key was
    already injected into the app by the direct lane, the second key's
    plan was rejected and replayed into the cleared composition, and the
    third key transforms with the second — visible result `oô`. -/
theorem triple_press_bug (c : Char) (hc : isDoubled c = true) :
    visible [c] (feed (replayClear ⟨[c]⟩ c) c) = [c, transformed c] := by
  simp [visible, replayClear, feed, shown, hc]

theorem ooo_bug : visible ['o'] (feed (replayClear ⟨['o']⟩ 'o') 'o') = ['o', 'ô'] := by
  decide

/-- Surrounding fallback applies the replay plan's erase + insert to the
    app text that already holds the injected first key. -/
def surroundingApply (app : List Char) (erase : Nat) (ins : List Char) : List Char :=
  app.take (app.length - erase) ++ ins

/-- With the Surrounding re-anchor, the replayed second key replaces the
    injected first key: `oo -> ô` (likewise `dd -> đ`, `aa -> â`). -/
theorem fix_surrounding_visible (c : Char) :
    surroundingApply [c] 1 [transformed c] = [transformed c] := by
  simp [surroundingApply]

end TrongDong
