#!/usr/bin/env python3
"""Cross-backend string helper boundary and trap-parity tests.

Exercises 8-byte-chunk string equality/ordering and concatenation across
lengths 0..129 with the default native engine (`lang run`), direct/fast/LLVM
x86-64, and direct/fast AArch64 under QEMU (when available), including
`--runtime=shared` links, and checks registered trap exit codes/text for
R0001/R0002/R0003 across the same backends.
"""
from __future__ import annotations

import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
LANG = ROOT / "build" / "lang"


def fail(msg: str) -> None:
    print(f"test_runtime_strings: FAIL: {msg}", file=sys.stderr)
    raise SystemExit(1)


def run(cmd: list[str], timeout: int = 120) -> subprocess.CompletedProcess:
    return subprocess.run(cmd, text=True, capture_output=True, timeout=timeout)


def literal(seed: int, length: int) -> str:
    chars = []
    for i in range(length):
        chars.append(chr(97 + ((i * 7 + seed * 13) % 26)))
    return "".join(chars)


def make_string_source() -> str:
    lens = [0, 1, 7, 8, 9, 15, 16, 17, 31, 32, 33, 63, 64, 65, 127, 128, 129]
    lines = [
        'extern "lang" fn print_u64(x: u64);',
        'extern "lang" fn print_nl();',
        "fn main() -> i32 {",
        "  u64 h = 0u64;",
    ]
    for n in lens:
        lines.append(f'  str s{n} = "{literal(n, n)}";')
    lines += [
        "  str c15 = str_concat(s7, s8);",
        "  str c16 = str_concat(s8, s8);",
        "  str c17 = str_concat(s8, s9);",
        "  str c63 = str_concat(s31, s32);",
        "  str c64 = str_concat(s32, s32);",
        "  str c65 = str_concat(s32, s33);",
        "  str c127 = str_concat(s63, s64);",
        "  str c128 = str_concat(s64, s64);",
        "  str c129 = str_concat(s64, s65);",
    ]
    # Hash selected predicates without overflowing u64.
    checks = [
        's0 == ""',
        's1 == "a"',
        "s7 != s8",
        "s8 == s8",
        "s63 == s63",
        "s64 == s64",
        "s65 == s65",
        "s127 == s127",
        "s128 == s128",
        "s129 == s129",
        'str_len(c15) == 15usize',
        'str_len(c16) == 16usize',
        'str_len(c17) == 17usize',
        'str_len(c63) == 63usize',
        'str_len(c64) == 64usize',
        'str_len(c65) == 65usize',
        'str_len(c127) == 127usize',
        'str_len(c128) == 128usize',
        'str_len(c129) == 129usize',
        f'c16 == "{literal(64, 16)}"',
        f'c64 == "{literal(128, 64)}"',
        f'c128 == "{literal(256, 128)}"',
        "c15 < c16",
        "c16 < c17",
        "c63 < c64",
        "c64 < c65",
        "c127 < c128",
        "c128 < c129",
        "s7 < s8",
        "s8 < s9",
    ]
    for idx, cond in enumerate(checks):
        lines.append(f"  if {cond} {{ h = (h * 17u64 + {idx + 1}u64) % 1000000007u64; }}")
    lines += ["  print_u64(h);", "  print_nl();", "  return 0;", "}"]
    return "\n".join(lines) + "\n"


TRAP_SOURCES = {
    "bounds": """\
extern "lang" fn print_u64(x: u64);
fn at(n: usize) -> u8 {
  str s = "abc";
  return s[n];
}
fn main() -> i32 {
  print_u64(at(7usize) as u64);
  return 0;
}
""",
    "overflow": """\
extern "lang" fn print_u64(x: u64);
fn add(a: i64, b: i64) -> i64 { return a + b; }
fn main() -> i32 {
  print_u64(add(9223372036854775807i64, 1i64) as u64);
  return 0;
}
""",
    "divzero": """\
extern "lang" fn print_u64(x: u64);
fn dv(a: u64, b: u64) -> u64 { return a / b; }
fn main() -> i32 {
  print_u64(dv(7u64, 0u64));
  return 0;
}
""",
}


def main() -> int:
    if not LANG.exists():
        fail(f"missing compiler binary {LANG}")
    qemu = shutil.which("qemu-aarch64-static") or shutil.which("qemu-aarch64")
    with tempfile.TemporaryDirectory(prefix="lang-runtime-strings-") as tmp:
        tmp_path = Path(tmp)
        src = tmp_path / "strings.lore"
        src.write_text(make_string_source(), encoding="utf-8")
        vm = run([str(LANG), "run", str(src)])
        if vm.returncode != 0:
            fail(f"VM string fixture failed ({vm.returncode}): {vm.stderr}")
        ref = vm.stdout
        cases = [("direct", [], True), ("fast", [], True),
                 ("llvm", [], True)]
        if qemu is not None:
            cases.append(("arm64", [], False))
        for backend, extra, native in cases:
            out = tmp_path / f"strings_{backend}"
            res = run([str(LANG), "build", "--no-cache", "-O2",
                       f"--backend={backend}", *extra, str(src),
                       "-o", str(out)])
            if res.returncode != 0:
                fail(f"{backend} build failed: {res.stderr}")
            got = run([str(out)] if native else [qemu, str(out)])
            if got.returncode != 0 or got.stdout != ref:
                fail(f"{backend} string parity mismatch: rc={got.returncode} "
                     f"stdout={got.stdout!r} ref={ref!r}")
        for backend, extra, native in cases:
            if backend == "llvm":
                continue
            out = tmp_path / f"strings_{backend}_shared"
            res = run([str(LANG), "build", "--no-cache", "-O2",
                       f"--backend={backend}", "--runtime=shared", *extra,
                       str(src), "-o", str(out)])
            if res.returncode != 0:
                fail(f"{backend} shared build failed: {res.stderr}")
            got = run([str(out)] if native else [qemu, str(out)])
            if got.returncode != 0 or got.stdout != ref:
                fail(f"{backend} shared string parity mismatch: "
                     f"rc={got.returncode} stdout={got.stdout!r} "
                     f"ref={ref!r}")

        trap_expect = {"bounds": ("R0001", "index out of bounds"),
                       "overflow": ("R0002", "integer overflow"),
                       "divzero": ("R0003", "divide by zero")}
        for name, text in TRAP_SOURCES.items():
            tsrc = tmp_path / f"trap_{name}.lore"
            tsrc.write_text(text, encoding="utf-8")
            want_code, want_msg = trap_expect[name]
            vm = run([str(LANG), "run", str(tsrc)])
            if vm.returncode != 101 or want_code not in vm.stderr:
                fail(f"VM trap {name} parity failed: rc={vm.returncode} "
                     f"stderr={vm.stderr!r}")
            for backend, _, native in cases:
                out = tmp_path / f"trap_{name}_{backend}"
                res = run([str(LANG), "build", "--no-cache", "-O2",
                           f"--backend={backend}", str(tsrc), "-o", str(out)])
                if res.returncode != 0:
                    fail(f"trap {name} {backend} build failed: {res.stderr}")
                got = run([str(out)] if native else [qemu, str(out)])
                if got.returncode != 101 or want_code not in got.stderr or \
                        want_msg not in got.stderr:
                    fail(f"trap {name} {backend} parity failed: "
                         f"rc={got.returncode} stderr={got.stderr!r}")
    print("test_runtime_strings: OK — default-native/QEMU/shared string parity "
          "and trap codes")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except subprocess.TimeoutExpired as exc:
        fail(f"timeout: {exc}")
