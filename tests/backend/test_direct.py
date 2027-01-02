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

        # Deterministic drop flags, overwrite drops, moves, params and temps.
        ds_src = os.path.join(ROOT, "tests/conformance/drop_semantics.lore")
        ds_direct = os.path.join(tmp, "drop_direct")
        ds_llvm = os.path.join(tmp, "drop_llvm")
        build(ds_src, ds_direct)
        build(ds_src, ds_llvm, "--backend=llvm")
        pd = run_exe(ds_direct)
        pl = run_exe(ds_llvm)
        want_ds = ("d1::t2d2:m5b5:m6m7d6:d8:t5d5:"
                   "d1-d2d310:d1+d420:d1d2d31:d7")
        check(pd.returncode == 0 and pd.stdout == want_ds,
              f"drop semantics direct: {pd}")
        check((pd.returncode, pd.stdout) == (pl.returncode, pl.stdout),
              f"drop semantics direct/llvm mismatch: {pd!r} vs {pl!r}")

        # Nested aggregate/array drops and match-payload drops: direct vs LLVM.
        for name, want in (
            ("drop_nested_aggregate",
             "m:d1d3:c15d4d6::::d13d10d11d7d9"),
            ("drop_match_payload",
             "A1d11:d3B22:hd44:hd55:id713::x19d102:w8d81:"
             "d1d2d31:e3:"),
            ("drop_owner_nested", "::Es3O2s1"),
            ("drop_partial_move",
             ":d2:t1d1:d4d37|:t5d5::t6d6d70|d9:d8:d11d100|"),
            ("drop_match_partial_errdefer",
             ":t1d1:d23|:t3d3:d44|:t5d5:d66|t10d10!fed20|"
             "t10d10;fd20|t1d1d11d2d12d3d131|:t30d30:d318|"
             "BAd40d411|Ld50d510|rk"),
            ("drop_array_move",
             ":t1d1:d2::t3d3:d4|:t11d11:d10:d13d12|"
             ":d23:t20d20:d21d22d24|:t31d31:d30d32d33"
             "t41d41!fed40|t41d41;fd40|"
             "t1d1Ld11Ld2d12Ld3d131|rk|"),
            ("drop_generic", "|t8d8|mmb6d6soki5d1"),
        ):
            src = os.path.join(ROOT, "tests/conformance", name + ".lore")
            d_bin = os.path.join(tmp, name + "_direct")
            l_bin = os.path.join(tmp, name + "_llvm")
            build(src, d_bin)
            build(src, l_bin, "--backend=llvm")
            pd = run_exe(d_bin)
            pl = run_exe(l_bin)
            check(pd.returncode == 0 and pd.stdout == want,
                  f"{name} direct output: {pd}")
            check((pd.returncode, pd.stdout) == (pl.returncode, pl.stdout),
                  f"{name} direct/llvm mismatch: {pd!r} vs {pl!r}")

        # Payload-binding and string-literal patterns match direct vs LLVM.
        for name, want in (
            ("payload_patterns", "41\n100\n12\n3\n70\n"),
            ("string_patterns", "1\n2\n7\n1\n5\n1\n"),
        ):
            src = os.path.join(ROOT, "tests/conformance", name + ".lore")
            d_bin = os.path.join(tmp, name + "_direct")
            l_bin = os.path.join(tmp, name + "_llvm")
            build(src, d_bin)
            build(src, l_bin, "--backend=llvm")
            pd = run_exe(d_bin)
            pl = run_exe(l_bin)
            check(pd.returncode == 0 and pd.stdout == want,
                  f"{name} direct pattern output: {pd}")
            check((pd.returncode, pd.stdout) == (pl.returncode, pl.stdout),
                  f"{name} direct/llvm mismatch: {pd!r} vs {pl!r}")

        # Generic functions/structs/enums monomorphized across direct/LLVM.
        gen_src = os.path.join(ROOT, "tests/conformance/generics.lore")
        gen_direct = os.path.join(tmp, "generics_direct")
        gen_llvm = os.path.join(tmp, "generics_llvm")
        build(gen_src, gen_direct)
        build(gen_src, gen_llvm, "--backend=llvm")
        pd = run_exe(gen_direct)
        pl = run_exe(gen_llvm)
        want_gen = "11\n27\n31\n120\n"
        check(pd.returncode == 0 and pd.stdout == want_gen,
              f"generics direct output: {pd}")
        check((pd.returncode, pd.stdout) == (pl.returncode, pl.stdout),
              f"generics direct/llvm mismatch: {pd!r} vs {pl!r}")

        # Static trait dispatch/default methods/supertraits/coherence parity.
        tr_src = os.path.join(ROOT, "tests/conformance/traits_impls.lore")
        tr_direct = os.path.join(tmp, "traits_direct")
        tr_llvm = os.path.join(tmp, "traits_llvm")
        build(tr_src, tr_direct)
        build(tr_src, tr_llvm, "--backend=llvm")
        pd = run_exe(tr_direct)
        pl = run_exe(tr_llvm)
        want_tr = "6:60:6:9:20\n"
        check(pd.returncode == 0 and pd.stdout == want_tr,
              f"traits direct output: {pd}")
        check((pd.returncode, pd.stdout) == (pl.returncode, pl.stdout),
              f"traits direct/llvm mismatch: {pd!r} vs {pl!r}")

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

        # Per-function/per-constant object sections + link-time GC/ICF.
        sec_src = os.path.join(tmp, "sections.lore")
        with open(sec_src, "w", encoding="utf-8") as f:
            f.write(
                "fn dup_a(x: i32) -> i32 { return x * 3 + 1; }\n"
                "fn dup_b(y: i32) -> i32 { return y * 3 + 1; }\n"
                "fn main() -> i32 {\n"
                "  print_str(\"sections\");\n"
                "  print_nl();\n"
                "  print_i32(dup_a(4));\n"
                "  print_nl();\n"
                "  print_i32(dup_b(5));\n"
                "  print_nl();\n"
                "  return 0;\n"
                "}\n")
        sec_obj = os.path.join(tmp, "sections.o")
        sec_obj2 = os.path.join(tmp, "sections2.o")
        for out in (sec_obj, sec_obj2):
            p = run([LANG, "build", "--emit=obj", "-o", out, sec_src])
            check(p.returncode == 0, f"section object emit failed: {p.stderr}")
        check(open(sec_obj, "rb").read() == open(sec_obj2, "rb").read(),
              "per-section object not deterministic")

        secs = run(["readelf", "-SW", sec_obj]).stdout
        for name in (".text.main", ".text.lang_fn_0_dup_a",
                     ".text.lang_fn_1_dup_b", ".rodata.lang_str_data_0",
                     ".data.lang_str_desc_0", ".rela.text.main",
                     ".rela.data.lang_str_desc_0", ".symtab"):
            check(name in secs, f"per-section object missing {name}:\n{secs}")
        syms = run(["readelf", "-sW", sec_obj]).stdout
        for sym in ("main", "lang_fn_0_dup_a", "lang_fn_1_dup_b",
                    "__lang_rt_print_i32"):
            check(sym in syms, f"per-section object missing symbol {sym}")
        rels = run(["readelf", "-rW", sec_obj]).stdout
        check("R_X86_64_PLT32" in rels and "R_X86_64_64" in rels and
              "lang_fn_0_dup_a" in rels and "lang_str_data_0" in rels,
              f"per-section object relocations wrong:\n{rels}")

        def ph_filesz(path, flags_mask):
            data = open(path, "rb").read()
            import struct as _struct
            phoff = _struct.unpack_from("<Q", data, 32)[0]
            phentsize = _struct.unpack_from("<H", data, 54)[0]
            phnum = _struct.unpack_from("<H", data, 56)[0]
            for i in range(phnum):
                off = phoff + i * phentsize
                _t, fl, _o, _v, _p, fsz = _struct.unpack_from(
                    "<IIQQQQ", data, off)
                if fl & flags_mask == flags_mask:
                    return fsz
            raise AssertionError(f"no PT_LOAD with flags {flags_mask}")

        want_sec_out = "sections\n13\n16\n"
        linked_files = {}
        for label, flags in (("plain", []), ("icf", ["--icf"]),
                             ("gc", ["--gc-sections"]),
                             ("min", ["--min-size"])):
            out = os.path.join(tmp, f"sections_{label}")
            linked_files[label] = out
            p = run([LANG, "link", *flags, "-o", out, sec_obj])
            check(p.returncode == 0,
                  f"link {label} failed: {p.stderr}")
            r = run_exe(out)
            check(r.returncode == 0 and r.stdout == want_sec_out,
                  f"link {label} execution failed: {r!r}")
        # Determinism of link flags.
        out_a = os.path.join(tmp, "sections_min_a")
        out_b = os.path.join(tmp, "sections_min_b")
        for out in (out_a, out_b):
            p = run([LANG, "link", "--min-size", "-o", out, sec_obj])
            check(p.returncode == 0, f"link min determinism failed: {p.stderr}")
        check(open(out_a, "rb").read() == open(out_b, "rb").read(),
              "link --min-size output not deterministic")

        # ICF folds identical direct functions; GC removes dead direct
        # functions/trap/constant sections and their referenced rodata.
        none_sz = ph_filesz(linked_files["plain"], 1)
        icf_sz = ph_filesz(linked_files["icf"], 1)
        gc_sz = ph_filesz(linked_files["gc"], 1)
        min_sz = ph_filesz(linked_files["min"], 1)
        check(icf_sz < none_sz,
              f"--icf did not fold direct duplicate functions: "
              f"{icf_sz} vs {none_sz}")
        check(gc_sz < none_sz,
              f"--gc-sections did not drop direct dead sections: "
              f"{gc_sz} vs {none_sz}")
        check(min_sz < gc_sz and min_sz < icf_sz,
              f"--min-size not smallest: min={min_sz} gc={gc_sz} "
              f"icf={icf_sz}")
        none_bytes = open(linked_files["plain"], "rb").read()
        gc_bytes = open(linked_files["gc"], "rb").read()
        check(b"R0003" in none_bytes and b"R0003" not in gc_bytes,
              "--gc-sections did not drop unreachable direct trap data")
        check(b"__lang_rt_str_cmp" not in gc_bytes,
              "--gc-sections left unreachable direct function bytes")

        # Relocatable round-trip of per-section direct object still executes.
        merged = os.path.join(tmp, "sections_merged.o")
        p = run([LANG, "link", "--relocatable", "-o", merged, sec_obj])
        check(p.returncode == 0, f"relocatable merge failed: {p.stderr}")
        rt = os.path.join(tmp, "sections_roundtrip")
        p = run([LANG, "link", "--min-size", "-o", rt, merged])
        check(p.returncode == 0, f"roundtrip link failed: {p.stderr}")
        r = run_exe(rt)
        check(r.returncode == 0 and r.stdout == want_sec_out,
              f"roundtrip execution failed: {r!r}")

        # Direct --min-size executable path (size_pass compact layout):
        # smaller than the default direct executable, deterministic, and
        # runtime/stderr/exit parity with the normal direct build.
        fib_src = os.path.join(ROOT, "tests/vm/fib.lore")
        fib_regular = os.path.join(tmp, "fib_regular")
        fib_min = os.path.join(tmp, "fib_min")
        fib_min2 = os.path.join(tmp, "fib_min2")
        fib_emit_min = os.path.join(tmp, "fib_emit_min")
        p = run([LANG, "build", fib_src, "-o", fib_regular])
        check(p.returncode == 0, f"regular fib build failed: {p.stderr}")
        for out in (fib_min, fib_min2):
            p = run([LANG, "build", "--min-size", fib_src, "-o", out])
            check(p.returncode == 0, f"min-size fib build failed: {p.stderr}")
        p = run([LANG, "build", "--min-size", "--emit=elf", fib_src,
                 "-o", fib_emit_min])
        check(p.returncode == 0, f"min-size emit=elf failed: {p.stderr}")
        check(open(fib_min, "rb").read() == open(fib_min2, "rb").read(),
              "direct --min-size executable not deterministic")
        check(open(fib_min, "rb").read() == open(fib_emit_min, "rb").read(),
              "direct --min-size build differs from --emit=elf")
        check(os.path.getsize(fib_min) < os.path.getsize(fib_regular),
              "direct --min-size executable not smaller")
        for out in (fib_regular, fib_min):
            r = run_exe(out)
            check((r.returncode, r.stdout) == (0, "55\n"),
                  f"fib build {out} mismatch: {r!r}")
        ph = run(["readelf", "-lW", fib_min]).stdout
        check("INTERP" not in ph and "RWE" not in ph,
              f"min-size fib segment flags wrong:\n{ph}")
        # Trap parity through the direct min-size path.
        trap_min = os.path.join(tmp, "trap_min")
        p = run([LANG, "build", "--min-size",
                 os.path.join(ROOT, "tests/conformance/trap_bounds.lore"),
                 "-o", trap_min])
        check(p.returncode == 0, f"min-size trap build failed: {p.stderr}")
        pt = run_exe(trap_min)
        check(pt.returncode == 101 and "R0001" in pt.stderr,
              f"min-size trap parity failed: {pt!r}")

        # Instruction-selection peepholes: power-of-two multiply strength
        # reduction (only when the signed overflow trap is proven dead),
        # with exact scalar/VM parity and preserved traps.
        peep_src = os.path.join(tmp, "peep.lore")
        with open(peep_src, "w", encoding="utf-8") as fh:
            fh.write(
                "fn shift_mul(n: i32) -> i32 {\n"
                "  i32 v = n & 255;\n"
                "  return v * 8;\n"
                "}\n"
                "fn checked_mul(n: i32) -> i32 {\n"
                "  return n * 8;\n"
                "}\n"
                "fn main() -> i32 {\n"
                "  print_i32(shift_mul(3)); print_nl();\n"
                "  print_i32(shift_mul(1000)); print_nl();\n"
                "  print_i32(checked_mul(3)); print_nl();\n"
                "  return 0;\n"
                "}\n")
        for flags in (("-O1",), ("-O2",), ("-O1", "--min-size")):
            peep_exe = os.path.join(tmp, "peep_" + "_".join(flags))
            build(peep_src, peep_exe, *flags)
            rp = run_exe(peep_exe)
            rv = run([LANG, "run", peep_src])
            check((rp.returncode, rp.stdout) == (rv.returncode, rv.stdout) and
                  rp.stdout == "24\n1856\n24\n",
                  f"strength reduction output mismatch {flags}: {rp!r}")
        asm = run([LANG, "build", "-O1", "--emit=asm", peep_src]).stdout
        fn0 = asm.split("lang_fn_0_shift_mul:", 1)[1].split("\nlang_fn_", 1)[0]
        check("shll $3" in fn0, f"expected shift strength reduction:\n{fn0}")
        check("imull" not in fn0 and "\tjo " not in fn0,
              f"reduced multiply kept imul/jo:\n{fn0}")
        fn1 = asm.split("lang_fn_1_checked_mul:", 1)[1].split(
            "\nlang_fn_", 1)[0]
        check("imull" in fn1 and "\tjo " in fn1,
              f"unproven signed multiply must keep trap:\n{fn1}")
        # The unproven multiply still traps R0002 exactly like the VM.
        trap_src = os.path.join(tmp, "peep_trap.lore")
        with open(trap_src, "w", encoding="utf-8") as fh:
            fh.write(
                "fn checked_mul(n: i32) -> i32 {\n"
                "  return n * 8;\n"
                "}\n"
                "fn main() -> i32 {\n"
                "  print_i32(checked_mul(2000000000)); print_nl();\n"
                "  return 0;\n"
                "}\n")
        trap_exe = os.path.join(tmp, "peep_trap")
        build(trap_src, trap_exe, "-O1")
        rt = run_exe(trap_exe)
        rtv = run([LANG, "run", trap_src])
        check(rt.returncode == 101 and "R0002" in rt.stderr and
              rtv.returncode == 101,
              f"multiply trap parity lost: {rt!r} vs {rtv!r}")
        # Sign-extended imm32 constants stay exact in min-size builds.
        neg = os.path.join(tmp, "negconst.lore")
        with open(neg, "w", encoding="utf-8") as fh:
            fh.write("fn main() -> i32 {\n"
                     "  i64 x = -5;\n"
                     "  print_i64(x); print_nl();\n"
                     "  return 0;\n"
                     "}\n")
        for flags in (("-O1",), ("-O1", "--min-size")):
            neg_exe = os.path.join(tmp, "negconst_" + "_".join(flags))
            build(neg, neg_exe, *flags)
            rg = run_exe(neg_exe)
            check(rg.returncode == 0 and rg.stdout == "-5\n",
                  f"imm32 movq constant mismatch {flags}: {rg!r}")
        # Shorter exact immediate encodings apply in optimized and debug builds
        # (movl for zero-extended u32 constants, sign-extending movq imm32 for
        # negative int32 values, movabsq only when the full 64-bit constant is
        # needed); all values must still round-trip exactly.
        imm_src = os.path.join(tmp, "imm_forms.lore")
        with open(imm_src, "w", encoding="utf-8") as fh:
            fh.write(
                "fn main() -> i32 {\n"
                "  i64 a = 0;\n"
                "  i64 b = 255;\n"
                "  u64 m = 18446744073709551611u64;\n"
                "  u64 d = 4886718345u64;\n"
                "  print_i64(a); print_nl();\n"
                "  print_i64(b); print_nl();\n"
                "  print_u64(m); print_nl();\n"
                "  print_u64(d); print_nl();\n"
                "  return 0;\n"
                "}\n")
        for flags in (("-O0",), ("-O1",)):
            asm_p = run([LANG, "build", "--backend=direct", *flags,
                         "--emit=asm", imm_src])
            check(asm_p.returncode == 0, f"imm asm failed {flags}: {asm_p.stderr}")
            check("movl $0x0," in asm_p.stdout and
                  "movl $0xff," in asm_p.stdout,
                  f"expected short movl zero-extended constants {flags}")
            check("movq $-5," in asm_p.stdout,
                  f"expected sign-extending movq immediate {flags}")
            check("movabsq $0x123456789," in asm_p.stdout,
                  f"expected movabsq for 64-bit constant {flags}")
            imm_exe = os.path.join(tmp, "imm_exe_" + "_".join(flags))
            build(imm_src, imm_exe, *flags)
            ri = run_exe(imm_exe)
            check(ri.returncode == 0 and
                  ri.stdout ==
                  "0\n255\n18446744073709551611\n4886718345\n",
                  f"immediate encoding parity mismatch {flags}: {ri!r}")

        # Compile-time service provider substitution across VM/direct/LLVM/fast.
        eff_src = os.path.join(ROOT, "tests/backend/effects_services.lore")
        rv = run([LANG, "run", eff_src])
        check(rv.returncode == 0 and rv.stdout == "42:7\n",
              f"service provider VM output: {rv!r}")
        for backend in ("direct", "llvm", "fast"):
            flags = () if backend == "direct" else (f"--backend={backend}",)
            eff_exe = os.path.join(tmp, "effects_" + backend)
            build(eff_src, eff_exe, *flags)
            re = run_exe(eff_exe)
            check(re.returncode == 0 and re.stdout == "42:7\n",
                  f"service provider {backend} output: {re!r}")

        # Direct x86-64 DWARF scope DIEs coalesce equal-range locals into a
        # shared lexical block (matching the direct AArch64 layout).
        lex_src = os.path.join(tmp, "lex_scope.lore")
        with open(lex_src, "w", encoding="utf-8") as fh:
            fh.write(
                "fn f(x: i32) -> i32 {\n"
                "  i32 a = x + 1;\n"
                "  i32 b = x + 2;\n"
                "  i32 i = 0;\n"
                "  while i < 3 { i = i + 1; }\n"
                "  return x + i;\n"
                "}\n"
                "fn main() -> i32 { print_i32(f(2)); print_nl(); return 0; }\n")
        lex_obj = os.path.join(tmp, "lex_scope.o")
        p = run([LANG, "build", "-O1", "--emit=obj", lex_src, "-o", lex_obj])
        check(p.returncode == 0, f"lexical scope obj build failed: {p.stderr}")
        if run(["which", "readelf"]).returncode == 0:
            info = run(["readelf", "--debug-dump=info", lex_obj]).stdout
            check("DW_TAG_lexical_block" in info and
                  "DW_TAG_variable" in info,
                  "coalesced scope DIEs missing")
            check(info.count("DW_TAG_lexical_block") <
                  info.count("DW_TAG_variable"),
                  f"equal-range locals did not share a lexical block:\n"
                  f"{info[:2000]}")
            check(": a\n" in info and ": b\n" in info,
                  "coalesced block lost variable names")

    print("direct backend tests: OK")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
