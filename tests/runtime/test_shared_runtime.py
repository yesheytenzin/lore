#!/usr/bin/env python3
"""Tests for optional shared-runtime linkage (`lang build --runtime=shared`).

Covers the direct x86-64, fast x86-64 and direct AArch64 backends:

  * default inline output is unchanged (`--runtime=inline` byte-identical);
  * shared mode links the ABI v6 `librt_x64.S` / `librt_arm64.S` runtime
    surface (all 147 `lang_rt_*` symbols) plus the fixed-name adapter object
    and runs programs using print/alloc/string helpers identically to inline;
  * object emission (`*_emit_object_runtime(..., shared=1)`) references
    `lang_rt_*` directly for print/alloc/assert/bounds/traps/checked
    arithmetic/str_len and defines no duplicate inline strong helpers (only
    the adapter string-equality/ordering shims and AArch64
    `__lang_rt_init` remain, with `__lang_rt_str_concat` supplied by the
    ABI-specific adapter object);
  * final shared executables contain no inline print/alloc wrapper
    definitions and have no duplicate strong symbol definitions;
  * explicit `extern "C"` calls into the shared ABI (`lang_rt_abi_version`,
    `lang_rt_add_i64`, `lang_rt_task_scheduler_workers`) execute; runtime
    concurrency symbols (tasks/threads/atomics) resolve in the final ELF;
  * shared-runtime builds are deterministic byte-for-byte across temp dirs;
  * bounds/overflow/div-by-zero/assert traps match inline output and exit;
  * assembler fallback works with `clang` alone (no `as` in PATH) as well as
    GNU `as`; `LANG_RUNTIME_AS` diagnostics are clear;
  * CLI validation (`--runtime=bad`, `--emit=obj --runtime=shared`,
    missing runtime source) and the `--link-runtime` synonym;
  * AArch64 shared-runtime build (assembled with clang/aarch64-as, linked by
    the built-in AArch64 static linker with no external `ld`/`lld`), symbol
    resolution, determinism and QEMU execution when an AArch64 assembler and
    QEMU are available; otherwise skipped cleanly.

Standard library only; no readelf/nm required (uses a small ELF64 parser).
Usage:
    python3 tests/runtime/test_shared_runtime.py
"""
import os
import platform
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
LANG = ROOT / "build" / "lang"

ET_REL = 1
ET_EXEC = 2
EM_X86_64 = 62
EM_AARCH64 = 183
EM_RISCV = 243
SHT_SYMTAB = 2
SHN_UNDEF = 0

INLINE_HELPER_SYMBOLS = [
    "__lang_rt_alloc",
    "__lang_rt_print_i32",
    "__lang_rt_print_i64",
    "__lang_rt_print_u32",
    "__lang_rt_print_u64",
    "__lang_rt_print_bool",
]

CONCURRENCY_SYMBOLS = [
    "lang_rt_task_spawn",
    "lang_rt_task_join",
    "lang_rt_task_scheduler_init",
    "lang_rt_task_scheduler_workers",
    "lang_rt_thread_spawn",
    "lang_rt_thread_join",
    "lang_rt_atomic_fetch_add_i64",
    "lang_rt_atomic_cas_i32",
]
RUNTIME_SYMBOLS = CONCURRENCY_SYMBOLS + [
    "lang_rt_abi_version",
    "lang_rt_alloc",
    "lang_rt_free",
    "lang_rt_memcpy",
    "lang_rt_print_i32",
    "lang_rt_print_i64",
    "lang_rt_print_bool",
    "lang_rt_print_str",
    "lang_rt_str_concat",
    "lang_rt_str_len",
    "lang_rt_trap",
    "lang_rt_trap_bounds",
    "lang_rt_trap_overflow",
    "lang_rt_trap_divzero",
    "lang_rt_bounds",
    "lang_rt_add_i32",
    "lang_rt_add_i64",
    "lang_rt_sub_i64",
    "lang_rt_mul_i64",
    "lang_rt_div_i64",
]


def fail(msg):
    raise AssertionError(msg)


def run(cmd, cwd=None, env=None, text=True):
    return subprocess.run([str(c) for c in cmd], cwd=cwd, env=env,
                          capture_output=True, text=text)


def must_run(cmd, cwd=None, env=None):
    res = run(cmd, cwd=cwd, env=env)
    if res.returncode != 0:
        fail(f"command {' '.join(str(c) for c in cmd)} exited "
             f"{res.returncode}\nstdout:\n{res.stdout}\nstderr:\n{res.stderr}")
    return res


def parse_elf64_symbols(path: Path):
    data = path.read_bytes()
    if len(data) < 64 or data[:4] != b"\x7fELF" or data[4] != 2 or data[5] != 1:
        fail(f"{path.name}: not ELF64 little-endian")
    e_type, e_machine = struct.unpack_from("<HH", data, 16)
    e_shoff = struct.unpack_from("<Q", data, 40)[0]
    e_shentsize, e_shnum = struct.unpack_from("<HH", data, 58)
    sections = []
    for i in range(e_shnum):
        off = e_shoff + i * e_shentsize
        if off + 64 > len(data):
            fail(f"{path.name}: truncated section header")
        sh = struct.unpack_from("<IIQQQQIIQQ", data, off)
        sections.append(sh)
    symbols = {}
    defined_any = set()
    defined_strong = set()
    for sh in sections:
        sh_type, sh_offset, sh_size, sh_link, sh_entsize = (
            sh[1], sh[4], sh[5], sh[6], sh[9])
        if sh_type != SHT_SYMTAB:
            continue
        if sh_entsize != 24 or sh_link >= len(sections):
            fail(f"{path.name}: invalid symtab metadata")
        str_off, str_size = sections[sh_link][4], sections[sh_link][5]
        strtab = data[str_off:str_off + str_size]
        count = sh_size // 24
        for j in range(count):
            so = sh_offset + j * 24
            st_name, st_info, st_shndx = struct.unpack_from("<IBH", data, so)
            end = strtab.find(b"\0", st_name)
            if end < 0:
                continue
            name = strtab[st_name:end].decode("utf-8", "replace")
            if not name:
                continue
            bind = st_info >> 4
            if st_shndx != SHN_UNDEF:
                if name.startswith("__lang_rt_") and name in defined_any:
                    fail(f"{path.name}: duplicate inline helper definition "
                         f"{name!r}")
                defined_any.add(name)
                if (bind == 1 or bind == 2) and name in defined_strong:
                    fail(f"{path.name}: duplicate strong definition "
                         f"{name!r}")
                if bind == 1 or bind == 2:
                    defined_strong.add(name)
            symbols[name] = (st_shndx, st_info)
    return e_type, e_machine, symbols


HELLO_SRC = """
fn main() -> i32 {
    print_str("hello shared");
    print_nl();
    print_i32(-42);
    print_nl();
    print_i64(1234567890123);
    print_nl();
    print_u32(4294967295);
    print_nl();
    print_u64(18446744073709551615);
    print_nl();
    print_bool(true);
    print_nl();
    str s = "ab" + "cd";
    print_str(s);
    print_nl();
    print_bool(s == "abcd");
    print_nl();
    u64 n = str_len(s) as u64;
    print_u64(n);
    print_nl();
    i64 x = 20;
    i64 y = 22;
    print_i64(x + y);
    print_nl();
    assert(x + y == 42);
    i32[3] a = [1, 2, 3];
    print_i32(a[1]);
    print_nl();
    return 0;
}
"""

ABI_SRC = """
extern "C" fn lang_rt_abi_version() -> u64;
extern "C" fn lang_rt_add_i64(a: i64, b: i64) -> i64;
extern "C" fn lang_rt_task_scheduler_workers() -> i64;

fn main() -> i32 {
    u64 ver = 0;
    i64 sum = 0;
    i64 workers = 0;
    unchecked "shared ABI probe" {
        ver = lang_rt_abi_version();
        sum = lang_rt_add_i64(40, 2);
        workers = lang_rt_task_scheduler_workers();
    }
    print_u64(ver);
    print_nl();
    print_i64(sum);
    print_nl();
    print_i64(workers);
    print_nl();
    return 0;
}
"""

TRAP_SRC = """
fn main() -> i32 {
    i32[2] a = [1, 2];
    return a[5];
}
"""

TRAP_OVERFLOW_SRC = """
fn main() -> i32 {
    i64 max = 9223372036854775807;
    i64 wrapped = max + 1;
    print_i64(wrapped);
    return 0;
}
"""

TRAP_DIVZERO_SRC = """
fn main() -> i32 {
    i32 a = 9;
    i32 b = 0;
    return a / b;
}
"""

TRAP_ASSERT_SRC = """
fn main() -> i32 {
    assert(false);
    return 0;
}
"""

TRAP_CASES = [
    ("bounds", TRAP_SRC, 101),
    ("overflow", TRAP_OVERFLOW_SRC, 101),
    ("divzero", TRAP_DIVZERO_SRC, 101),
    ("assert", TRAP_ASSERT_SRC, 1),
]


def build_shared(src: Path, out: Path, backend: str, extra=()):
    return run([LANG, "build", f"--backend={backend}", "--runtime=shared",
                *extra, src, "-o", out])


def check_elf_symbols(path: Path, machine: int, expect_runtime=True):
    e_type, e_machine, syms = parse_elf64_symbols(path)
    if e_type != ET_EXEC:
        fail(f"{path.name}: expected ET_EXEC, got {e_type}")
    if e_machine != machine:
        fail(f"{path.name}: expected e_machine {machine}, got {e_machine}")
    if expect_runtime:
        missing = [s for s in RUNTIME_SYMBOLS if s not in syms]
        if missing:
            fail(f"{path.name}: missing linked shared runtime symbols: "
                 f"{missing}")
        undef = [s for s in RUNTIME_SYMBOLS if syms[s][0] == SHN_UNDEF]
        if undef:
            fail(f"{path.name}: unresolved runtime symbols: {undef}")
    return syms


def check_shared_executable(path: Path, machine: int):
    syms = check_elf_symbols(path, machine)
    for name in INLINE_HELPER_SYMBOLS:
        if name in syms and syms[name][0] != SHN_UNDEF:
            fail(f"{path.name}: inline helper {name} still defined in "
                 f"shared executable")
    # The only ABI-specific adapter symbol is the descriptor<->LangStr
    # string-concat shim; the backend's local string equality/ordering
    # helpers stay because the shared ABI has no equivalent symbols.
    if "__lang_rt_str_concat" not in syms:
        fail(f"{path.name}: missing ABI-specific __lang_rt_str_concat shim")
    allowed_local = {"__lang_rt_str_eq", "__lang_rt_str_cmp"}
    if machine in (EM_AARCH64, EM_RISCV):
        allowed_local.add("__lang_rt_init")
    for name, (shndx, _info) in syms.items():
        if shndx == SHN_UNDEF or not name.startswith("__lang_rt_"):
            continue
        if name not in allowed_local and name != "__lang_rt_str_concat":
            fail(f"{path.name}: unexpected __lang_rt_* definition {name}")
    return syms


def test_x64_backends(tmp: Path):
    hello = tmp / "hello.lore"
    hello.write_text(HELLO_SRC)
    abi = tmp / "abi.lore"
    abi.write_text(ABI_SRC)

    for backend in ("direct", "fast"):
        # Default inline build and explicit --runtime=inline are identical.
        inline = tmp / f"{backend}_inline"
        explicit_inline = tmp / f"{backend}_inline_explicit"
        must_run([LANG, "build", f"--backend={backend}", hello, "-o", inline])
        must_run([LANG, "build", f"--backend={backend}", "--runtime=inline",
                  hello, "-o", explicit_inline])
        if inline.read_bytes() != explicit_inline.read_bytes():
            fail(f"{backend}: --runtime=inline changed standalone output")
        inline_syms = check_elf_symbols(inline, EM_X86_64,
                                        expect_runtime=False)
        if "lang_rt_task_spawn" in inline_syms:
            fail(f"{backend}: inline output unexpectedly exports shared "
                 f"runtime symbols")

        shared = tmp / f"{backend}_shared"
        must_run([LANG, "build", f"--backend={backend}", "--runtime=shared",
                  hello, "-o", shared])
        check_shared_executable(shared, EM_X86_64)
        r_inline = must_run([inline])
        r_shared = must_run([shared])
        if r_shared.stdout != r_inline.stdout:
            fail(f"{backend}: shared stdout mismatch\ninline={r_inline.stdout!r}"
                 f"\nshared={r_shared.stdout!r}")
        if r_shared.stderr != r_inline.stderr:
            fail(f"{backend}: shared stderr mismatch")

        # --link-runtime alias + explicit ABI calls.
        abi_out = tmp / f"{backend}_abi"
        res = run([LANG, "build", f"--backend={backend}",
                   "--link-runtime", abi, "-o", abi_out])
        if res.returncode != 0:
            fail(f"{backend}: --link-runtime build failed: {res.stderr}")
        check_shared_executable(abi_out, EM_X86_64)
        rr = must_run([abi_out])
        if rr.stdout != "6\n42\n4\n":
            fail(f"{backend}: ABI probe stdout {rr.stdout!r}")

        # Symbol resolution of concurrency primitives is verified via the
        # parsed symbol table above; also assert a directly referenced
        # worker-count symbol runs.
        # Deterministic shared output across distinct temp paths.
        shared2 = tmp / f"{backend}_shared_again"
        must_run([LANG, "build", f"--backend={backend}", "--runtime=shared",
                  hello, "-o", shared2])
        if shared.read_bytes() != shared2.read_bytes():
            fail(f"{backend}: shared runtime build is not deterministic")

        # Traps/asserts keep identical message, stream output and exit code.
        for tname, tsrc, expect_rc in TRAP_CASES:
            trap_file = tmp / f"{backend}_{tname}.lore"
            trap_file.write_text(tsrc)
            trap_inline = tmp / f"{backend}_{tname}_inline"
            trap_shared = tmp / f"{backend}_{tname}_shared"
            must_run([LANG, "build", f"--backend={backend}", trap_file, "-o",
                      trap_inline])
            must_run([LANG, "build", f"--backend={backend}",
                      "--runtime=shared", trap_file, "-o", trap_shared])
            ti = run([trap_inline])
            ts = run([trap_shared])
            if ti.returncode != expect_rc or ts.returncode != expect_rc:
                fail(f"{backend} {tname}: trap exit mismatch "
                     f"inline={ti.returncode} shared={ts.returncode} "
                     f"expected={expect_rc}")
            if ti.stderr != ts.stderr:
                fail(f"{backend} {tname}: trap stderr mismatch\n"
                     f"inline={ti.stderr!r}\nshared={ts.stderr!r}")
            if ti.stdout != ts.stdout:
                fail(f"{backend} {tname}: trap stdout mismatch\n"
                     f"inline={ti.stdout!r}\nshared={ts.stdout!r}")

        # --min-size + shared runtime still links and runs.
        ms = tmp / f"{backend}_min_shared"
        must_run([LANG, "build", f"--backend={backend}",
                  "--runtime=shared", "--min-size", hello, "-o", ms])
        check_shared_executable(ms, EM_X86_64)
        if must_run([ms]).stdout != r_inline.stdout:
            fail(f"{backend}: min-size shared output mismatch")


def test_cli_validation(tmp: Path):
    src = tmp / "hello.lore"
    src.write_text('fn main() -> i32 { print_i32(1); print_nl(); return 0; }\n')
    out = tmp / "bad_out"
    r = run([LANG, "build", "--runtime=bogus", src, "-o", out])
    if r.returncode == 0 or not out.exists():
        if r.returncode == 0:
            fail("--runtime=bogus unexpectedly succeeded")
    if "unknown --runtime mode" not in r.stderr:
        fail(f"--runtime=bogus diagnostic unclear: {r.stderr!r}")

    r = run([LANG, "build", "--runtime=shared", "--emit=obj", src, "-o", out])
    if r.returncode == 0 or "only supported for executable builds" not in r.stderr:
        fail(f"--runtime=shared --emit=obj diagnostic unclear: {r.stderr!r}")

    env = dict(os.environ)
    env["LANG_RUNTIME_SRC"] = str(tmp / "does_not_exist.S")
    r = run([LANG, "build", "--runtime=shared", src, "-o", out], env=env)
    if r.returncode == 0:
        fail("missing LANG_RUNTIME_SRC unexpectedly built")
    if "LANG_RUNTIME_SRC" not in r.stderr or "does_not_exist.S" not in r.stderr:
        fail(f"missing runtime source diagnostic unclear: {r.stderr!r}")

    env = dict(os.environ)
    env["LANG_RUNTIME_AS"] = str(tmp / "no_such_assembler")
    r = run([LANG, "build", "--runtime=shared", src, "-o", out], env=env)
    if r.returncode == 0:
        fail("missing LANG_RUNTIME_AS unexpectedly built")
    if "LANG_RUNTIME_AS" not in r.stderr or "no_such_assembler" not in r.stderr:
        fail(f"missing assembler diagnostic unclear: {r.stderr!r}")


OBJECT_PROBE_SRC = """
fn add(a: i64, b: i64) -> i64 { return a + b; }
fn main() -> i32 {
    print_str("probe");
    print_nl();
    i32 n = 0 - 42;
    print_i32(n);
    print_nl();
    print_i64(add(40, 2));
    print_nl();
    str s = "ab" + "cd";
    u64 len = str_len(s) as u64;
    print_u64(len);
    print_nl();
    assert(len == 4);
    i32[2] arr = [1, 2];
    print_i32(arr[1]);
    print_nl();
    return 0;
}
"""


def compile_object_harness(tmp: Path):
    cc = os.environ.get("CC") or shutil.which("cc") or shutil.which("clang")
    if not cc:
        return None
    harness = ROOT / "tests" / "runtime" / "shared_obj_harness.c"
    out = tmp / "shared_obj_harness"
    cmd = [cc, "-std=c11", f"-I{ROOT / 'src'}", "-D_POSIX_C_SOURCE=200809L",
           "-D_DEFAULT_SOURCE=1", "-pthread", str(harness),
           *[str(p) for p in sorted((ROOT / "src" / "frontend").glob("*.c"))],
           *[str(p) for p in sorted((ROOT / "src" / "ir").glob("*.c"))],
           *[str(p) for p in sorted((ROOT / "src" / "backend").glob("*.c"))],
           "-o", str(out)]
    res = run(cmd)
    if res.returncode != 0:
        print("skip: object symbol test (harness compile failed)")
        if res.stderr:
            print(res.stderr[:400])
        return None
    return out


def test_object_symbols(tmp: Path):
    harness = compile_object_harness(tmp)
    if harness is None:
        return
    src = tmp / "object_probe.lore"
    src.write_text(OBJECT_PROBE_SRC)
    required = {
        "lang_rt_assert",
        "lang_rt_add_i64",
        "lang_rt_print_i32",
        "lang_rt_print_u64",
        "lang_rt_str_len",
        "lang_rt_trap",
        "lang_rt_trap_bounds",
        "lang_rt_trap_divzero",
        "lang_rt_trap_overflow",
        "lang_rt_fatal",
    }
    for backend, machine in (("direct", EM_X86_64),
                             ("fast", EM_X86_64),
                             ("arm64", EM_AARCH64),
                             ("riscv64", EM_RISCV)):
        obj = tmp / f"probe_{backend}.o"
        must_run([harness, backend, src, obj])
        e_type, e_machine, syms = parse_elf64_symbols(obj)
        if e_type != ET_REL or e_machine != machine:
            fail(f"{backend} object: bad ELF type/machine {e_type}/{e_machine}")
        defined = {n for n, (shndx, _info) in syms.items()
                   if shndx != SHN_UNDEF}
        for name in INLINE_HELPER_SYMBOLS:
            if name in defined:
                fail(f"{backend} object: inline helper {name} defined")
        allowed = {"__lang_rt_str_eq", "__lang_rt_str_cmp"}
        if backend in ("arm64", "riscv64"):
            allowed.add("__lang_rt_init")
        bad = sorted(n for n in defined
                     if n.startswith("__lang_rt_") and n not in allowed)
        if bad:
            fail(f"{backend} object: unexpected inline helper defs {bad}")
        missing = sorted(n for n in required
                         if n not in syms or syms[n][0] != SHN_UNDEF)
        if missing:
            fail(f"{backend} object: missing direct lang_rt_* references: "
                 f"{missing}")
        if "__lang_rt_str_concat" in defined:
            fail(f"{backend} object: string-concat shim should live in the "
                 f"adapter object")
    print("PASS: shared object symbols reference lang_rt_* directly")


def test_clang_assembler_fallback(tmp: Path):
    clang = shutil.which("clang")
    if not clang or not sys.platform.startswith("linux"):
        print("skip: clang-only assembler fallback (clang unavailable)")
        return
    bindir = tmp / "clang-only"
    bindir.mkdir()
    (bindir / "clang").symlink_to(os.path.realpath(clang))
    src = tmp / "fallback.lore"
    src.write_text(HELLO_SRC)
    env = dict(os.environ)
    env["PATH"] = str(bindir)
    env.pop("LANG_RUNTIME_AS", None)
    for backend in ("direct", "fast"):
        out = tmp / f"fallback_out_{backend}"
        res = run([LANG, "build", f"--backend={backend}", "--runtime=shared",
                   src, "-o", out], env=env)
        if res.returncode != 0:
            fail(f"{backend}: clang-only assembler fallback failed: "
                 f"{res.stderr}")
        check_shared_executable(out, EM_X86_64)
        rr = must_run([out])
        if "hello shared" not in rr.stdout:
            fail(f"{backend}: clang-only fallback output mismatch: "
                 f"{rr.stdout!r}")
    print("PASS: shared runtime assembler fallback via clang (direct/fast)")


def arm64_tools():
    asm = (shutil.which("aarch64-linux-gnu-as") or shutil.which("clang"))
    qemu = (shutil.which("qemu-aarch64-static")
            or shutil.which("qemu-aarch64"))
    return asm, qemu


def test_arm64(tmp: Path):
    asm, qemu = arm64_tools()
    if not asm:
        print("skip: AArch64 shared-runtime test (no AArch64 assembler/clang)")
        return
    if not qemu:
        print("skip: AArch64 shared-runtime test (no qemu-aarch64 emulator)")
        return
    hello = tmp / "hello_arm64.lore"
    hello.write_text(HELLO_SRC)
    abi = tmp / "abi_arm64.lore"
    abi.write_text(ABI_SRC)

    inline = tmp / "arm64_inline"
    explicit_inline = tmp / "arm64_inline_explicit"
    must_run([LANG, "build", "--backend=arm64", hello, "-o", inline])
    must_run([LANG, "build", "--backend=arm64", "--runtime=inline", hello,
              "-o", explicit_inline])
    if inline.read_bytes() != explicit_inline.read_bytes():
        fail("arm64: --runtime=inline changed standalone output")
    inline_syms = check_elf_symbols(inline, EM_AARCH64, expect_runtime=False)
    if "lang_rt_task_spawn" in inline_syms:
        fail("arm64: inline output unexpectedly exports shared runtime symbols")

    shared = tmp / "arm64_shared"
    res = build_shared(hello, shared, "arm64")
    if res.returncode != 0:
        fail(f"arm64 shared build failed: {res.stderr}")
    # The built-in AArch64 static linker must not need an external
    # aarch64-linux-gnu-ld/ld.lld: build with only clang (or the cross GNU
    # assembler) reachable in PATH.
    asm_name = Path(asm).name
    bindir = tmp / "arm64-no-ld"
    bindir.mkdir()
    (bindir / asm_name).symlink_to(os.path.realpath(asm))
    env = dict(os.environ)
    env["PATH"] = str(bindir)
    env.pop("LANG_RUNTIME_AS", None)
    env.pop("LANG_RUNTIME_LD", None)
    no_ld = tmp / "arm64_shared_no_ld"
    res = run([LANG, "build", "--backend=arm64", "--runtime=shared", hello,
               "-o", no_ld], env=env)
    if res.returncode != 0:
        fail(f"arm64 shared build without external ld failed: {res.stderr}")
    if no_ld.read_bytes() != shared.read_bytes():
        fail("arm64: built-in shared link differs without external tools")
    check_shared_executable(shared, EM_AARCH64)
    out_inline = must_run([qemu, inline])
    out_shared = must_run([qemu, shared])
    if out_shared.stdout != out_inline.stdout:
        fail(f"arm64 shared stdout mismatch\ninline={out_inline.stdout!r}"
             f"\nshared={out_shared.stdout!r}")

    abi_out = tmp / "arm64_abi"
    must_run([LANG, "build", "--backend=arm64", "--runtime=shared", abi,
              "-o", abi_out])
    check_shared_executable(abi_out, EM_AARCH64)
    rr = must_run([qemu, abi_out])
    if rr.stdout != "6\n42\n4\n":
        fail(f"arm64 ABI probe stdout {rr.stdout!r}")

    shared2 = tmp / "arm64_shared_again"
    must_run([LANG, "build", "--backend=arm64", "--runtime=shared", hello,
              "-o", shared2])
    if shared.read_bytes() != shared2.read_bytes():
        fail("arm64: shared runtime build is not deterministic")

    for tname, tsrc, expect_rc in TRAP_CASES:
        trap_file = tmp / f"arm64_{tname}.lore"
        trap_file.write_text(tsrc)
        ti_path = tmp / f"arm64_{tname}_inline"
        ts_path = tmp / f"arm64_{tname}_shared"
        must_run([LANG, "build", "--backend=arm64", trap_file, "-o", ti_path])
        must_run([LANG, "build", "--backend=arm64", "--runtime=shared",
                  trap_file, "-o", ts_path])
        ti = run([qemu, ti_path])
        ts = run([qemu, ts_path])
        if ti.returncode != expect_rc or ts.returncode != expect_rc:
            fail(f"arm64 {tname}: trap exit mismatch inline={ti.returncode} "
                 f"shared={ts.returncode} expected={expect_rc}")
        if ti.stderr != ts.stderr:
            fail(f"arm64 {tname}: trap stderr mismatch\ninline={ti.stderr!r}"
                 f"\nshared={ts.stderr!r}")
        if ti.stdout != ts.stdout:
            fail(f"arm64 {tname}: trap stdout mismatch\ninline={ti.stdout!r}"
                 f"\nshared={ts.stdout!r}")


def riscv64_tools():
    asm = shutil.which("clang")
    qemu = (shutil.which("qemu-riscv64-static")
            or shutil.which("qemu-riscv64"))
    return asm, qemu


def test_riscv64(tmp: Path):
    asm, qemu = riscv64_tools()
    if not asm or not qemu:
        print("test_riscv64: prerequisites (clang/qemu-riscv64) unavailable")
        return
    hello = tmp / "hello_riscv64.lore"
    hello.write_text(HELLO_SRC)
    abi = tmp / "abi_riscv64.lore"
    abi.write_text(ABI_SRC)

    inline = tmp / "riscv64_inline"
    explicit_inline = tmp / "riscv64_inline_explicit"
    must_run([LANG, "build", "--backend=riscv64", hello, "-o", inline])
    must_run([LANG, "build", "--backend=riscv64", "--runtime=inline", hello,
              "-o", explicit_inline])
    if inline.read_bytes() != explicit_inline.read_bytes():
        fail("riscv64: --runtime=inline changed standalone output")
    inline_syms = check_elf_symbols(inline, EM_RISCV, expect_runtime=False)
    if "lang_rt_task_spawn" in inline_syms:
        fail("riscv64: inline output unexpectedly exports shared runtime "
             "symbols")

    shared = tmp / "riscv64_shared"
    res = build_shared(hello, shared, "riscv64")
    if res.returncode != 0:
        fail(f"riscv64 shared build failed: {res.stderr}")
    check_shared_executable(shared, EM_RISCV)
    out_inline = must_run([qemu, inline])
    out_shared = must_run([qemu, shared])
    if out_shared.stdout != out_inline.stdout:
        fail(f"riscv64 shared stdout mismatch\ninline={out_inline.stdout!r}"
             f"\nshared={out_shared.stdout!r}")

    abi_out = tmp / "riscv64_abi"
    must_run([LANG, "build", "--backend=riscv64", "--runtime=shared", abi,
              "-o", abi_out])
    check_shared_executable(abi_out, EM_RISCV)
    rr = must_run([qemu, abi_out])
    if rr.stdout != "6\n42\n4\n":
        fail(f"riscv64 ABI probe stdout {rr.stdout!r}")

    shared2 = tmp / "riscv64_shared_again"
    must_run([LANG, "build", "--backend=riscv64", "--runtime=shared", hello,
              "-o", shared2])
    if shared.read_bytes() != shared2.read_bytes():
        fail("riscv64: shared runtime build is not deterministic")

    ms = tmp / "riscv64_min_shared"
    must_run([LANG, "build", "--backend=riscv64", "--runtime=shared",
              "--min-size", hello, "-o", ms])
    check_shared_executable(ms, EM_RISCV)
    if must_run([qemu, ms]).stdout != out_inline.stdout:
        fail("riscv64: min-size shared output mismatch")

    for tname, tsrc, expect_rc in TRAP_CASES:
        trap_file = tmp / f"riscv64_{tname}.lore"
        trap_file.write_text(tsrc)
        ti_path = tmp / f"riscv64_{tname}_inline"
        ts_path = tmp / f"riscv64_{tname}_shared"
        must_run([LANG, "build", "--backend=riscv64", trap_file, "-o", ti_path])
        must_run([LANG, "build", "--backend=riscv64", "--runtime=shared",
                  trap_file, "-o", ts_path])
        ti = run([qemu, ti_path])
        ts = run([qemu, ts_path])
        if ti.returncode != expect_rc or ts.returncode != expect_rc:
            fail(f"riscv64 {tname}: trap exit mismatch inline="
                 f"{ti.returncode} shared={ts.returncode} "
                 f"expected={expect_rc}")
        if ti.stderr != ts.stderr:
            fail(f"riscv64 {tname}: trap stderr mismatch\n"
                 f"inline={ti.stderr!r}\nshared={ts.stderr!r}")
        if ti.stdout != ts.stdout:
            fail(f"riscv64 {tname}: trap stdout mismatch\n"
                 f"inline={ti.stdout!r}\nshared={ts.stdout!r}")


def main():
    if not LANG.is_file():
        fail(f"missing language compiler binary: {LANG} (run make)")
    print("test_shared_runtime: x86-64 direct/fast shared-runtime checks")
    with tempfile.TemporaryDirectory(prefix="lang-shared-rt-") as td:
        tmp = Path(td)
        test_cli_validation(tmp)
        if sys.platform.startswith("linux") and \
                platform.machine().lower() in ("x86_64", "amd64"):
            test_x64_backends(tmp)
            test_clang_assembler_fallback(tmp)
        else:
            print("skip: x86-64 shared-runtime execution checks (not x86-64)")
        test_object_symbols(tmp)
        test_arm64(tmp)
        test_riscv64(tmp)
    print("shared runtime tests: OK")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except AssertionError as exc:
        print(f"FAIL: {exc}", file=sys.stderr)
        sys.exit(1)
