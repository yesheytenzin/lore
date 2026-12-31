#!/usr/bin/env python3
"""Best-effort TSan/pthread concurrency validation for librt ABI v6.

The freestanding assembly runtime cannot be instrumented with
ThreadSanitizer, so this test compiles tests/runtime/tsan_protocol_harness.c
with -fsanitize=thread -pthread and runs a TSan-instrumented pthread model
of the ABI v6 task-scheduler protocol plus C-visible header/ABI layout
assertions.  It skips cleanly with a note when the compiler/TSan runtime is
unavailable (or fails to start for known sandbox/ASLR reasons), and fails
on any harness/TSan error once compilation succeeds.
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
SKIP_ENV_MARKERS = (
    "unexpected memory mapping",
    "FATAL: ThreadSanitizer: failed to intercept",
    "FATAL: ThreadSanitizer: unexpected memory mapping",
    "ThreadSanitizer: CHECK failed",
)


def main():
    if not sys.platform.startswith("linux"):
        print("test_tsan: skipped (requires Linux)")
        return 0
    cc = os.environ.get("CC") or shutil.which("cc") or shutil.which("gcc")
    if not cc:
        print("test_tsan: skipped (no C compiler)")
        return 0
    with tempfile.TemporaryDirectory(prefix="lang-tsan-") as tmp:
        tmp = Path(tmp)
        probe_c = tmp / "probe.c"
        probe = tmp / "probe"
        probe_c.write_text("int main(void){return 0;}\n")
        res = subprocess.run(
            [cc, "-std=c11", "-fsanitize=thread", "-pthread", str(probe_c),
             "-o", str(probe)],
            capture_output=True, text=True)
        if res.returncode != 0:
            print("test_tsan: skipped (compiler/TSan unavailable: "
                  f"{(res.stderr or res.stdout).splitlines()[:1]})")
            return 0
        res = subprocess.run([str(probe)], capture_output=True, text=True,
                             timeout=30)
        if res.returncode != 0:
            out = res.stdout + res.stderr
            if any(m in out for m in SKIP_ENV_MARKERS):
                print("test_tsan: skipped (TSan runtime disabled in sandbox: "
                      f"{out.splitlines()[:1]})")
                return 0
            print(f"test_tsan: FAIL (TSan probe exit {res.returncode})\n{out}",
                  file=sys.stderr)
            return 1

        exe = tmp / "tsan_harness"
        cmd = [cc, "-std=c11", "-O1", "-g", "-pthread", "-fsanitize=thread",
               "-fno-omit-frame-pointer", "-Wall", "-Wextra", "-Wpedantic",
               "-Isrc", str(HARNESS), "-o", str(exe)]
        res = subprocess.run(cmd, capture_output=True, text=True)
        if res.returncode != 0:
            print("test_tsan: FAIL compiling harness:\n"
                  f"{res.stdout}{res.stderr}", file=sys.stderr)
            return 1
        env = os.environ.copy()
        env.setdefault("TSAN_OPTIONS",
                       "halt_on_error=1 second_deadlock_stack=1")
        try:
            res = subprocess.run([str(exe)], capture_output=True, text=True,
                                 timeout=120, env=env)
        except subprocess.TimeoutExpired:
            print("test_tsan: FAIL (timeout)", file=sys.stderr)
            return 1
        out = res.stdout + res.stderr
        if res.returncode != 0:
            if any(m in out for m in SKIP_ENV_MARKERS):
                print("test_tsan: skipped (TSan runtime/ASLR unsupported: "
                      f"{out.splitlines()[:2]})")
                return 0
            print(f"test_tsan: FAIL (exit {res.returncode})\n{out}",
                  file=sys.stderr)
            return 1
        if "tsan-ok" not in res.stdout:
            print(f"test_tsan: FAIL (missing tsan-ok marker)\n{out}",
                  file=sys.stderr)
            return 1
        print("test_tsan: OK ("
              f"{platform.machine()}, ABI v6 pthread/TSan protocol harness)")
        return 0


if __name__ == "__main__":
    sys.exit(main())
