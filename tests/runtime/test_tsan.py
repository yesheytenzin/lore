#!/usr/bin/env python3
"""Mandatory ThreadSanitizer concurrency suite for the ABI v6 protocol.

The freestanding assembly runtime (src/runtime/librt_*.S) uses raw clone/futex
syscalls and a custom TLS bootstrap, so it cannot be linked with the glibc
ThreadSanitizer runtime.  This suite instead compiles C concurrency harnesses
with `-fsanitize=thread -pthread` and executes them under TSan on supported
Linux hosts:

  * `tsan_protocol_harness.c` exercises the ABI v6 pthread/condvar scheduler
    protocol model (bounded worker pool, per-worker queues/work stealing,
    tasks, handles, join/cancel/timeout/shutdown, timers, stack pooling) and
    asserts C-visible header/ABI layout invariants.
  * The real C query-engine runtime (`src/query/*.c`, pthread worker pool)
    compiled with `tests/unit/test_query.c` under TSan.
  * A small negative-control program intentionally races two writers on one
    address; the suite requires TSan to report that race, proving the
    sanitizer runtime is actually instrumenting and checking the harness.

There is no skip path: missing compiler, missing/incomplete TSan runtime,
instrumentation failure, timeout, harness crash, or any TSan report fails the
test loudly with the captured diagnostics.  `scripts/gate.sh` and the CI /
nightly workflows make this suite mandatory.
"""
import os
import platform
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
HARNESS = ROOT / "tests" / "runtime" / "tsan_protocol_harness.c"

PROBE_C = "int main(void){return 0;}\n"

RACE_PROBE_C = r"""
#define _POSIX_C_SOURCE 200809L
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>

static volatile int shared_slot;
static atomic_int ready;

static void *writer(void *arg) {
  (void)arg;
  atomic_fetch_add(&ready, 1);
  while (atomic_load(&ready) < 2) {
    sched_yield();
  }
  for (int i = 0; i < 2000; i++) {
    shared_slot = i;
  }
  return NULL;
}

int main(void) {
  pthread_t a;
  pthread_t b;
  if (pthread_create(&a, NULL, writer, NULL) != 0) return 2;
  if (pthread_create(&b, NULL, writer, NULL) != 0) return 3;
  if (pthread_join(a, NULL) != 0) return 4;
  if (pthread_join(b, NULL) != 0) return 5;
  return shared_slot == -1;
}
"""


def fail(msg: str, extra: str = "") -> int:
    text = msg if not extra else f"{msg}\n{extra}"
    print(f"test_tsan: FAIL: {text}", file=sys.stderr)
    return 1


def compiler_candidates() -> list[str]:
    found: list[str] = []
    env_cc = os.environ.get("CC")
    if env_cc:
        found.append(env_cc)
    for name in ("cc", "clang", "gcc"):
        path = shutil.which(name)
        if path and path not in found:
            found.append(path)
    return found


def compile_and_run(cc: str, sources: list[Path], exe: Path,
                    extra: list[str], env: dict[str, str], timeout: int):
    cmd = [cc, "-std=c11", "-O1", "-g", "-pthread", "-fsanitize=thread",
           "-fno-omit-frame-pointer", "-Wall", "-Wextra", "-Wpedantic",
           *extra, *[str(s) for s in sources], "-o", str(exe)]
    try:
        built = subprocess.run(cmd, capture_output=True, text=True,
                               timeout=timeout)
    except (OSError, subprocess.TimeoutExpired) as exc:
        return None, f"compile failed: {exc}"
    if built.returncode != 0:
        return None, (built.stdout + built.stderr).strip()
    try:
        running = subprocess.run([str(exe)], capture_output=True, text=True,
                                 timeout=timeout, env=env)
    except (OSError, subprocess.TimeoutExpired) as exc:
        return None, f"run failed: {exc}"
    return running, ""


def main() -> int:
    if platform.system() != "Linux":
        return fail("requires Linux (ThreadSanitizer concurrency suite is "
                    f"mandatory on supported hosts, got {platform.system()})")
    candidates = compiler_candidates()
    if not candidates:
        return fail("no C compiler found (set CC or install clang/gcc)")

    with tempfile.TemporaryDirectory(prefix="lang-tsan-") as tmp:
        tmp_path = Path(tmp)
        probe_c = tmp_path / "probe.c"
        probe_c.write_text(PROBE_C, encoding="utf-8")
        selected = None
        probe_errors: list[str] = []
        for cc in candidates:
            probe = tmp_path / "probe"
            env = os.environ.copy()
            env["TSAN_OPTIONS"] = "halt_on_error=1 exitcode=66"
            res, err = compile_and_run(cc, [probe_c], probe, [], env, 60)
            if res is None:
                probe_errors.append(f"{cc}: {err or 'failed'}")
                continue
            out = res.stdout + res.stderr
            if res.returncode != 0:
                probe_errors.append(
                    f"{cc}: probe exit {res.returncode}: "
                    f"{' | '.join(out.splitlines()[:2])}")
                continue
            selected = cc
            break
        if selected is None:
            return fail("no compiler with a working ThreadSanitizer runtime",
                        "\n".join(probe_errors))

        race_c = tmp_path / "race_probe.c"
        race_c.write_text(RACE_PROBE_C, encoding="utf-8")
        race_exe = tmp_path / "race_probe"
        env = os.environ.copy()
        env["TSAN_OPTIONS"] = "halt_on_error=1 exitcode=66"
        race_res, race_err = compile_and_run(selected, [race_c], race_exe,
                                             [], env, 60)
        if race_res is None:
            return fail(f"TSan negative-control compile/run failed with "
                        f"{selected}: {race_err}")
        race_out = race_res.stdout + race_res.stderr
        if (race_res.returncode == 0
                or "ThreadSanitizer" not in race_out
                or "data race" not in race_out):
            return fail("TSan did not report the intentional data race "
                        f"(exit {race_res.returncode}); instrumentation is "
                        "not active", race_out)

        exe = tmp_path / "tsan_harness"
        env = os.environ.copy()
        env["TSAN_OPTIONS"] = "halt_on_error=1 second_deadlock_stack=1"
        harness_res, harness_err = compile_and_run(
            selected, [HARNESS], exe, ["-Isrc"], env, 120)
        if harness_res is None:
            return fail("failed to compile/run TSan protocol harness:\n"
                        f"{harness_err}")
        out = harness_res.stdout + harness_res.stderr
        if harness_res.returncode != 0:
            return fail(f"TSan harness failed (exit {harness_res.returncode})",
                        out)
        if "tsan-ok" not in harness_res.stdout:
            return fail("TSan harness exited 0 without tsan-ok marker", out)

        query_exe = tmp_path / "tsan_query_runtime"
        query_sources = (
            [ROOT / "tests" / "unit" / "test_query.c"]
            + sorted((ROOT / "src" / "query").glob("*.c"))
            + sorted((ROOT / "src" / "store").glob("*.c"))
        )
        query_res, query_err = compile_and_run(
            selected, query_sources, query_exe,
            ["-Isrc", "-D_POSIX_C_SOURCE=200809L", "-D_DEFAULT_SOURCE=1"],
            env, 120)
        if query_res is None:
            return fail("failed to compile/run query runtime under TSan:\n"
                        f"{query_err}")
        qout = query_res.stdout + query_res.stderr
        if query_res.returncode != 0:
            return fail(f"query runtime failed under TSan "
                        f"(exit {query_res.returncode})", qout)
        if "unit: OK" not in query_res.stdout:
            return fail("query runtime exited 0 without unit: OK marker", qout)

        par_exe = tmp_path / "tsan_par_pool"
        par_sources = [
            ROOT / "tests" / "runtime" / "par_tsan_harness.c",
            ROOT / "src" / "frontend" / "par.c",
        ]
        par_res, par_err = compile_and_run(
            selected, par_sources, par_exe,
            ["-Isrc", "-D_POSIX_C_SOURCE=200809L", "-D_DEFAULT_SOURCE=1"],
            env, 120)
        if par_res is None:
            return fail("failed to compile/run LangParPool under TSan:\n"
                        f"{par_err}")
        pout = par_res.stdout + par_res.stderr
        if par_res.returncode != 0:
            return fail(f"LangParPool failed under TSan "
                        f"(exit {par_res.returncode})", pout)
        if "par-tsan-ok" not in par_res.stdout:
            return fail("LangParPool exited 0 without par-tsan-ok marker",
                        pout)
        print("test_tsan: OK ("
              f"{platform.machine()}, cc={selected}, negative-control race "
              "detected, query runtime + work-stealing LangParPool + ABI v6 "
              "pthread/TSan protocol harness under TSan)")
        return 0

if __name__ == "__main__":
    sys.exit(main())
