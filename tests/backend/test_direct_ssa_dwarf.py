#!/usr/bin/env python3
"""Focused tests for direct x64 SSA register allocation and .debug_line."""
from __future__ import annotations

import os
import re
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
LANG = ROOT / "build" / "lang"

SAMPLE = """fn mix(a: i32, b: i32) -> i32 {
    i32 x = a + b;
    i32 y = x * 2;
    i32 z = y - a;
    return z + 7;
}

fn main() -> i32 {
    i32 s = 0;
    i32 i = 0;
    while i < 5 {
        s = s + mix(i, s);
        i = i + 1;
    }
    print_i32(s);
    print_nl();
    return 0;
}
"""

SPILL_SRC = """fn sum8(a: i64, b: i64, c: i64, d: i64, e: i64, f: i64, g: i64, h: i64) -> i64 {
    return a + b * 2 + c * 3 + d * 4 + e * 5 + f * 6 + g * 7 + h * 8;
}

fn main() -> i32 {
    i64 a = 1;
    i64 b = 2;
    i64 c = 3;
    i64 d = 4;
    i64 e = 5;
    i64 f = 6;
    i64 g = 7;
    i64 h = 8;
    i64 sum = 0;
    i64 i = 0;
    while i < 10 {
        sum = sum + a + b + c + d + e + f + g + h + i;
        a = a + 1;
        b = b + 2;
        c = c + 3;
        d = d + 4;
        e = e + 5;
        f = f + 6;
        g = g + 7;
        h = h + 8;
        i = i + 1;
    }
    print_i64(sum);
    print_nl();
    print_i64(sum8(a, b, c, d, e, f, g, h));
    print_nl();
    return 0;
}
"""


def run(cmd, **kw):
    return subprocess.run(cmd, text=True, stdout=subprocess.PIPE,
                          stderr=subprocess.PIPE, **kw)


def check(cond, msg):
    if not cond:
        raise AssertionError(msg)


def build_emit(src: Path, out: Path, emit: str):
    res = subprocess.run([str(LANG), "build", "-O0", f"--emit={emit}",
                          str(src)], stdout=subprocess.PIPE,
                         stderr=subprocess.PIPE)
    check(res.returncode == 0, f"{emit} build failed: {res.stderr!r}")
    out.write_bytes(res.stdout)
    return res.stdout


def decoded_lines(path: Path) -> str:
    res = run(["readelf", "--debug-dump=decodedline", str(path)])
    check(res.returncode == 0, f"readelf decodedline failed: {res.stderr}")
    return res.stdout


def main() -> int:
    check(LANG.exists(), f"missing compiler binary: {LANG}")
    with tempfile.TemporaryDirectory(prefix="lang-direct-ssa-dwarf-") as tmp:
        tmpd = Path(tmp)
        src = tmpd / "sample.lore"
        src.write_text(SAMPLE, encoding="utf-8")

        # 1. SSA linear-scan allocation assigns callee-saved registers and
        #    preserves them across calls; asm remains deterministic.
        asm1 = tmpd / "sample1.s"
        asm2 = tmpd / "sample2.s"
        build_emit(src, asm1, "asm")
        build_emit(src, asm2, "asm")
        check(asm1.read_bytes() == asm2.read_bytes(), "asm not deterministic")
        text = asm1.read_text(encoding="utf-8")
        used = sorted(set(re.findall(r"%(?:rbx|r12|r13|r14|r15)\b", text)))
        check(len(used) >= 3,
              f"expected SSA allocation to use callee-saved regs, got {used}")
        for reg in used:
            check(re.search(rf"movq\s+{reg},\s*-?\d+\(%rbp\)", text) and
                  re.search(rf"movq\s+-?\d+\(%rbp\),\s*{reg}", text),
                  f"{reg} not saved/restored in prologue/epilogue")
        check("movq %rdi, %rax" in text or "movq %rax, %rbx" in text,
              "parameter initialization missing")

        # 2. ET_REL object carries a deterministic .debug_line built from
        #    LangIrInstr line metadata (text-relative addresses).
        obj = tmpd / "sample.o"
        build_emit(src, obj, "obj")
        hdr = run(["readelf", "-h", str(obj)]).stdout
        check("REL (Relocatable file)" in hdr, hdr)
        secs = run(["readelf", "-S", str(obj)]).stdout
        check(".debug_line" in secs and "PROGBITS" in secs, secs)
        dec = decoded_lines(obj)
        check("sample.lore" in dec, f"missing source file name:\n{dec}")
        present = set(int(m) for m in re.findall(r"sample\.lore\s+(\d+)", dec))
        for line in (2, 3, 4, 5, 9, 10, 11, 12, 13, 15, 16):
            check(line in present,
                  f"object .debug_line missing source line {line}: {sorted(present)}")
        check("/" not in dec.splitlines()[2],
              "absolute host path leaked into object .debug_line")

        # Object still links and runs after adding the debug section.
        linked = tmpd / "sample_linked"
        ldres = run([str(LANG), "link", "-o", str(linked), str(obj)])
        check(ldres.returncode == 0, f"lang link failed: {ldres.stderr}")
        lrun = run([str(linked)])
        check(lrun.returncode == 0, f"linked object run failed: {lrun.stderr}")

        # 3. ET_EXEC also exposes .debug_line (final virtual addresses) while
        #    staying W^X and runnable.
        exe = tmpd / "sample.elf"
        build_emit(src, exe, "elf")
        os.chmod(exe, 0o755)
        eh = run(["readelf", "-S", str(exe)]).stdout
        check(".debug_line" in eh, f"executable missing .debug_line:\n{eh}")
        edec = decoded_lines(exe)
        addrs = [int(a, 16) for a in re.findall(r"\s(0x[0-9a-fA-F]+)\s", edec)]
        check(addrs and all(a >= 0x400000 for a in addrs),
              f"executable debug addresses not virtual: {addrs[:4]}")
        check("sample.lore" in edec, f"missing file in executable debug:\n{edec}")
        ph = run(["readelf", "-l", str(exe)]).stdout
        check("RWE" not in ph, f"W+X segment present:\n{ph}")
        erun = run([str(exe)])
        check(erun.returncode == 0 and erun.stdout.strip().isdigit(),
              f"executable run failed: rc={erun.returncode} out={erun.stdout!r}")

        # 4. Spill-heavy loop/phi/8-argument-call program matches semantics.
        spill_src = tmpd / "spill.lore"
        spill_src.write_text(SPILL_SRC, encoding="utf-8")
        spill_exe = tmpd / "spill"
        res = run([str(LANG), "build", "-O0", str(spill_src), "-o",
                   str(spill_exe)])
        check(res.returncode == 0, f"spill build failed: {res.stderr}")
        srun = run([str(spill_exe)])
        # sum over i=0..9 of sum(a..h)+i with a..h incrementing each iter.
        # First iteration sum=1..8 sum=36 plus i=0; etc.  Compute expected.
        vals = [1, 2, 3, 4, 5, 6, 7, 8]
        total = 0
        for i in range(10):
            total += sum(vals) + i
            vals = [vals[k] + (k + 1) for k in range(8)]
        line_sum, line_call = srun.stdout.strip().splitlines()
        check(srun.returncode == 0 and int(line_sum) == total,
              f"spill loop mismatch: rc={srun.returncode} out={srun.stdout!r}")
        check(int(line_call) == sum(vals[k] * (k + 1) for k in range(8)),
              f"8-arg call mismatch: {line_call!r}")

    print("direct SSA + DWARF line tests: OK")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
