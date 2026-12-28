#!/usr/bin/env bash
# Deterministic release builder/validator; see docs/releases.md.
# Thin wrapper around scripts/release.py (standard-library Python only).
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PYTHON="${PYTHON:-python3}"
exec "$PYTHON" "$SCRIPT_DIR/release.py" "$@"
