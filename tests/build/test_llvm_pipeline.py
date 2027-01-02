#!/usr/bin/env python3
"""End-to-end tests for the LLVM release pipeline (src/build/llvm_pipeline).

The suite builds a small C harness with the repository's strict
warnings-as-errors flags, then exercises:

  * source, module and IR path inputs;
  * textual LLVM IR output (`--output=ir` / `--emit=ir`), including
    deterministic bytes and DWARF debug line metadata in objects;
  * deterministic native builds (byte-identical across time/temp paths),
    linking emitted IR with the shared runtime `src/runtime/librt_x64.S`;
  * target selection (`--target=x86_64|aarch64`): target validation, runtime
    selection (`librt_x64.S` vs `librt_arm64.S`), AArch64 freestanding clang
    flags/lld startup, readelf machine/type, deterministic bytes, and
    qemu-aarch64 execution when an AArch64 linker/emulator is available;
  * runtime source lookup (explicit option, `LANG_LLVM_RUNTIME`, repo/executable
    discovery) and clear errors when the runtime source is missing;
  * LTO;
  * PGO generate (instrument, single/multi-run training, llvm-profdata
    merge, failure cleanup, deterministic merged profiles) and PGO use;
  * AutoFDO sample profiles (-fprofile-sample-use);
  * BOLT discovery (explicit/env/PATH/versioned), skip/fallback, fake-tool
    invocation and a real llvm-bolt invocation only when present;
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
import re
import shlex
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
RUNTIME_S = REPO / "src/runtime/librt_x64.S"
RUNTIME_ARM64_S = REPO / "src/runtime/librt_arm64.S"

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


FAKE_TRAIN_CLANG = r"""#!/bin/sh
out=""
prev=""
for a in "$@"; do
  if [ "$prev" = "-o" ]; then out="$a"; fi
  prev="$a"
done
if [ -z "$out" ]; then exit 2; fi
cat > "$out" <<'ENDOFTRAIN'
#!/bin/sh
count_file="${FAKE_TRAIN_COUNTER:?}"
n=0
if [ -f "$count_file" ]; then n=$(cat "$count_file"); fi
n=$((n + 1))
printf '%s\n' "$n" > "$count_file"
if [ "${FAKE_TRAIN_NO_RAW:-0}" != "1" ]; then
  printf 'run-%s\n' "$n" > "${LLVM_PROFILE_FILE:?}"
fi
if [ "$n" -eq "${FAKE_TRAIN_FAIL_ON:-0}" ]; then
  echo "fake training failure" >&2
  exit 7
fi
exit 0
ENDOFTRAIN
chmod +x "$out"
exit 0
"""

FAKE_PROFDATA = r"""#!/bin/sh
log="${FAKE_PROFDATA_LOG-}"
if [ -n "$log" ]; then
  {
    printf 'ARGS:'
    for a in "$@"; do printf ' %s' "$a"; done
    printf '\n'
  } >> "$log"
fi
out=""
prev=""
for a in "$@"; do
  if [ "$prev" = "-o" ]; then out="$a"; fi
  prev="$a"
done
if [ -z "$out" ]; then exit 2; fi
: > "$out"
for a in "$@"; do
  case "$a" in
    merge|-sparse|-o|"$out") ;;
    *) if [ -f "$a" ]; then cat "$a" >> "$out"; fi;;
  esac
done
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
        str(REPO / "src/build/build_cache.c"),
        str(REPO / "src/codegen/emit_llvm.c"),
    ]
    sources += sorted(glob.glob(str(REPO / "src/frontend/*.c")))
    sources += sorted(glob.glob(str(REPO / "src/query/*.c")))
    sources += sorted(glob.glob(str(REPO / "src/store/*.c")))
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


def find_aarch64_lld() -> str | None:
    env = os.environ.get("LANG_LLVM_LLD")
    if env:
        return env if os.access(env, os.X_OK) else None
    for name in ("ld.lld", "lld"):
        found = shutil.which(name)
        if found is not None:
            return found
    for pattern in ("/usr/lib/llvm-*/bin/ld.lld",
                    "/usr/local/opt/llvm/bin/ld.lld",
                    "/opt/homebrew/opt/llvm/bin/ld.lld",
                    "/usr/lib/llvm/bin/ld.lld"):
        for candidate in sorted(glob.glob(pattern)):
            if os.access(candidate, os.X_OK):
                return candidate
    return None


def find_aarch64_qemu() -> list[str] | None:
    env = os.environ.get("QEMU_AARCH64")
    if env:
        return shlex.split(env)
    for name in ("qemu-aarch64-static", "qemu-aarch64"):
        found = shutil.which(name)
        if found is not None:
            return [found]
    return None


def find_llvm_bolt() -> str | None:
    found = shutil.which("llvm-bolt")
    if found is not None:
        return found
    candidates: list[Path] = []
    for entry in os.environ.get("PATH", "").split(":"):
        directory = Path(entry or ".")
        if not directory.is_dir():
            continue
        try:
            for child in directory.iterdir():
                name = child.name
                if not name.startswith("llvm-bolt-"):
                    continue
                suffix = name[len("llvm-bolt-"):]
                if suffix.isdigit() and os.access(child, os.X_OK):
                    candidates.append(child)
        except OSError:
            continue
    patterns = [
        "/usr/lib/llvm-*/bin/llvm-bolt",
        "/usr/lib64/llvm*/bin/llvm-bolt",
        "/usr/local/opt/llvm/bin/llvm-bolt",
        "/opt/homebrew/opt/llvm/bin/llvm-bolt",
        "/usr/local/llvm/bin/llvm-bolt",
        "/opt/llvm/bin/llvm-bolt",
    ]
    for pattern in patterns:
        for match in glob.glob(pattern):
            candidate = Path(match)
            if os.access(candidate, os.X_OK):
                candidates.append(candidate)
    if not candidates:
        return None

    def version_key(path: Path) -> tuple[int, str]:
        if path.name.startswith("llvm-bolt-"):
            suffix = path.name[len("llvm-bolt-"):]
            if suffix.isdigit():
                return int(suffix), str(path)
        return 0, str(path)

    return str(max(candidates, key=version_key))


def test_pgo_fake_runs(harness_exe: Path, tmp: Path) -> None:
    root = tmp / "fake-pgo"
    root.mkdir()
    src = root / "fake_pgo.lore"
    src.write_text(PROGRAM)
    fake_clang = write_script(root / "fake-train-clang", FAKE_TRAIN_CLANG)
    fake_profdata = write_script(root / "fake-profdata", FAKE_PROFDATA)
    prof_log = root / "profdata.log"

    def run_pgo(name: str, profile: Path, extra: list[str], env_extra: dict[str, str],
                expect_rc: int = 0):
        counter = root / f"{name}.counter"
        env = os.environ.copy()
        env["FAKE_TRAIN_COUNTER"] = str(counter)
        env["FAKE_PROFDATA_LOG"] = str(prof_log)
        env.update(env_extra)
        out = root / f"{name}.out"
        res, rep = harness(
            harness_exe,
            ["build", str(src), str(out), "--opt=2", "--pgo=generate",
             f"--pgo-profile={profile}", "--pgo-train",
             f"--clang={fake_clang}", *extra, "--json"],
            expect_rc=expect_rc,
            env=env,
        )
        return res, rep, out, counter

    # N=1 default: raw path is exactly <profile>.raw, removed after merge.
    prof1 = root / "one.profdata"
    _, rep, _, counter1 = run_pgo(
        "one", prof1, [f"--profdata={fake_profdata}"], {})
    check_report(rep, {
        "pgo": "used",
        "pgo_instrumented": True,
        "pgo_trained": True,
        "pgo_profile_written": True,
        "pgo_runs": 1,
        "pgo_trained_raws": 1,
    }, "fake PGO N=1")
    expect(counter1.read_text().strip() == "1",
           "N=1 training did not run exactly once")
    expect(prof1.read_text() == "run-1\n",
           f"unexpected N=1 merged profile {prof1.read_text()!r}")
    expect(not (root / "one.profdata.raw").exists(),
           "N=1 auto raw profile was not removed")
    invocations = read_invocations(prof_log)
    expect(invocations[-1] ==
           ["merge", "-sparse", f"{prof1}.raw", "-o", str(prof1)],
           f"unexpected N=1 merge argv: {invocations[-1]}")

    # N=3: distinct auto raw paths merged in deterministic run order.
    prof_log.unlink()
    prof3 = root / "three.profdata"
    _, rep, _, counter3 = run_pgo(
        "three", prof3, [f"--profdata={fake_profdata}", "--pgo-runs=3"], {})
    check_report(rep, {
        "pgo": "used",
        "pgo_instrumented": True,
        "pgo_trained": True,
        "pgo_profile_written": True,
        "pgo_runs": 3,
        "pgo_trained_raws": 3,
    }, "fake PGO N=3")
    expect(counter3.read_text().strip() == "3",
           "N=3 training did not run three times")
    expect(prof3.read_text() == "run-1\nrun-2\nrun-3\n",
           f"unexpected N=3 merged profile {prof3.read_text()!r}")
    expect(list(root.glob("three.profdata.raw*")) == [],
           "N=3 auto raw profiles were not removed")
    invocations = read_invocations(prof_log)
    expected_argv = ["merge", "-sparse",
                     f"{prof3}.raw.0", f"{prof3}.raw.1", f"{prof3}.raw.2",
                     "-o", str(prof3)]
    expect(invocations[-1] == expected_argv,
           f"unexpected N=3 merge argv: {invocations[-1]}")
    again = root / "three_again"
    out_again = root / "three_again.out"
    counter_again = root / "three_again.counter"
    env_again = os.environ.copy()
    env_again["FAKE_TRAIN_COUNTER"] = str(counter_again)
    env_again["FAKE_PROFDATA_LOG"] = str(prof_log)
    harness(
        harness_exe,
        ["build", str(src), str(out_again), "--opt=2", "--pgo=generate",
         f"--pgo-profile={again}", "--pgo-train", "--pgo-runs=3",
         f"--clang={fake_clang}", f"--profdata={fake_profdata}", "--json"],
        env=env_again,
    )
    expect(again.read_bytes() == prof3.read_bytes(),
           "N=3 merged profiles are not deterministic with fake tools")

    # N=3 with explicit raw base: <base>.<i> profiles are kept after merge.
    prof_exp = root / "explicit.profdata"
    raw_base = root / "explicit.raw"
    _, rep, _, _ = run_pgo(
        "explicit", prof_exp,
        [f"--profdata={fake_profdata}", "--pgo-runs=3",
         f"--pgo-raw={raw_base}"], {})
    check_report(rep, {"pgo": "used", "pgo_runs": 3,
                       "pgo_trained_raws": 3}, "fake PGO explicit raw base")
    for i in range(3):
        raw_i = Path(f"{raw_base}.{i}")
        expect(raw_i.exists() and raw_i.stat().st_size > 0,
               f"explicit per-run raw profile missing: {raw_i}")
    expect(prof_exp.read_text() == "run-1\nrun-2\nrun-3\n",
           f"unexpected explicit-base merged profile {prof_exp.read_text()!r}")

    # Failure on run 2/3: return 1, report counts, remove auto partial raws.
    prof_fail = root / "fail.profdata"
    res, rep, out_fail, counter_fail = run_pgo(
        "fail", prof_fail, [f"--profdata={fake_profdata}", "--pgo-runs=3"],
        {"FAKE_TRAIN_FAIL_ON": "2"}, expect_rc=1)
    expect("PGO training run 2/3 failed" in res.stderr,
           f"training failure diagnostic missing: {res.stderr!r}")
    check_report(rep, {
        "pgo": "failed",
        "pgo_instrumented": True,
        "pgo_trained": False,
        "pgo_profile_written": False,
        "pgo_runs": 1,
        "pgo_trained_raws": 1,
    }, "PGO training failure")
    expect(counter_fail.read_text().strip() == "2",
           "training failure did not stop after run 2")
    expect(not out_fail.exists(), "output installed despite training failure")
    expect(not prof_fail.exists(), "profile written despite training failure")
    expect(list(root.glob("fail.profdata.raw*")) == [],
           "partial auto raw profiles were not cleaned after failure")

    # A training run that exits 0 but produces no raw profile fails cleanly.
    prof_noraw = root / "noraw.profdata"
    res, rep, out_noraw, _ = run_pgo(
        "noraw", prof_noraw, [f"--profdata={fake_profdata}", "--pgo-runs=2"],
        {"FAKE_TRAIN_NO_RAW": "1"}, expect_rc=1)
    expect("produced no raw profile" in res.stderr,
           f"missing raw profile diagnostic missing: {res.stderr!r}")
    check_report(rep, {
        "pgo": "failed",
        "pgo_trained": False,
        "pgo_runs": 1,
        "pgo_trained_raws": 0,
    }, "PGO training no raw profile")
    expect(not out_noraw.exists() and not prof_noraw.exists(),
           "output/profile written despite missing raw profile")
    expect(list(root.glob("noraw.profdata.raw*")) == [],
           "auto raw path left behind after missing-raw failure")

    # Missing llvm-profdata with N=3: fallback keeps all per-run raw profiles.
    prof_fb = root / "fb.profdata"
    _, rep, _, _ = run_pgo(
        "fb", prof_fb,
        ["--profdata=/nonexistent/llvm-profdata", "--pgo-runs=3"], {})
    check_report(rep, {
        "pgo": "fallback",
        "pgo_instrumented": True,
        "pgo_trained": True,
        "pgo_profile_written": False,
        "pgo_runs": 3,
        "pgo_trained_raws": 3,
        "llvm_profdata_available": False,
    }, "PGO N=3 missing llvm-profdata fallback")
    for i in range(3):
        raw_i = root / f"fb.profdata.raw.{i}"
        expect(raw_i.exists() and raw_i.stat().st_size > 0,
               f"fallback raw profile missing: {raw_i}")
    expect(not prof_fb.exists(), "merged profile written without llvm-profdata")

    # AArch64 PGO training wraps the instrumented binary in QEMU.
    qemu_log = root / "qemu.log"
    fake_qemu = write_script(
        root / "fake-qemu",
        "#!/bin/sh\n"
        "printf 'QEMU:' >> \"${FAKE_QEMU_LOG:?}\"\n"
        "for a in \"$@\"; do printf ' %s' \"$a\" >> \"$FAKE_QEMU_LOG\"; done\n"
        "printf '\\n' >> \"$FAKE_QEMU_LOG\"\n"
        "exec \"$@\"\n")
    prof_arm = root / "arm.profdata"
    env_arm = {"QEMU": str(fake_qemu), "FAKE_QEMU_LOG": str(qemu_log)}
    _, rep, out_arm, counter_arm = run_pgo(
        "arm", prof_arm,
        [f"--profdata={fake_profdata}", "--target=aarch64"], env_arm)
    check_report(rep, {
        "pgo": "used",
        "pgo_instrumented": True,
        "pgo_trained": True,
        "pgo_profile_written": True,
        "pgo_runs": 1,
        "pgo_trained_raws": 1,
    }, "fake AArch64 QEMU PGO training")
    expect(counter_arm.read_text().strip() == "1",
           "AArch64 training did not run through QEMU wrapper")
    expect(prof_arm.read_text() == "run-1\n",
           f"unexpected AArch64 merged profile {prof_arm.read_text()!r}")
    qlines = qemu_log.read_text().splitlines()
    expect(len(qlines) == 1 and qlines[0].startswith("QEMU: ") and
           qlines[0].endswith("/linked.bin"),
           f"unexpected QEMU invocation log: {qlines!r}")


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

    # View runtime traps (ownership is bypassed by the build API harness):
    # mutation through a read-only view and dangling stack/Box views trap.
    for name, text, code in (
        ("view_ro",
         "fn main() -> i32 {\n"
         "  i32 x = 1;\n"
         "  view i32 v = &x;\n"
         "  *v = 2;\n"
         "  return 0;\n"
         "}\n", "R0008"),
        ("view_dangle",
         "fn bad() -> view i32 {\n"
         "  i32 x = 1;\n"
         "  return &x;\n"
         "}\n"
         "fn main() -> i32 {\n"
         "  view i32 v = bad();\n"
         "  print_i32(*v);\n"
         "  return 0;\n"
         "}\n", "R0007"),
        ("view_box",
         "fn main() -> i32 {\n"
         "  Box[i32] b = box(7);\n"
         "  view i32 v = &*b;\n"
         "  box_free(b);\n"
         "  print_i32(*v);\n"
         "  return 0;\n"
         "}\n", "R0007"),
    ):
        vsrc = tmp / f"{name}.lore"
        vsrc.write_text(text)
        vout = tmp / name
        harness(harness_exe,
                ["build", str(vsrc), str(vout), "--opt=2", "--json"])
        vres = subprocess.run([str(vout)], text=True, stdout=subprocess.PIPE,
                              stderr=subprocess.PIPE, timeout=20)
        expect(vres.returncode == 101 and code in vres.stderr,
               f"{name}: expected rc 101 + {code}, got rc={vres.returncode} "
               f"stderr={vres.stderr!r}")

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
        "pgo_runs": 1,
        "pgo_trained_raws": 1,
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

    # Multi-run training (N=3) merges all three raw profiles into one file.
    prof_m1 = tmp / "pgo_multi1.profdata"
    inst_m1 = tmp / "pgo_multi_inst1"
    _, rep = harness(
        harness_exe,
        ["build", str(src), str(inst_m1), "--opt=2", "--pgo=generate",
         f"--pgo-profile={prof_m1}", "--pgo-train", "--pgo-runs=3", "--json"],
    )
    check_report(rep, {
        "pgo": "used",
        "pgo_instrumented": True,
        "pgo_trained": True,
        "pgo_profile_written": True,
        "pgo_runs": 3,
        "pgo_trained_raws": 3,
    }, "PGO generate N=3")
    expect(prof_m1.exists() and prof_m1.stat().st_size > 0,
           "merged N=3 PGO profile missing")
    expect(list(tmp.glob("pgo_multi1.profdata.raw*")) == [],
           "N=3 intermediate raw profiles were not removed")
    prof_m2 = tmp / "pgo_multi2.profdata"
    inst_m2 = tmp / "pgo_multi_inst2"
    harness(
        harness_exe,
        ["build", str(src), str(inst_m2), "--opt=2", "--pgo=generate",
         f"--pgo-profile={prof_m2}", "--pgo-train", "--pgo-runs=3", "--json"],
    )
    if prof_m1.read_bytes() != prof_m2.read_bytes():
        fail("N=3 generated PGO profiles are not deterministic")
    multi_use = tmp / "pgo_multi_use"
    _, rep = harness(
        harness_exe,
        ["build", str(src), str(multi_use), "--opt=2", "--pgo=use",
         f"--pgo-profile={prof_m1}", "--json"],
    )
    check_report(rep, {"pgo": "used", "pgo_profile_written": False},
                 "PGO use with N=3 profile")
    run_program(multi_use)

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


def test_bolt(harness_exe: Path, tmp: Path, clang: str | None,
              llvm_bolt: str | None) -> None:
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
    check_report(rep, {
        "bolt": "skipped",
        "llvm_bolt_available": False,
        "bolt_tool": "",
        "bolt_profile_used": False,
        "bolt_detail": "not_found",
    }, "BOLT missing tool")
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
    check_report(rep, {
        "bolt": "used",
        "llvm_bolt_available": True,
        "bolt_tool": str(fake_bolt),
        "bolt_profile_used": True,
        "bolt_detail": "used",
    }, "fake BOLT success")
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
    check_report(rep, {
        "bolt": "fallback",
        "bolt_tool": str(fake_bolt),
        "bolt_profile_used": False,
        "bolt_detail": "failed",
    }, "fake BOLT fallback")
    run_program(fail_out)

    # BOLT discovery via LLVM_BOLT environment variable.
    env_bolt = os.environ.copy()
    env_bolt.pop("LLVM_BOLT_PATH", None)
    env_bolt["LLVM_BOLT"] = str(fake_bolt)
    env_bolt["FAKE_BOLT_LOG"] = str(tmp / "bolt_env.log")
    env_out = tmp / "bolt_env_used"
    _, rep = harness(
        harness_exe,
        ["build", str(src), str(env_out), "--opt=2", "--bolt", "--json"],
        env=env_bolt,
    )
    check_report(rep, {
        "bolt": "used",
        "llvm_bolt_available": True,
        "bolt_tool": str(fake_bolt),
        "bolt_detail": "used",
    }, "BOLT env discovery")
    run_program(env_out)

    # BOLT discovery via a versioned llvm-bolt-<N> on PATH (fake tools only,
    # so no host llvm-bolt can shadow it).
    versioned_dir = tmp / "bolt-versioned-bin"
    versioned_dir.mkdir()
    write_script(versioned_dir / "llvm-bolt-9", FAKE_BOLT)
    versioned_bolt = write_script(versioned_dir / "llvm-bolt-99", FAKE_BOLT)
    tool_dir = tmp / "bolt-min-tools"
    tool_dir.mkdir()
    for tool_name in ("cat", "chmod", "cp", "sh"):
        tool_path = shutil.which(tool_name)
        if tool_path is not None:
            os.symlink(tool_path, tool_dir / tool_name)
    fake_clang = write_script(tmp / "fake-clang-bolt-disc", FAKE_CLANG)
    env_ver = os.environ.copy()
    env_ver.pop("LLVM_BOLT", None)
    env_ver.pop("LLVM_BOLT_PATH", None)
    env_ver["PATH"] = f"{versioned_dir}:{tool_dir}"
    env_ver["FAKE_BOLT_LOG"] = str(tmp / "bolt_versioned.log")
    ver_out = tmp / "bolt_versioned"
    _, rep = harness(
        harness_exe,
        ["build", str(src), str(ver_out), "--opt=2", "--bolt",
         f"--clang={fake_clang}", "--json"],
        env=env_ver,
    )
    check_report(rep, {
        "bolt": "used",
        "llvm_bolt_available": True,
        "bolt_tool": str(versioned_bolt),
        "bolt_detail": "used",
    }, "BOLT versioned PATH discovery")
    fake_res = run([str(ver_out)])
    expect(fake_res.returncode == 0 and
           fake_res.stdout == "fake clang output\n",
           f"fake versioned BOLT output failed: rc={fake_res.returncode} "
           f"out={fake_res.stdout!r}")

    # Unreadable BOLT profile still runs llvm-bolt without -data.
    noprof_log = tmp / "bolt_noprof.log"
    env_np = os.environ.copy()
    env_np["FAKE_BOLT_LOG"] = str(noprof_log)
    np_out = tmp / "bolt_unreadable_profile"
    _, rep = harness(
        harness_exe,
        ["build", str(src), str(np_out), "--opt=2", "--bolt",
         f"--bolt-tool={fake_bolt}",
         f"--bolt-profile={tmp / 'missing-bolt.data'}", "--json"],
        env=env_np,
    )
    check_report(rep, {
        "bolt": "used",
        "bolt_profile_used": False,
        "bolt_detail": "used_without_profile",
    }, "BOLT unreadable profile")
    args_line = next(line for line in noprof_log.read_text().splitlines()
                     if line.startswith("ARGS:"))
    expect("-data=" not in args_line,
           f"unreadable BOLT profile was still passed: {args_line}")
    run_program(np_out)

    # Real llvm-bolt: only when present on the host. The pipeline must invoke
    # it and either use its output or fall back to a runnable pre-BOLT binary.
    if llvm_bolt is None:
        print("skip: real llvm-bolt invocation test (llvm-bolt not found)")
    else:
        real_out = tmp / "bolt_real"
        _, rep = harness(
            harness_exe,
            ["build", str(src), str(real_out), "--opt=2", "--bolt", "--json"],
        )
        expect(rep["llvm_bolt_available"] is True,
               "real llvm-bolt was not discovered")
        expect(str(rep["bolt_tool"]) != "",
               "real llvm-bolt tool path was not reported")
        if rep["bolt"] == "used":
            check_report(rep, {"bolt": "used", "bolt_detail": "used"},
                         "real BOLT success")
        else:
            check_report(rep, {
                "bolt": "fallback",
                "bolt_detail": "failed",
            }, "real BOLT fallback")
            print("note: real llvm-bolt failed on this binary; "
                  "pipeline fell back to the pre-BOLT executable")
        run_program(real_out)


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
        "target": "x86_64",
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
    expect(not any(a.startswith("--target=") for a in args),
           f"x86-64 link invocation must not pass --target: {args}")
    expect(not any(a.startswith("--target=") for a in asm_calls[0]),
           f"x86-64 runtime assembly must not pass --target: {asm_calls[0]}")
    expect("-nostdlib" not in args and "-nostdlib" not in asm_calls[0],
           f"x86-64 invocation must not pass freestanding flags: {args}")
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


def test_target_fake(harness_exe: Path, tmp: Path) -> None:
    src = tmp / "target_fake.lore"
    src.write_text(PROGRAM)
    fake_clang = write_script(tmp / "fake-clang-target", FAKE_CLANG)
    fake_lld = write_script(tmp / "fake-ld.lld", "#!/bin/sh\nexit 0\n")

    # Invalid target values are rejected before any tool runs.
    bad_log = tmp / "target_bad.log"
    bad_env = os.environ.copy()
    bad_env["FAKE_CLANG_LOG"] = str(bad_log)
    bad_out = tmp / "target_bad_out"
    res, _ = harness(
        harness_exe,
        ["build", str(src), str(bad_out), "--opt=2", "--target=riscv",
         f"--clang={fake_clang}"],
        expect_rc=2,
        env=bad_env,
    )
    expect("invalid --target=riscv" in res.stderr,
           f"invalid target diagnostic unclear: {res.stderr!r}")
    expect(not bad_out.exists(), "output created for invalid target")
    expect(not bad_log.exists(), "fake clang ran for invalid target")

    # AArch64 selection: librt_arm64.S, deterministic target/freestanding
    # flags, generated startup stub, and discovered/explicit lld.
    log_path = tmp / "target_arm64.log"
    env = os.environ.copy()
    env.pop("LANG_LLVM_RUNTIME", None)
    env["FAKE_CLANG_LOG"] = str(log_path)
    env["LANG_LLVM_LLD"] = str(fake_lld)
    sysroot = tmp / "target_sysroot"
    sysroot.mkdir()
    out = tmp / "target_arm64_out"
    _, rep = harness(
        harness_exe,
        ["build", str(src), str(out), "--opt=2", "--target=aarch64",
         f"--clang={fake_clang}", f"--sysroot={sysroot}", "--json"],
        env=env,
    )
    check_report(rep, {
        "target": "aarch64",
        "clang_available": True,
        "clang_invocations": 3,  # runtime asm + startup asm + IR link
    }, "fake arm64 target build")
    invocations = read_invocations(log_path)
    expect(len(invocations) == 3,
           f"expected 3 arm64 clang invocations, got {invocations}")
    sysflag = f"--sysroot={sysroot}"
    for invocation in invocations:
        expect(sysflag in invocation,
               f"sysroot flag missing from clang invocation: {invocation}")
    asm_calls = runtime_asm_invocations(invocations)
    expect(len(asm_calls) == 2,
           f"expected runtime + startup assembly, got {asm_calls}")
    runtime_call = next((a for a in asm_calls
                         if any(x.endswith("librt_arm64.S") for x in a)), None)
    startup_call = next((a for a in asm_calls
                         if any(x.endswith("start.S") for x in a)), None)
    expect(runtime_call is not None,
           f"arm64 runtime did not select librt_arm64.S: {asm_calls}")
    expect(startup_call is not None,
           f"arm64 build did not assemble startup stub: {asm_calls}")
    expect(not any("librt_x64.S" in x for x in runtime_call),
           f"arm64 runtime selected x86-64 runtime: {runtime_call}")
    for flag in ("--target=aarch64-linux-gnu", "-nostdlib", "-ffreestanding",
                 "-c", "-x", "assembler-with-cpp", "-fno-ident"):
        expect(flag in runtime_call,
               f"arm64 runtime assembly missing {flag!r}: {runtime_call}")
        expect(flag in startup_call,
               f"arm64 startup assembly missing {flag!r}: {startup_call}")

    link_calls = ir_invocations(invocations)
    expect(len(link_calls) == 1,
           f"expected one arm64 IR link invocation, got {link_calls}")
    args = link_calls[0]
    for flag in ("--target=aarch64-linux-gnu", "-nostdlib", "-ffreestanding",
                 "-static", f"--ld-path={fake_lld}", "-Wl,--build-id=none",
                 "-Wl,-e,_start", "-x", "ir", "-fno-ident"):
        expect(flag in args, f"arm64 link missing {flag!r}: {args}")
    expect(any(a.endswith("librt.o") for a in args),
           f"arm64 link missing runtime object: {args}")
    expect(any(a.endswith("start.o") for a in args),
           f"arm64 link missing startup object: {args}")
    expect(not any("librt_x64.S" in a for a in args),
           f"arm64 link referenced x86-64 runtime: {args}")

    # Explicit --runtime overrides the target default for AArch64 too.
    log_path.unlink()
    alt_runtime = tmp / "alt_arm64.S"
    shutil.copyfile(RUNTIME_ARM64_S, alt_runtime)
    alt_out = tmp / "target_arm64_alt_out"
    _, rep = harness(
        harness_exe,
        ["build", str(src), str(alt_out), "--opt=2", "--target=aarch64",
         f"--clang={fake_clang}", f"--runtime={alt_runtime}",
         f"--lld={fake_lld}", "--json"],
        env=env,
    )
    check_report(rep, {"target": "aarch64", "clang_invocations": 3},
                 "arm64 explicit runtime")
    asm_calls = runtime_asm_invocations(read_invocations(log_path))
    expect(any(str(alt_runtime) in a for a in asm_calls),
           f"arm64 explicit runtime override ignored: {asm_calls}")

    # Missing runtime environment override fails before clang for AArch64.
    log_path.unlink()
    missing_env = env.copy()
    missing_env["LANG_LLVM_RUNTIME"] = str(tmp / "missing_arm64.S")
    missing_out = tmp / "target_arm64_missing"
    res, rep = harness(
        harness_exe,
        ["build", str(src), str(missing_out), "--opt=2", "--target=aarch64",
         f"--clang={fake_clang}", "--json"],
        expect_rc=1,
        env=missing_env,
    )
    expect("LANG_LLVM_RUNTIME" in res.stderr and "missing_arm64.S" in res.stderr,
           f"arm64 missing runtime error unclear: {res.stderr!r}")
    check_report(rep, {"target": "aarch64", "clang_invocations": 0},
                 "arm64 missing runtime report")
    expect(not missing_out.exists(), "arm64 output created with missing runtime")
    expect(not log_path.exists(), "clang ran despite missing arm64 runtime")

    # Explicit --lld naming a non-executable path fails clearly.
    bad_lld_out = tmp / "target_bad_lld"
    res, _ = harness(
        harness_exe,
        ["build", str(src), str(bad_lld_out), "--opt=2", "--target=aarch64",
         f"--clang={fake_clang}", "--lld=/nonexistent/ld.lld", "--json"],
        expect_rc=1,
        env={k: v for k, v in env.items() if k != "LANG_LLVM_LLD"},
    )
    expect("/nonexistent/ld.lld" in res.stderr,
           f"invalid --lld error unclear: {res.stderr!r}")
    expect(not bad_lld_out.exists(), "output created with invalid --lld")


def test_target_real(harness_exe: Path, tmp: Path, clang: str | None) -> None:
    if clang is None:
        print("skip: real AArch64 LLVM target tests (clang not found)")
        return
    lld = find_aarch64_lld()
    if lld is None:
        print("skip: real AArch64 LLVM target tests (no AArch64 linker/lld; "
              "install lld or set LANG_LLVM_LLD)")
        return
    src = tmp / "target_arm64.lore"
    src.write_text(PROGRAM)
    env = os.environ.copy()
    env.pop("LANG_LLVM_RUNTIME", None)
    env["LANG_LLVM_LLD"] = lld

    out1 = tmp / "target_arm64_real1"
    _, rep = harness(
        harness_exe,
        ["build", str(src), str(out1), "--opt=2", "--target=aarch64", "--json"],
        env=env,
    )
    check_report(rep, {
        "target": "aarch64",
        "input": "source",
        "clang_available": True,
        "clang_invocations": 3,
        "retained_work_dir": "",
    }, "real arm64 build")

    readelf = shutil.which("readelf") or shutil.which("llvm-readelf")
    expect(readelf is not None, "readelf not found; cannot verify AArch64 ELF")
    h = run([readelf, "-h", str(out1)])
    expect(h.returncode == 0, f"readelf -h failed: {h.stderr}")
    expect(re.search(r"Machine:\s+AArch64", h.stdout) is not None,
           f"readelf -h missing AArch64 machine: {h.stdout}")
    expect(re.search(r"Type:\s+EXEC", h.stdout) is not None,
           f"readelf -h expected EXEC type: {h.stdout}")
    l = run([readelf, "-l", str(out1)])
    expect(l.returncode == 0, f"readelf -l failed: {l.stderr}")
    expect("INTERP" not in l.stdout,
           f"AArch64 executable unexpectedly has PT_INTERP: {l.stdout}")
    expect("DYNAMIC" not in l.stdout,
           f"AArch64 executable unexpectedly has PT_DYNAMIC: {l.stdout}")

    nm = shutil.which("nm") or shutil.which("llvm-nm")
    if nm is not None:
        nm_res = run([nm, "-g", "--defined-only", str(out1)])
        expect(nm_res.returncode == 0, f"nm failed: {nm_res.stderr}")
        for sym in ("lang_rt_print_i32", "lang_rt_add_i32"):
            expect(sym in nm_res.stdout,
                   f"AArch64 executable missing runtime symbol {sym}")

    time.sleep(1.05)
    out2 = tmp / "target_arm64_real2"
    harness(
        harness_exe,
        ["build", str(src), str(out2), "--opt=2", "--target=aarch64", "--json"],
        env=env,
    )
    expect(out1.read_bytes() == out2.read_bytes(),
           "AArch64 LLVM builds are not byte-identical across runs")
    expect(list(tmp.glob(".lang-llvm-*")) == [],
           "AArch64 temp work directories were not cleaned up")

    qemu = find_aarch64_qemu()
    if qemu is None:
        print("skip: AArch64 qemu execution (qemu-aarch64(-static) not found; "
              "ELF/readelf/determinism checks passed)")
        return
    res = subprocess.run(
        qemu + [str(out1)],
        cwd=str(tmp),
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        timeout=60,
    )
    expect(res.returncode == 0,
           f"AArch64 program under qemu exited {res.returncode}: {res.stderr!r}")
    expect(res.stdout == EXPECTED_OUT,
           f"AArch64 program stdout {res.stdout!r} != {EXPECTED_OUT!r}")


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


def test_ir_output(harness_exe: Path, tmp: Path, clang: str | None) -> None:
    """`--emit=ir` (LANG_LLVM_OUTPUT_IR) installs deterministic textual LLVM IR.

    No external tool runs, optional stages stay skipped, and the emitted
    module carries DWARF debug metadata for profilers/symbolizers.
    """
    src = tmp / "emit_ir.lore"
    src.write_text(PROGRAM)
    out1 = tmp / "emit_ir1.ll"
    out2 = tmp / "emit_ir2.ll"
    env = os.environ.copy()
    env.pop("LANG_LLVM_RUNTIME", None)
    _, rep = harness(
        harness_exe,
        ["build", str(src), str(out1), "--opt=2", "--output=ir", "--json"],
        env=env,
    )
    check_report(rep, {
        "output": "ir",
        "input": "source",
        "lto": "skipped",
        "pgo": "skipped",
        "autofdo": "skipped",
        "bolt": "skipped",
        "clang_invocations": 0,
        "clang_available": False,
        "pgo_detail": "disabled",
        "autofdo_detail": "disabled",
        "retained_work_dir": "",
    }, "--output=ir report")
    text = out1.read_text()
    expect(text.startswith("; Generated by the Lang LLVM backend."),
           f"IR output missing header: {text[:80]!r}")
    expect("source_filename = \"lang\"" in text,
           "IR output missing source_filename")
    for needle in ("!llvm.dbg.cu = !{!0}", "!DIFile(filename:",
                   "directory: \"", "!DISubprogram(name:",
                   "!DIBasicType(name: \"i32\"",
                   "!DILocalVariable(name: \"n\", arg: 1",
                   "declare void @llvm.dbg.declare(metadata, metadata, "
                   "metadata)",
                   "call void @llvm.dbg.declare(metadata ptr %l0",
                   "!DILocation(line:", "!dbg !"):
        expect(needle in text, f"IR output missing debug metadata {needle!r}")
    expect("@lang_rt_print_i32" in text,
           "IR output missing shared runtime declaration")

    time.sleep(1.05)
    harness(
        harness_exe,
        ["build", str(src), str(out2), "--opt=2", "--output=ir", "--json"],
        env=env,
    )
    expect(out1.read_bytes() == out2.read_bytes(),
           "LLVM IR output is not byte-identical across runs")
    expect(list(tmp.glob(".lang-llvm-*")) == [],
           "IR output left temporary work directories behind")

    # Target selection must be reflected in the emitted module triple even on
    # an x86-64 host (cross-target IR output remains deterministic).
    arm_ir = tmp / "emit_ir_aarch64.ll"
    _, rep_arm = harness(
        harness_exe,
        ["build", str(src), str(arm_ir), "--opt=2", "--target=aarch64",
         "--output=ir", "--json"],
        env=env,
    )
    check_report(rep_arm, {"output": "ir", "target": "aarch64",
                           "clang_invocations": 0}, "aarch64 IR output")
    arm_text = arm_ir.read_text()
    expect('target triple = "aarch64-unknown-linux-gnu"' in arm_text,
           "aarch64 IR output missing aarch64 target triple")
    expect("x86_64-pc-linux-gnu" not in arm_text,
           "aarch64 IR output leaked x86-64 host triple")

    # PGO generation and BOLT need a linked executable.
    for extra in (["--output=ir", "--bolt"],
                  ["--output=ir", "--pgo=generate",
                   f"--pgo-profile={tmp / 'ir.profdata'}"]):
        bad_out = tmp / "emit_ir_bad.ll"
        _, _ = harness(
            harness_exe,
            ["build", str(src), str(bad_out), "--opt=2", *extra,
             "--json"],
            expect_rc=2,
        )
        expect(not bad_out.exists(),
               f"IR output created for unsupported option {extra!r}")

    if clang is None:
        print("skip: real clang --emit=obj debug-info test (clang not found)")
        return
    obj1 = tmp / "emit_obj1.o"
    obj2 = tmp / "emit_obj2.o"
    harness(
        harness_exe,
        ["build", str(src), str(obj1), "--opt=2", "--output=obj", "--json"],
        env=env,
    )
    _, rep = harness(
        harness_exe,
        ["build", str(src), str(obj2), "--opt=2", "--output=obj", "--json"],
        env=env,
    )
    check_report(rep, {"output": "object"}, "--output=obj report")
    expect(obj1.read_bytes() == obj2.read_bytes(),
           "LLVM object output is not byte-identical across runs")
    dwarfdump = shutil.which("llvm-dwarfdump") or shutil.which("llvm-dwarfdump-18")
    readelf = shutil.which("readelf") or shutil.which("llvm-readelf")
    if dwarfdump is None and readelf is None:
        print("skip: debug_line inspection (no llvm-dwarfdump/readelf)")
        return
    if readelf is not None:
        sec = run([readelf, "-S", str(obj1)])
        expect(sec.returncode == 0, f"readelf -S failed: {sec.stderr}")
        expect(".debug_line" in sec.stdout,
               f"object missing .debug_line: {sec.stdout}")
    if dwarfdump is not None:
        dl = run([dwarfdump, "--debug-line", str(obj1)])
        if dl.returncode == 0:
            expect("emit_ir.lore" in dl.stdout,
                   f"line table missing source file: {dl.stdout[:400]}")
            # The sample program starts with a blank line, so its functions
            # live on source lines 2..10; require several distinct lines.
            rows = re.findall(r"^0x[0-9a-f]+\s+(\d+)\s+\d+\s+1\b",
                              dl.stdout, re.MULTILINE)
            lines = sorted({int(n) for n in rows if int(n) > 0})
            expect(len(lines) >= 3,
                   f"line table lacks source lines: {lines!r}")
            di = run([dwarfdump, "--debug-info", str(obj1)])
            if di.returncode == 0:
                for needle in ("DW_TAG_subprogram", "DW_TAG_formal_parameter",
                               "DW_TAG_base_type", "DW_AT_name"):
                    expect(needle in di.stdout,
                           f"object debug_info missing {needle!r}: "
                           f"{di.stdout[:400]}")
                expect('DW_AT_name\t("n")' in di.stdout,
                       f"debug_info lacks named parameter: {di.stdout[:400]}")


def test_multi_link(harness_exe: Path, tmp: Path) -> None:
    """Multi-object / static-archive LTO entry point and target linking."""
    root = tmp / "multi-link"
    root.mkdir()
    fake_clang = write_script(root / "fake-clang-link", FAKE_CLANG)
    fake_lld = write_script(root / "fake-ld.lld", "#!/bin/sh\nexit 0\n")

    # Dummy relocatable objects and a static archive: the fake clang accepts
    # them in link order and records the exact argv.
    obj_a = root / "mod_a.o"
    obj_b = root / "mod_b.o"
    lib = root / "libmods.a"
    obj_a.write_bytes(b"OBJA")
    obj_b.write_bytes(b"OBJB")
    lib.write_bytes(b"!<arch>\n")
    ir = root / "extra.ll"
    ir.write_text("; ModuleID = 'extra'\ntarget triple = \"x86_64-pc-linux-gnu\"\n")

    log_path = root / "link.log"
    env = os.environ.copy()
    env["FAKE_CLANG_LOG"] = str(log_path)
    out = root / "app"
    _, rep = harness(
        harness_exe,
        ["link", str(out), str(obj_a), str(lib), str(obj_b),
         "--opt=2", "--lto", f"--clang={fake_clang}", "--json"],
        env=env,
    )
    check_report(rep, {
        "target": "x86_64",
        "output": "executable",
        "lto": "used",
        "clang_invocations": 2,
    }, "multi-object LTO link")
    invocations = read_invocations(log_path)
    asm_calls = runtime_asm_invocations(invocations)
    expect(len(asm_calls) == 1,
           f"multi-link expected one runtime assembly, got {invocations}")
    link_calls = [a for a in invocations if "-x" not in a and "-o" in a]
    expect(len(link_calls) == 1,
           f"multi-link expected one link invocation, got {invocations}")
    args = link_calls[0]
    expect("-flto" in args, f"multi-link missing -flto: {args}")
    expect("-x" not in args,
           f"multi-link should not force -x ir for object/archive inputs: {args}")
    pos = [i for i, a in enumerate(args)
           if a in (str(obj_a), str(obj_b), str(lib))]
    expect(len(pos) == 3 and pos == sorted(pos) and
           args[pos[0]] == str(obj_a)
           and args[pos[1]] == str(lib)
           and args[pos[2]] == str(obj_b),
           f"multi-link did not preserve input order: {args}")
    rt_idx = next(i for i, a in enumerate(args) if a.endswith("librt.o"))
    expect(rt_idx > max(pos),
           f"runtime object must follow user inputs: {args}")

    # LTO link failure retries without -flto and reports fallback.
    log_path.unlink()
    env_lto = env.copy()
    env_lto["FAKE_CLANG_FAIL_ON"] = "-flto"
    out_fb = root / "app_fallback"
    _, rep = harness(
        harness_exe,
        ["link", str(out_fb), str(obj_a), str(lib),
         "--opt=2", "--lto", f"--clang={fake_clang}", "--json"],
        env=env_lto,
    )
    check_report(rep, {"lto": "fallback", "clang_invocations": 3},
                 "multi-object LTO fallback")
    invocations = read_invocations(log_path)
    link_calls = [a for a in invocations
                  if any(x == str(obj_a) for x in a)]
    expect(len(link_calls) == 2,
           f"expected LTO link retry, got {link_calls}")
    expect("-flto" in link_calls[0] and "-flto" not in link_calls[1],
           f"LTO fallback argv wrong: {link_calls}")
    expect(os.access(out_fb, os.X_OK),
           "LTO fallback output is not executable")

    # AArch64 target passes the explicit lld and cross flags; an LLVM IR input
    # is compiled to an object first, then linked with the other inputs.
    log_path.unlink()
    env_arm = env.copy()
    env_arm.pop("LANG_LLVM_LLD", None)
    out_arm = root / "app_arm64"
    _, rep = harness(
        harness_exe,
        ["link", str(out_arm), str(obj_a), str(ir),
         "--opt=2", "--target=aarch64", f"--lld={fake_lld}",
         f"--clang={fake_clang}", "--json"],
        env=env_arm,
    )
    check_report(rep, {"target": "aarch64", "clang_invocations": 4},
                 "multi-input AArch64 link with IR")
    invocations = read_invocations(log_path)
    ir_calls = ir_invocations(invocations)
    expect(len(ir_calls) == 1 and any(a == str(ir) for a in ir_calls[0])
           and "-c" in ir_calls[0],
           f"IR link input was not compiled to an object: {invocations}")
    asm_calls = runtime_asm_invocations(invocations)
    expect(len(asm_calls) == 2,
           f"expected arm64 runtime+startup assembly, got {asm_calls}")
    link_calls = [a for a in invocations
                  if any(x == str(obj_a) for x in a)]
    expect(len(link_calls) == 1,
           f"expected one multi arm64 link, got {invocations}")
    args = link_calls[0]
    for flag in ("--target=aarch64-linux-gnu", "-nostdlib", "-static",
                 f"--ld-path={fake_lld}"):
        expect(flag in args, f"multi arm64 link missing {flag!r}: {args}")
    expect(any(a.endswith("input_1.o") for a in args),
           f"compiled IR object not passed to link: {args}")
    expect(any(a.endswith("start.o") for a in args),
           f"arm64 startup object not passed to link: {args}")
    expect(not any(a == str(ir) for a in args),
           f"raw .ll input passed to link instead of object: {args}")

    # Missing input is a usage/I/O error and produces no output.
    missing_out = root / "missing"
    res, _ = harness(
        harness_exe,
        ["link", str(missing_out), str(root / "nope.o"),
         f"--clang={fake_clang}", "--json"],
        expect_rc=2,
        env=env,
    )
    expect("nope.o" in res.stderr,
           f"missing multi-link input diagnostic unclear: {res.stderr!r}")
    expect(not missing_out.exists(), "output created for missing input")

    # Non-executable output kind is rejected for multi-input links.
    res, _ = harness(
        harness_exe,
        ["link", str(root / "bad_emit"), str(obj_a),
         "--output=obj", f"--clang={fake_clang}", "--json"],
        expect_rc=2,
        env=env,
    )
    expect("executable" in res.stderr,
           f"multi-link --output=obj diagnostic unclear: {res.stderr!r}")


def test_codegen_fallbacks(harness_exe: Path, tmp: Path) -> None:
    """--output=obj/asm degrade optional stages with structured statuses."""
    root = tmp / "obj-fallbacks"
    root.mkdir()
    src = root / "fb.lore"
    src.write_text(PROGRAM)
    fake_clang = write_script(root / "fake-clang-fb", FAKE_CLANG)
    env = os.environ.copy()
    env.pop("LANG_LLVM_LLD", None)

    # Missing profiles are skipped/fallback rather than failing the build.
    out = root / "fb.o"
    _, rep = harness(
        harness_exe,
        ["build", str(src), str(out), "--opt=2", "--output=obj",
         f"--autofdo={root / 'missing.prof'}",
         f"--pgo=use", f"--pgo-profile={root / 'missing.profdata'}",
         f"--clang={fake_clang}", "--json"],
        env=env,
    )
    check_report(rep, {
        "output": "object",
        "autofdo": "skipped",
        "pgo": "fallback",
        "lto": "skipped",
    }, "object output missing profiles")

    # Failure with AutoFDO/LTO retries without the optional stage.
    env_fail = env.copy()
    env_fail["FAKE_CLANG_FAIL_ON"] = "-flto"
    out_fb = root / "fb_lto.o"
    _, rep = harness(
        harness_exe,
        ["build", str(src), str(out_fb), "--opt=2", "--output=obj", "--lto",
         f"--clang={fake_clang}", "--json"],
        env=env_fail,
    )
    check_report(rep, {"output": "object", "lto": "fallback",
                       "clang_invocations": 2}, "object LTO fallback")


def test_aarch64_no_lld_diagnostic(harness_exe: Path, tmp: Path) -> None:
    """When no lld is discoverable, AArch64 build warns and still invokes
    clang with its default cross linker (no --ld-path)."""
    if find_aarch64_lld() is not None:
        print("skip: no-lld diagnostic test (an AArch64 lld is installed)")
        return
    src = tmp / "nolld.lore"
    src.write_text(PROGRAM)
    fake_clang = write_script(tmp / "fake-clang-nolld", FAKE_CLANG)
    log_path = tmp / "nolld.log"
    env = os.environ.copy()
    env.pop("LANG_LLVM_LLD", None)
    env["FAKE_CLANG_LOG"] = str(log_path)
    out = tmp / "nolld_out"
    res, rep = harness(
        harness_exe,
        ["build", str(src), str(out), "--opt=2", "--target=aarch64",
         f"--clang={fake_clang}", "--json"],
        env=env,
    )
    expect("ld.lld" in res.stderr and "LANG_LLVM_LLD" in res.stderr,
           f"no-lld warning missing guidance: {res.stderr!r}")
    check_report(rep, {"target": "aarch64"}, "no-lld AArch64 build")
    link_calls = ir_invocations(read_invocations(log_path))
    expect(len(link_calls) == 1 and
           not any(a.startswith("--ld-path=") for a in link_calls[0]),
           f"no-lld build unexpectedly passed --ld-path: {link_calls}")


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
    for bad_runs in ("0", "-1", "abc"):
        _, _ = harness(
            harness_exe,
            ["build", str(tmp / "keep.lore"), str(tmp / "bad_runs_out"),
             "--pgo=generate", f"--pgo-profile={tmp / 'runs.profdata'}",
             "--pgo-train", f"--pgo-runs={bad_runs}",
             f"--clang={fake_clang}", "--json"],
            expect_rc=2,
        )


def test_multi_source_lang_inputs(harness_exe: Path, tmp: Path,
                                  clang: str | None) -> None:
    """Multi-module Lang source link inputs and AArch64 object emission."""
    root = tmp / "multi-source"
    root.mkdir()
    main_src = root / "app_main.lore"
    main_src.write_text(PROGRAM)
    lib_src = root / "app_lib.lore"
    lib_src.write_text(
        "fn helper(x: i32) -> i32 {\n"
        "  if x > 0 { return x * 2; }\n"
        "  return 0;\n"
        "}\n"
    )
    if clang is None:
        print("skip: real multi-source link (clang not found)")
    else:
        out1 = root / "app_multi"
        out2 = root / "app_multi2"
        for out in (out1, out2):
            _, rep = harness(
                harness_exe,
                ["link", str(out), str(main_src), str(lib_src),
                 "--opt=2", "--json"],
            )
            check_report(rep, {
                "input": "source",
                "output": "executable",
                "pgo_detail": "disabled",
                "autofdo_detail": "disabled",
            }, "multi-source Lang link")
        run_program(out1)
        expect(out1.read_bytes() == out2.read_bytes(),
               "multi-source Lang link is not byte-identical across runs")

        # Two source inputs that both define main are rejected cleanly.
        other_main = root / "other_main.lore"
        other_main.write_text(
            "fn main() -> i32 { return 0; }\n"
        )
        bad_out = root / "bad_multi"
        res = run([str(harness_exe), "link", str(bad_out), str(main_src),
                   str(other_main), "--opt=2", "--json"])
        expect(res.returncode == 1,
               f"duplicate main multi-source expected rc 1, got "
               f"{res.returncode}: {res.stderr!r}")
        expect("define main" in res.stderr or "define main" in res.stdout or
               "main" in res.stderr,
               f"duplicate main diagnostic unclear: {res.stderr!r}")
        expect(not bad_out.exists(),
               "duplicate main multi-source installed an output")

    # AArch64 object/assembly output works without any AArch64 linker (no
    # linking step) and carries the AArch64 target triple/machine.
    obj = root / "arm_obj.o"
    _, rep = harness(
        harness_exe,
        ["build", str(main_src), str(obj), "--opt=2", "--target=aarch64",
         "--output=obj", "--json"],
    )
    check_report(rep, {"target": "aarch64", "output": "object"},
                 "aarch64 object report")
    if clang is not None:
        rl = shutil.which("readelf") or shutil.which("llvm-readelf")
        if rl is not None:
            rh = run([rl, "-h", str(obj)])
            expect(rh.returncode == 0, f"readelf -h failed: {rh.stderr}")
            expect("AArch64" in rh.stdout,
                   f"aarch64 object lacks AArch64 machine: {rh.stdout}")
        asm = root / "arm_obj.s"
        harness(
            harness_exe,
            ["build", str(main_src), str(asm), "--opt=2",
             "--target=aarch64", "--output=asm", "--json"],
        )
        atext = asm.read_text()
        expect("lang_fn_" in atext and ".text" in atext,
               f"aarch64 assembly unexpected: {atext[:200]!r}")


def test_structured_fallback_details(harness_exe: Path, tmp: Path) -> None:
    """PGO/AutoFDO/BOLT detail tokens and empty-profile edge cases."""
    root = tmp / "structured-details"
    root.mkdir()
    fake_clang = write_script(root / "fake-clang-detail", FAKE_CLANG)
    src = root / "prog.lore"
    src.write_text(PROGRAM)
    log = root / "detail.log"
    env = os.environ.copy()
    env["FAKE_CLANG_LOG"] = str(log)

    empty_profile = root / "empty.prof"
    empty_profile.write_text("")

    # Missing/empty PGO-use profile: fallback with structured detail.
    out = root / "pgo_missing"
    _, rep = harness(
        harness_exe,
        ["build", str(src), str(out), "--opt=2", "--pgo=use",
         f"--pgo-profile={root / 'missing.profdata'}",
         f"--clang={fake_clang}", "--json"],
        env=env,
    )
    check_report(rep, {"pgo": "fallback", "pgo_detail": "profile_unavailable"},
                 "missing PGO profile detail")

    out = root / "pgo_empty"
    _, rep = harness(
        harness_exe,
        ["build", str(src), str(out), "--opt=2", "--pgo=use",
         f"--pgo-profile={empty_profile}", f"--clang={fake_clang}", "--json"],
        env=env,
    )
    check_report(rep, {"pgo": "fallback", "pgo_detail": "profile_unavailable"},
                 "empty PGO profile detail")

    # Missing/empty AutoFDO profile: skipped with structured detail.
    out = root / "afdo_missing"
    _, rep = harness(
        harness_exe,
        ["build", str(src), str(out), "--opt=2",
         f"--autofdo={root / 'missing.sample'}", f"--clang={fake_clang}",
         "--json"],
        env=env,
    )
    check_report(rep, {"autofdo": "skipped",
                       "autofdo_detail": "profile_unavailable"},
                 "missing AutoFDO detail")

    out = root / "afdo_empty"
    _, rep = harness(
        harness_exe,
        ["build", str(src), str(out), "--opt=2",
         f"--autofdo={empty_profile}", f"--clang={fake_clang}", "--json"],
        env=env,
    )
    check_report(rep, {"autofdo": "skipped",
                       "autofdo_detail": "profile_unavailable"},
                 "empty AutoFDO detail")

    # PGO generate without training: instrumented detail, no merge.
    out = root / "gen_notrain"
    _, rep = harness(
        harness_exe,
        ["build", str(src), str(out), "--opt=2", "--pgo=generate",
         f"--pgo-profile={root / 'gen.profdata'}",
         f"--clang={fake_clang}", "--json"],
        env=env,
    )
    check_report(rep, {"pgo": "used", "pgo_instrumented": True,
                       "pgo_trained": False, "pgo_profile_written": False,
                       "pgo_detail": "instrumented"},
                 "PGO generate without training detail")

    # BOLT with an empty data profile: profile ignored (used_without_profile).
    fake_bolt = write_script(root / "fake-bolt-detail", FAKE_BOLT)
    bolt_out = root / "bolt_empty_profile"
    _, rep = harness(
        harness_exe,
        ["build", str(src), str(bolt_out), "--opt=2", "--bolt",
         f"--bolt-tool={fake_bolt}", f"--bolt-profile={empty_profile}",
         f"--clang={fake_clang}", "--json"],
        env=env,
    )
    check_report(rep, {"bolt": "used", "bolt_profile_used": False,
                       "bolt_detail": "used_without_profile"},
                 "BOLT empty profile detail")


def main() -> int:
    checks = 0
    clang = shutil.which("clang")
    llvm_profdata = shutil.which("llvm-profdata")
    llvm_bolt = find_llvm_bolt()
    arm64_lld = find_aarch64_lld()
    arm64_qemu = find_aarch64_qemu()
    print(f"clang: {clang or 'not found'}")
    print(f"llvm-profdata: {llvm_profdata or 'not found'}")
    print(f"llvm-bolt: {llvm_bolt or 'not found'}")
    print(f"aarch64 lld: {arm64_lld or 'not found'}")
    print(f"aarch64 qemu: {' '.join(arm64_qemu) if arm64_qemu else 'not found'}")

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
        test_pgo_fake_runs(harness_exe, tmp)
        checks += 1
        test_autofdo(harness_exe, tmp, clang)
        checks += 1
        test_bolt(harness_exe, tmp, clang, llvm_bolt)
        checks += 1
        test_fake_clang(harness_exe, tmp)
        checks += 1
        test_target_fake(harness_exe, tmp)
        checks += 1
        test_target_real(harness_exe, tmp, clang)
        checks += 1
        test_runtime_lookup(harness_exe, tmp, clang)
        checks += 1
        test_cleanup_and_keep_temps(harness_exe, tmp)
        checks += 1
        test_ir_output(harness_exe, tmp, clang)
        checks += 1
        test_multi_link(harness_exe, tmp)
        checks += 1
        test_codegen_fallbacks(harness_exe, tmp)
        checks += 1
        test_multi_source_lang_inputs(harness_exe, tmp, clang)
        checks += 1
        test_structured_fallback_details(harness_exe, tmp)
        checks += 1
        test_aarch64_no_lld_diagnostic(harness_exe, tmp)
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
