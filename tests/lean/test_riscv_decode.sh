#!/usr/bin/env bash
set -euo pipefail

root="$(cd "$(dirname "$0")/../.." && pwd)"
lean_dir="$root/proofs/lean"

for f in RiscvDecode.lean RiscvSemantics.lean RiscvElf.lean RiscvAbi.lean; do
  if grep -nE '\b(sorry|admit|axiom)\b' "$lean_dir/$f"; then
    echo "error: forbidden proof placeholder found in $f" >&2
    exit 1
  fi
done

work="$(mktemp -d "${TMPDIR:-/tmp}/lore-riscv-decode.XXXXXX")"
trap 'rm -rf "$work"' EXIT

cp "$lean_dir/RiscvEncode.lean" "$lean_dir/RiscvDecode.lean" \
   "$lean_dir/RiscvSemantics.lean" "$lean_dir/RiscvElf.lean" \
   "$lean_dir/Abi.lean" "$lean_dir/RiscvAbi.lean" "$lean_dir/lean-toolchain" "$work/"

cd "$work"
lean -o RiscvEncode.olean RiscvEncode.lean
LEAN_PATH=. lean -o RiscvDecode.olean RiscvDecode.lean
LEAN_PATH=. lean RiscvSemantics.lean
LEAN_PATH=. lean RiscvElf.lean
lean -o Abi.olean Abi.lean
LEAN_PATH=. lean RiscvAbi.lean

echo "riscv decode, semantics, ELF emitter, and ABI lean checks passed"
