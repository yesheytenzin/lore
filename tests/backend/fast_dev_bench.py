#!/usr/bin/env python3
"""Template-copy / compile-time benchmark receipts for fast_dev.

Builds the fast_dev harness with the strict project flags, compiles each
corpus fixture repeatedly, records deterministic FastDevStats counters
(template copies, fused-template hits, slot traffic, code bytes) against the
pre-optimization baselines and checks preserved fast-vs-direct execution.
Writes a JSON receipt when --json PATH is given; stdout is a stable table
besides the timing fields.

Usage:
  python3 tests/backend/fast_dev_bench.py [--json build/fast-dev-bench.json]
"""
import json
import sys
import tempfile
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import test_fast_dev as t  # noqa: E402

ROOT = t.ROOT

# (name, relative path, pre-optimization template_copies baseline)
CORPUS = [
    ("hello", "tests/vm/hello.lore", 258),
    ("fib", "tests/vm/fib.lore", 304),
    ("exit7", "tests/vm/exit7.lore", 247),
    ("defer_labeled", "tests/conformance/defer_labeled.lore", 613),
    ("try_coalesce", "tests/conformance/try_coalesce_errdefer.lore", 946),
    ("loops_rec", "tests/stdlib/idioms_loops_recursion.lore", 547),
    ("struct", "tests/stdlib/idioms_struct.lore", 407),
    ("arrays_str", "tests/stdlib/idioms_arrays_strings.lore", 601),
    ("enum_match", "tests/stdlib/idioms_enum_match.lore", 577),
    ("payload", "tests/conformance/payload_patterns.lore", 1284),
    ("strings", "tests/conformance/string_patterns.lore", 927),
    ("prelude", "tests/stdlib/driver_prelude.lore", 874),
    ("math", "tests/stdlib/driver_math.lore", 2314),
]

STAT_FIELDS = (
    "template_copies", "patched_sites", "code_bytes", "image_bytes",
    "accumulator_writes", "accumulator_reads", "peephole_immediates",
    "fused_compare_branches", "fused_load_op_stores", "fused_local_copies",
    "fused_mem_compare_branches", "fused_local_ops", "fused_local_loads",
    "fused_compare_sets", "extra_register_writes", "extra_register_reads",
    "extra_register_spills", "callee_register_writes",
    "callee_register_reads", "callee_register_preserves",
    "callee_register_spills", "rematerialized_constants",
    "rematerialized_reads", "rematerialized_local_pins",
    "branch_register_retains", "global_loads_forwarded",
    "slot_stores", "slot_loads", "slot_stores_elided", "debug_rows",
    "local_register_pins", "local_register_loads",
    "local_register_stores", "local_register_spills",
    "local_register_reloads", "local_register_graph_nodes",
    "local_register_graph_edges", "local_register_coalesces",
    "local_register_spill_candidates", "local_register_moves_elided",
)

# Pre-callee-saved-pool slot traffic (slot_stores + slot_loads) baselines
# measured on the previous four-register cache revision.
SLOT_BASELINE = {
    "hello": 0, "fib": 2, "exit7": 0, "defer_labeled": 41,
    "try_coalesce": 66, "loops_rec": 22, "struct": 19, "arrays_str": 38,
    "enum_match": 9, "payload": 99, "strings": 37, "prelude": 29,
    "math": 77,
}


def main() -> int:
    json_path = None
    if len(sys.argv) >= 3 and sys.argv[1] == "--json":
        json_path = Path(sys.argv[2])
    with tempfile.TemporaryDirectory(prefix="lang-fast-bench-") as td:
        tmp = Path(td)
        harness = t.compile_harness(tmp)
        import os
        env = dict(os.environ)
        env["LANG_STDLIB"] = str(ROOT / "stdlib")
        rows = []
        total_old = 0
        total_new = 0
        total_slot_old = 0
        total_slot_new = 0
        compile_ms = []
        for name, rel, old_copies in CORPUS:
            path = ROOT / rel
            t0 = time.perf_counter()
            res = t.run([harness, "stats", path], env=env)
            compile_ms.append((time.perf_counter() - t0) * 1000.0)
            if res.returncode != 0:
                t.fail(f"bench stats failed for {name}: {res.stderr}")
            kv = t.parse_kv(res.stdout)
            res2 = t.run([harness, "stats", path], env=env)
            if res2.stdout != res.stdout:
                t.fail(f"bench stats not deterministic for {name}")
            for key in STAT_FIELDS:
                if key not in kv:
                    t.fail(f"bench stats missing {key} for {name}")
            copies = kv["template_copies"]
            if copies >= old_copies:
                t.fail(f"bench {name}: copies {copies} >= baseline "
                       f"{old_copies}")
            fast = tmp / f"{name}.fast"
            direct = tmp / f"{name}.direct"
            rf = t.run([harness, "emit-fast", path, fast], env=env)
            rd = t.run([harness, "emit-direct", path, direct], env=env)
            if rf.returncode != 0 or rd.returncode != 0:
                t.fail(f"bench emit failed for {name}: {rf.stderr} "
                       f"{rd.stderr}")
            fast.chmod(0o755)
            direct.chmod(0o755)
            xf = t.run([fast], env=env, timeout=10)
            xd = t.run([direct], env=env, timeout=10)
            if (xf.returncode, xf.stdout, xf.stderr) != (
                    xd.returncode, xd.stdout, xd.stderr):
                t.fail(f"bench fast/direct execution mismatch for {name}")
            total_old += old_copies
            total_new += copies
            row = {"fixture": rel, "name": name, "baseline_copies": old_copies}
            row.update({k: kv[k] for k in STAT_FIELDS})
            slot_old = SLOT_BASELINE[name]
            slot_new = kv["slot_stores"] + kv["slot_loads"]
            if slot_new > slot_old:
                t.fail(f"bench {name}: slot traffic {slot_new} regressed "
                       f"over baseline {slot_old}")
            total_slot_old += slot_old
            total_slot_new += slot_new
            row["slot_baseline"] = slot_old
            row["slot_traffic"] = slot_new
            row["slot_traffic_saved"] = slot_old - slot_new
            row["copies_saved"] = old_copies - copies
            row["copy_reduction_pct"] = round(
                100.0 * (old_copies - copies) / old_copies, 2)
            row["parity"] = "ok"
            rows.append(row)
        if total_new >= total_old:
            t.fail(f"aggregate copies did not improve: {total_new} >= "
                   f"{total_old}")
        if total_slot_new >= total_slot_old:
            t.fail(f"aggregate slot traffic did not improve: "
                   f"{total_slot_new} >= {total_slot_old}")
        compile_ms.sort()
        median_ms = compile_ms[len(compile_ms) // 2]
        receipt = {
            "schema": "lang-fast-dev-bench-v1",
            "template_count": t.parse_kv(
                t.run([harness, "stats",
                       ROOT / "tests/vm/fib.lore"], env=env).stdout)["templates"],
            "aggregate": {
                "baseline_template_copies": total_old,
                "template_copies": total_new,
                "copies_saved": total_old - total_new,
                "copy_reduction_pct": round(
                    100.0 * (total_old - total_new) / total_old, 2),
                "baseline_slot_traffic": total_slot_old,
                "slot_traffic": total_slot_new,
                "slot_traffic_saved": total_slot_old - total_slot_new,
                "slot_traffic_reduction_pct": round(
                    100.0 * (total_slot_old - total_slot_new) /
                    total_slot_old, 2),
            },
            "compile_time_ms": {
                "median": round(median_ms, 3),
                "min": round(min(compile_ms), 3),
                "max": round(max(compile_ms), 3),
                "runs": len(compile_ms),
                "note": "host wall time for one harness stats compile+emit",
            },
            "fixtures": rows,
        }
        print(f"templates={receipt['template_count']} "
              f"aggregate_copies={total_old}->{total_new} "
              f"(-{receipt['aggregate']['copy_reduction_pct']:.1f}%) "
              f"slot_traffic={total_slot_old}->{total_slot_new} "
              f"(-{receipt['aggregate']['slot_traffic_reduction_pct']:.1f}%) "
              f"median_compile_ms={median_ms:.2f}")
        print(f"{'fixture':42} {'old':>5} {'new':>5} {'save':>5} "
              f"{'pct':>6} {'bytes':>6} {'fcmp':>5} {'flos':>5} "
              f"{'copy':>5} {'st':>4} {'ld':>4} {'el':>4}")
        for r in rows:
            print(f"{r['fixture']:42} {r['baseline_copies']:5d} "
                  f"{r['template_copies']:5d} {r['copies_saved']:5d} "
                  f"{r['copy_reduction_pct']:6.1f} {r['code_bytes']:6d} "
                  f"{r['fused_compare_branches']:5d} "
                  f"{r['fused_load_op_stores']:5d} "
                  f"{r['fused_local_copies']:5d} "
                  f"{r['slot_stores']:4d} {r['slot_loads']:4d} "
                  f"{r['slot_stores_elided']:4d} "
                  f"{r['callee_register_writes']:3d} "
                  f"{r['callee_register_preserves']:3d}")
        if json_path is not None:
            json_path.parent.mkdir(parents=True, exist_ok=True)
            json_path.write_text(
                json.dumps(receipt, indent=2, sort_keys=True) + "\n",
                encoding="utf-8")
        print("fast_dev benchmark receipt: OK")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
