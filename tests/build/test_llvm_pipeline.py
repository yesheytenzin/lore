#!/usr/bin/env python3
"""End-to-end tests for the LLVM release pipeline (src/build/llvm_pipeline).

The suite builds a small C harness with the repository's strict
warnings-as-errors flags, then exercises:

  * source, module and IR path inputs;
  * deterministic native builds (byte-identical across time/temp paths),
    linking emitted IR with the shared runtime `src/runtime/librt_x64.S`;
  * runtime source lookup (explicit option, `LANG_LLVM_RUNTIME`, repo/executable
    discovery) and clear errors when the runtime source is missing;
  * LTO;
  * PGO generate (instrument, train, llvm-profdata merge) and PGO use;
  * AutoFDO sample profiles (-fprofile-sample-use);
  * BOLT skip/fallback plus fake-llvm-bolt invocation;
  * deterministic flags/environment via a recording fake clang;
  * fallback/skip behavior for missing tools and profiles;
  * temp-directory cleanup and keep-temps behavior.

Real clang/llvm-profdata/llvm-bolt tests run only when those tools are
available; fake-tool tests always run. Standard library only.

Run from the repository root:

    python3 tests/build/test_llvm_pipeline.py
"""
from __future__ import annotations

import glob
import json
import os
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
RUNTIME_S = REPO / "src/runtime/librt_x64.S"

STRICT_CFLAGS = [
    "-std=c11",
    f"-I{REPO / 'src'}",
    "-D_POSIX_C_SOURCE=200809L",
    "-D_DEFAULT_SOURCE=1",
    "-Wall",
    "-Wextra",
    "-Wpedantic",
    "-Wshadow",
    "-Wconversion",
    "-Wcast-qual",
    "-Wstrict-prototypes",
    "-Wmissing-prototypes",
    "-Wvla",
    "-Wformat=2",
    "-fno-common",
    "-Werror=implicit-function-declaration",
    "-Werror",
]

PROGRAM = """
fn fib(n: i32) -> i32 {
  if n < 2 { return n; }
  return fib(n - 1) + fib(n - 2);
}

fn main() -> i32 {
  print_i32(fib(10));
  print_nl();
  return 0;
}
"""

EXPECTED_OUT = "55\n"

SAMPLE_PROFILE = """main:1:100
 1: 50
lang_fn_0_main:1:100
 1: 50
"""

FAKE_CLANG = r"""#!/bin/sh
log="${FAKE_CLANG_LOG-}"
if [ -n "$log" ]; then
  {
    printf 'ARGS:'
    for a in "$@"; do printf ' %s' "$a"; done
    printf '\n'
    printf 'LC_ALL=%s\n' "${LC_ALL-}"
    printf 'LANG=%s\n' "${LANG-}"
    printf 'TZ=%s\n' "${TZ-}"
    printf 'SOURCE_DATE_EPOCH=%s\n' "${SOURCE_DATE_EPOCH-}"
  } >> "$log"
fi
if [ -n "${FAKE_CLANG_FAIL_ON-}" ]; then
  case "$*" in
    *"$FAKE_CLANG_FAIL_ON"*) echo "fake clang failure" >&2; exit 1;;
  esac
fi
out=""
prev=""
for a in "$@"; do
  if [ "$prev" = "-o" ]; then out="$a"; fi
  prev="$a"
done
if [ -z "$out" ]; then exit 2; fi
cat > "$out" <<'EOF'
#!/bin/sh
echo "fake clang output"
EOF
chmod +x "$out"
exit 0
"""

FAKE_BOLT = r"""#!/bin/sh
log="${FAKE_BOLT_LOG-}"
if [ -n "$log" ]; then
  {
    printf 'ARGS:'
    for a in "$@"; do printf ' %s' "$a"; done
    printf '\n'
    printf 'LC_ALL=%s\n' "${LC_ALL-}"
    printf 'LANG=%s\n' "${LANG-}"
    printf 'TZ=%s\n' "${TZ-}"
    printf 'SOURCE_DATE_EPOCH=%s\n' "${SOURCE_DATE_EPOCH-}"
  } >> "$log"
fi
if [ -n "${FAKE_BOLT_FAIL-}" ]; then exit 1; fi
out=""
prev=""
for a in "$@"; do
  if [ "$prev" = "-o" ]; then out="$a"; fi
  prev="$a"
done
if [ -z "$out" ]; then exit 2; fi
cp "$1" "$out"
chmod +x "$out"
exit 0
"""


def fail(message: str) -> None:
    raise AssertionError(message)


def expect(cond: bool, message: str) -> None:
    if not cond:
        fail(message)


def run(cmd: list[str], timeout: int = 120, env: dict[str, str] | None = None,
        cwd: Path = REPO) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        cmd,
        cwd=str(cwd),
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        timeout=timeout,
        env=env,
    )


def build_harness(tmp: Path) -> Path:
    cc = os.environ.get("CC", "cc")
    sources = [
        str(REPO / "tests/build/test_llvm_pipeline.c"),
        str(REPO / "src/build/llvm_pipeline.c"),
        str(REPO / "src/codegen/emit_llvm.c"),
    ]
    sources += sorted(glob.glob(str(REPO / "src/frontend/*.c")))
    sources += sorted(glob.glob(str(REPO / "src/ir/*.c")))
    exe = tmp / "llvm_pipeline_harness"
    res = run([cc, *STRICT_CFLAGS, *sources, "-o", str(exe)], timeout=180)
    if res.returncode != 0:
        sys.stderr.write(res.stdout)
        sys.stderr.write(res.stderr)
        fail("failed to compile test_llvm_pipeline harness with strict flags")
    if res.stderr.strip():
        fail(f"strict harness compile emitted warnings:\n{res.stderr}")
    return exe


def parse_report(res: subprocess.CompletedProcess[str]) -> dict[str, object]:
    lines = [line for line in res.stdout.splitlines() if line.strip()]
    if not lines:
        fail(f"missing JSON report; stderr={res.stderr!r}")
    try:
        return json.loads(lines[-1])
    except json.JSONDecodeError as exc:
        fail(f"invalid JSON report {lines[-1]!r}: {exc}; stderr={res.stderr!r}")


def harness(harness_exe: Path, args: list[str], expect_rc: int = 0,
            env: dict[str, str] | None = None
            ) -> tuple[subprocess.CompletedProcess[str], dict[str, object]]:
    res = run([str(harness_exe), *args], timeout=90, env=env)
    if res.returncode != expect_rc:
        fail(
            f"harness {' '.join(args)} exited {res.returncode}, "
            f"expected {expect_rc}\nstdout={res.stdout}\nstderr={res.stderr}"
        )
    if "--json" in args:
        report = parse_report(res)
    else:
        report = {}
    return res, report


def check_report(report: dict[str, object], expected: dict[str, object],
                 context: str) -> None:
    for key, value in expected.items():
        if report.get(key) != value:
            fail(f"{context}: report[{key!r}]={report.get(key)!r} != {value!r}")


def run_program(exe: Path, env: dict[str, str] | None = None) -> None:
    run_env = os.environ.copy()
    if env:
        run_env.update(env)
    res = subprocess.run(
        [str(exe)],
        cwd=str(exe.parent),
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        timeout=20,
        env=run_env,
    )
    if res.returncode != 0:
        fail(f"{exe.name} exited {res.returncode}: {res.stderr!r}")
    if res.stdout != EXPECTED_OUT:
        fail(f"{exe.name} stdout {res.stdout!r} != {EXPECTED_OUT!r}")


def write_script(path: Path, text: str) -> Path:
    path.write_text(text)
    path.chmod(0o755)
    return path


def test_real_build(harness_exe: Path, tmp: Path, clang: str | None) -> None:
    if clang is None:
        print("skip: real clang build tests (clang not found)")
        return
    src = tmp / "prog.lore"
    src.write_text(PROGRAM)

    out1 = tmp / "prog1"
    _, rep = harness(
        harness_exe,
        ["build", str(src), str(out1), "--opt=2", "--json"],
    )
    check_report(rep, {
        "input": "source",
        "lto": "skipped",
        "pgo": "skipped",
        "autofdo": "skipped",
        "bolt": "skipped",
        "clang_available": True,
        "clang_invocations": 2,  # shared runtime assembly + IR link
        "retained_work_dir": "",
    }, "basic build")
    run_program(out1)
    # The shared runtime helpers must actually be linked into the executable.
    nm = shutil.which("nm") or shutil.which("llvm-nm")
    if nm is not None:
        nm_res = run([nm, "-g", "--defined-only", str(out1)])
        expect(nm_res.returncode == 0, f"nm failed: {nm_res.stderr}")
        for sym in ("lang_rt_print_i32", "lang_rt_print_nl",
                    "lang_rt_add_i32"):
            expect(sym in nm_res.stdout,
                   f"linked executable missing runtime symbol {sym}")

    # Reproducible across wall-clock time and distinct temp work directories.
    time.sleep(1.05)
    out2 = tmp / "prog2"
    harness(harness_exe, ["build", str(src), str(out2), "--opt=2", "--json"])
    if out1.read_bytes() != out2.read_bytes():
        fail("source LLVM builds are not byte-identical across runs")
    expect(list(tmp.glob(".lang-llvm-*")) == [],
           "temp work directories were not cleaned up")

    # LangIrModule entry point.
    mod_out = tmp / "prog_module"
    _, rep = harness(
        harness_exe,
        ["module", str(src), str(mod_out), "--opt=2", "--json"],
    )
    check_report(rep, {"input": "source", "clang_available": True}, "module build")
    if mod_out.read_bytes() != out1.read_bytes():
        fail("module build differs from source path build")
    run_program(mod_out)

    # Textual LLVM IR input via AUTO detection and explicit --input=ir.
    ll_path = tmp / "prog.ll"
    res = run([str(harness_exe), "emit-ir", str(src), str(ll_path), "2"])
    if res.returncode != 0:
        fail(f"emit-ir failed: {res.stderr}")
    ll_text = ll_path.read_text()
    expect('source_filename = "lang"' in ll_text, "emitted IR header missing")
    expect("define i32 @main()" in ll_text, "emitted IR main missing")

    ir_out = tmp / "prog_ir"
    _, rep = harness(
        harness_exe,
        ["build", str(ll_path), str(ir_out), "--opt=2", "--json"],
    )
    check_report(rep, {"input": "ir", "clang_available": True}, "IR build")
    run_program(ir_out)

    ir_noext = tmp / "llvm_ir_input"
    ir_noext.write_text(ll_text)
    ir_noext_out = tmp / "prog_ir_noext"
    _, rep = harness(
        harness_exe,
        ["build", str(ir_noext), str(ir_noext_out), "--opt=2", "--input=ir",
         "--json"],
    )
    check_report(rep, {"input": "ir"}, "explicit IR build")
    run_program(ir_noext_out)


def test_lto(harness_exe: Path, tmp: Path, clang: str | None) -> None:
    if clang is None:
        print("skip: real clang LTO test (clang not found)")
        return
    src = tmp / "lto.lore"
    src.write_text(PROGRAM)
    out1 = tmp / "lto1"
    _, rep = harness(
        harness_exe,
        ["build", str(src), str(out1), "--opt=2", "--lto", "--json"],
    )
    expect(rep["lto"] in ("used", "fallback"),
           f"unexpected LTO status {rep['lto']!r}")
    if rep["lto"] == "fallback":
        print("note: clang LTO unavailable; pipeline fell back gracefully")
    run_program(out1)
    out2 = tmp / "lto2"
    harness(harness_exe, ["build", str(src), str(out2), "--opt=2", "--lto",
                          "--json"])
    if out1.read_bytes() != out2.read_bytes():
        fail("LTO builds are not byte-identical across runs")


def test_pgo(harness_exe: Path, tmp: Path, clang: str | None,
             llvm_profdata: str | None) -> None:
    src = tmp / "pgo.lore"
    src.write_text(PROGRAM)
    if clang is None:
        print("skip: real clang PGO test (clang not found)")
        return

    # Missing tools/profiles always degrade gracefully, even with real clang.
    missing_prof = tmp / "missing.profdata"
    out_missing_use = tmp / "pgo_missing_use"
    _, rep = harness(
        harness_exe,
        ["build", str(src), str(out_missing_use), "--opt=2", "--pgo=use",
         f"--pgo-profile={missing_prof}", "--json"],
    )
    check_report(rep, {"pgo": "fallback"}, "PGO use missing profile")
    run_program(out_missing_use)

    test_prof = tmp / "test.profdata"
    test_prof.write_text("not a real profile")
    out_bad_use = tmp / "pgo_bad_use"
    _, rep = harness(
        harness_exe,
        ["build", str(src), str(out_bad_use), "--opt=2", "--pgo=use",
         f"--pgo-profile={test_prof}", "--json"],
    )
    check_report(rep, {"pgo": "fallback"}, "PGO use invalid profile fallback")
    expect(int(rep["clang_invocations"]) >= 3,
           "expected runtime assembly plus a clang fallback retry")
    run_program(out_bad_use)

    if llvm_profdata is None:
        print("skip: real PGO generate/use test (llvm-profdata not found)")
        # Generate with missing llvm-profdata still builds an instrumented
        # executable and leaves the raw profile behind.
        prof = tmp / "noprofdata.profdata"
        raw = tmp / "noprofdata.profdata.raw"
        out_inst = tmp / "pgo_inst_noprofdata"
        _, rep = harness(
            harness_exe,
            ["build", str(src), str(out_inst), "--opt=2", "--pgo=generate",
             f"--pgo-profile={prof}", "--pgo-train",
             "--profdata=/nonexistent/llvm-profdata", "--json"],
        )
        check_report(rep, {
            "pgo": "fallback",
            "pgo_instrumented": True,
            "pgo_trained": True,
            "pgo_profile_written": False,
            "llvm_profdata_available": False,
        }, "PGO generate missing llvm-profdata")
        expect(raw.exists() and raw.stat().st_size > 0,
               "raw profile missing after missing-profdata fallback")
        run_program(out_inst)
        return

    prof1 = tmp / "pgo1.profdata"
    inst1 = tmp / "pgo_inst1"
    _, rep = harness(
        harness_exe,
        ["build", str(src), str(inst1), "--opt=2", "--pgo=generate",
         f"--pgo-profile={prof1}", "--pgo-train", "--json"],
    )
    check_report(rep, {
        "pgo": "used",
        "pgo_instrumented": True,
        "pgo_trained": True,
        "pgo_profile_written": True,
        "llvm_profdata_available": True,
    }, "PGO generate")
    expect(prof1.exists() and prof1.stat().st_size > 0,
           "merged PGO profile missing")
    expect(not (tmp / "pgo1.profdata.raw").exists(),
           "default intermediate raw profile was not removed")
    # The instrumented build itself also runs normally. Redirect its runtime
    # counters into the temporary test directory.
    run_program(inst1,
                env={"LLVM_PROFILE_FILE": str(tmp / "inst1_run.profraw")})

    # A second generate run must produce a byte-identical merged profile.
    prof2 = tmp / "pgo2.profdata"
    inst2 = tmp / "pgo_inst2"
    harness(
        harness_exe,
        ["build", str(src), str(inst2), "--opt=2", "--pgo=generate",
         f"--pgo-profile={prof2}", "--pgo-train", "--json"],
    )
    if prof1.read_bytes() != prof2.read_bytes():
        fail("generated PGO profiles are not deterministic")

    use1 = tmp / "pgo_use1"
    _, rep = harness(
        harness_exe,
        ["build", str(src), str(use1), "--opt=2", "--pgo=use",
         f"--pgo-profile={prof1}", "--json"],
    )
    check_report(rep, {
        "pgo": "used",
        "pgo_instrumented": False,
        "pgo_trained": False,
        "pgo_profile_written": False,
    }, "PGO use")
    run_program(use1)

    use2 = tmp / "pgo_use2"
    harness(
        harness_exe,
        ["build", str(src), str(use2), "--opt=2", "--pgo=use",
         f"--pgo-profile={prof1}", "--json"],
    )
    if use1.read_bytes() != use2.read_bytes():
        fail("PGO-use builds are not byte-identical across runs")

    # Explicit raw path is retained after merging.
    prof3 = tmp / "pgo3.profdata"
    raw3 = tmp / "pgo3.custom.raw"
    inst3 = tmp / "pgo_inst3"
    _, rep = harness(
        harness_exe,
        ["build", str(src), str(inst3), "--opt=2", "--pgo=generate",
         f"--pgo-profile={prof3}", f"--pgo-raw={raw3}", "--pgo-train",
         "--json"],
    )
    check_report(rep, {"pgo": "used", "pgo_profile_written": True},
                 "PGO generate custom raw path")
    expect(prof3.exists() and raw3.exists(),
           "custom raw profile was not kept")

    # Missing llvm-profdata override: instrumented build succeeds, raw stays.
    prof4 = tmp / "pgo4.profdata"
    raw4 = tmp / "pgo4.profdata.raw"
    inst4 = tmp / "pgo_inst4"
    _, rep = harness(
        harness_exe,
        ["build", str(src), str(inst4), "--opt=2", "--pgo=generate",
         f"--pgo-profile={prof4}", "--pgo-train",
         "--profdata=/nonexistent/llvm-profdata", "--json"],
    )
    check_report(rep, {
        "pgo": "fallback",
        "pgo_instrumented": True,
        "pgo_trained": True,
        "pgo_profile_written": False,
        "llvm_profdata_available": False,
    }, "PGO generate missing llvm-profdata")
    expect(raw4.exists() and raw4.stat().st_size > 0,
           "raw profile missing after profdata fallback")
    expect(not prof4.exists(), "merged profile unexpectedly written")
    run_program(inst4,
                env={"LLVM_PROFILE_FILE": str(tmp / "inst4_run.profraw")})


def test_autofdo(harness_exe: Path, tmp: Path, clang: str | None) -> None:
    if clang is None:
        print("skip: real clang AutoFDO test (clang not found)")
        return
    src = tmp / "afdo.lore"
    src.write_text(PROGRAM)
    sample = tmp / "sample.prof"
    sample.write_text(SAMPLE_PROFILE)
    out1 = tmp / "afdo1"
    _, rep = harness(
        harness_exe,
        ["build", str(src), str(out1), "--opt=2", f"--autofdo={sample}",
         "--json"],
    )
    check_report(rep, {"autofdo": "used"}, "AutoFDO build")
    run_program(out1)
    out2 = tmp / "afdo2"
    harness(
        harness_exe,
        ["build", str(src), str(out2), "--opt=2", f"--autofdo={sample}",
         "--json"],
    )
    if out1.read_bytes() != out2.read_bytes():
        fail("AutoFDO builds are not byte-identical across runs")

    missing_out = tmp / "afdo_missing"
    _, rep = harness(
        harness_exe,
        ["build", str(src), str(missing_out), "--opt=2",
         f"--autofdo={tmp / 'nonexistent.prof'}", "--json"],
    )
    check_report(rep, {"autofdo": "skipped"}, "AutoFDO missing profile")
    run_program(missing_out)


def test_bolt(harness_exe: Path, tmp: Path, clang: str | None) -> None:
    if clang is None:
        print("skip: real clang BOLT tests (clang not found)")
        return
    src = tmp / "bolt.lore"
    src.write_text(PROGRAM)

    # Forced-missing llvm-bolt must skip cleanly.
    skip_out = tmp / "bolt_skip"
    _, rep = harness(
        harness_exe,
        ["build", str(src), str(skip_out), "--opt=2", "--bolt",
         "--bolt-tool=/nonexistent/llvm-bolt", "--json"],
    )
    check_report(rep, {"bolt": "skipped", "llvm_bolt_available": False},
                 "BOLT missing tool")
    run_program(skip_out)

    fake_bolt = write_script(tmp / "fake-llvm-bolt", FAKE_BOLT)
    bolt_log = tmp / "bolt.log"
    bolt_profile = tmp / "bolt.data"
    bolt_profile.write_text("dummy bolt profile")
    used_out = tmp / "bolt_used"
    env = os.environ.copy()
    env["FAKE_BOLT_LOG"] = str(bolt_log)
    _, rep = harness(
        harness_exe,
        ["build", str(src), str(used_out), "--opt=2", "--bolt",
         f"--bolt-tool={fake_bolt}", f"--bolt-profile={bolt_profile}",
         "--json"],
        env=env,
    )
    check_report(rep, {"bolt": "used", "llvm_bolt_available": True},
                 "fake BOLT success")
    run_program(used_out)
    log_text = bolt_log.read_text()
    expect("ARGS:" in log_text, "BOLT invocation was not recorded")
    args_line = next(line for line in log_text.splitlines()
                     if line.startswith("ARGS:"))
    for needle in ("-o", "-reorder-blocks=ext-tsp", "-reorder-functions=hfsort",
                   "-split-functions", f"-data={bolt_profile}"):
        expect(needle in args_line, f"BOLT args missing {needle!r}: {args_line}")
    for line in ("LC_ALL=C", "LANG=C", "TZ=UTC", "SOURCE_DATE_EPOCH=0"):
        expect(line in log_text.splitlines(),
               f"BOLT environment missing {line!r}: {log_text!r}")

    # BOLT failure falls back to the pre-BOLT executable.
    fail_out = tmp / "bolt_fallback"
    fail_log = tmp / "bolt_fail.log"
    env_fail = os.environ.copy()
    env_fail["FAKE_BOLT_LOG"] = str(fail_log)
    env_fail["FAKE_BOLT_FAIL"] = "1"
    _, rep = harness(
        harness_exe,
        ["build", str(src), str(fail_out), "--opt=2", "--bolt",
         f"--bolt-tool={fake_bolt}", "--json"],
        env=env_fail,
    )
    check_report(rep, {"bolt": "fallback"}, "fake BOLT fallback")
    run_program(fail_out)


def read_invocations(log_path: Path) -> list[list[str]]:
    if not log_path.exists():
        fail(f"fake tool log {log_path} not created")
    invocations: list[list[str]] = []
    for line in log_path.read_text().splitlines():
        if line.startswith("ARGS:"):
            invocations.append(line[len("ARGS:"):].split())
    return invocations


def ir_invocations(invocations: list[list[str]]) -> list[list[str]]:
    return [args for args in invocations if "-x" in args and "ir" in args]


def runtime_asm_invocations(invocations: list[list[str]]) -> list[list[str]]:
    return [args for args in invocations
            if "-x" in args and "assembler-with-cpp" in args]


def test_fake_clang(harness_exe: Path, tmp: Path) -> None:
    src = tmp / "fake.lore"
    src.write_text(PROGRAM)
    fake_clang = write_script(tmp / "fake-clang", FAKE_CLANG)
    log_path = tmp / "clang.log"
    env = os.environ.copy()
    env["FAKE_CLANG_LOG"] = str(log_path)

    profile = tmp / "use.profdata"
    profile.write_text("dummy")
    sample = tmp / "sample.prof"
    sample.write_text(SAMPLE_PROFILE)

    out = tmp / "fake_all"
    _, rep = harness(
        harness_exe,
        ["build", str(src), str(out), "--opt=3", "--lto", "--pgo=use",
         f"--pgo-profile={profile}", f"--autofdo={sample}", "--seed=test-seed",
         f"--clang={fake_clang}", "--json"],
        env=env,
    )
    check_report(rep, {
        "lto": "used",
        "pgo": "used",
        "autofdo": "used",
        "clang_available": True,
        "clang_invocations": 2,
    }, "fake clang all flags")
    res = run([str(out)])
    expect(res.returncode == 0 and res.stdout == "fake clang output\n",
           f"fake clang output failed: rc={res.returncode} out={res.stdout!r}")

    invocations = read_invocations(log_path)
    expect(len(invocations) == 2,
           f"expected runtime assembly + 1 link invocation, got {invocations}")
    asm_calls = runtime_asm_invocations(invocations)
    expect(len(asm_calls) == 1,
           f"expected one runtime assembly invocation, got {invocations}")
    expect(any(a.endswith("src/runtime/librt_x64.S") for a in asm_calls[0]),
           f"runtime assembly did not use librt_x64.S: {asm_calls[0]}")
    ir_calls = ir_invocations(invocations)
    expect(len(ir_calls) == 1,
           f"expected one IR clang invocation, got {invocations}")
    args = ir_calls[0]
    for needle in ("-x", "ir", "-O3", "-Wno-override-module",
                   "-frandom-seed=test-seed", "-fno-ident", "-flto",
                   f"-fprofile-instr-use={profile}",
                   f"-fprofile-sample-use={sample}", "-o", "-x", "none"):
        expect(needle in args, f"clang args missing {needle!r}: {args}")
    expect(any(a.endswith("librt.o") for a in args),
           f"link invocation did not include the runtime object: {args}")
    log_lines = log_path.read_text().splitlines()
    for line in ("LC_ALL=C", "LANG=C", "TZ=UTC", "SOURCE_DATE_EPOCH=0"):
        expect(line in log_lines,
               f"clang environment missing {line!r}: {log_lines!r}")

    # PGO generate flag and default deterministic seed.
    log_path.unlink()
    gen_profile = tmp / "gen.profdata"
    gen_out = tmp / "fake_gen"
    _, rep = harness(
        harness_exe,
        ["build", str(src), str(gen_out), "--opt=2", "--pgo=generate",
         f"--pgo-profile={gen_profile}", f"--clang={fake_clang}", "--json"],
        env=env,
    )
    check_report(rep, {
        "pgo": "used",
        "pgo_instrumented": True,
        "pgo_trained": False,
        "pgo_profile_written": False,
        "clang_invocations": 2,
    }, "fake clang PGO generate")
    ir_calls = ir_invocations(read_invocations(log_path))
    expect(len(ir_calls) == 1, "expected one IR link invocation in PGO mode")
    args = ir_calls[0]
    for needle in ("-fprofile-instr-generate",
                   "-frandom-seed=lang-llvm-pipeline"):
        expect(needle in args, f"clang args missing {needle!r}: {args}")
    expect(not any(a.startswith("-fprofile-instr-use=") for a in args),
           f"unexpected PGO use flag in generate mode: {args}")

    # LTO failure retries without -flto and marks fallback.
    log_path.unlink()
    lto_fb_out = tmp / "fake_lto_fb"
    env_lto = env.copy()
    env_lto["FAKE_CLANG_FAIL_ON"] = "-flto"
    _, rep = harness(
        harness_exe,
        ["build", str(src), str(lto_fb_out), "--opt=2", "--lto",
         f"--clang={fake_clang}", "--json"],
        env=env_lto,
    )
    check_report(rep, {"lto": "fallback", "clang_invocations": 3},
                 "fake clang LTO fallback")
    invocations = read_invocations(log_path)
    expect(len(invocations) == 3,
           f"expected runtime assembly + 2 LTO attempts, got {invocations}")
    link_calls = ir_invocations(invocations)
    expect(len(link_calls) == 2,
           f"expected 2 LTO link attempts, got {invocations}")
    expect("-flto" in link_calls[0], "first attempt did not request LTO")
    expect("-flto" not in link_calls[1], "fallback attempt kept -flto")
    res = run([str(lto_fb_out)])
    expect(res.returncode == 0 and res.stdout == "fake clang output\n",
           "LTO fallback output failed")

    # PGO-use failure retries without the profile and marks fallback.
    log_path.unlink()
    pgo_fb_out = tmp / "fake_pgo_fb"
    env_pgo = env.copy()
    env_pgo["FAKE_CLANG_FAIL_ON"] = "-fprofile-instr-use"
    _, rep = harness(
        harness_exe,
        ["build", str(src), str(pgo_fb_out), "--opt=2", "--pgo=use",
         f"--pgo-profile={profile}", f"--clang={fake_clang}", "--json"],
        env=env_pgo,
    )
    check_report(rep, {"pgo": "fallback", "clang_invocations": 3},
                 "fake clang PGO fallback")
    invocations = read_invocations(log_path)
    link_calls = ir_invocations(invocations)
    expect(len(link_calls) == 2,
           f"expected 2 PGO link attempts, got {invocations}")
    expect(any("-fprofile-instr-use" in a for a in link_calls[0]),
           "first attempt did not use PGO profile")
    expect(not any("-fprofile-instr-use" in a for a in link_calls[1]),
           "fallback attempt kept -fprofile-instr-use")
    run([str(pgo_fb_out)])

    # AutoFDO failure retries without the sample profile and marks fallback.
    log_path.unlink()
    afdo_fb_out = tmp / "fake_afdo_fb"
    env_afdo = env.copy()
    env_afdo["FAKE_CLANG_FAIL_ON"] = "-fprofile-sample-use"
    _, rep = harness(
        harness_exe,
        ["build", str(src), str(afdo_fb_out), "--opt=2",
         f"--autofdo={sample}", f"--clang={fake_clang}", "--json"],
        env=env_afdo,
    )
    check_report(rep, {"autofdo": "fallback", "clang_invocations": 3},
                 "fake clang AutoFDO fallback")
    link_calls = ir_invocations(read_invocations(log_path))
    expect(len(link_calls) == 2,
           f"expected 2 AutoFDO link attempts, got {link_calls}")
    run([str(afdo_fb_out)])

    # Missing clang is a clean build failure, with a report.
    missing_clang_out = tmp / "fake_missing_clang"
    _, rep = harness(
        harness_exe,
        ["build", str(src), str(missing_clang_out), "--opt=2",
         "--clang=/nonexistent/clang", "--json"],
        expect_rc=1,
    )
    check_report(rep, {"clang_available": False}, "missing clang")
    expect(not missing_clang_out.exists(),
           "output created despite missing clang")


def test_runtime_lookup(harness_exe: Path, tmp: Path,
                        clang: str | None) -> None:
    src = tmp / "runtime_lookup.lore"
    src.write_text(PROGRAM)
    fake_clang = write_script(tmp / "fake-clang-rt", FAKE_CLANG)

    # Environment override is honoured and passed to the runtime assembly step.
    log_path = tmp / "rt_env.log"
    env = os.environ.copy()
    env["FAKE_CLANG_LOG"] = str(log_path)
    env["LANG_LLVM_RUNTIME"] = str(RUNTIME_S)
    env_out = tmp / "rt_env_out"
    _, rep = harness(
        harness_exe,
        ["build", str(src), str(env_out), "--opt=2", f"--clang={fake_clang}",
         "--json"],
        env=env,
    )
    check_report(rep, {"clang_invocations": 2}, "runtime env override")
    asm_calls = runtime_asm_invocations(read_invocations(log_path))
    expect(len(asm_calls) == 1, "expected one runtime assembly invocation")
    expect(str(RUNTIME_S) in asm_calls[0],
           f"env runtime override not used: {asm_calls[0]}")
    log_path.unlink()

    # Explicit options->runtime_path wins over LANG_LLVM_RUNTIME.
    alt_runtime = tmp / "alt_runtime.S"
    shutil.copyfile(RUNTIME_S, alt_runtime)
    opt_out = tmp / "rt_opt_out"
    _, rep = harness(
        harness_exe,
        ["build", str(src), str(opt_out), "--opt=2", f"--clang={fake_clang}",
         f"--runtime={alt_runtime}", "--json"],
        env=env,
    )
    check_report(rep, {"clang_invocations": 2}, "runtime option override")
    asm_calls = runtime_asm_invocations(read_invocations(log_path))
    expect(len(asm_calls) == 1, "expected one runtime assembly invocation")
    expect(str(alt_runtime) in asm_calls[0],
           f"explicit runtime option not used: {asm_calls[0]}")
    expect(str(RUNTIME_S) not in asm_calls[0],
           "options->runtime_path did not override LANG_LLVM_RUNTIME")
    log_path.unlink()

    # Missing runtime source reports a clear error and never runs clang.
    env_missing = os.environ.copy()
    env_missing["FAKE_CLANG_LOG"] = str(log_path)
    env_missing["LANG_LLVM_RUNTIME"] = str(tmp / "missing_librt.S")
    missing_out = tmp / "rt_missing_out"
    res, rep = harness(
        harness_exe,
        ["build", str(src), str(missing_out), "--opt=2",
         f"--clang={fake_clang}", "--json"],
        expect_rc=1,
        env=env_missing,
    )
    expect("LANG_LLVM_RUNTIME" in res.stderr and "missing_librt.S" in res.stderr,
           f"missing runtime error unclear: {res.stderr!r}")
    expect(not missing_out.exists(), "output created despite missing runtime")
    check_report(rep, {"clang_available": True, "clang_invocations": 0},
                 "missing runtime report")
    expect(not log_path.exists(), "clang ran despite missing runtime source")

    # Missing explicit --runtime=PATH also fails clearly.
    opt_missing_out = tmp / "rt_opt_missing_out"
    res, _ = harness(
        harness_exe,
        ["build", str(src), str(opt_missing_out), "--opt=2",
         f"--clang={fake_clang}", "--runtime=/nonexistent/librt_x64.S",
         "--json"],
        expect_rc=1,
        env={k: v for k, v in env.items() if k != "LANG_LLVM_RUNTIME"},
    )
    expect("/nonexistent/librt_x64.S" in res.stderr,
           f"missing --runtime error unclear: {res.stderr!r}")
    expect(not opt_missing_out.exists(),
           "output created despite missing --runtime")

    if clang is not None:
        # Repository/runtime discovery must work from any working directory
        # (no LANG_LLVM_RUNTIME set).
        cwd_env = {k: v for k, v in os.environ.items()
                   if k != "LANG_LLVM_RUNTIME"}
        cwd_out = tmp / "rt_cwd_out"
        res = run([str(harness_exe), "build", str(src), str(cwd_out),
                   "--opt=2", "--json"], env=cwd_env, cwd=tmp)
        expect(res.returncode == 0,
               f"repo runtime discovery from another cwd failed: "
               f"{res.stderr}")
        run_program(cwd_out)
    else:
        print("skip: real clang runtime discovery test (clang not found)")


def test_cleanup_and_keep_temps(harness_exe: Path, tmp: Path) -> None:
    src = tmp / "keep.lore"
    src.write_text(PROGRAM)
    fake_clang = write_script(tmp / "fake-clang-keep", FAKE_CLANG)
    env = os.environ.copy()
    env["FAKE_CLANG_LOG"] = str(tmp / "keep.log")

    work_parent = tmp / "work"
    work_parent.mkdir()
    out = work_parent / "prog"
    _, rep = harness(
        harness_exe,
        ["build", str(src), str(out), "--opt=2", f"--clang={fake_clang}",
         "--json"],
        env=env,
    )
    check_report(rep, {"retained_work_dir": ""}, "cleanup report")
    expect(out.exists(), "output missing")
    expect(list(work_parent.glob(".lang-llvm-*")) == [],
           "temporary work directory left behind")

    kept_out = work_parent / "prog_kept"
    _, rep = harness(
        harness_exe,
        ["build", str(src), str(kept_out), "--opt=2", f"--clang={fake_clang}",
         "--keep-temps", "--json"],
        env=env,
    )
    retained = str(rep["retained_work_dir"])
    expect(retained != "", "keep-temps did not report retained_work_dir")
    kept_dir = Path(retained)
    if not kept_dir.is_absolute():
        kept_dir = REPO / kept_dir
    expect(kept_dir.is_dir(), f"retained work dir missing: {kept_dir}")
    expect((kept_dir / "input.ll").exists(),
           "retained work dir lacks emitted IR")
    expect((kept_dir / "librt.o").exists(),
           "retained work dir lacks assembled shared runtime object")
    shutil.rmtree(kept_dir, ignore_errors=True)


def test_errors(harness_exe: Path, tmp: Path) -> None:
    src = tmp / "err.lore"
    src.write_text("fn main() -> i32 { return ; }\n")
    out = tmp / "err_out"
    _, rep = harness(
        harness_exe,
        ["build", str(src), str(out), "--opt=2", "--json"],
        expect_rc=1,
    )
    check_report(rep, {"input": "source"}, "compile error report")
    expect(not out.exists(), "output created for invalid source")

    missing_src = tmp / "does_not_exist.lore"
    missing_out = tmp / "missing_out"
    _, _ = harness(
        harness_exe,
        ["build", str(missing_src), str(missing_out), "--opt=2", "--json"],
        expect_rc=2,
    )
    expect(not missing_out.exists(), "output created for missing input")

    fake_clang = write_script(tmp / "fake-clang-err", FAKE_CLANG)
    bad_opt_out = tmp / "bad_opt_out"
    _, _ = harness(
        harness_exe,
        ["build", str(tmp / "keep.lore"), str(bad_opt_out), "--opt=9",
         f"--clang={fake_clang}", "--json"],
        expect_rc=2,
    )
    expect(not bad_opt_out.exists(), "output created for invalid opt level")

    _, _ = harness(
        harness_exe,
        ["build", str(tmp / "keep.lore"), str(tmp / "no_profile_out"),
         "--pgo=use", f"--clang={fake_clang}", "--json"],
        expect_rc=2,
    )
    _, _ = harness(
        harness_exe,
        ["build", str(tmp / "keep.lore"), str(tmp / "no_gen_profile_out"),
         "--pgo=generate", f"--clang={fake_clang}", "--json"],
        expect_rc=2,
    )
    _, _ = harness(
        harness_exe,
        ["build", str(tmp / "keep.lore"), str(tmp / "bad_train_out"),
         "--pgo=use", "--pgo-profile=/tmp/ignored.profdata", "--pgo-train",
         f"--clang={fake_clang}", "--json"],
        expect_rc=2,
    )


def main() -> int:
    checks = 0
    clang = shutil.which("clang")
    llvm_profdata = shutil.which("llvm-profdata")
    print(f"clang: {clang or 'not found'}")
    print(f"llvm-profdata: {llvm_profdata or 'not found'}")
    print(f"llvm-bolt: {shutil.which('llvm-bolt') or 'not found'}")

    with tempfile.TemporaryDirectory(prefix="lang-llvm-pipeline-test-") as td:
        tmp = Path(td)
        harness_exe = build_harness(tmp)
        checks += 1

        test_real_build(harness_exe, tmp, clang)
        checks += 1
        test_lto(harness_exe, tmp, clang)
        checks += 1
        test_pgo(harness_exe, tmp, clang, llvm_profdata)
        checks += 1
        test_autofdo(harness_exe, tmp, clang)
        checks += 1
        test_bolt(harness_exe, tmp, clang)
        checks += 1
        test_fake_clang(harness_exe, tmp)
        checks += 1
        test_runtime_lookup(harness_exe, tmp, clang)
        checks += 1
        test_cleanup_and_keep_temps(harness_exe, tmp)
        checks += 1
        test_errors(harness_exe, tmp)
        checks += 1

    print(f"test_llvm_pipeline: {checks} test groups passed")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except AssertionError as exc:
        print(f"FAIL: {exc}", file=sys.stderr)
        raise SystemExit(1)
