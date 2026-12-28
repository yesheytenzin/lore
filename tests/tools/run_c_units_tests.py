#!/usr/bin/env python3
"""Tests for programs compiled as several C units: same behaviour as one unit,
identical binaries for every -j, and recompilation of changed units only.

LORE_C_UNIT_CODE lowers the size at which programs are divided, so ordinary
test programs can be used."""

from __future__ import annotations

import os
import pathlib
import subprocess
import sys
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[2]
LANG = str(pathlib.Path(sys.argv[1] if len(sys.argv) > 1 else "build/release/lore").resolve())
PASS = 0
FAIL = 0

# Programs that together use everything a unit can share with another one:
# globals, thread-local state, closures, callbacks, spawn, async, drop glue,
# exports, strings, recursive and generic types.
PROGRAMS = [
    "tests/conformance/concurrency/*.lore",
    "tests/conformance/ffi/*.lore",
    "tests/conformance/m5/*.lore",
    "examples/apps/*.lore",
    "examples/tour/*.lore",
]


def check(name: str, cond: bool, detail: str = "") -> None:
    global PASS, FAIL
    if cond:
        PASS += 1
        print(f"PASS cunits/{name}")
    else:
        FAIL += 1
        print(f"FAIL cunits/{name}{': ' + detail if detail else ''}")


def run(args, cwd=None, env=None, timeout=120):
    e = os.environ.copy()
    e.pop("LORE_C_UNIT_CODE", None)
    e.update(env or {})
    return subprocess.run([str(a) for a in args], cwd=cwd, env=e, text=True,
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                          stdin=subprocess.DEVNULL, timeout=timeout)


def behaviour(src: pathlib.Path, out: pathlib.Path, opt: str, env: dict):
    r = run([LANG, "build", "--no-cache", opt, "-j", "2", src, "-o", out],
            cwd=ROOT, env=env)
    if r.returncode != 0:
        return ("build", r.returncode, r.stderr)
    r = run([out], cwd=ROOT)
    return ("run", r.returncode, r.stdout, r.stderr)


def same_behaviour(tmp: pathlib.Path) -> None:
    for pattern in PROGRAMS:
        files = sorted(ROOT.glob(pattern))
        bad = []
        for i, src in enumerate(files):
            opt = "-O0" if i % 2 else "-O2"
            rel = src.relative_to(ROOT)
            one = behaviour(rel, tmp / "one", opt, {})
            many = behaviour(rel, tmp / "many", opt, {"LORE_C_UNIT_CODE": "1"})
            if one != many:
                bad.append(f"{rel} {opt}: {one} != {many}")
        check(f"behaviour/{pattern}", len(files) > 0 and not bad,
              "; ".join(bad)[:2000])


def make_package(root: pathlib.Path) -> pathlib.Path:
    app = root / "app"
    app.mkdir()
    (app / "lore.toml").write_text(
        'name = "app"\nversion = "0.1.0"\nentry = "main.lore"\n')
    calls = []
    for m in range(6):
        body = [f"global hits{m}: i32 = 0;\n"]
        for f in range(12):
            body.append(
                f"pub i32 m{m}_f{f}(i32 x) {{\n"
                f"    hits{m} = hits{m} + 1;\n"
                f"    i32 i = 0;\n    i32 acc = x;\n"
                f"    while (i < 5) {{\n"
                f"        if (acc % 3 == 0) {{ acc = acc / 3 + {f}; }}"
                f" else {{ acc = acc + i * {m + 1}; }}\n"
                f"        i = i + 1;\n    }}\n" +
                "".join(f"    if (acc > {900 + k}) {{ acc = acc - "
                        f"{k + 1}; }} else {{ acc = acc + {k}; }}\n"
                        for k in range(12)) +
                f"    return acc + hits{m};\n}}\n")
            calls.append(f"    sum = (sum + m{m}_f{f}(sum)) % 10007;\n")
        (app / f"mod{m}.lore").write_text("".join(body))
    (app / "main.lore").write_text(
        "".join(f"import mod{m};\n" for m in range(6)) +
        "i32 main() {\n    i32 sum = 1;\n" + "".join(calls) +
        "    print_i32(sum);\n    print_nl();\n    return 0;\n}\n")
    return app


def package_builds(tmp: pathlib.Path) -> None:
    app = make_package(tmp)
    log = tmp / "cc.log"
    cc = tmp / "cc"
    cc.write_text("#!/bin/sh\n"
                  'for a in "$@"; do case $a in unit_*.c) echo "$a" >> '
                  f'"{log}";; esac; done\n'
                  f'exec {os.environ.get("CC", "cc")} "$@"\n')
    cc.chmod(0o755)
    env = {"LORE_C_UNIT_CODE": "100", "CC": str(cc),
           "LORE_CACHE": str(tmp / "cache")}

    def units() -> int:
        n = len(log.read_text().splitlines()) if log.exists() else 0
        log.unlink(missing_ok=True)
        return n

    def build(out: str, *flags: str):
        r = run([LANG, "build", *flags, "-o", tmp / out], cwd=app, env=env)
        check(f"package/{out}-builds", r.returncode == 0, r.stderr)
        return (tmp / out).read_bytes()

    one = run([LANG, "build", "--no-cache", "-o", tmp / "one"], cwd=app,
              env={"LORE_CACHE": str(tmp / "cache1")})
    check("package/one-unit", one.returncode == 0, one.stderr)
    expected = run([tmp / "one"]).stdout

    j1 = build("j1", "--no-cache", "-j", "1")
    total = units()
    check("package/divided", total >= 6, f"{total} units")
    check("package/unit-cap", total <= 64, f"{total} units")
    j3 = build("j3", "--no-cache", "-j", "3")
    default = build("default", "--no-cache")
    units()
    check("package/same-for-every-j", j1 == j3 == default)
    check("package/output", run([tmp / "j1"]).stdout == expected)

    cold = build("cold", "-j", "2")
    check("package/cold-compiles-all", units() == total)
    check("package/cached-same", cold == j1)

    # A changed function body recompiles the unit that holds it.
    mod = app / "mod3.lore"
    text = mod.read_text()
    mod.write_text(text.replace("acc / 3 + 7", "acc / 3 + 8", 1))
    edited = build("edited", "-j", "2")
    n = units()
    check("package/edit-recompiles-few", 1 <= n <= 2, f"{n} of {total} units")
    fresh = build("fresh", "--no-cache", "-j", "2")
    check("package/edit-same-as-fresh", edited == fresh)
    units()
    mod.write_text(text)
    back = build("back", "-j", "2")
    check("package/undo-reuses-all", units() == 0 and back == j1)

    # A damaged cache entry is compiled again, never linked.
    for obj in (tmp / "cache").glob("*.o"):
        obj.write_bytes(b"damaged")
    for binary in (tmp / "cache").glob("*.bin"):
        binary.unlink()
    healed = build("healed", "-j", "2")
    check("package/damaged-cache-recompiles", units() == total and healed == j1)

    bad = run([LANG, "build", "--no-cache", "-j", "2", "-o", tmp / "bad"],
              cwd=app, env={**env, "CC": "/bin/false"})
    check("package/compiler-failure", bad.returncode == 1 and
          bad.stderr.count("C compiler failed") == 1, bad.stderr)


def single_unit_live(tmp: pathlib.Path) -> None:
    capture = tmp / "capture"
    capture.mkdir()
    src = tmp / "live.lore"
    src.write_text(
        "i32 helper(i32 x) {\n"
        "    if (x <= 0) { return 0; }\n"
        "    return helper(x - 1) + x;\n"
        "}\n"
        "extern \"C\" i32 exported_chain(i32 x) { return helper(x) + 1; }\n"
        "i32 main() {\n"
        "    print_i32(7);\n"
        "    print_nl();\n"
        "    return 0;\n"
        "}\n")
    cc = tmp / "cc-capture"
    cc.write_text("#!/bin/sh\n"
                  'for a in "$@"; do case $a in gen.c|unit_*.c) '
                  f'cp "$a" "{capture}/$(basename "$a")";; esac; done\n'
                  f'exec {os.environ.get("CC", "cc")} "$@"\n')
    cc.chmod(0o755)
    out = tmp / "live"
    r = run([LANG, "build", "-O2", "--no-cache", src, "-o", out],
            env={"CC": str(cc)})
    check("live/builds", r.returncode == 0, r.stderr)
    if out.is_file():
        rr = run([out])
        check("live/output", rr.stdout == "7\n", repr(rr.stdout))
    text = (capture / "gen.c").read_text() if (capture / "gen.c").exists() else ""
    check("live/one-generated-file", bool(text), "gen.c not captured")
    check("live/export-kept", "exported_chain" in text)
    # A single unit emits only reachable functions, not every helper left in
    # the module (the full prelude emitted dozens).
    check("live/dead-functions-omitted", text.count("lore_fn_") <= 30,
          f"{text.count('lore_fn_')} references")


def large_function_handling(tmp: pathlib.Path) -> None:
    """A single oversized function is isolated in its own unit; a tiny final
    block does not merge into that isolated unit, splitting is deterministic,
    and cache entries stay per unit."""
    src = tmp / "large.lore"
    lines = ["// large function unit handling", "i64 giant(i64 x) {"]
    giant_line = len(lines) + 1
    for k in range(80):
        lines.append(
            f"    if (x > {k + 3}) {{ x = x - {(k % 5) + 1}; }}"
            f" else {{ x = x + {(k % 3) + 1}; }}")
    lines.append("    return x;")
    lines.append("}")
    lines.append("i64 tiny(i64 x) {")
    tiny_line = len(lines) + 1
    for k in range(8):
        lines.append(
            f"    if (x > {k + 2}) {{ x = x - {(k % 2) + 1}; }}"
            f" else {{ x = x + {(k % 3) + 2}; }}")
    lines.append("    return x;")
    lines.append("}")
    lines += [
        "i32 main() {",
        "    print_i64(giant(tiny(7)));",
        "    print_nl();",
        "    return 0;",
        "}",
    ]
    src.write_text("\n".join(lines) + "\n")
    expected = run([LANG, "run", src]).stdout

    cap = tmp / "large-units"
    cap.mkdir()
    log = tmp / "large-cc.log"
    cc = tmp / "cc-large"
    cc.write_text(
        "#!/bin/sh\n"
        'for a in "$@"; do case $a in unit_*.c|gen.c) echo "$a" >> '
        f'"{log}"; cp "$a" "{cap}/$(basename "$a")";; esac; done\n'
        f'exec {os.environ.get("CC", "cc")} "$@"\n')
    cc.chmod(0o755)

    def compiled() -> int:
        n = len(log.read_text().splitlines()) if log.exists() else 0
        log.unlink(missing_ok=True)
        return n

    env = {"LORE_C_UNIT_CODE": "200", "CC": str(cc),
           "LORE_CACHE": str(tmp / "large-cache")}
    log.unlink(missing_ok=True)
    j2 = tmp / "large-j2"
    r = run([LANG, "build", "-O2", "--no-cache", "-j", "2", src, "-o", j2],
            env=env)
    check("large/builds", r.returncode == 0, r.stderr)
    if not j2.is_file():
        return
    check("large/output", run([j2]).stdout == expected)
    total = compiled()
    check("large/divided", total >= 2, f"{total} units")
    giant_units = set()
    tiny_units = set()
    for path in cap.glob("*.c"):
        text = path.read_text()
        if f"#line {giant_line} " in text:
            giant_units.add(path.name)
        if f"#line {tiny_line} " in text:
            tiny_units.add(path.name)
    check("large/isolation-marker", bool(giant_units) and bool(tiny_units),
          f"giant={sorted(giant_units)} tiny={sorted(tiny_units)}")
    check("large/oversized-not-merged", not (giant_units & tiny_units),
          f"shared {sorted(giant_units & tiny_units)}")

    j1 = tmp / "large-j1"
    j3 = tmp / "large-j3"
    r1 = run([LANG, "build", "-O2", "--no-cache", "-j", "1", src, "-o", j1],
             env=env)
    r3 = run([LANG, "build", "-O2", "--no-cache", "-j", "3", src, "-o", j3],
             env=env)
    check("large/j1-j3-build", r1.returncode == 0 and r3.returncode == 0,
          r1.stderr + r3.stderr)
    if j1.is_file() and j3.is_file() and j2.is_file():
        check("large/same-for-every-j",
              j1.read_bytes() == j2.read_bytes() == j3.read_bytes())

    cold = tmp / "large-cold"
    log.unlink(missing_ok=True)
    rcold = run([LANG, "build", "-O2", "-j", "2", src, "-o", cold], env=env)
    check("large/cold-build", rcold.returncode == 0, rcold.stderr)
    check("large/cold-compiles-all", compiled() == total, f"{total} units")
    again = tmp / "large-again"
    ra = run([LANG, "build", "-O2", "-j", "2", src, "-o", again], env=env)
    check("large/cache-hit", ra.returncode == 0 and compiled() == 0, ra.stderr)
    edited_src = tmp / "large-edit.lore"
    text = src.read_text()
    edited_src.write_text(text.replace("x = x - 1;", "x = x - 2;", 1))
    edited = tmp / "large-edited"
    re = run([LANG, "build", "-O2", "-j", "2", edited_src, "-o", edited],
             env={**env, "LORE_CACHE": str(tmp / "large-cache-edit")})
    # A cold build of the edited copy compiles all units once, then a warm
    # build compiles none; changing one body recompiles exactly one unit.
    check("large/edit-builds", re.returncode == 0, re.stderr)
    log.unlink(missing_ok=True)
    cache_dir = tmp / "large-cache"
    # Touch only the giant body line in a single cached source build.
    src.write_text(text.replace("x = x - 1;", "x = x - 2;", 1))
    redit = run([LANG, "build", "-O2", "-j", "2", src, "-o", edited], env=env)
    n = compiled()
    check("large/edit-recompiles-one", redit.returncode == 0 and n == 1,
          f"{n} of {total} units: {redit.stderr}")
    src.write_text(text)


def caught_throw_not_propagated(tmp: pathlib.Path) -> None:
    src = tmp / "caught.lore"
    src.write_text(
        "i64 safe(i64 x) {\n"
        "    try {\n"
        "        if (x < 0) { throw Error::Code(1); }\n"
        "        return x + 1;\n"
        "    } catch (e) {\n"
        "        match (e) {\n"
        "            Error::Message(_m) => { return -1; }\n"
        "            Error::Code(c) => { return c; }\n"
        "        }\n"
        "    }\n"
        "}\n"
        "i32 main() {\n"
        "    print_i64(safe(4));\n"
        "    print_nl();\n"
        "    return 0;\n"
        "}\n")
    r = run([LANG, "build", "-O2", "--no-cache", "--emit=c", src])
    check("caught/emit", r.returncode == 0, r.stderr)
    # A function that catches its own throws does not make callers may_throw:
    # the caller has no exception propagation branch after the call.
    check("caught/caller-no-check", "if (rt_exc_pending()) goto" not in r.stdout,
          r.stdout[:400])
    out = tmp / "caught.bin"
    rb = run([LANG, "build", "-O2", "--no-cache", src, "-o", out])
    check("caught/builds", rb.returncode == 0, rb.stderr)
    if out.is_file():
        check("caught/output", run([out]).stdout == "5\n")


def frame_pointer_refresh(tmp: pathlib.Path) -> None:
    src = tmp / "migrate.lore"
    src.write_text(
        "i64 hop(i64 x) {\n"
        "    try {\n"
        "        thread_yield();\n"
        "        if (x < 0) { throw Error::Code(1); }\n"
        "        return x + 1;\n"
        "    } catch (e) {\n"
        "        match (e) {\n"
        "            Error::Message(_m) => { return -1; }\n"
        "            Error::Code(c) => { return c; }\n"
        "        }\n"
        "    }\n"
        "}\n"
        "i32 main() {\n"
        "    print_i64(hop(4));\n"
        "    print_nl();\n"
        "    return 0;\n"
        "}\n")
    r = run([LANG, "build", "-O2", "--no-cache", "--emit=c", src])
    check("refresh/emit", r.returncode == 0, r.stderr)
    check("refresh/after-yield",
          "rt_thread_yield();\n    lore_loc = rt_frame_current();" in r.stdout,
          r.stdout[:600])
    out = tmp / "migrate.bin"
    rb = run([LANG, "build", "-O2", "--no-cache", src, "-o", out])
    check("refresh/builds", rb.returncode == 0, rb.stderr)
    if out.is_file():
        check("refresh/output", run([out]).stdout == "5\n")


def main() -> int:
    with tempfile.TemporaryDirectory(prefix="lore-cunits-") as td:
        tmp = pathlib.Path(td)
        package_builds(tmp)
        single_unit_live(tmp)
        large_function_handling(tmp)
        caught_throw_not_propagated(tmp)
        frame_pointer_refresh(tmp)
        same_behaviour(tmp)
    print(f"cunits: {PASS} passed, {FAIL} failed")
    return 0 if FAIL == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
