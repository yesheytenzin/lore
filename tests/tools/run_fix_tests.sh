#!/bin/sh
# lore fix / deprecation codemod tests: deterministic rules, --check dry-run,
# --json schema, --rule filtering, idempotence, atomic preflight skip, and
# shared lint --fix structured-fix behavior.
set -eu
SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$SCRIPT_DIR/../.." && pwd)
PYTHON=${PYTHON:-python3}
LORE_BIN=${1:-${LORE_BIN:-$ROOT/build/release/lore}}
LORE_BIN=$(CDPATH= cd -- "$(dirname -- "$LORE_BIN")" && pwd)/$(basename "$LORE_BIN")
cd "$ROOT"
TMP=$(mktemp -d "${TMPDIR:-/tmp}/lore-fix.XXXXXX")
trap 'rm -rf "$TMP"' EXIT HUP INT TERM
PASS=0
FAIL=0
pass() { PASS=$((PASS + 1)); echo "PASS fix/$1"; }
fail() { FAIL=$((FAIL + 1)); echo "FAIL fix/$1${2:+: $2}"; }
check_rc() {
    name=$1; want=$2; shift 2
    set +e
    "$@" >"$TMP/out" 2>"$TMP/err"
    rc=$?
    set -e
    if [ "$rc" = "$want" ]; then pass "$name"; else fail "$name" "rc=$rc want=$want err=$(head -c 300 "$TMP/err")"; fi
}

check_rc help 0 "$LORE_BIN" fix --help
if grep -q "deprecated-item" "$TMP/out" && grep -q "redundant-cast" "$TMP/out"; then pass help-rules; else fail help-rules; fi

cat > "$TMP/mig.lore" <<'AGR'
import os;

i32 main() {
    i32 x = 1;
    i32 y = x as i32;
    i64 z = y as i64;
    chan c = os_channel_create(1);
    os_channel_send(c, z);
    os_channel_close(c);
    print_i64(z);
    print_nl();
    return 0;
    print_str("unreachable");
}
AGR
cp "$TMP/mig.lore" "$TMP/mig.orig"
check_rc check-json 1 "$LORE_BIN" fix "$TMP/mig.lore" --check --json
"$PYTHON" - "$TMP/out" <<'PY' && pass check-json-schema || fail check-json-schema
import json,sys
d=json.load(open(sys.argv[1]))
assert d["schema_version"]==1 and d["changed"] is True and d["ok"] is True
assert d["files"][0]["changed"] is True and d["files"][0]["fixes"] >= 4
assert isinstance(d["diagnostics"], list)
PY
if cmp -s "$TMP/mig.lore" "$TMP/mig.orig"; then pass check-nonmutating; else fail check-nonmutating; fi
"$LORE_BIN" fix "$TMP/mig.lore" --check --json > "$TMP/check2.json" 2>/dev/null || true
if cmp -s "$TMP/out" "$TMP/check2.json"; then pass deterministic-json; else fail deterministic-json; fi

# --rule filtering applies only the named rule.
cp "$TMP/mig.orig" "$TMP/rule.lore"
check_rc rule-cast 0 "$LORE_BIN" fix "$TMP/rule.lore" --rule redundant-cast
if grep -q "x as i32" "$TMP/rule.lore"; then fail rule-cast-applied; else pass rule-cast-applied; fi
if grep -q "os_channel_create" "$TMP/rule.lore"; then pass rule-filter-kept; else fail rule-filter-kept; fi
if "$LORE_BIN" lint "$TMP/rule.lore" >/dev/null 2>&1; then fail rule-remaining-lint; else pass rule-remaining-lint; fi
check_rc rule-unknown 2 "$LORE_BIN" fix "$TMP/rule.lore" --rule no-such-rule

# Full fix applies all rules, is idempotent, and produces compiling code.
check_rc apply 0 "$LORE_BIN" fix "$TMP/mig.lore" --json
"$PYTHON" - "$TMP/out" <<'PY' && pass apply-json-schema || fail apply-json-schema
import json,sys
d=json.load(open(sys.argv[1]))
assert d["schema_version"]==1 and d["changed"] is True and d["ok"] is True
assert d["files"][0]["changed"] and d["files"][0]["fixes"] >= 4
PY
if grep -q "os_channel_" "$TMP/mig.lore"; then fail apply-deprecated-rewritten; else pass apply-deprecated-rewritten; fi
if grep -q "x as i32" "$TMP/mig.lore"; then fail apply-cast-rewritten; else pass apply-cast-rewritten; fi
if grep -q 'print_str("unreachable")' "$TMP/mig.lore"; then fail apply-unreachable-removed; else pass apply-unreachable-removed; fi
check_rc apply-lint-clean 0 "$LORE_BIN" lint "$TMP/mig.lore"
check_rc apply-run 0 "$LORE_BIN" run "$TMP/mig.lore"
cp "$TMP/mig.lore" "$TMP/mig.once"
check_rc idempotent 0 "$LORE_BIN" fix "$TMP/mig.lore" --json
if cmp -s "$TMP/mig.lore" "$TMP/mig.once" && grep -q '"changed":false' "$TMP/out"; then pass idempotent-clean; else fail idempotent-clean; fi

# --check + --write conflict; --write is accepted as explicit default.
check_rc check-write-conflict 2 "$LORE_BIN" fix "$TMP/mig.lore" --check --write
cp "$TMP/mig.orig" "$TMP/write.lore"
check_rc write-flag 0 "$LORE_BIN" fix "$TMP/write.lore" --write
if ! cmp -s "$TMP/write.lore" "$TMP/mig.orig"; then pass write-flag-applied; else fail write-flag-applied; fi

# Preflight: parse and type errors are reported and skipped; no other file is
# modified (atomic all-or-nothing preflight), and --json uses the standard
# diagnostics schema.
printf 'i32 main() { i32 x = ; }\n' > "$TMP/badparse.lore"
cp "$TMP/mig.orig" "$TMP/untouched.lore"
check_rc parse-error-skip 1 "$LORE_BIN" fix "$TMP/untouched.lore" "$TMP/badparse.lore" --json
"$PYTHON" - "$TMP/out" <<'PY' && pass parse-error-json-schema || fail parse-error-json-schema
import json,sys
d=json.load(open(sys.argv[1]))
assert d["schema_version"]==1 and d["diagnostics"][0]["code"]=="E0203"
assert d["diagnostics"][0]["spans"][0]["file"].endswith("badparse.lore")
PY
if cmp -s "$TMP/untouched.lore" "$TMP/mig.orig"; then pass parse-error-no-partial-write; else fail parse-error-no-partial-write; fi
cat > "$TMP/badtype.lore" <<'AGR'
i32 main() { i32 x = true; return 0; }
AGR
cp "$TMP/mig.orig" "$TMP/untouched2.lore"
check_rc type-error-skip 1 "$LORE_BIN" fix "$TMP/untouched2.lore" "$TMP/badtype.lore"
if grep -q "E0304" "$TMP/err" && cmp -s "$TMP/untouched2.lore" "$TMP/mig.orig"; then pass type-error-no-partial-write; else fail type-error-no-partial-write; fi
check_rc unreadable 2 "$LORE_BIN" fix "$TMP/does-not-exist.lore"

# Shared structured-fix machinery: lore lint --fix applies the W0200 fix.
cp tests/conformance/lint/w0200_deprecated.lore "$TMP/lintfix.lore"
check_rc lint-fix-w0200 0 "$LORE_BIN" lint "$TMP/lintfix.lore" --fix
if grep -q "chan_create" "$TMP/lintfix.lore" && "$LORE_BIN" lint "$TMP/lintfix.lore" >/dev/null 2>&1; then pass lint-fix-w0200-clean; else fail lint-fix-w0200-clean; fi
check_rc lint-fix-runs 0 "$LORE_BIN" run "$TMP/lintfix.lore"

# Compatibility corpus fixture: deprecated wrapper fix preserves output.
cp tests/compat/0.5.0-m4/deprecated_os_channel.lore "$TMP/compat.lore"
check_rc compat-fix 0 "$LORE_BIN" fix "$TMP/compat.lore" --rule deprecated-item
if "$LORE_BIN" run "$TMP/compat.lore" > "$TMP/compat.out" && grep -qx "42" "$TMP/compat.out" && ! grep -q "os_channel_" "$TMP/compat.lore"; then pass compat-fix-runs; else fail compat-fix-runs; fi

echo "fix: $PASS passed, $FAIL failed"
[ "$FAIL" -eq 0 ]
