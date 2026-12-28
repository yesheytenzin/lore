#!/bin/sh
# Deterministic conformance test runner for Lore M0.
#
# Usage:
#   tests/run-tests.sh [options] [command...]
#
# The command may be an lore binary or a command line with spaces, e.g.:
#   tests/run-tests.sh build/release/lore
#   tests/run-tests.sh "python3 tools/reference/refinterp.py"
#   tests/run-tests.sh --ref build/debug/lore
#   tests/run-tests.sh -run fib build/release/lore
#   tests/run-tests.sh tests/conformance/syntax/hello.lore
#
# Environment:
#   LORE_BIN   command to test (overrides positional command)
#   CONFIG     default binary selection build/$CONFIG/lore
#   REF=1      also differential-test against tools/reference/refinterp.py
#
# Exit status: 0 all tests pass, 1 failures, 2 usage/environment error.

set -u

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$SCRIPT_DIR/.." && pwd)
PYTHON=${PYTHON:-python3}
REF_CMD="$PYTHON $ROOT/tools/reference/refinterp.py"

REF=${REF:-0}
NATIVE=${NATIVE:-0}
NATIVE_BACKEND=${NATIVE_BACKEND:-}
FILTER=""
SINGLE=""
CMD_PARTS=""
JOBS=${JOBS:-1}
TEST_SHARD=""
SHARD_SET=0
MAX_JOBS=256
TIMEOUT_BIN=""
TIMEOUT_FOREGROUND=""
if command -v timeout >/dev/null 2>&1; then
    TIMEOUT_BIN=timeout
    if timeout --foreground 1 true >/dev/null 2>&1; then
        TIMEOUT_FOREGROUND=--foreground
    fi
fi
SETSID_BIN=""
if command -v setsid >/dev/null 2>&1; then
    SETSID_BIN=setsid
fi

usage() {
    cat <<'EOF'
usage: tests/run-tests.sh [--ref] [--native] [-run <regex>] [<test.lore>] [command...]

Runs tests/conformance/**/*.lore against a lore-compatible command.
Options:
  --ref          also run the Python reference interpreter and compare
  --native       build and run native binaries (lore build) and compare all
                 three: dev VM, native backend, and (with --ref) reference
  --backend <b>  native build backend passed to lore build (default: default)
  -run <regex>   run only tests whose path matches the extended regex
  -j, --jobs N   run test files in N parallel shards (default 1; JOBS env)
  <test.lore>     run a single test file (when no command is given)
  --             end option parsing
Environment: LORE_BIN (command), CONFIG (build/$CONFIG/lore), REF=1, JOBS=N.
EOF
}

while [ $# -gt 0 ]; do
    case "$1" in
        --ref)
            REF=1
            shift
            ;;
        --native)
            NATIVE=1
            shift
            ;;
        --backend)
            if [ $# -lt 2 ]; then
                echo "tests/run-tests.sh: --backend requires a name" >&2
                exit 2
            fi
            NATIVE_BACKEND=$2
            shift 2
            ;;
        --backend=*)
            NATIVE_BACKEND=${1#--backend=}
            shift
            ;;
        -j|--jobs)
            if [ $# -lt 2 ]; then
                echo "tests/run-tests.sh: --jobs requires a number" >&2
                exit 2
            fi
            JOBS=$2
            shift 2
            ;;
        --jobs=*)
            JOBS=${1#--jobs=}
            shift
            ;;
        --shard)
            echo "tests/run-tests.sh: --shard requires I/N" >&2
            exit 2
            ;;
        --shard=*)
            TEST_SHARD=${1#--shard=}
            SHARD_SET=1
            shift
            ;;
        -run|--run)
            if [ $# -lt 2 ]; then
                echo "tests/run-tests.sh: -run requires a pattern" >&2
                exit 2
            fi
            FILTER=$2
            shift 2
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        --)
            shift
            break
            ;;
        *.lore)
            if [ -f "$1" ] && [ -z "$SINGLE" ] && [ -z "$CMD_PARTS" ]; then
                SINGLE=$1
                shift
            else
                CMD_PARTS="${CMD_PARTS:+$CMD_PARTS }$1"
                shift
            fi
            ;;
        *)
            CMD_PARTS="${CMD_PARTS:+$CMD_PARTS }$1"
            shift
            ;;
    esac
done
# Remaining args after -- are command words.
while [ $# -gt 0 ]; do
    CMD_PARTS="${CMD_PARTS:+$CMD_PARTS }$1"
    shift
done

if [ -n "${LORE_BIN:-}" ]; then
    CMD=$LORE_BIN
elif [ -n "$CMD_PARTS" ]; then
    CMD=$CMD_PARTS
elif [ -n "${CONFIG:-}" ]; then
    if [ -x "$ROOT/build/$CONFIG/lore" ]; then
        CMD="$ROOT/build/$CONFIG/lore"
    else
        echo "tests/run-tests.sh: no executable at build/$CONFIG/lore" >&2
        exit 2
    fi
else
    if [ -x "$ROOT/build/release/lore" ]; then
        CMD="$ROOT/build/release/lore"
    elif [ -x "$ROOT/build/debug/lore" ]; then
        CMD="$ROOT/build/debug/lore"
    else
        echo "tests/run-tests.sh: no lore binary found (pass a command, set LORE_BIN, or build build/release/lore or build/debug/lore)" >&2
        exit 2
    fi
fi

if [ -n "$SINGLE" ]; then
    case "$SINGLE" in
        /*) ;;
        *) SINGLE="$PWD/$SINGLE" ;;
    esac
    if [ ! -f "$SINGLE" ]; then
        echo "tests/run-tests.sh: test file not found: $SINGLE" >&2
        exit 2
    fi
fi

# Validate --jobs/JOBS as a decimal integer in 1..MAX_JOBS. Strip leading
# zeros first so shell arithmetic never reads the value as octal.
case "$JOBS" in
    ''|*[!0-9]*)
        echo "tests/run-tests.sh: --jobs must be an integer in 1..$MAX_JOBS" >&2
        exit 2
        ;;
esac
while case "$JOBS" in 0?*) true ;; *) false ;; esac; do
    JOBS=${JOBS#0}
done
if [ "$JOBS" = "0" ] || [ "${#JOBS}" -gt 3 ] || [ "$JOBS" -gt "$MAX_JOBS" ]; then
    echo "tests/run-tests.sh: --jobs must be an integer in 1..$MAX_JOBS" >&2
    exit 2
fi

# Strictly validate the internal --shard=I/N form: decimal components without
# leading zeros, N > 0, and 0 <= I < N. Reject anything malformed with exit 2
# so a bad shard can never divide by zero or silently select zero tests.
valid_shard_component() {
    case "$1" in
        ''|*[!0-9]*|0?*) return 1 ;;
    esac
    [ "${#1}" -le 18 ]
}
if [ "$SHARD_SET" -eq 1 ]; then
    case "$TEST_SHARD" in
        */*/*)
            echo "tests/run-tests.sh: invalid --shard '$TEST_SHARD' (expected I/N)" >&2
            exit 2
            ;;
        */*) ;;
        *)
            echo "tests/run-tests.sh: invalid --shard '$TEST_SHARD' (expected I/N)" >&2
            exit 2
            ;;
    esac
    SHARD_I=${TEST_SHARD%%/*}
    SHARD_N=${TEST_SHARD#*/}
    if ! valid_shard_component "$SHARD_I" || ! valid_shard_component "$SHARD_N" || \
       [ "$SHARD_N" = "0" ] || [ "$SHARD_I" -ge "$SHARD_N" ]; then
        echo "tests/run-tests.sh: invalid --shard '$TEST_SHARD' (expected I/N with decimal I,N, 0<=I<N)" >&2
        exit 2
    fi
fi

if [ -n "${LORE_SHARD_TMPROOT:-}" ]; then
    TMPROOT=$(mktemp -d "$LORE_SHARD_TMPROOT/shard.XXXXXX") || exit 2
else
    TMPROOT=$(mktemp -d "${TMPDIR:-/tmp}/lore-tests.XXXXXX") || exit 2
fi
SHARD_PIDS=""
terminate_shards() {
    for pid in $SHARD_PIDS; do
        if [ -n "$SETSID_BIN" ]; then
            kill -TERM -- "-$pid" 2>/dev/null || true
        else
            kill -TERM "$pid" 2>/dev/null || true
        fi
    done
    if [ -n "$SHARD_PIDS" ]; then
        sleep 0.2 2>/dev/null || sleep 1
    fi
    for pid in $SHARD_PIDS; do
        if [ -n "$SETSID_BIN" ]; then
            kill -KILL -- "-$pid" 2>/dev/null || true
        else
            kill -KILL "$pid" 2>/dev/null || true
        fi
        wait "$pid" 2>/dev/null || true
    done
    SHARD_PIDS=""
}
cleanup() {
    terminate_shards
    if [ -n "${TMPROOT:-}" ]; then
        rm -rf "$TMPROOT"
    fi
}
on_signal() {
    cleanup
    trap - EXIT HUP INT TERM
    case "$1" in
        HUP) exit 129 ;;
        INT) exit 130 ;;
        TERM) exit 143 ;;
        *) exit 1 ;;
    esac
}
trap cleanup EXIT
trap 'on_signal HUP' HUP
trap 'on_signal INT' INT
trap 'on_signal TERM' TERM

PASSED=0
FAILED=0
SKIPPED=0
TEST_INDEX=0

base_message() {
    case "$1" in
        E0000) echo "internal compiler error" ;;
        E0101) echo "invalid character" ;;
        E0102) echo "unterminated string literal" ;;
        E0103) echo "unterminated block comment" ;;
        E0104) echo "invalid escape sequence" ;;
        E0105) echo "identifier exceeds 255 bytes" ;;
        E0106) echo "integer literal out of range" ;;
        E0107) echo "string literal exceeds 65535 bytes" ;;
        E0201) echo "unexpected token" ;;
        E0202) echo "expected token" ;;
        E0203) echo "expected expression" ;;
        E0204) echo "declaration not allowed here" ;;
        E0205) echo "limit exceeded" ;;
        E0301) echo "unknown identifier" ;;
        E0302) echo "duplicate declaration" ;;
        E0303) echo "unknown type" ;;
        E0304) echo "type mismatch in initializer" ;;
        E0305) echo "wrong number of arguments" ;;
        E0306) echo "wrong argument type" ;;
        E0307) echo "condition must have type bool" ;;
        E0308) echo "invalid return" ;;
        E0309) echo "break or continue outside loop" ;;
        E0310) echo "assignment to undeclared variable" ;;
        E0311) echo "assignment type mismatch" ;;
        E0312) echo "missing return" ;;
        E0313) echo "duplicate parameter" ;;
        E0314) echo "invalid operand type for operator" ;;
        E0315) echo "invalid main function" ;;
        E0316) echo "function name cannot be used as a variable" ;;
        E0317) echo "integer literal out of range for type" ;;
        E0318) echo "unknown function" ;;
        E0319) echo "void is only valid as a function return type" ;;
        E0320) echo "unknown field" ;;
        E0321) echo "missing field in struct literal" ;;
        E0322) echo "not a struct" ;;
        E0323) echo "invalid enum variant" ;;
        E0324) echo "invalid cast" ;;
        E0325) echo "non-exhaustive match" ;;
        E0326) echo "invalid match" ;;
        E0327) echo "reference type is only allowed as a parameter, local, or return type" ;;
        E0328) echo "invalid field or payload type" ;;
        E0329) echo "invalid dereference" ;;
        E0401) echo "use of moved value" ;;
        E0402) echo "borrow conflict" ;;
        E0403) echo "assignment to borrowed value" ;;
        E0404) echo "mutation through immutable reference" ;;
        E0405) echo "invalid borrow target" ;;
        E0406) echo "cannot assign to reference" ;;
        E0407) echo "cannot move out of borrowed content" ;;
        E0408) echo "reference may outlive its target" ;;
        E0330) echo "invalid extern declaration" ;;
        E0331) echo "invalid spawn or thread operation" ;;
        E0332) echo "value is not Send" ;;
        E0333) echo "invalid contract" ;;
        E0340) echo "cyclic import" ;;
        E0341) echo "module not found" ;;
        E0342) echo "generic argument mismatch" ;;
        E0343) echo "invalid array or aggregate type" ;;
        E0344) echo "invalid index or size" ;;
        E0345) echo "invalid package manifest" ;;
        E0346) echo "dependency resolution failed" ;;
        E0347) echo "removed or changed syntax" ;;
        E0348) echo "invalid error propagation" ;;
        E0349) echo "invalid drop declaration" ;;
        E0350) echo "invalid unchecked boundary" ;;
        E0351) echo "invalid attribute or layout" ;;
        E0352) echo "invalid constant declaration or use" ;;
        E0353) echo "floating-point literal out of range for type" ;;
        E0354) echo "invalid label" ;;
        E0355) echo "contracts are only supported on while and for loops" ;;
        E0356) echo "match arm type mismatch" ;;
        E0357) echo "invalid defer statement" ;;
        E0358) echo "invalid global declaration or use" ;;
        E0359) echo "invalid function prototype" ;;
        E0360) echo "invalid format specifier" ;;
        E0361) echo "invalid goto statement" ;;
        E0362) echo "invalid trait declaration" ;;
        E0363) echo "unsatisfied trait bound" ;;
        E0364) echo "conflicting trait implementation" ;;
        E0365) echo "invalid trait implementation or method" ;;
        E0366) echo "unsupported trait or generic constraint form" ;;
        E0367) echo "recursive trait constraint" ;;
        E0368) echo "operation requires unchecked" ;;
        E0369) echo "invalid exception operation" ;;
        E0370) echo "invalid function type parameter" ;;
        E0371) echo "module-private declaration" ;;
        E0372) echo "invalid select statement" ;;
        E0373) echo "invalid atomic memory ordering" ;;
        E0409) echo "invalid error conversion" ;;
        E0410) echo "invalid function value" ;;
        E0411) echo "invalid lambda expression" ;;
        E0419) echo "invalid associated type declaration or binding" ;;
        E0420) echo "invalid associated type projection" ;;
        E0421) echo "invalid generic trait declaration or argument" ;;
        E0422) echo "invalid higher-kinded type parameter or application" ;;
        E0423) echo "duplicate or conflicting inherent method" ;;
        E0424) echo "invalid inherent implementation or method" ;;
        E0439) echo "invalid Send/Share trait implementation" ;;
        E0440) echo "conflicting Send/Share trait implementation" ;;
        E0441) echo "invalid thread-local declaration" ;;
        R0010) echo "array index out of bounds" ;;
        R0011) echo "string index out of bounds" ;;
        R0012) echo "assertion failed" ;;
        R0013) echo "allocation failed" ;;
        R0014) echo "null pointer dereference" ;;
        R0015) echo "uncaught exception" ;;
        *) echo "" ;;
    esac
}

# extract_diag <stderr-file>
# Sets D_OK, D_LINE, D_COL, D_CODE, D_MSG, D_FORMAT_OK.
extract_diag() {
    dfile=$1
    D_OK=0
    D_FORMAT_OK=0
    D_LINE=""
    D_COL=""
    D_CODE=""
    D_MSG=""
    dlines=$(wc -l < "$dfile" | tr -d ' ')
    if [ "$dlines" != "3" ]; then
        return 0
    fi
    dheader=$(sed -n '1p' "$dfile")
    dparsed=$(printf '%s\n' "$dheader" | sed -n 's/^.*:\([0-9][0-9]*\):\([0-9][0-9]*\): error\[\(E[0-9][0-9][0-9][0-9]\)\]: \(.*\)$/\1 \2 \3 \4/p')
    if [ -z "$dparsed" ]; then
        return 0
    fi
    D_LINE=${dparsed%% *}
    drest=${dparsed#* }
    D_COL=${drest%% *}
    drest=${drest#* }
    D_CODE=${drest%% *}
    D_MSG=${drest#* }
    dline2=$(sed -n '2p' "$dfile")
    dline3=$(sed -n '3p' "$dfile")
    case "$dline2" in
        "  "*) ;;
        *) return 0 ;;
    esac
    case "$dline3" in
        "  "*"^") ;;
        *) return 0 ;;
    esac
    D_FORMAT_OK=1
    D_OK=1
    return 0
}

validate_diag() {
    # validate_diag <errfile> <expected-code> <expected-span> <outfile>
    vfile=$1
    vcode=$2
    vspan=$3
    vout=$4
    if [ -s "$vout" ]; then
        return 1
    fi
    extract_diag "$vfile"
    if [ "$D_OK" != "1" ] || [ "$D_FORMAT_OK" != "1" ]; then
        return 1
    fi
    if [ "$D_CODE" != "$vcode" ]; then
        return 1
    fi
    if [ -n "$vspan" ]; then
        vstart=${vspan%%-*}
        if [ "$D_LINE:$D_COL" != "$vstart" ]; then
            return 1
        fi
    fi
    vbase=$(base_message "$D_CODE")
    if [ -z "$vbase" ]; then
        return 1
    fi
    case "$D_MSG" in
        "$vbase"|"$vbase":*) ;;
        *) return 1 ;;
    esac
    return 0
}

validate_trap_stderr() {
    # validate_trap_stderr <errfile> <expected-prefix-file> <locs-file> <frames-total>
    te=$1
    tp=$2
    tl=$3
    tf=$4
    nprefix=$(wc -l < "$tp" | tr -d ' ')
    nlines=$(wc -l < "$te" | tr -d ' ')
    if [ "$nprefix" -gt 0 ]; then
        head -n "$nprefix" "$te" > "$te.prefix"
        if ! cmp -s "$tp" "$te.prefix"; then
            rm -f "$te.prefix"
            return 1
        fi
        rm -f "$te.prefix"
    fi
    if [ "$nlines" -lt "$nprefix" ]; then
        return 1
    fi
    frame_count=$((nlines - nprefix))
    if [ -n "$tf" ]; then
        if [ "$tf" -le 32 ]; then
            want_frames=$tf
        else
            want_frames=32
        fi
        if [ "$tf" -gt 32 ]; then
            if [ "$frame_count" -ne $((want_frames + 1)) ]; then
                return 1
            fi
            lastline=$(sed -n "${nlines}p" "$te")
            if [ "$lastline" != "  ... $((tf - 32)) more frames" ]; then
                return 1
            fi
        elif [ "$frame_count" -ne "$want_frames" ]; then
            return 1
        fi
    fi
    # Validate frame line syntax for every frame line.
    i=1
    while [ "$i" -le "$frame_count" ]; do
        ln=$((nprefix + i))
        line=$(sed -n "${ln}p" "$te")
        case "$line" in
            "  at "*" in "*)
                ;;
            "  ... "*" more frames")
                ;;
            *)
                return 1
                ;;
        esac
        i=$((i + 1))
    done
    # Validate expected innermost frame locations.
    nloc=$(wc -l < "$tl" | tr -d ' ')
    if [ "$nloc" -gt 0 ]; then
        if [ "$frame_count" -lt "$nloc" ]; then
            return 1
        fi
        j=1
        while [ "$j" -le "$nloc" ]; do
            loc=$(sed -n "${j}p" "$tl")
            lc=${loc%% *}
            fn=${loc#* }
            if [ "$lc" = "$loc" ]; then
                fn=""
            fi
            line=$(sed -n "$((nprefix + j))p" "$te")
            if [ -n "$fn" ]; then
                want="  at $TEST_FILE:$lc in $fn"
                if [ "$line" != "$want" ]; then
                    return 1
                fi
            else
                case "$line" in
                    "  at $TEST_FILE:$lc in "*) ;;
                    *) return 1 ;;
                esac
            fi
            j=$((j + 1))
        done
    fi
    return 0
}

show_diff() {
    # show_diff <label> <expected-file> <actual-file>
    if command -v diff >/dev/null 2>&1; then
        echo "  $1 differs:"
        diff -u "$2" "$3" | sed 's/^/    /'
    else
        echo "  $1 differs"
    fi
}

# invoke <cmdstring> <outfile> <errfile> [args...]
invoke() {
    icmd=$1
    iout=$2
    ierr=$3
    shift 3
    if [ -n "$TIMEOUT_BIN" ]; then
        "$TIMEOUT_BIN" $TIMEOUT_FOREGROUND 25s sh -c 'exec '"$icmd"' "$@"' _ "$@" >"$iout" 2>"$ierr"
    else
        sh -c 'exec '"$icmd"' "$@"' _ "$@" >"$iout" 2>"$ierr"
    fi
    return $?
}

# Collect test files deterministically.
if [ -n "$SINGLE" ]; then
    TEST_LIST=$SINGLE
elif [ -n "$FILTER" ]; then
    TEST_LIST=$(find "$ROOT/tests/conformance" -type f -name '*.lore' -not -path '*/support/*' | LC_ALL=C sort | grep -E -- "$FILTER" || true)
else
    TEST_LIST=$(find "$ROOT/tests/conformance" -type f -name '*.lore' -not -path '*/support/*' | LC_ALL=C sort)
fi

if [ -z "$TEST_LIST" ]; then
    echo "0 passed, 0 failed, 0 skipped"
    exit 0
fi

if [ -z "$TEST_SHARD" ] && [ "$JOBS" -gt 1 ] && [ -z "$SINGLE" ]; then
    SHARD_DIR="$TMPROOT/shards"
    mkdir -p "$SHARD_DIR/tmp" || exit 2
    set --
    [ "$REF" = "1" ] && set -- "$@" --ref
    [ "$NATIVE" = "1" ] && set -- "$@" --native
    [ -n "$NATIVE_BACKEND" ] && set -- "$@" --backend "$NATIVE_BACKEND"
    [ -n "$FILTER" ] && set -- "$@" -run "$FILTER"
    si=0
    while [ "$si" -lt "$JOBS" ]; do
        if [ -n "$SETSID_BIN" ]; then
            LORE_BIN="$CMD" LORE_SHARD_TMPROOT="$SHARD_DIR/tmp" \
                "$SETSID_BIN" sh "$0" "$@" --jobs 1 --shard="$si/$JOBS" \
                > "$SHARD_DIR/$si.log" 2>&1 &
        else
            LORE_BIN="$CMD" LORE_SHARD_TMPROOT="$SHARD_DIR/tmp" \
                sh "$0" "$@" --jobs 1 --shard="$si/$JOBS" \
                > "$SHARD_DIR/$si.log" 2>&1 &
        fi
        pid=$!
        printf '%s\n' "$pid" > "$SHARD_DIR/$si.pid"
        SHARD_PIDS="${SHARD_PIDS:+$SHARD_PIDS }$pid"
        si=$((si + 1))
    done
    # Reap each shard directly so its exit code is captured without an extra
    # wrapper subshell, and keep the PID list current for signal cleanup.
    si=0
    while [ "$si" -lt "$JOBS" ]; do
        pid=$(cat "$SHARD_DIR/$si.pid" 2>/dev/null || true)
        rc=1
        if [ -n "$pid" ]; then
            rc=0
            wait "$pid" || rc=$?
        fi
        printf '%s\n' "$rc" > "$SHARD_DIR/$si.rc"
        si=$((si + 1))
    done
    SHARD_PIDS=""
    TP=0
    TF=0
    TS=0
    si=0
    while [ "$si" -lt "$JOBS" ]; do
        cat "$SHARD_DIR/$si.log" 2>/dev/null || true
        rc=$(cat "$SHARD_DIR/$si.rc" 2>/dev/null || echo 1)
        sm=$(grep -E '^[0-9]+ passed, [0-9]+ failed, [0-9]+ skipped$' \
            "$SHARD_DIR/$si.log" 2>/dev/null | tail -n 1)
        if [ -z "$sm" ]; then
            # Missing summary: count the failed shard exactly once, even when
            # its exit status is also non-zero or another shard already failed.
            TF=$((TF + 1))
        else
            sp=$(printf '%s' "$sm" | awk '{print $1}')
            sf=$(printf '%s' "$sm" | awk '{print $3}')
            ss=$(printf '%s' "$sm" | awk '{print $5}')
            TP=$((TP + sp))
            TF=$((TF + sf))
            TS=$((TS + ss))
            if [ "$rc" != "0" ] && [ "$sf" -eq 0 ]; then
                # Non-zero exit with a clean summary means the shard itself
                # failed; count it once in the reported failed total.
                TF=$((TF + 1))
            fi
        fi
        si=$((si + 1))
    done
    printf '%d passed, %d failed, %d skipped\n' "$TP" "$TF" "$TS"
    if [ "$TF" -eq 0 ]; then
        exit 0
    fi
    exit 1
fi

# Process newline-separated list (paths contain no newlines).
OLDIFS=$IFS
IFS='
'
for TEST_FILE in $TEST_LIST; do
    IFS=$OLDIFS
    TEST_INDEX=$((TEST_INDEX + 1))
    if [ -n "$TEST_SHARD" ]; then
        SHARD_I=${TEST_SHARD%%/*}
        SHARD_N=${TEST_SHARD#*/}
        if [ "$((TEST_INDEX % SHARD_N))" -ne "$SHARD_I" ]; then
            IFS='
'
            continue
        fi
    fi
    TEST_DIR=$(mktemp -d "$TMPROOT/t.XXXXXX") || exit 2
    REL=${TEST_FILE#"$ROOT"/}

    EXP_OUT="$TEST_DIR/expected_out"
    EXP_ERR="$TEST_DIR/expected_err"
    TRAP_LOCS="$TEST_DIR/expected_trap_locs"
    : > "$EXP_OUT"
    : > "$EXP_ERR"
    : > "$TRAP_LOCS"
    EXP_EXIT=0
    EXP_ERROR=""
    EXP_SPAN=""
    EXP_TRAP_FRAMES=""

    cr=$(printf '\r')
    bom=$(printf '\357\273\277')
    hfirst=1
    while IFS= read -r hline || [ -n "$hline" ]; do
        hline=${hline%"$cr"}
        if [ "$hfirst" = "1" ]; then
            hline=${hline#"$bom"}
            hfirst=0
        fi
        case "$hline" in
            "// expect-exit:"*)
                val=${hline#// expect-exit:}
                val=${val# }
                EXP_EXIT=$(printf '%s' "$val" | tr -d ' \t\r')
                ;;
            "// expect-error-span:"*)
                val=${hline#// expect-error-span:}
                val=${val# }
                EXP_SPAN=$(printf '%s' "$val" | tr -d ' \t\r')
                ;;
            "// expect-trap-location:"*)
                val=${hline#// expect-trap-location:}
                val=${val# }
                printf '%s\n' "$val" >> "$TRAP_LOCS"
                ;;
            "// expect-trap-frames:"*)
                val=${hline#// expect-trap-frames:}
                val=${val# }
                EXP_TRAP_FRAMES=$(printf '%s' "$val" | tr -d ' \t\r')
                ;;
            "// expect-error:"*)
                val=${hline#// expect-error:}
                val=${val# }
                EXP_ERROR=$(printf '%s' "$val" | tr -d ' \t\r')
                ;;
            "// expect-stderr:"*)
                val=${hline#// expect-stderr:}
                val=${val# }
                printf '%s\n' "$val" >> "$EXP_ERR"
                ;;
            "// expect:"*)
                val=${hline#// expect:}
                val=${val# }
                printf '%s\n' "$val" >> "$EXP_OUT"
                ;;
            "//"*)
                ;;
            *)
                # Stop at first non-comment, non-blank line (the code).
                if [ -z "$(printf '%s' "$hline" | tr -d ' \t\r')" ]; then
                    continue
                fi
                break
                ;;
        esac
    done < "$TEST_FILE"
    IFS='
'

    OUT1="$TEST_DIR/out1"
    ERR1="$TEST_DIR/err1"
    OUT2="$TEST_DIR/out2"
    ERR2="$TEST_DIR/err2"
    OUT3="$TEST_DIR/out3"
    ERR3="$TEST_DIR/err3"
    FAIL_REASON=""

    if [ -n "$EXP_ERROR" ]; then
        # Invalid program: check and run must both fail with the same diagnostic.
        invoke "$CMD" "$OUT1" "$ERR1" check "$TEST_FILE"
        RC=$?
        if [ "$RC" != "1" ]; then
            FAIL_REASON="check exit $RC, expected 1"
        elif [ -s "$OUT1" ]; then
            FAIL_REASON="check produced stdout on error"
        elif ! validate_diag "$ERR1" "$EXP_ERROR" "$EXP_SPAN" "$OUT1"; then
            FAIL_REASON="diagnostic mismatch (expected $EXP_ERROR ${EXP_SPAN:-})"
        else
            invoke "$CMD" "$OUT2" "$ERR2" run "$TEST_FILE"
            RC2=$?
            if [ "$RC2" != "1" ]; then
                FAIL_REASON="run exit $RC2, expected 1"
            elif [ -s "$OUT2" ]; then
                FAIL_REASON="run produced stdout on compile error"
            elif ! validate_diag "$ERR2" "$EXP_ERROR" "$EXP_SPAN" "$OUT2"; then
                FAIL_REASON="run diagnostic mismatch"
            elif ! cmp -s "$ERR1" "$ERR2"; then
                FAIL_REASON="run diagnostic differs from check diagnostic"
            fi
            if [ -z "$FAIL_REASON" ] && [ "$NATIVE" = "1" ]; then
                invoke "$CMD" "$OUT3" "$ERR3" build --trap-frames "$TEST_FILE" -o "$TEST_DIR/reject_prog"
                RC3=$?
                if [ "$RC3" != "1" ]; then
                    FAIL_REASON="build exit $RC3 on compile error, expected 1"
                elif [ -s "$OUT3" ]; then
                    FAIL_REASON="build produced stdout on compile error"
                elif ! cmp -s "$ERR1" "$ERR3"; then
                    FAIL_REASON="build diagnostic differs from check diagnostic"
                fi
            fi
        fi

        if [ -z "$FAIL_REASON" ] && [ "$REF" = "1" ]; then
            invoke "$REF_CMD" "$OUT2" "$ERR2" check "$TEST_FILE"
            RRC=$?
            if [ "$RRC" != "1" ]; then
                FAIL_REASON="reference check exit $RRC, expected 1"
            elif [ -s "$OUT2" ]; then
                FAIL_REASON="reference produced stdout on error"
            elif ! validate_diag "$ERR2" "$EXP_ERROR" "$EXP_SPAN" "$OUT2"; then
                FAIL_REASON="reference diagnostic mismatch"
            else
                extract_diag "$ERR1"
                T_LINE=$D_LINE; T_COL=$D_COL; T_CODE=$D_CODE
                extract_diag "$ERR2"
                if [ "$D_CODE" != "$T_CODE" ] || [ "$D_LINE" != "$T_LINE" ] || [ "$D_COL" != "$T_COL" ]; then
                    FAIL_REASON="reference diagnostic code/position differs from target"
                fi
            fi
        fi

        if [ -z "$FAIL_REASON" ]; then
            PASSED=$((PASSED + 1))
            echo "PASS $REL"
        else
            FAILED=$((FAILED + 1))
            echo "FAIL $REL: $FAIL_REASON"
            if [ -s "$ERR1" ]; then
                echo "  stderr:"
                sed -n '1,3p' "$ERR1" | cut -c1-240 | sed 's/^/    /'
            fi
            if [ -s "$ERR2" ]; then
                echo "  second stderr:"
                sed -n '1,3p' "$ERR2" | cut -c1-240 | sed 's/^/    /'
            fi
        fi
    else
        # Valid program: run and compare stdout, stderr, exit code.
        if [ "$NATIVE" = "1" ]; then
            if [ -n "$NATIVE_BACKEND" ]; then
                invoke "$CMD" "$OUT2" "$ERR2" build --backend="$NATIVE_BACKEND" --trap-frames "$TEST_FILE" -o "$TEST_DIR/native_prog"
            else
                invoke "$CMD" "$OUT2" "$ERR2" build --trap-frames "$TEST_FILE" -o "$TEST_DIR/native_prog"
            fi
            BRC=$?
            if [ "$BRC" != "0" ]; then
                FAIL_REASON="native build exit $BRC"
                if [ -s "$ERR2" ]; then
                    sed -n '1,8p' "$ERR2" | cut -c1-240 | sed 's/^/    /'
                fi
            elif [ -s "$OUT2" ]; then
                FAIL_REASON="native build produced stdout"
            else
                invoke "$TEST_DIR/native_prog" "$OUT1" "$ERR1"
            fi
            RC=$?
            if [ -z "$FAIL_REASON" ]; then
                if [ "$RC" = "124" ] || [ "$RC" = "137" ]; then
                    FAIL_REASON="timeout"
                elif [ "$RC" != "$EXP_EXIT" ]; then
                    FAIL_REASON="native exit $RC, expected $EXP_EXIT"
                elif ! cmp -s "$EXP_OUT" "$OUT1"; then
                    FAIL_REASON="stdout mismatch"
                elif [ "$EXP_EXIT" = "101" ]; then
                    if ! validate_trap_stderr "$ERR1" "$EXP_ERR" "$TRAP_LOCS" "$EXP_TRAP_FRAMES"; then
                        FAIL_REASON="trap stderr mismatch"
                    fi
                elif ! cmp -s "$EXP_ERR" "$ERR1"; then
                    FAIL_REASON="stderr mismatch"
                fi
            fi
            if [ -z "$FAIL_REASON" ]; then
                invoke "$CMD" "$OUT2" "$ERR2" run "$TEST_FILE"
                VRC=$?
                if [ "$VRC" != "$RC" ]; then
                    FAIL_REASON="VM exit $VRC differs from native $RC"
                elif ! cmp -s "$OUT1" "$OUT2"; then
                    FAIL_REASON="VM stdout differs from native"
                elif ! cmp -s "$ERR1" "$ERR2"; then
                    FAIL_REASON="VM stderr differs from native"
                fi
            fi
        else
            invoke "$CMD" "$OUT1" "$ERR1" run "$TEST_FILE"
            RC=$?
            if [ "$RC" = "124" ] || [ "$RC" = "137" ]; then
                FAIL_REASON="timeout"
            elif [ "$RC" != "$EXP_EXIT" ]; then
                FAIL_REASON="exit $RC, expected $EXP_EXIT"
            elif ! cmp -s "$EXP_OUT" "$OUT1"; then
                FAIL_REASON="stdout mismatch"
            elif [ "$EXP_EXIT" = "101" ]; then
                if ! validate_trap_stderr "$ERR1" "$EXP_ERR" "$TRAP_LOCS" "$EXP_TRAP_FRAMES"; then
                    FAIL_REASON="trap stderr mismatch"
                fi
            elif ! cmp -s "$EXP_ERR" "$ERR1"; then
                FAIL_REASON="stderr mismatch"
            fi
        fi

        if [ -z "$FAIL_REASON" ] && [ "$REF" = "1" ]; then
            invoke "$REF_CMD" "$OUT3" "$ERR3" run "$TEST_FILE"
            RRC=$?
            if [ "$RRC" != "$RC" ]; then
                FAIL_REASON="reference exit $RRC differs from target $RC"
            elif ! cmp -s "$OUT1" "$OUT3"; then
                FAIL_REASON="reference stdout differs from target"
            elif ! cmp -s "$ERR1" "$ERR3"; then
                FAIL_REASON="reference stderr differs from target"
            fi
        fi

        if [ -z "$FAIL_REASON" ]; then
            PASSED=$((PASSED + 1))
            echo "PASS $REL"
        else
            FAILED=$((FAILED + 1))
            echo "FAIL $REL: $FAIL_REASON"
            if [ "$FAIL_REASON" = "stdout mismatch" ] || [ "$FAIL_REASON" = "reference stdout differs from target" ] || [ "$FAIL_REASON" = "VM stdout differs from native" ]; then
                if [ "$FAIL_REASON" = "stdout mismatch" ]; then
                    show_diff "stdout" "$EXP_OUT" "$OUT1"
                elif [ "$FAIL_REASON" = "reference stdout differs from target" ]; then
                    show_diff "reference-vs-target stdout" "$OUT1" "$OUT3"
                else
                    show_diff "VM-vs-native stdout" "$OUT1" "$OUT2"
                fi
            fi
            if [ "$FAIL_REASON" = "stderr mismatch" ]; then
                show_diff "stderr" "$EXP_ERR" "$ERR1"
            fi
            if [ -s "$ERR1" ] && [ "$FAIL_REASON" != "stderr mismatch" ]; then
                echo "  stderr:"
                sed -n '1,3p' "$ERR1" | cut -c1-240 | sed 's/^/    /'
            fi
            if [ "$REF" = "1" ] && [ -s "$ERR3" ] && [ "$FAIL_REASON" = "reference stderr differs from target" ]; then
                show_diff "reference-vs-target stderr" "$ERR1" "$ERR3"
            fi
        fi
    fi

    IFS='
'
done
IFS=$OLDIFS

printf '%d passed, %d failed, %d skipped\n' "$PASSED" "$FAILED" "$SKIPPED"
if [ "$FAILED" -eq 0 ]; then
    exit 0
fi
exit 1
