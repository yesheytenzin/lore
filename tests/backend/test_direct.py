#!/usr/bin/env python3
"""Direct x86-64 backend + LLVM parity smoke tests via the lang CLI."""
from __future__ import annotations

import os
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
LANG = os.path.join(ROOT, "build", "lang")


def run(cmd, **kw):
    return subprocess.run(cmd, text=True, stdout=subprocess.PIPE,
                          stderr=subprocess.PIPE, **kw)


def check(cond, msg):
    if not cond:
        raise AssertionError(msg)


def build(src, out, *flags):
    p = run([LANG, "build", *flags, src, "-o", out])
    check(p.returncode == 0, f"build failed {src}: {p.stderr}")
    return p


def run_exe(path):
    return run([path])


def main() -> int:
    with tempfile.TemporaryDirectory(prefix="lang-direct-") as tmp:
        # CLI end-to-end: default backend is direct.
        hello = os.path.join(tmp, "hello")
        build(os.path.join(ROOT, "tests/vm/hello.lore"), hello)
        p = run_exe(hello)
        check(p.returncode == 0 and p.stdout == "hello\n", f"hello: {p}")

        fib = os.path.join(tmp, "fib")
        build(os.path.join(ROOT, "tests/vm/fib.lore"), fib)
        p = run_exe(fib)
        check(p.returncode == 0 and p.stdout == "55\n", f"fib: {p}")

        # Multiple heap allocations must not alias (prelude Option/Result).
        prelude = os.path.join(ROOT, "tests/stdlib/driver_prelude.lore")
        d_bin = os.path.join(tmp, "prelude_direct")
        l_bin = os.path.join(tmp, "prelude_llvm")
        build(prelude, d_bin)
        build(prelude, l_bin, "--backend=llvm")
        pd = run_exe(d_bin)
        pl = run_exe(l_bin)
        check(pd.returncode == 0, f"prelude direct rc: {pd}")
        check((pd.returncode, pd.stdout) == (pl.returncode, pl.stdout),
              f"direct/llvm prelude mismatch: {pd!r} vs {pl!r}")

        # defer cleanup and labeled loops must match direct vs LLVM.
        dl_src = os.path.join(ROOT, "tests/conformance/defer_labeled.lore")
        dl_direct = os.path.join(tmp, "defer_direct")
        dl_llvm = os.path.join(tmp, "defer_llvm")
        build(dl_src, dl_direct)
        build(dl_src, dl_llvm, "--backend=llvm")
        pd = run_exe(dl_direct)
        pl = run_exe(dl_llvm)
        want = "f21:41\n31:7\nd:0\n415\n"
        check(pd.returncode == 0 and pd.stdout == want,
              f"defer/labeled direct: {pd}")
        check((pd.returncode, pd.stdout) == (pl.returncode, pl.stdout),
              f"defer/labeled direct/llvm mismatch: {pd!r} vs {pl!r}")

        # ?/??, From conversion, errdefer error paths, and drop cleanup.
        tc_src = os.path.join(
            ROOT, "tests/conformance/try_coalesce_errdefer.lore")
        tc_direct = os.path.join(tmp, "try_direct")
        tc_llvm = os.path.join(tmp, "try_llvm")
        build(tc_src, tc_direct)
        build(tc_src, tc_llvm, "--backend=llvm")
        pd = run_exe(tc_direct)
        pl = run_exe(tc_llvm)
        want_tc = "-g7:!-g7:12\nd:de:12\n5:s9:3:s6\n"
        check(pd.returncode == 0 and pd.stdout == want_tc,
              f"try/coalesce/cleanup direct: {pd}")
        check((pd.returncode, pd.stdout) == (pl.returncode, pl.stdout),
              f"try/coalesce/cleanup direct/llvm mismatch: {pd!r} vs {pl!r}")

        # Trap parity.
        trap = os.path.join(ROOT, "tests/conformance/trap_bounds.lore")
        trap_bin = os.path.join(tmp, "trap")
        build(trap, trap_bin)
        pt = run_exe(trap_bin)
        check(pt.returncode == 101 and "R0001" in pt.stderr,
              f"trap: rc={pt.returncode} err={pt.stderr!r}")

        # Runtime contract checks trap R0004 consistently on direct and LLVM.
        for name in ("trap_contract_requires", "trap_contract_ensures"):
            src = os.path.join(ROOT, "tests/conformance", name + ".lore")
            d_bin = os.path.join(tmp, name + "_direct")
            l_bin = os.path.join(tmp, name + "_llvm")
            build(src, d_bin)
            build(src, l_bin, "--backend=llvm")
            pd = run_exe(d_bin)
            pl = run_exe(l_bin)
            check(pd.returncode == 101 and pl.returncode == 101 and
                  "R0004" in pd.stderr and "R0004" in pl.stderr,
                  f"contract trap {name}: direct={pd!r} llvm={pl!r}")

        # Deterministic asm and expected symbols.
        a1 = run([LANG, "build", "--emit=asm",
                  os.path.join(ROOT, "tests/vm/fib.lore")])
        a2 = run([LANG, "build", "--emit=asm",
                  os.path.join(ROOT, "tests/vm/fib.lore")])
        check(a1.returncode == 0 and a1.stdout == a2.stdout,
              "asm not deterministic")
        check(".text" in a1.stdout and "lang_fn_0_fib" in a1.stdout,
              "asm missing expected labels")

        # Deterministic ET_REL object, relocatable and linkable with ld.
        o1 = os.path.join(tmp, "fib1.o")
        o2 = os.path.join(tmp, "fib2.o")
        with open(o1, "wb") as f:
            f.write(subprocess.run([LANG, "build", "--emit=obj",
                                    os.path.join(ROOT, "tests/vm/fib.lore")],
                                   stdout=subprocess.PIPE, check=True).stdout)
        with open(o2, "wb") as f:
            f.write(subprocess.run([LANG, "build", "--emit=obj",
                                    os.path.join(ROOT, "tests/vm/fib.lore")],
                                   stdout=subprocess.PIPE, check=True).stdout)
        check(open(o1, "rb").read() == open(o2, "rb").read(),
              "object not deterministic")
        hdr = run(["readelf", "-h", o1])
        check("REL (Relocatable file)" in hdr.stdout, hdr.stdout)
        secs = run(["readelf", "-S", o1]).stdout
        for sec in (".text", ".rodata", ".rela.text", ".symtab"):
            check(sec in secs, f"object missing {sec}")
        syms = run(["readelf", "-s", o1]).stdout
        check("_start" not in syms, "object unexpectedly defines _start")
        check("main" in syms, "object missing main symbol")
        linked = os.path.join(tmp, "fib_obj")
        ld = run([LANG, "link", "-o", linked, o1])
        check(ld.returncode == 0, f"lang link failed: {ld.stderr}")
        po = run_exe(linked)
        check(po.returncode == 0 and po.stdout == "55\n", f"linked obj: {po}")

        # f64 -> integer casts follow VM range/unsigned semantics.
        cast_src = os.path.join(tmp, "cast.lore")
        with open(cast_src, "w", encoding="utf-8") as f:
            f.write("""extern "lang" fn print_i64(x: i64);
extern "lang" fn print_u64(x: u64);
extern "lang" fn print_nl();
fn main() -> i32 {
  f64 big = 9223372036854775808.0;
  f64 neg = -42.9;
  print_u64(big as u64); print_nl();
  print_i64(big as i64); print_nl();
  print_u64(neg as u64); print_nl();
  print_i64(neg as i64);
  print_nl();
  return 0;
}
""")
        cast_bin = os.path.join(tmp, "cast")
        build(cast_src, cast_bin)
        pc = run_exe(cast_bin)
        check(pc.returncode == 0 and
              pc.stdout == "9223372036854775808\n-9223372036854775808\n0\n-42\n",
              f"cast semantics: {pc}")
        trap_src = os.path.join(tmp, "cast_trap.lore")
        with open(trap_src, "w", encoding="utf-8") as f:
            f.write("""extern "lang" fn print_i64(x: i64);
fn main() -> i32 { f64 x = 1.0 / 0.0; print_i64(x as i64); return 0; }
""")
        trap_bin = os.path.join(tmp, "cast_trap")
        build(trap_src, trap_bin)
        ptrap = run_exe(trap_bin)
        check(ptrap.returncode == 101 and "R0002" in ptrap.stderr and
              "cast out of range" in ptrap.stderr, f"cast trap: {ptrap}")

        # Deterministic freestanding ET_EXEC with W^X segments.
        e1 = os.path.join(tmp, "fib1.elf")
        e2 = os.path.join(tmp, "fib2.elf")
        for out in (e1, e2):
            data = subprocess.run([LANG, "build", "--emit=elf",
                                   os.path.join(ROOT, "tests/vm/fib.lore")],
                                  stdout=subprocess.PIPE, check=True).stdout
            with open(out, "wb") as f:
                f.write(data)
            os.chmod(out, 0o755)
        check(open(e1, "rb").read() == open(e2, "rb").read(),
              "elf not deterministic")
        eh = run(["readelf", "-h", e1]).stdout
        check("EXEC (Executable file)" in eh, eh)
        ph = run(["readelf", "-l", e1]).stdout
        check("INTERP" not in ph, "unexpected PT_INTERP")
        check("RWE" not in ph, f"W+X segment present:\n{ph}")
        pe = run_exe(e1)
        check(pe.returncode == 0 and pe.stdout == "55\n", f"elf run: {pe}")

    print("direct backend tests: OK")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
