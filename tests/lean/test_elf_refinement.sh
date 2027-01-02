#!/usr/bin/env bash
set -euo pipefail

root="$(cd "$(dirname "$0")/../.." && pwd)"
lean_dir="$root/proofs/lean"

for f in ElfRefinement.lean ElfLinkProofs.lean; do
  if grep -nE '\b(sorry|admit|axiom|native_decide|unsafe|implemented_by)\b' "$lean_dir/$f"; then
    echo "error: forbidden proof token found in $f" >&2
    exit 1
  fi
done

guards="$(grep -c '^#guard ' "$lean_dir/ElfRefinement.lean" "$lean_dir/ElfLinkProofs.lean" | awk -F: '{s+=$2} END {print s}')"
if [ "$guards" -lt 35 ]; then
  echo "error: expected at least 35 executable #guard checks, found $guards" >&2
  exit 1
fi

work="$(mktemp -d "${TMPDIR:-/tmp}/lore-elf-refinement.XXXXXX")"
trap 'rm -rf "$work"' EXIT

cp "$lean_dir/RiscvEncode.lean" \
   "$lean_dir/RiscvDecode.lean" \
   "$lean_dir/RiscvSemantics.lean" \
   "$lean_dir/RiscvElf.lean" \
   "$lean_dir/X64Encode.lean" \
   "$lean_dir/A64Encode.lean" \
   "$lean_dir/ElfLinkProofs.lean" \
   "$lean_dir/ElfRefinement.lean" \
   "$lean_dir/lean-toolchain" "$work/"

cd "$work"
export PATH="/home/tenz/.elan/bin:$PATH"
LEAN_PATH=. lean -o RiscvEncode.olean RiscvEncode.lean
LEAN_PATH=. lean -o RiscvDecode.olean RiscvDecode.lean
LEAN_PATH=. lean -o RiscvSemantics.olean RiscvSemantics.lean
LEAN_PATH=. lean -o RiscvElf.olean RiscvElf.lean
LEAN_PATH=. lean -o X64Encode.olean X64Encode.lean
LEAN_PATH=. lean -o A64Encode.olean A64Encode.lean
LEAN_PATH=. lean -o ElfLinkProofs.olean ElfLinkProofs.lean
LEAN_PATH=. lean -o ElfRefinement.olean ElfRefinement.lean

cat > ElfRefinementChecks.lean <<'LEAN'
import ElfRefinement
open Lore.ElfRefinement
open Lore.ElfLink

#check @bytesValid_sound
#check @rvWordsBytes_length
#check @rvWordsBytes_all
#check @a64WordsBytes_length
#check @a64WordsBytes_all
#check @x64_sample_section_valid
#check @rv_hello_section_length
#check @rv_hello_first_word_decode
#check @rv_hello_elf_contract
#check @riscv_reloc_width_allowed
#check @riscv_reloc_matrix_entries
#check @riscv_pc_relative_bias_invariant
#check @checkOutputPolicy_sound
#check @checkOutputPolicy_rejects_ifunc
#check @checkOutputPolicy_rejects_tlsdesc
#check @checkOutputPolicy_rejects_wx
#check @checkOutputPolicy_static_rejects_dynamic
#check @checkOutputPolicy_rejects_odd_width
#check @reloc_matrix_entries_bounded
#check @reloc_matrix_entries_width_ok
#check @policy_accept_no_ifunc
#check @policy_accept_no_tlsdesc
#check @static_riscv_policy_ok
#check @riscv_flags_match_linker_wx
LEAN

LEAN_PATH=. lean ElfRefinementChecks.lean

echo "elf word/linker refinement checks passed ($guards #guard checks)"
