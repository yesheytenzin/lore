#!/usr/bin/env bash
# Build-pipeline integration tests: IR/verifier unit test, C emission and
# native build/run via the system C compiler.
set -eu

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
cd "$ROOT"

TMPBASE="${TMPDIR:-/tmp}"
mkdir -p "$TMPBASE"
TMP="$(mktemp -d "$TMPBASE/lang-build-tests.XXXXXX")"
cleanup() { rm -rf "$TMP"; }
trap cleanup EXIT

STRICT=(-std=c11 -Isrc -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE=1
  -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wcast-qual
  -Wstrict-prototypes -Wmissing-prototypes -Wvla -Wformat=2 -fno-common
  -Werror=implicit-function-declaration -Werror)

fail() {
  echo "FAIL: $*" >&2
  exit 1
}

pass() {
  echo "PASS: $*"
}

# ---- IR + verifier unit test (strict, then ASan/UBSan) -------------------
cc "${STRICT[@]}" tests/unit/test_ir.c src/ir/*.c src/codegen/*.c src/backend/*.c \
  src/build/*.c src/frontend/*.c src/query/*.c src/store/*.c -o "$TMP/ir_test"
"$TMP/ir_test"
pass "unit test_ir strict"

cc "${STRICT[@]}" -g -O1 -fsanitize=address,undefined \
  -fno-omit-frame-pointer tests/unit/test_ir.c src/ir/*.c \
  src/codegen/*.c src/backend/*.c src/build/*.c src/frontend/*.c src/query/*.c src/store/*.c -o "$TMP/ir_test_san"
"$TMP/ir_test_san"
pass "unit test_ir ASan/UBSan"

# ---- build driver --------------------------------------------------------
cc "${STRICT[@]}" tests/build/test_build.c src/ir/*.c src/codegen/*.c \
  src/backend/*.c src/build/*.c src/frontend/*.c src/query/*.c src/store/*.c -o "$TMP/builder"
DRIVER="$TMP/builder"

# ---- hello ----------------------------------------------------------------
cat > "$TMP/hello.lore" <<'EOF'
fn main() -> i32 {
    print_str("hello, world!");
    print_nl();
    return 0;
}
EOF
"$DRIVER" build "$TMP/hello.lore" "$TMP/hello" 0
set +e
"$TMP/hello" > "$TMP/hello.out" 2> "$TMP/hello.err"
rc=$?
set -e
[ "$rc" -eq 0 ] || fail "hello exit $rc"
[ "$(cat "$TMP/hello.out")" = "hello, world!" ] || fail "hello stdout"
[ ! -s "$TMP/hello.err" ] || fail "hello stderr not empty"
pass "hello build/run"

# ---- arithmetic loop + exit code -----------------------------------------
cat > "$TMP/loop.lore" <<'EOF'
fn main() -> i32 {
    i32 sum = 0;
    i32 i = 1;
    while i <= 10 {
        sum = sum + i;
        i = i + 1;
    }
    print_i32(sum);
    print_nl();
    return 7;
}
EOF
"$DRIVER" build "$TMP/loop.lore" "$TMP/loop" 2
set +e
"$TMP/loop" > "$TMP/loop.out"
rc=$?
set -e
[ "$rc" -eq 7 ] || fail "loop exit expected 7 got $rc"
[ "$(cat "$TMP/loop.out")" = "55" ] || fail "loop stdout: $(cat "$TMP/loop.out")"
pass "arithmetic while loop + main exit code"

# ---- fibonacci recursion --------------------------------------------------
cat > "$TMP/fib.lore" <<'EOF'
fn fib(n: i64) -> i64 {
    if n <= 1 { return n; }
    return fib(n - 1) + fib(n - 2);
}
fn main() -> i32 {
    print_i64(fib(10));
    print_nl();
    return 0;
}
EOF
"$DRIVER" build "$TMP/fib.lore" "$TMP/fib" 1
"$TMP/fib" > "$TMP/fib.out"
[ "$(cat "$TMP/fib.out")" = "55" ] || fail "fib stdout: $(cat "$TMP/fib.out")"
pass "recursive fibonacci"

# ---- if/else, array indexing, for loop, bool/u64 printing ---------------
cat > "$TMP/array.lore" <<'EOF'
fn main() -> i32 {
    i32[5] a = [5, 4, 3, 2, 1];
    i32 sum = 0;
    for v in a {
        sum = sum + v;
    }
    a[2] = 10;
    sum = sum + a[2];
    if sum == 25 {
        print_str("yes");
    } else {
        print_str("no");
    }
    print_nl();
    print_bool(sum == 25);
    print_nl();
    print_u64(42);
    print_nl();
    return 0;
}
EOF
"$DRIVER" build "$TMP/array.lore" "$TMP/array" 0
"$TMP/array" > "$TMP/array.out"
expected=$'yes\ntrue\n42'
[ "$(cat "$TMP/array.out")" = "$expected" ] || fail "array stdout: $(cat "$TMP/array.out")"
pass "if/else + array indexing + for loop"

# ---- void main + stderr ------------------------------------------------
cat > "$TMP/voidmain.lore" <<'EOF'
fn main() -> void {
    eprint_str("err");
    eprint_nl();
    print_str("out");
    print_nl();
}
EOF
"$DRIVER" build "$TMP/voidmain.lore" "$TMP/voidmain" 0
"$TMP/voidmain" > "$TMP/voidmain.out" 2> "$TMP/voidmain.err"
[ "$(cat "$TMP/voidmain.out")" = "out" ] || fail "voidmain stdout"
[ "$(cat "$TMP/voidmain.err")" = "err" ] || fail "voidmain stderr"
pass "void main + eprint_str"

# ---- deterministic IR/C dumps -------------------------------------------
"$DRIVER" emit-ir "$TMP/array.lore" > "$TMP/a.ir"
"$DRIVER" emit-ir "$TMP/array.lore" > "$TMP/b.ir"
cmp -s "$TMP/a.ir" "$TMP/b.ir" || fail "IR dump not deterministic"
grep -q "ir v1" "$TMP/a.ir" || fail "IR dump missing header"
"$DRIVER" emit-asm "$TMP/array.lore" > "$TMP/a.s"
"$DRIVER" emit-asm "$TMP/array.lore" > "$TMP/b.s"
cmp -s "$TMP/a.s" "$TMP/b.s" || fail "asm dump not deterministic"
grep -q ".text" "$TMP/a.s" || fail "asm dump missing .text"
grep -q "main:" "$TMP/a.s" || fail "asm dump missing main label"
pass "deterministic --emit=ir and --emit=asm"

# ---- compile error returns nonzero cleanly, no output -------------------
cat > "$TMP/bad.lore" <<'EOF'
fn main() -> i32 {
    return missing_name;
}
EOF
set +e
"$DRIVER" build "$TMP/bad.lore" "$TMP/bad" 0 > "$TMP/bad.out" 2> "$TMP/bad.err"
rc=$?
set -e
[ "$rc" -ne 0 ] || fail "compile error returned 0"
[ ! -e "$TMP/bad" ] || fail "compile error left output file"
[ -s "$TMP/bad.err" ] || fail "compile error printed nothing"
pass "compile error fails cleanly"

# ---- runtime bounds trap ------------------------------------------------
cat > "$TMP/bounds.lore" <<'EOF'
fn main() -> i32 {
    i32[2] a = [1, 2];
    return a[5];
}
EOF
"$DRIVER" build "$TMP/bounds.lore" "$TMP/bounds" 0
set +e
"$TMP/bounds" > "$TMP/bounds.out" 2> "$TMP/bounds.err"
rc=$?
set -e
[ "$rc" -eq 101 ] || fail "bounds trap exit expected 101 got $rc"
grep -q "R0001" "$TMP/bounds.err" || fail "bounds trap missing R0001"
pass "array bounds trap"

# ---- optimizer: folding/dead code visible at -O1, deterministic -------
cat > "$TMP/fold.lore" <<'EOF'
fn main() -> i32 {
    i32 x = 1 + 2 * 3;
    4 + 5;
    if true {
        print_i32(x);
        print_nl();
    } else {
        print_i32(777);
        print_nl();
    }
    return x;
}
EOF
"$DRIVER" emit-ir "$TMP/fold.lore" 0 > "$TMP/fold0.ir"
"$DRIVER" emit-ir "$TMP/fold.lore" 1 > "$TMP/fold1.ir"
"$DRIVER" emit-ir "$TMP/fold.lore" 1 > "$TMP/fold1b.ir"
cmp -s "$TMP/fold1.ir" "$TMP/fold1b.ir" || fail "optimized IR not deterministic"
grep -q "add" "$TMP/fold0.ir" || fail "O0 IR lost arithmetic"
grep -q "push.i32.*7" "$TMP/fold1.ir" || fail "O1 IR missing folded 7"
if grep -q "add" "$TMP/fold1.ir"; then fail "O1 IR still has add"; fi
if grep -q "777" "$TMP/fold1.ir"; then fail "O1 IR kept dead else"; fi
"$DRIVER" build "$TMP/fold.lore" "$TMP/fold" 2
set +e
"$TMP/fold" > "$TMP/fold.out"
rc=$?
set -e
[ "$rc" -eq 7 ] || fail "optimized fold exit expected 7 got $rc"
[ "$(cat "$TMP/fold.out")" = "7" ] || fail "optimized fold stdout: $(cat "$TMP/fold.out")"
pass "optimizer constant folding + dead code -O1/-O2"

# ---- structs: constructor, field read/write, nested lvalue ------------
cat > "$TMP/struct.lore" <<'EOF'
struct Pair { a: i32, b: i32 }
struct Inner { v: i32 }
struct Outer { in_: Inner, n: i32 }
fn bump(v: i32) -> i32 { return v + 1; }
fn sum(p: Pair) -> i32 { return p.a + p.b; }
fn main() -> i32 {
    Pair p = Pair(3, 4);
    p.a = bump(p.a);
    print_i32(sum(p));
    print_nl();
    print_i32(p.b);
    print_nl();
    Outer o = Outer(Inner(10), 2);
    o.in_.v = o.in_.v + 5;
    print_i32(o.in_.v + o.n);
    print_nl();
    return 0;
}
EOF
for opt in 0 1 2; do
  "$DRIVER" build "$TMP/struct.lore" "$TMP/struct$opt" "$opt"
  "$TMP/struct$opt" > "$TMP/struct$opt.out"
  expected=$'8\n4\n17'
  [ "$(cat "$TMP/struct$opt.out")" = "$expected" ] || fail "struct -O$opt stdout: $(cat "$TMP/struct$opt.out")"
done
pass "struct constructor + field read/write (-O0..-O2)"

# ---- enums with payloads + match patterns/guards -----------------------
cat > "$TMP/enum.lore" <<'EOF'
enum Color { Red, Green, Blue }
enum Opt { Some(i32), None }
fn code(c: Color) -> i32 {
    match c {
        Color::Red => { return 1; }
        Color::Green if true => { return 2; }
        _ => { return 3; }
    }
    return 0;
}
fn classify(n: i32) -> i32 {
    match n {
        0 => { return 10; }
        1 if true => { return 20; }
        k => { return k + 1; }
    }
    return 0;
}
fn boolcode(b: bool) -> i32 {
    match b {
        true => { return 7; }
        false => { return 8; }
    }
    return 0;
}
fn main() -> i32 {
    Color c = Color::Green;
    print_i32(code(c)); print_nl();
    print_i32(code(Color::Red)); print_nl();
    print_i32(code(Color::Blue)); print_nl();
    print_i32(classify(0)); print_nl();
    print_i32(classify(1)); print_nl();
    print_i32(classify(41)); print_nl();
    print_i32(boolcode(true)); print_nl();
    print_i32(boolcode(false)); print_nl();
    Opt x = Opt::Some(42);
    match x {
        Opt::None => { print_str("none"); }
        Opt::Some => { print_str("some"); }
    }
    print_nl();
    return 0;
}
EOF
for opt in 0 1 2; do
  "$DRIVER" build "$TMP/enum.lore" "$TMP/enum$opt" "$opt"
  "$TMP/enum$opt" > "$TMP/enum$opt.out"
  expected=$'2\n1\n3\n10\n20\n42\n7\n8\nsome'
  [ "$(cat "$TMP/enum$opt.out")" = "$expected" ] || fail "enum -O$opt stdout: $(cat "$TMP/enum$opt.out")"
done
pass "enums with payloads + match (-O0..-O2)"

# ---- payload-binding + string literal patterns -------------------------
cat > "$TMP/patterns.lore" <<'EOF'
enum Option { None, Some(i32) }
enum Result { Ok(i32), Err(str) }
enum Shape { Empty, Circle(i32), Rect(i32, i32) }
enum Inner { Pair(bool, str), Solo(i32) }
enum Outer { Wrap(Inner), Plain }
enum Msg { Text(str), Empty }
fn unwrap(o: Option, d: i32) -> i32 {
    match o {
        Option::None => { return d; }
        Option::Some(x) => { return x; }
    }
    return -1;
}
fn result_code(r: Result) -> i32 {
    match r {
        Result::Ok(x) => { return x; }
        Result::Err(e) if e == "bad" => { return 100; }
        Result::Err(_) => { return 200; }
    }
    return -1;
}
fn area(s: Shape) -> i32 {
    match s {
        Shape::Empty => { return 0; }
        Shape::Circle(r) => { return r * 2; }
        Shape::Rect(w, 0) => { return w; }
        Shape::Rect(w, h) => { return w * h; }
    }
    return -1;
}
fn nested(o: Outer) -> i32 {
    match o {
        Outer::Wrap(Inner::Solo(v)) => { return v; }
        Outer::Wrap(Inner::Pair(true, s)) => { return str_len(s) as i32; }
        Outer::Wrap(Inner::Pair(false, _)) => { return 77; }
        Outer::Plain => { return 88; }
    }
    return -1;
}
fn classify(s: str) -> i32 {
    match s {
        "hello" => { return 1; }
        "a\nb" => { return 2; }
        "q\"z" => { return 3; }
        "\x41" => { return 4; }
        _ => { return 9; }
    }
    return -1;
}
fn msg_code(m: Msg) -> i32 {
    match m {
        Msg::Empty => { return 0; }
        Msg::Text("hi") => { return 1; }
        Msg::Text(s) => { return 3 + (str_len(s) as i32); }
    }
    return -1;
}
fn main() -> i32 {
    print_i32(unwrap(Option::Some(41), 0)); print_nl();
    print_i32(result_code(Result::Err("bad"))); print_nl();
    print_i32(area(Shape::Rect(3, 4))); print_nl();
    print_i32(nested(Outer::Wrap(Inner::Pair(true, "abc")))); print_nl();
    print_i32(classify("a\nb")); print_nl();
    print_i32(classify("A")); print_nl();
    print_i32(msg_code(Msg::Text("hi"))); print_nl();
    print_i32(msg_code(Msg::Text("xy"))); print_nl();
    return 0;
}
EOF
"$DRIVER" emit-ir "$TMP/patterns.lore" 0 > "$TMP/patterns.ir"
grep -q "enum.payload" "$TMP/patterns.ir" || fail "patterns IR missing enum.payload"
grep -q "enum.tag" "$TMP/patterns.ir" || fail "patterns IR missing enum.tag"
for opt in 0 1 2; do
  "$DRIVER" build "$TMP/patterns.lore" "$TMP/patterns$opt" "$opt"
  "$TMP/patterns$opt" > "$TMP/patterns$opt.out"
  expected=$'41\n100\n12\n3\n2\n4\n1\n5'
  [ "$(cat "$TMP/patterns$opt.out")" = "$expected" ] || fail "patterns -O$opt stdout: $(cat "$TMP/patterns$opt.out")"
done
pass "payload-binding + string literal patterns (-O0..-O2)"

# ---- strings: concat/len/index/equality/for over str -------------------
cat > "$TMP/strings.lore" <<'EOF'
fn main() -> i32 {
    str a = "ab";
    str b = "cd";
    str c = str_concat(a, b);
    print_str(c); print_nl();
    usize n = str_len(c);
    if n == 4 { print_str("len"); } else { print_str("bad"); }
    print_nl();
    u8 ch = c[1];
    if ch == 98 { print_str("byte"); } else { print_str("badbyte"); }
    print_nl();
    print_bool(a == "ab"); print_nl();
    print_bool(a != b); print_nl();
    str d = a + b;
    print_bool(d == c); print_nl();
    print_bool(a < b); print_nl();
    print_bool(b > a); print_nl();
    i32 count = 0;
    for x in c {
        if x == 99 { count = count + 1; }
    }
    print_i32(count); print_nl();
    return 0;
}
EOF
for opt in 0 1 2; do
  "$DRIVER" build "$TMP/strings.lore" "$TMP/strings$opt" "$opt"
  "$TMP/strings$opt" > "$TMP/strings$opt.out"
  expected=$'abcd\nlen\nbyte\ntrue\ntrue\ntrue\ntrue\ntrue\n1'
  [ "$(cat "$TMP/strings$opt.out")" = "$expected" ] || fail "strings -O$opt stdout: $(cat "$TMP/strings$opt.out")"
done
pass "strings concat/+/len/index/comparison/for (-O0..-O2)"

# ---- string bounds trap + assert runtime error -------------------------
cat > "$TMP/strbounds.lore" <<'EOF'
fn main() -> i32 {
    str s = "hi";
    u8 ch = s[2];
    if ch == 0 { return 0; }
    return 1;
}
EOF
"$DRIVER" build "$TMP/strbounds.lore" "$TMP/strbounds" 1
set +e
"$TMP/strbounds" > /dev/null 2> "$TMP/strbounds.err"
rc=$?
set -e
[ "$rc" -eq 101 ] || fail "string bounds trap exit expected 101 got $rc"
grep -q "R0001" "$TMP/strbounds.err" || fail "string bounds trap missing R0001"
cat > "$TMP/assert.lore" <<'EOF'
fn main() -> i32 {
    assert(1 + 1 == 2);
    assert(false);
    return 0;
}
EOF
"$DRIVER" build "$TMP/assert.lore" "$TMP/assert" 1
set +e
"$TMP/assert" > "$TMP/assert.out" 2> "$TMP/assert.err"
rc=$?
set -e
[ "$rc" -eq 1 ] || fail "assert failure exit expected 1 got $rc"
grep -q "assertion failed" "$TMP/assert.err" || fail "assert failure message"
if grep -q "R000" "$TMP/assert.err"; then fail "assert used unregistered R code"; fi
pass "string bounds R0001 trap + assert failure"

# ---- compound assignments: local/field/array/float ---------------------
cat > "$TMP/compound.lore" <<'EOF'
struct Pair { a: i32, b: i32 }
fn main() -> i32 {
    i32 x = 10;
    x += 5;
    x -= 3;
    x *= 2;
    x /= 4;
    x %= 4;
    print_i32(x); print_nl();
    Pair p = Pair(4, 7);
    p.a *= 3;
    p.b -= 2;
    print_i32(p.a); print_nl();
    print_i32(p.b); print_nl();
    i32[3] a = [1, 2, 3];
    a[1] += 7;
    print_i32(a[1]); print_nl();
    f64 f = 1.5;
    f += 0.25;
    f *= 2.0;
    print_bool(f == 3.5); print_nl();
    return 0;
}
EOF
for opt in 0 1 2; do
  "$DRIVER" build "$TMP/compound.lore" "$TMP/compound$opt" "$opt"
  "$TMP/compound$opt" > "$TMP/compound$opt.out"
  expected=$'2\n12\n5\n9\ntrue'
  [ "$(cat "$TMP/compound$opt.out")" = "$expected" ] || fail "compound -O$opt stdout: $(cat "$TMP/compound$opt.out")"
done
pass "compound assignments local/field/array/float (-O0..-O2)"

# ---- run helper ---------------------------------------------------------
"$DRIVER" run "$TMP/hello.lore" > "$TMP/run.out"
[ "$(cat "$TMP/run.out")" = "hello, world!" ] || fail "run helper stdout"
pass "lang_run_native_file"

echo "all build tests passed"
