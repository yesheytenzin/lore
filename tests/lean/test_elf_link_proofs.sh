#!/usr/bin/env bash
set -euo pipefail

root="$(cd "$(dirname "$0")/../.." && pwd)"
lean_dir="$root/proofs/lean"

if grep -nE '\b(sorry|admit|axiom)\b' "$lean_dir/ElfLinkProofs.lean"; then
  echo "error: forbidden proof placeholder found in ElfLinkProofs.lean" >&2
  exit 1
fi

if grep -nE '\b(native_decide|unsafe)\b' "$lean_dir/ElfLinkProofs.lean"; then
  echo "error: forbidden unsafe/oracle proof token found in ElfLinkProofs.lean" >&2
  exit 1
fi

work="$(mktemp -d "${TMPDIR:-/tmp}/lore-elf-link-proofs.XXXXXX")"
trap 'rm -rf "$work"' EXIT

cp "$lean_dir/ElfLinkProofs.lean" "$work/"

cd "$work"
lean ElfLinkProofs.lean

echo "elf link proofs lean checks passed"
