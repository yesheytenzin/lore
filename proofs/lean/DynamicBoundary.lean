/-!
# Dynamic loading and shared-library exclusion boundary

This module formalizes the trusted-computing-base boundary for dynamic loading
and shared libraries in the verified safety claim.  The verified compilation
and execution model is closed-world static:

* all imports must be statically linked modules;
* no dynamic relocations, `dlopen`/`dlsym`/loader symbols, or shared-object
  writer features are present;
* the entry point must lie inside the statically emitted image.

`checkStaticImage` is the executable boundary predicate.  The theorems show
that accepted images contain no dynamic feature at all, that each dynamic
feature is rejected, and that the static claim is only made for images
accepted by this predicate.  Dynamic loading and shared libraries remain
outside the verified model and in the documented TCB; this is a model boundary,
not a refinement of the production linker or loader.
-/

namespace Lore.DynamicBoundary

inductive ImportKind where
  | staticModule
  | dynamicLibrary
  deriving DecidableEq, Repr, Inhabited

def ImportKind.isStatic : ImportKind → Bool
  | .staticModule => true
  | .dynamicLibrary => false

structure Image where
  entry : Nat
  codeSize : Nat
  imports : List ImportKind
  dynamicRelocations : Nat
  sharedObjectWriter : Bool
  loaderSymbols : List String
  deriving DecidableEq, Repr, Inhabited

def hasDynamicFeature (img : Image) : Bool :=
  img.imports.any (fun k => k == ImportKind.dynamicLibrary) ||
  (img.dynamicRelocations != 0) ||
  img.sharedObjectWriter ||
  !img.loaderSymbols.isEmpty

def checkStaticImage (img : Image) : Bool :=
  (img.entry < img.codeSize) && !hasDynamicFeature img

theorem checkStaticImage_sound {img : Image}
    (h : checkStaticImage img = true) :
    img.entry < img.codeSize ∧ hasDynamicFeature img = false := by
  unfold checkStaticImage at h
  simp only [Bool.and_eq_true, Bool.not_eq_true'] at h
  exact ⟨of_decide_eq_true h.1, h.2⟩

theorem accepted_image_has_no_dynamic_feature {img : Image}
    (h : checkStaticImage img = true) : hasDynamicFeature img = false :=
  (checkStaticImage_sound h).2

theorem accepted_image_imports_static {img : Image}
    (h : checkStaticImage img = true) :
    ∀ k ∈ img.imports, k = ImportKind.staticModule := by
  have hnd := accepted_image_has_no_dynamic_feature h
  unfold hasDynamicFeature at hnd
  intro k hk
  cases k with
  | staticModule => rfl
  | dynamicLibrary =>
      have hany : img.imports.any (fun k => k == ImportKind.dynamicLibrary) = true := by
        simp [List.any_eq_true, hk]
      rw [hany] at hnd
      simp at hnd

theorem dynamic_library_import_rejected {img : Image}
    (hmem : ImportKind.dynamicLibrary ∈ img.imports) :
    checkStaticImage img = false := by
  unfold checkStaticImage
  have hany : img.imports.any (fun k => k == ImportKind.dynamicLibrary) = true := by
    simp [List.any_eq_true, hmem]
  simp [hasDynamicFeature, hany]

theorem dynamic_relocation_rejected {img : Image}
    (hrel : img.dynamicRelocations ≠ 0) :
    checkStaticImage img = false := by
  unfold checkStaticImage
  have hne : (img.dynamicRelocations != 0) = true := by simpa using hrel
  have hdyn : hasDynamicFeature img = true := by simp [hasDynamicFeature, hne]
  simp [hdyn]

theorem shared_object_writer_rejected {img : Image}
    (hwriter : img.sharedObjectWriter = true) :
    checkStaticImage img = false := by
  unfold checkStaticImage
  have hdyn : hasDynamicFeature img = true := by simp [hasDynamicFeature, hwriter]
  simp [hdyn]

theorem loader_symbol_rejected {img : Image} {sym : String}
    (hmem : sym ∈ img.loaderSymbols) :
    checkStaticImage img = false := by
  unfold checkStaticImage
  have hne : img.loaderSymbols.isEmpty = false := by
    cases h : img.loaderSymbols <;> simp_all
  have hdyn : hasDynamicFeature img = true := by simp [hasDynamicFeature, hne]
  simp [hdyn]

/-! ## Executable checks -/

private def staticImage : Image :=
  { entry := 0, codeSize := 64, imports := [.staticModule],
    dynamicRelocations := 0, sharedObjectWriter := false, loaderSymbols := [] }

private def dynamicImportImage : Image :=
  { staticImage with imports := [.staticModule, .dynamicLibrary] }

private def dynamicRelocImage : Image :=
  { staticImage with dynamicRelocations := 2 }

private def sharedWriterImage : Image :=
  { staticImage with sharedObjectWriter := true }

private def loaderSymbolImage : Image :=
  { staticImage with loaderSymbols := ["dlopen"] }

#guard checkStaticImage staticImage
#guard hasDynamicFeature staticImage = false
#guard !checkStaticImage dynamicImportImage
#guard !checkStaticImage dynamicRelocImage
#guard !checkStaticImage sharedWriterImage
#guard !checkStaticImage loaderSymbolImage
#guard hasDynamicFeature dynamicImportImage

end Lore.DynamicBoundary
