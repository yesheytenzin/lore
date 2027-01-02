#!/usr/bin/env python3
"""Self-tests for the Lore-written bootstrap frontend (stage 0)."""
from __future__ import annotations

import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
BIN = ROOT / "build" / "lang"
SCRIPT = ROOT / "scripts" / "bootstrap.py"
FIXTURES = ROOT / "tests" / "bootstrap" / "fixtures"

sys.path.insert(0, str(ROOT / "scripts"))
import bootstrap_elf_emulator as elf_emulator  # noqa: E402

EXPECTED_SEMANTIC_FAILURES = {
    "err_undefined_name.lore": (2, 10, "E0100", "undefined name 'missing'"),
    "err_type_mismatch.lore": (2, 3, "E0200",
                                "return type mismatch: expected 'i32', found 'str'"),
    "err_arity_mismatch.lore": (5, 10, "E0201",
                                "wrong number of arguments to 'f': expected 1, found 0"),
    "err_duplicate_decl.lore": (2, 8, "E0100", "duplicate declaration of 'x'"),
    "err_unknown_field.lore": (6, 12, "E0100",
                               "struct 'Pair' has no field 'right'"),
    "err_break_outside.lore": (2, 3, "E0200", "break outside loop"),
    "err_missing_return.lore": (1, 4, "E0200",
                                "function 'f' may exit without returning a value"),
    "err_use_after_move.lore": (5, 11, "E0301",
                               "use of moved value 'x'"),
    "err_possibly_moved.lore": (7, 10, "E0301",
                                "use of possibly-moved value 'x'"),
    "err_borrow_mutation.lore": (4, 3, "E0302",
                                 "cannot assign to 'x' while borrowed by view 'v'"),
    "err_borrow_conflict.lore": (4, 25, "E0302",
                                 "cannot borrow 'x' while borrowed by view 'v'"),
    "err_borrow_read_mut.lore": (4, 11, "E0302",
                                 "cannot read 'x' while borrowed by view 'm'"),
    "err_view_read_mutate.lore": (4, 4, "E0302",
                                  "cannot mutate through read-only view 'v'"),
    "err_move_borrowed.lore": (4, 16, "E0302",
                               "cannot move 'x' while borrowed by view 'v'"),
    "err_linear_double.lore": (5, 13, "E0304",
                               "linear value 'h' is consumed more than once"),
    "err_linear_loop.lore": (5, 15, "E0304",
                             "linear value 'h' may be consumed more than once in loop"),
    "err_linear_unconsumed.lore": (2, 14, "E0303",
                                   "linear value 'h' is not consumed on every exit path"),
    "err_linear_overwrite.lore": (3, 3, "E0303",
                                  "linear value 'h' is overwritten before being consumed"),
    "err_view_escape.lore": (4, 10, "E0305",
                             "view of local origin escapes function"),
    "err_defer_return.lore": (2, 11, "E0200",
                              "return inside defer is not supported in bootstrap subset"),
    "err_errdefer.lore": (2, 3, "E0200",
                          "errdefer is not supported in bootstrap subset (no error-propagation surface)"),
    "err_move_param.lore": (4, 8, "E0200",
                            "argument to move parameter of 'take' must be written move expr"),
    "err_contract_type.lore": (1, 30, "E0200",
                               "'requires' contract clause must be 'bool', found 'i32'"),
    "err_contract_ensures_type.lore": (1, 29, "E0200",
                                       "'ensures' contract clause must be 'bool', found 'i32'"),
    "err_contract_result_requires.lore": (1, 30, "E0100",
                                          "undefined name 'result'"),
    "err_contract_void_result.lore": (1, 16, "E0100",
                                      "undefined name 'result'"),
    "err_contract_call.lore": (5, 30, "E0200",
                               "contract expression cannot call 'g'"),
    "err_contract_move_param.lore": (1, 35, "E0200",
                                     "contract expression cannot reference move parameter 'x'"),
    "err_contract_move_expr.lore": (1, 30, "E0200",
                                    "contract expression must be pure (no move)"),
    "err_contract_unsupported.lore": (1, 21, "E0200",
                                      "contract clause 'invariant' is not supported in bootstrap subset"),
    "err_assert_type.lore": (2, 10, "E0200",
                             "argument type mismatch in call to 'assert': expected 'bool', found 'i32'"),
    "err_assert_arity.lore": (2, 3, "E0201",
                              "wrong number of arguments to 'assert': expected 1, found 0"),
    "err_bitwise_type.lore": (4, 12, "E0200",
                              "operator '&' requires matching integer operands, found 'i32' and 'bool'"),
}

EXPECTED_FAILURES = {
    "err_invalid_escape.lore": (2, 11, "E0001", "unsupported escape in string literal"),
    "err_invalid_int.lore": (1, 17, "E0001", "invalid integer literal"),
    "err_missing_brace.lore": (3, 1, "E0002", "expected '}'"),
    "err_missing_semicolon.lore": (3, 1, "E0002", "expected ';'"),
    "err_non_ascii.lore": (2, 12, "E0001",
                           "non-ASCII byte outside comment is not in the bootstrap subset"),
    "err_unterminated_comment.lore": (1, 1, "E0001", "unterminated block comment"),
    "err_unterminated_string.lore": (2, 11, "E0001", "newline in string literal"),
    "err_unsupported_enum.lore": (1, 1, "E0002",
                                  "unsupported top-level item in bootstrap subset"),
}


def run(argv: list[str], *, cwd: Path = ROOT) -> subprocess.CompletedProcess:
    return subprocess.run([str(a) for a in argv], cwd=str(cwd),
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE)


class BootstrapFrontendTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        if not BIN.is_file():
            raise RuntimeError(f"missing host compiler: {BIN}")
        cls.tmp = tempfile.TemporaryDirectory(prefix="lore-bootstrap-",
                                              dir="/tmp/opencode")
        cls.work = Path(cls.tmp.name)
        cls.work1 = cls.work / "run1"
        cls.work2 = cls.work / "run2"
        res = run([sys.executable, SCRIPT, "--workdir", cls.work1])
        if res.returncode != 0:
            raise RuntimeError(res.stderr.decode("utf-8", "replace"))
        cls.receipt1_bytes = (cls.work1 / "receipt.json").read_bytes()
        cls.receipt1 = json.loads(cls.receipt1_bytes)
        cls.stage0 = cls.work1 / "stage0" / "stage0"
        cls.backend = cls.work1 / "backend_x64" / "backend_x64"
        res = run([sys.executable, SCRIPT, "--workdir", cls.work2])
        if res.returncode != 0:
            raise RuntimeError(res.stderr.decode("utf-8", "replace"))
        cls.receipt2_bytes = (cls.work2 / "receipt.json").read_bytes()

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def test_receipt_schema_and_pins(self):
        r = self.receipt1
        self.assertEqual(r["schema_version"], 1)
        self.assertEqual(r["kind"], "bootstrap-frontend-receipt")
        self.assertIs(r["ok"], True)
        self.assertIs(r["offline"], True)
        self.assertIs(r["network"], False)
        self.assertEqual(
            r["stage"],
            "stage1-self-hosting-compilers-and-dual-stdlib")
        self.assertIn("missing", r["scope"])
        self.assertTrue(r["scope"]["missing"])
        self.assertIn("name resolution", r["scope"]["implemented"])
        self.assertIn("type checker", r["scope"]["implemented"])
        self.assertIn("ownership/borrow/cleanup checker (move/linear/view/defer)",
                      r["scope"]["implemented"])
        self.assertIn("bootstrap IR lowering JSON", r["scope"]["implemented"])
        self.assertIn("bounded contract checker (requires/ensures/assert) with IR contract_check lowering",
                      r["scope"]["implemented"])
        self.assertIn("Lore-written x86-64 ELF64 static backend for scalar/string/aggregate/view/call/contract IR subset",
                      r["scope"]["implemented"])
        self.assertIn("ELF structural validation and independent Python x86-64 emulation",
                      r["scope"]["implemented"])
        self.assertIn("Lore-written stage1 artifact drivers compiled by Lore stage0+backend_x64 and emulated",
                      r["scope"]["implemented"])
        sd = r["stage1_drivers"]
        self.assertIs(sd["all_ok"], True)
        self.assertEqual(sd["sources"], [
            "bootstrap/src/stage1_driver.lore",
            "bootstrap/src/stage1_elf_driver.lore",
        ])
        self.assertEqual(len(sd["binaries"]), 2)
        for b in sd["binaries"]:
            self.assertEqual(len(b["elf_sha256"]), 64)
            self.assertEqual(len(b["ir_sha256"]), 64)
            self.assertIs(b["deterministic"], True)
        targets = set(sd["targets"])
        for rel in ("bootstrap/corpus/ir_scalar.lore",
                    "bootstrap/corpus/contracts.lore",
                    "bootstrap/corpus/elf_program.lore",
                    "bootstrap/corpus/elf_aggregates.lore",
                    "bootstrap/corpus/valid_subset.lore",
                    "bootstrap/src/stage1_driver.lore",
                    "bootstrap/src/stage1_elf_driver.lore"):
            self.assertIn(rel, targets)
        self.assertEqual(len(sd["artifact_checks"]), len(targets) * 2)
        self.assertEqual(len(sd["elf_checks"]), len(targets))
        self.assertEqual(len(sd["fixpoint_checks"]), len(targets) * 4 + 12)
        for rec in sd["artifact_checks"]:
            self.assertEqual(rec["exit"], 0)
            self.assertIsNone(rec["trap"])
            self.assertIn(rec["stdout"], (rec["stdout"].strip() + "\n",))
            self.assertEqual(len(rec["stdout_sha256"]), 64)
            self.assertGreater(rec["emulator_steps"], 0)
        for rec in sd["elf_checks"]:
            self.assertTrue(rec["stdout"].startswith("elf-ok "))
            self.assertEqual(rec["exit"], 0)
            self.assertIsNone(rec["trap"])
        for rec in sd["fixpoint_checks"]:
            self.assertEqual(rec["exit"], 0)
            self.assertIsNone(rec["trap"])
        sc = r["stage1_compiler"]
        self.assertIs(sc["all_ok"], True)
        self.assertEqual(sc["sources"], [
            "bootstrap/src/stage0.lore",
            "bootstrap/src/backend_x64.lore",
        ])
        self.assertEqual(len(sc["binaries"]), 2)
        for b in sc["binaries"]:
            self.assertEqual(len(b["elf_sha256"]), 64)
            self.assertEqual(len(b["ir_sha256"]), 64)
            self.assertIs(b["deterministic"], True)
            self.assertIs(b["structural_validation"], True)
            self.assertGreater(b["elf_size"], 0)
        self.assertEqual(len(sc["self_host_checks"]), len(r["sources"]))
        self.assertEqual(sc["mode_runs"], len(r["sources"]) * 5)
        for rec in sc["self_host_checks"]:
            self.assertIs(rec["all_equal"], True)
            self.assertEqual(len(rec["modes"]), 5)
        self.assertEqual(len(sc["fixpoint"]), 2)
        for rec in sc["fixpoint"]:
            self.assertIs(rec["equal"], True)
            self.assertEqual(rec["stage1_elf_sha256"],
                             rec["stage2_elf_sha256"])
        self.assertEqual(len(sc["emulator_checks"]), 1)
        self.assertEqual(sc["emulator_checks"][0]["exit"], 0)
        self.assertIsNone(sc["emulator_checks"][0]["trap"])
        self.assertIs(sc["emulator_checks"][0]["matches_host_stage0"], True)
        st = r["stdlib"]
        bv = st["bootstrap_visible"]
        self.assertIs(bv["host_check"], True)
        self.assertIs(bv["stage0_check"], True)
        self.assertIs(bv["stage1_ir_equal"], True)
        self.assertIs(bv["stage2_equal"], True)
        self.assertEqual(bv["stdout"], "stdlib-ok\n")
        self.assertEqual(bv["exit"], 0)
        self.assertEqual(bv["native_exit"], 0)
        self.assertIs(bv["structural_validation"], True)
        self.assertEqual(len(bv["module_sha256"]), 64)
        self.assertEqual(len(bv["probe_sha256"]), 64)
        self.assertGreaterEqual(len(st["full_corpus"]), 20)
        self.assertEqual(len(st["full_corpus"]),
                         st["full_corpus_stage1_diagnostic_parity"])
        allowed = {"E0001", "E0002", "E0100", "E0200", "E0201",
                   "E0301", "E0302", "E0303", "E0304", "E0305"}
        for rec in st["full_corpus"]:
            self.assertEqual(rec["status"], "fail-closed")
            self.assertEqual(rec["exit"], 1)
            self.assertIn(rec["code"], allowed)
            self.assertIs(rec["deterministic"], True)
            self.assertEqual(len(rec["diagnostic_sha256"]), 64)
        self.assertEqual(r["host_toolchain"]["version"],
                         (ROOT / "VERSION").read_text().strip())
        self.assertEqual(r["pinned"]["lock"], "bootstrap/stage0.lock.json")
        self.assertEqual(r["pinned"]["subset_manifest"], "bootstrap/subset.json")
        self.assertTrue(r["stage0_build"]["reproducible"])
        self.assertEqual(r["stage0_build"]["binary_sha256"],
                         r["stage0_build"]["rebuild_sha256"])
        eb = r["elf_backend"]
        self.assertEqual(eb["source"], "bootstrap/src/backend_x64.lore")
        self.assertEqual(eb["target"], "x86_64-linux-elf64")
        self.assertIs(eb["reproducible"], True)
        self.assertIs(eb["no_external_tools"], True)
        self.assertEqual(eb["binary_sha256"], eb["rebuild_sha256"])
        self.assertEqual(len(eb["corpus"]), 6)
        for rec in eb["corpus"]:
            self.assertEqual(len(rec["elf_sha256"]), 64)
            self.assertEqual(len(rec["ir_sha256"]), 64)
            want_exit = 46 if rec["path"] == "bootstrap/corpus/valid_subset.lore" else 0
            self.assertEqual(rec["exit"], want_exit)
            self.assertIs(rec["structural_validation"], True)
            self.assertIsNone(rec["trap"])
        for key in ("binary_sha256", "source_tree_sha256"):
            self.assertEqual(len(r["host_toolchain"][key]), 64)
        for item in r["stdlib"]["files"]:
            self.assertEqual(len(item["sha256"]), 64)
            self.assertFalse(item["path"].startswith("/"))
        self.assertTrue(all(len(s["sha256"]) == 64 for s in r["sources"]))
        text = self.receipt1_bytes.decode("utf-8")
        self.assertNotIn("/home/", text)
        self.assertNotIn(str(ROOT), text)
        self.assertNotIn('"timestamp"', text)
        self.assertNotIn('"time"', text)

    def test_fixpoint_and_outputs(self):
        r = self.receipt1
        self.assertTrue(all(r["fixpoint"].values()), r["fixpoint"])
        self.assertTrue(r["native_parity"]["equal"])
        for rec in r["sources"]:
            rel = rec["path"]
            for root, key in (
                ("stage0_ast", "stage0_ast_sha256"),
                ("stage1_ast", "stage1_ast_sha256"),
                ("stage2_ast", "stage2_ast_sha256"),
                ("stage1_src", "stage1_canon_sha256"),
                ("stage2_src", "stage2_canon_sha256"),
                ("stage3_src", "stage3_canon_sha256"),
                ("stage0_typed", "stage0_typed_sha256"),
                ("stage1_typed", "stage1_typed_sha256"),
                ("stage2_typed", "stage2_typed_sha256"),
                ("stage0_ir", "stage0_ir_sha256"),
                ("stage1_ir", "stage1_ir_sha256"),
                ("stage2_ir", "stage2_ir_sha256"),
            ):
                path = self.work1 / root / rel
                self.assertTrue(path.is_file(), path)
                self.assertEqual(len(rec[key]), 64)
            ast = json.loads((self.work1 / "stage0_ast" / rel).read_bytes())
            self.assertEqual(ast["schema_version"], 1)
            self.assertIsInstance(ast["items"], list)
            self.assertTrue(ast["items"])
            typed = json.loads((self.work1 / "stage0_typed" / rel).read_bytes())
            self.assertEqual(typed["schema_version"], 1)
            self.assertEqual(typed["kind"], "bootstrap-checked-ast")
            self.assertEqual(len(typed["items"]), len(ast["items"]))
            ir = json.loads((self.work1 / "stage0_ir" / rel).read_bytes())
            self.assertEqual(ir["schema_version"], 1)
            self.assertEqual(ir["kind"], "bootstrap-ir")
            self.assertEqual(len(ir["items"]), len(ast["items"]))
            check = json.loads((self.work1 / "stage0_check" / rel).read_bytes())
            self.assertEqual(check, {"schema_version": 1, "ok": True,
                                     "diagnostics": []})
        self.assertEqual(
            r["native_parity"]["comparisons"],
            len(r["native_parity"]["corpus_files"]) *
            len(r["native_parity"]["modes"]) +
            len(r["native_parity"]["stage0_self_modes"]))
        # Canonical source from stage 1 must also be accepted by the host compiler.
        for rel in ("bootstrap/src/stage0.lore",
                    "bootstrap/src/backend_x64.lore",
                    "bootstrap/src/stage1_driver.lore",
                    "bootstrap/src/stage1_elf_driver.lore",
                    "bootstrap/corpus/valid_subset.lore",
                    "bootstrap/corpus/ir_scalar.lore",
                    "bootstrap/corpus/contracts.lore",
                    "bootstrap/corpus/elf_aggregates.lore",
                    "bootstrap/corpus/bitwise.lore",
                    "bootstrap/stdlib/encoding.lore"):
            canon = self.work1 / "stage1_src" / rel
            res = run([BIN, "check", canon, "--json"])
            self.assertEqual(res.returncode, 0, res.stdout + res.stderr)

    def test_repeated_runs_are_byte_identical(self):
        self.assertEqual(self.receipt1_bytes, self.receipt2_bytes)
        for rel in ("stage0_ast/bootstrap/src/stage0.lore",
                    "stage1_src/bootstrap/src/stage0.lore",
                    "stage2_src/bootstrap/src/stage0.lore",
                    "stage3_src/bootstrap/src/stage0.lore",
                    "stage0_typed/bootstrap/src/stage0.lore",
                    "stage0_ir/bootstrap/src/stage0.lore",
                    "stage0_ir/bootstrap/src/backend_x64.lore",
                    "elf/bootstrap/corpus/elf_program.lore",
                    "stage1/stage1_driver.elf",
                    "stage1/stage1_elf_driver.elf",
                    "stage1_compiler/stage1_stage0.elf",
                    "stage1_compiler/stage1_backend.elf",
                    "stage0_extra/stdlib_encoding_bundle.elf"):
            self.assertEqual((self.work1 / rel).read_bytes(),
                             (self.work2 / rel).read_bytes(), rel)

    def test_failure_paths_are_stable(self):
        self.assertTrue(EXPECTED_FAILURES)
        for name, (line, col, code, message) in sorted(EXPECTED_FAILURES.items()):
            rel = f"tests/bootstrap/fixtures/{name}"
            first = run([self.stage0, "check", rel])
            second = run([self.stage0, "check", rel])
            self.assertEqual(first.returncode, 1, name)
            self.assertEqual(first.stdout, second.stdout, name)
            self.assertEqual(first.stderr, b"", name)
            doc = json.loads(first.stdout)
            self.assertEqual(doc["schema_version"], 1)
            self.assertIs(doc["ok"], False)
            self.assertEqual(len(doc["diagnostics"]), 1)
            diag = doc["diagnostics"][0]
            self.assertEqual(diag["path"], rel)
            self.assertEqual(diag["code"], code)
            self.assertEqual(diag["line"], line)
            self.assertEqual(diag["column"], col)
            self.assertEqual(diag["message"], message)
            expected_text = f"{rel}:{line}:{col}: {code}: {message}\n".encode()
            for mode in ("ast", "canon"):
                bad = run([self.stage0, mode, rel])
                self.assertEqual(bad.returncode, 1, (name, mode))
                self.assertEqual(bad.stdout, b"", (name, mode))
                self.assertEqual(bad.stderr, expected_text, (name, mode))

    def test_semantic_failure_paths_are_stable(self):
        self.assertTrue(EXPECTED_SEMANTIC_FAILURES)
        for name, (line, col, code, message) in sorted(EXPECTED_SEMANTIC_FAILURES.items()):
            rel = f"tests/bootstrap/fixtures/{name}"
            first = run([self.stage0, "check", rel])
            second = run([self.stage0, "check", rel])
            self.assertEqual(first.returncode, 1, name)
            self.assertEqual(first.stdout, second.stdout, name)
            self.assertEqual(first.stderr, b"", name)
            doc = json.loads(first.stdout)
            self.assertEqual(doc["schema_version"], 1)
            self.assertIs(doc["ok"], False)
            self.assertEqual(len(doc["diagnostics"]), 1)
            diag = doc["diagnostics"][0]
            self.assertEqual(diag["path"], rel)
            self.assertEqual(diag["code"], code)
            self.assertEqual(diag["line"], line)
            self.assertEqual(diag["column"], col)
            self.assertEqual(diag["message"], message)
            expected_text = f"{rel}:{line}:{col}: {code}: {message}\n".encode()
            for mode in ("typed", "ir"):
                bad = run([self.stage0, mode, rel])
                self.assertEqual(bad.returncode, 1, (name, mode))
                self.assertEqual(bad.stdout, b"", (name, mode))
                self.assertEqual(bad.stderr, expected_text, (name, mode))
            for mode in ("ast", "canon"):
                ok = run([self.stage0, mode, rel])
                self.assertEqual(ok.returncode, 0, (name, mode))
                self.assertTrue(ok.stdout, (name, mode))

    def test_usage_missing_and_size_limit(self):
        res = run([self.stage0])
        self.assertEqual(res.returncode, 2)
        self.assertIn(b"usage: stage0", res.stderr)
        res = run([self.stage0, "bogus", "bootstrap/src/stage0.lore"])
        self.assertEqual(res.returncode, 2)
        res = run([self.stage0, "check", "no/such/file.lore"])
        self.assertEqual(res.returncode, 2)
        self.assertIn(b"cannot read file", res.stderr)
        big = self.work / "too_big.lore"
        big.write_bytes(b" " * 262145)
        res = run([self.stage0, "check", big])
        self.assertEqual(res.returncode, 2)
        self.assertIn(b"262144-byte bootstrap read limit", res.stderr)

    def test_no_host_spawn_or_network_cheating(self):
        for rel in ("bootstrap/src/stage0.lore",
                    "bootstrap/src/backend_x64.lore",
                    "bootstrap/src/stage1_driver.lore",
                    "bootstrap/src/stage1_elf_driver.lore",
                    "bootstrap/stdlib/encoding.lore",
                    "bootstrap/probe/stdlib_encoding_main.lore"):
            lore = (ROOT / rel).read_text()
            for forbidden in ("os_spawn", "os_wait", "process_run",
                              "os_file_write", "os_file_append",
                              "os_file_remove", "os_rename", "os_mkdir",
                              "os_chdir", "build/lang"):
                self.assertNotIn(forbidden, lore, rel)
        script = SCRIPT.read_text()
        for forbidden in ("import socket", "import urllib", "import requests",
                          "http://", "https://", "subprocess.Popen"):
            self.assertNotIn(forbidden, script)
        self.assertIn("network", self.receipt1)
        self.assertIs(self.receipt1["network"], False)

    def test_native_build_and_default_run_agree_on_corpus(self):
        for rel in ("bootstrap/corpus/valid_subset.lore",
                    "bootstrap/corpus/ir_scalar.lore",
                    "bootstrap/corpus/contracts.lore",
                    "bootstrap/corpus/elf_aggregates.lore",
                    "bootstrap/corpus/bitwise.lore",
                    "bootstrap/stdlib/encoding.lore"):
            for mode in ("check", "ast", "canon", "typed", "ir"):
                native = run([self.stage0, mode, rel])
                cli = run([BIN, "run", "bootstrap/src/stage0.lore", mode, rel])
                self.assertEqual(native.returncode, 0, (mode, native.stderr))
                self.assertEqual(cli.returncode, 0, (mode, cli.stderr))
                self.assertEqual(native.stdout, cli.stdout, (rel, mode))

    def test_typed_ast_and_ir_lowering(self):
        rel = "bootstrap/corpus/ir_scalar.lore"
        typed = json.loads(run([self.stage0, "typed", rel]).stdout)
        self.assertEqual(typed["kind"], "bootstrap-checked-ast")
        expr_kinds = {"int", "str", "bool", "ident", "paren", "unary",
                      "binary", "call", "member", "index", "cast", "array"}

        def walk_expr(node):
            self.assertIn(node["kind"], expr_kinds)
            self.assertIsInstance(node["type"], str)
            self.assertTrue(node["type"])
            if node["kind"] == "call":
                self.assertIn(node["callee"]["role"],
                              {"fn", "builtin", "struct"})
            for key in ("expr", "left", "right", "base", "index", "value"):
                child = node.get(key)
                if isinstance(child, dict) and child.get("kind") in expr_kinds:
                    walk_expr(child)
            for child in node.get("args", []):
                walk_expr(child)
            for child in node.get("elems", []):
                walk_expr(child)

        def walk_block(stmts):
            for stmt in stmts:
                kind = stmt["kind"]
                if kind == "var":
                    walk_expr(stmt["init"])
                elif kind == "assign":
                    walk_expr(stmt["value"])
                    walk_expr(stmt["target"])
                elif kind == "expr":
                    walk_expr(stmt["expr"])
                elif kind == "return" and stmt["value"] is not None:
                    walk_expr(stmt["value"])
                elif kind == "if":
                    walk_expr(stmt["cond"])
                    walk_block(stmt["then"])
                    if stmt["else"] is not None:
                        walk_block(stmt["else"])
                elif kind == "while":
                    walk_expr(stmt["cond"])
                    walk_block(stmt["body"])

        for item in typed["items"]:
            if item["kind"] == "fn":
                self.assertIsInstance(item["returns"], str)
                for param in item["params"]:
                    self.assertIsInstance(param["type"], str)
                walk_block(item["body"])
            elif item["kind"] == "global":
                walk_expr(item["init"])

        ir = json.loads(run([self.stage0, "ir", rel]).stdout)
        self.assertEqual(ir["kind"], "bootstrap-ir")
        funcs = {it["name"]: it for it in ir["items"] if it["kind"] == "fn"}
        self.assertEqual(set(funcs), {"add", "main"})
        self.assertEqual(funcs["main"]["returns"], "i32")
        ops = [ins["op"] for ins in funcs["main"]["instrs"]]
        for required in ("label", "jz", "jmp", "call", "call_builtin",
                         "binary", "store_local", "ret"):
            self.assertIn(required, ops)

        labels = {}
        for name, fn in funcs.items():
            for pc, ins in enumerate(fn["instrs"]):
                if ins["op"] == "label":
                    labels[(name, ins["label"])] = pc

        def eval_bin(op, a, b):
            return {
                "add": lambda: a + b, "sub": lambda: a - b,
                "mul": lambda: a * b, "div": lambda: int(a / b),
                "mod": lambda: a - int(a / b) * b,
                "eq": lambda: a == b, "ne": lambda: a != b,
                "lt": lambda: a < b, "le": lambda: a <= b,
                "gt": lambda: a > b, "ge": lambda: a >= b,
            }[op]()

        def run_fn(name, args):
            fn = funcs[name]
            nslots = len(fn["params"]) + len(fn["locals"])
            slots = [0] * nslots
            for i, v in enumerate(args):
                slots[i] = v
            stack = []
            out = []
            pc = 0
            while pc < len(fn["instrs"]):
                ins = fn["instrs"][pc]
                op = ins["op"]
                if op == "label":
                    pass
                elif op == "const":
                    lit = ins["literal"]
                    if ins["type"] == "i32":
                        stack.append(int(lit, 0))
                    elif ins["type"] == "bool":
                        stack.append(lit == "true")
                    elif ins["type"] == "str":
                        stack.append(json.loads(lit))
                    else:
                        raise AssertionError(f"unsupported const type {ins['type']}")
                elif op == "load_local":
                    stack.append(slots[ins["slot"]])
                elif op == "store_local":
                    slots[ins["slot"]] = stack.pop()
                elif op == "addr_local":
                    stack.append(("slot", ins["slot"]))
                elif op == "addr_global":
                    stack.append(("global", ins["name"]))
                elif op == "store":
                    value = stack.pop()
                    target = stack.pop()
                    if target[0] == "slot":
                        slots[target[1]] = value
                    else:
                        raise AssertionError(f"unsupported store target {target}")
                elif op == "binary":
                    b = stack.pop()
                    a = stack.pop()
                    stack.append(eval_bin(ins["operator"], a, b))
                elif op == "jz":
                    cond = stack.pop()
                    if not cond:
                        pc = labels[(name, ins["label"])]
                        continue
                elif op == "jmp":
                    pc = labels[(name, ins["label"])]
                    continue
                elif op == "call":
                    cargs = [stack.pop() for _ in range(ins["args"])][::-1]
                    result = run_fn(ins["name"], cargs)
                    if ins["type"] == "i32":
                        value, call_out = result
                        self.assertEqual(call_out, "")
                        stack.append(value)
                elif op == "call_builtin":
                    cargs = [stack.pop() for _ in range(ins["args"])][::-1]
                    if ins["name"] == "print_str":
                        out.append(cargs[0])
                    elif ins["name"] == "print_nl":
                        out.append("\n")
                    else:
                        raise AssertionError(f"unsupported builtin {ins['name']}")
                elif op == "ret":
                    if ins["type"] == "void":
                        return out
                    return stack.pop(), "".join(out)
                else:
                    raise AssertionError(f"unsupported IR op {op}")
                pc += 1
            raise AssertionError(f"function {name} fell off end")
        self.assertEqual(run_fn("main", []), (0, "ok\n"))
        self.assertEqual(run_fn("add", [6, 3]), (10, ""))

    def test_valid_ownership_and_defer_fixtures(self):
        typed_expr_kinds = {"move", "borrow", "deref"}

        def walk_expr(node, seen):
            self.assertIsInstance(node, dict)
            if node.get("kind") in typed_expr_kinds:
                seen.add(node["kind"])
            for key in ("expr", "left", "right", "base", "index", "value"):
                child = node.get(key)
                if isinstance(child, dict) and "kind" in child:
                    walk_expr(child, seen)
            for child in node.get("args", []):
                walk_expr(child, seen)
            for child in node.get("elems", []):
                walk_expr(child, seen)

        def walk_block(stmts, seen, defer_bodies):
            for stmt in stmts:
                if stmt["kind"] == "var":
                    walk_expr(stmt["init"], seen)
                elif stmt["kind"] == "assign":
                    walk_expr(stmt["target"], seen)
                    walk_expr(stmt["value"], seen)
                elif stmt["kind"] == "expr":
                    walk_expr(stmt["expr"], seen)
                elif stmt["kind"] == "return" and stmt["value"] is not None:
                    walk_expr(stmt["value"], seen)
                elif stmt["kind"] == "if":
                    walk_expr(stmt["cond"], seen)
                    walk_block(stmt["then"], seen, defer_bodies)
                    if stmt["else"] is not None:
                        walk_block(stmt["else"], seen, defer_bodies)
                elif stmt["kind"] == "while":
                    walk_expr(stmt["cond"], seen)
                    walk_block(stmt["body"], seen, defer_bodies)
                elif stmt["kind"] == "defer":
                    defer_bodies.append(stmt["body"])
                    walk_block(stmt["body"], seen, defer_bodies)

        for name in ("valid_ownership.lore", "valid_defer.lore"):
            rel = f"tests/bootstrap/fixtures/{name}"
            check = run([self.stage0, "check", rel])
            self.assertEqual(check.returncode, 0, (name, check.stdout, check.stderr))
            self.assertEqual(json.loads(check.stdout),
                             {"schema_version": 1, "ok": True, "diagnostics": []})
            for mode in ("ast", "canon", "typed", "ir"):
                res = run([self.stage0, mode, rel])
                self.assertEqual(res.returncode, 0, (name, mode, res.stderr))
                if mode in ("typed", "ir"):
                    json.loads(res.stdout)

        rel = "tests/bootstrap/fixtures/valid_ownership.lore"
        typed = json.loads(run([self.stage0, "typed", rel]).stdout)
        seen = set()
        defer_bodies = []
        for item in typed["items"]:
            if item["kind"] == "fn":
                walk_block(item["body"], seen, defer_bodies)
        self.assertEqual(seen, typed_expr_kinds)
        self.assertEqual(len(defer_bodies), 1)
        take_fn = next(it for it in typed["items"]
                       if it["kind"] == "fn" and it["name"] == "take")
        self.assertEqual(take_fn["params"][0].get("move"), True)
        ir = json.loads(run([self.stage0, "ir", rel]).stdout)
        main_ir = next(it for it in ir["items"]
                       if it["kind"] == "fn" and it["name"] == "main")
        ops = [ins["op"] for ins in main_ir["instrs"]]
        for op in ("borrow", "view_get", "view_set", "call", "ret"):
            self.assertIn(op, ops)

        rel = "tests/bootstrap/fixtures/valid_defer.lore"
        typed = json.loads(run([self.stage0, "typed", rel]).stdout)
        defer_bodies = []
        for item in typed["items"]:
            if item["kind"] == "fn":
                seen = set()
                walk_block(item["body"], seen, defer_bodies)
        self.assertEqual(len(defer_bodies), 4)
        ir = json.loads(run([self.stage0, "ir", rel]).stdout)
        funcs = {it["name"]: it for it in ir["items"] if it["kind"] == "fn"}
        cleanup_lits = [ins["literal"] for ins in funcs["cleanup"]["instrs"]
                        if ins["op"] == "const"]
        self.assertEqual(cleanup_lits, ['"x"', '"b"', '"a"'])
        main_instrs = funcs["main"]["instrs"]
        first_ret = next(i for i, ins in enumerate(main_instrs)
                         if ins["op"] == "ret")
        reachable_lits = [ins["literal"] for ins in main_instrs[:first_ret + 1]
                          if ins["op"] == "const"]
        self.assertEqual(reachable_lits, ['"body"', '0', '"two"', '"one"'])

    def test_contract_typed_ast_ir_and_runtime_traps(self):
        rel = "tests/bootstrap/fixtures/valid_contracts.lore"
        check = run([self.stage0, "check", rel])
        self.assertEqual(check.returncode, 0, check.stdout + check.stderr)
        typed = json.loads(run([self.stage0, "typed", rel]).stdout)
        bump = next(it for it in typed["items"]
                    if it["kind"] == "fn" and it["name"] == "bump")
        self.assertEqual([c["kind"] for c in bump["contracts"]],
                         ["requires", "ensures", "ensures"])
        self.assertEqual(bump["contracts"][0]["expr"]["type"], "bool")
        result_ident = bump["contracts"][1]["expr"]["left"]
        self.assertEqual(result_ident["name"], "result")
        self.assertEqual(result_ident["type"], "i32")
        ir = json.loads(run([self.stage0, "ir", rel]).stdout)
        contract_ops = [
            ins for it in ir["items"] if it["kind"] == "fn"
            for ins in it["instrs"] if ins["op"] == "contract_check"
        ]
        kinds = [ins["kind"] for ins in contract_ops]
        for required in ("requires", "ensures", "assert"):
            self.assertIn(required, kinds)
        for ins in contract_ops:
            self.assertEqual(ins["type"], "void")
            self.assertIn("function", ins)
            self.assertIn("index", ins)

        value, out = run_bootstrap_ir(ir, "main", [])
        self.assertEqual((value, out), (0, ""))

        corpus_rel = "bootstrap/corpus/contracts.lore"
        corpus_ir = json.loads(run([self.stage0, "ir", corpus_rel]).stdout)
        value, out = run_bootstrap_ir(corpus_ir, "main", [])
        self.assertEqual((value, out), (0, "ok\n"))

        trap_ir = json.loads(run([self.stage0, "ir",
                                  "tests/bootstrap/fixtures/contract_trap.lore"]).stdout)
        for fn_name, args, kind in (
            ("requires_fail", [0], "requires"),
            ("ensures_fail", [1], "ensures"),
            ("assert_fail", [], "assert"),
        ):
            with self.assertRaises(BootstrapContractTrap) as ctx:
                run_bootstrap_ir(trap_ir, fn_name, args)
            trap = ctx.exception
            self.assertEqual(trap.code, "R0004")
            self.assertEqual(trap.kind, kind)
            self.assertEqual(trap.function, fn_name)
        self.assertEqual(run_bootstrap_ir(trap_ir, "requires_fail", [3])[0], 3)

    def compile_elf(self, rel: str, name: str):
        ir_res = run([self.stage0, "ir", rel])
        self.assertEqual(ir_res.returncode, 0, (rel, ir_res.stderr))
        ir_path = self.work / f"{name}.json"
        ir_path.write_bytes(ir_res.stdout)
        out1 = run([self.backend, ir_path])
        out2 = run([self.backend, ir_path])
        self.assertEqual(out1.returncode, 0, out1.stderr)
        self.assertEqual(out1.stderr, b"")
        self.assertEqual(out1.stdout, out2.stdout)
        return out1.stdout

    def test_elf_backend_executes_corpus_and_is_structural(self):
        expected = {
            "bootstrap/corpus/ir_scalar.lore": (b"ok\n", 0),
            "bootstrap/corpus/contracts.lore": (b"ok\n", 0),
            "bootstrap/corpus/elf_program.lore": (
                b"hello world\nstr-ok\nmath-ok\nloop-ok\n", 0),
            "bootstrap/corpus/elf_aggregates.lore": (b"agg-ok\n", 0),
            "bootstrap/corpus/valid_subset.lore": (b"", 46),
            "bootstrap/corpus/bitwise.lore": (b"bit-ok\n", 0),
        }
        for rel, (want_out, want_exit) in expected.items():
            data = (self.work1 / "elf" / rel).read_bytes()
            self.assertEqual(data[:4], b"\x7fELF")
            info = elf_emulator.parse_elf(data)
            self.assertEqual(info["machine"], 62)
            self.assertEqual(info["entry"], 0x4000B0)
            result = elf_emulator.run_elf(data)
            self.assertEqual(result["stdout"], want_out, rel)
            self.assertEqual(result["stderr"], b"", rel)
            self.assertEqual(result["exit"], want_exit, rel)
            self.assertIsNone(result["trap"], rel)
            # Independent recompile also yields byte-identical ELF.
            fresh = self.compile_elf(rel, "fresh_" + Path(rel).stem)
            self.assertEqual(fresh, data, rel)

    def test_elf_contract_and_assert_traps(self):
        cases = (
            ("tests/bootstrap/fixtures/contract_trap.lore", "R0004"),
            ("tests/bootstrap/fixtures/elf_assert_trap.lore", "R0004"),
            ("tests/bootstrap/fixtures/elf_ensures_trap.lore", "R0004"),
            ("tests/bootstrap/fixtures/elf_divzero_trap.lore", "R0003"),
        )
        for rel, code in cases:
            elf = self.compile_elf(rel, Path(rel).stem)
            result = elf_emulator.run_elf(elf)
            self.assertEqual(result["exit"], 101, rel)
            self.assertEqual(result["trap"], code, rel)
            self.assertEqual(result["stdout"], b"", rel)
            if code == "R0004":
                self.assertEqual(
                    result["stderr"],
                    b"lang: runtime error [R0004]: contract violation\n",
                    rel)
            else:
                self.assertEqual(
                    result["stderr"],
                    b"lang: runtime error [R0003]: divide by zero\n",
                    rel)

    def test_elf_bounds_and_view_traps(self):
        cases = (
            ("tests/bootstrap/fixtures/elf_bounds_trap.lore",
             "R0001", b"lang: runtime error [R0001]: bounds error\n"),
            ("tests/bootstrap/fixtures/elf_str_bounds_trap.lore",
             "R0001", b"lang: runtime error [R0001]: bounds error\n"),
        )
        for rel, code, message in cases:
            elf = self.compile_elf(rel, Path(rel).stem)
            result = elf_emulator.run_elf(elf)
            self.assertEqual(result["exit"], 101, rel)
            self.assertEqual(result["trap"], code, rel)
            self.assertEqual(result["stdout"], b"", rel)
            self.assertEqual(result["stderr"], message, rel)
        ir_path = FIXTURES / "elf_readonly_view.ir.json"
        out1 = run([self.backend, ir_path])
        out2 = run([self.backend, ir_path])
        self.assertEqual(out1.returncode, 0, out1.stderr)
        self.assertEqual(out1.stderr, b"")
        self.assertEqual(out1.stdout, out2.stdout)
        result = elf_emulator.run_elf(out1.stdout)
        self.assertEqual(result["exit"], 101)
        self.assertEqual(result["trap"], "R0008")
        self.assertEqual(result["stdout"], b"")
        self.assertEqual(
            result["stderr"],
            b"lang: runtime error [R0008]: mutation through read-only view\n")

    def test_elf_backend_fails_loud_on_unsupported_ir(self):
        # Malformed aggregate IR is rejected during validation before emission.
        ir_res = run([self.stage0, "ir",
                      "bootstrap/corpus/valid_subset.lore"])
        self.assertEqual(ir_res.returncode, 0, ir_res.stderr)
        bad = ir_res.stdout.replace(b'"field":"left"', b'"field":"missing"')
        self.assertNotEqual(bad, ir_res.stdout)
        ir_path = self.work / "bad_field.json"
        ir_path.write_bytes(bad)
        res = run([self.backend, ir_path])
        self.assertEqual(res.returncode, 1)
        self.assertEqual(res.stdout, b"")
        self.assertIn(b"E0200", res.stderr)
        self.assertIn(b"unknown field 'missing' on struct 'Pair'", res.stderr)
        # Unsupported builtin is rejected before any ELF bytes are printed.
        ir_path = FIXTURES / "elf_unsupported_builtin.ir.json"
        res = run([self.backend, ir_path])
        self.assertEqual(res.returncode, 1)
        self.assertEqual(res.stdout, b"")
        self.assertIn(b"E0200", res.stderr)
        self.assertIn(b"unsupported builtin 'os_spawn'", res.stderr)
        # Usage and missing-file errors are exit 2 with no stdout.
        res = run([self.backend])
        self.assertEqual(res.returncode, 2)
        self.assertIn(b"usage: backend_x64", res.stderr)
        res = run([self.backend, self.work / "does_not_exist.json"])
        self.assertEqual(res.returncode, 2)
        self.assertIn(b"cannot read file", res.stderr)
        self.assertEqual(res.stdout, b"")

    def test_stage1_compiler_and_dual_stdlib(self):
        r = self.receipt1
        sc = r["stage1_compiler"]
        self.assertEqual(sc["binaries"][0]["role"], "stage1_stage0")
        self.assertEqual(sc["binaries"][1]["role"], "stage1_backend")
        for b in sc["binaries"]:
            path = self.work1 / b["elf_path"]
            self.assertTrue(path.is_file(), path)
            data = path.read_bytes()
            self.assertEqual(len(data), b["elf_size"])
            info = elf_emulator.parse_elf(data)
            self.assertEqual(info["machine"], 62)
            self.assertEqual(info["phdrs"][0]["flags"], 5)
            self.assertEqual(info["phdrs"][1]["flags"], 6)
        # Native stage1 compiler emits the same artifacts as the pinned host
        # stage0 for the full self-source and corpus/module set.
        stage1_stage0 = self.work1 / "stage1_compiler" / "stage1_stage0.elf"
        stage1_backend = self.work1 / "stage1_compiler" / "stage1_backend.elf"
        rel = "bootstrap/corpus/ir_scalar.lore"
        expected_ir = (self.work1 / "stage0_ir" / rel).read_bytes()
        res = run([stage1_stage0, "ir", rel])
        self.assertEqual(res.returncode, 0, res.stderr)
        self.assertEqual(res.stdout, expected_ir)
        self.assertEqual(res.stderr, b"")
        ir_path = self.work / "stage1_ir_check.json"
        ir_path.write_bytes(res.stdout)
        res = run([stage1_backend, ir_path])
        self.assertEqual(res.returncode, 0, res.stderr)
        self.assertEqual(res.stdout, (self.work1 / "elf" / rel).read_bytes())
        # Dual stdlib: bootstrap-visible bundle ELF is independently emulated
        # and native-executed with exact output.
        bundle_elf = (self.work1 / "stage0_extra" /
                      "stdlib_encoding_bundle.elf").read_bytes()
        result = elf_emulator.run_elf(bundle_elf)
        self.assertEqual(result["stdout"], b"stdlib-ok\n")
        self.assertEqual(result["stderr"], b"")
        self.assertEqual(result["exit"], 0)
        self.assertIsNone(result["trap"])
        # Full stdlib files fail closed with deterministic registered codes and
        # identical stage1 diagnostics.
        for rel in ("stdlib/encoding.lore", "stdlib/core.lore"):
            a = run([self.stage0, "check", rel])
            b = run([stage1_stage0, "check", rel])
            self.assertEqual(a.returncode, 1, rel)
            self.assertEqual(b.returncode, 1, rel)
            self.assertEqual(a.stdout, b.stdout, rel)
            self.assertEqual(a.stderr, b"", rel)
            self.assertEqual(b.stderr, b"", rel)
            doc = json.loads(a.stdout)
            self.assertIs(doc["ok"], False)
            self.assertIn(doc["diagnostics"][0]["code"],
                          {"E0001", "E0002", "E0100", "E0200", "E0201",
                           "E0301", "E0302", "E0303", "E0304", "E0305"})
        # Compiled stage1 compiler error paths fail closed identically.
        bad_rel = "tests/bootstrap/fixtures/err_bitwise_type.lore"
        host_err = run([self.stage0, "check", bad_rel])
        s1_err = run([stage1_stage0, "check", bad_rel])
        self.assertEqual(host_err.returncode, 1)
        self.assertEqual(s1_err.returncode, 1)
        self.assertEqual(s1_err.stdout, host_err.stdout)
        self.assertEqual(s1_err.stderr, b"")
        bad_ir = FIXTURES / "elf_unsupported_builtin.ir.json"
        s1_backend_err = run([stage1_backend, bad_ir])
        self.assertEqual(s1_backend_err.returncode, 1)
        self.assertEqual(s1_backend_err.stdout, b"")
        self.assertIn(b"E0200", s1_backend_err.stderr)

    def test_lock_mismatch_fails_loud(self):
        # A temporary copy of the tree with a modified lock must fail before
        # building anything; run from a scratch cwd override would be heavier,
        # so verify the lock comparison function directly instead.
        sys.path.insert(0, str(ROOT / "scripts"))
        try:
            import bootstrap
        finally:
            sys.path.pop(0)
        lock = json.loads((ROOT / "bootstrap" / "stage0.lock.json").read_text())
        version = (ROOT / "VERSION").read_text().strip()
        self.assertEqual(bootstrap.verify_lock(lock, version), [])
        tampered = dict(lock)
        tampered["stdlib_digest_sha256"] = "0" * 64
        errors = bootstrap.verify_lock(tampered, version)
        self.assertEqual(len(errors), 1)
        self.assertIn("stdlib_digest_sha256", errors[0])


    def test_elf_backend_file_and_argv_builtins(self):
        rel = "tests/bootstrap/fixtures/valid_file_io.lore"
        elf = self.compile_elf(rel, "valid_file_io")
        result = elf_emulator.run_elf(
            elf, argv=["file_io", "/hello.txt"],
            files={"/hello.txt": b"hello"}, max_steps=5000000)
        self.assertEqual(result["exit"], 0)
        self.assertEqual(result["stdout"], b"hello\n")
        self.assertEqual(result["stderr"], b"")
        self.assertIsNone(result["trap"])

    def test_stage1_drivers_run_and_fail_loud(self):
        ast_driver = self.work1 / "stage1" / "stage1_driver.elf"
        elf_driver = self.work1 / "stage1" / "stage1_elf_driver.elf"
        ast_bytes = (self.work1 / "stage0_ast" /
                     "bootstrap/corpus/ir_scalar.lore").read_bytes()
        ir_bytes = (self.work1 / "stage0_ir" /
                    "bootstrap/corpus/ir_scalar.lore").read_bytes()
        elf_bytes = (self.work1 / "elf" /
                     "bootstrap/corpus/ir_scalar.lore").read_bytes()
        res = elf_emulator.run_elf(
            ast_driver.read_bytes(),
            argv=["stage1_driver", "ast", "/a.json"],
            files={"/a.json": ast_bytes},
            max_steps=20000000)
        self.assertEqual(res["exit"], 0)
        self.assertEqual(res["stderr"], b"")
        self.assertIsNone(res["trap"])
        self.assertTrue(res["stdout"].startswith(b"ast-ok bytes="))
        # Canonical JSON validation fails loudly on whitespace injection.
        bad_ast = ast_bytes.replace(b'","', b'", "', 1)
        res = elf_emulator.run_elf(
            ast_driver.read_bytes(),
            argv=["stage1_driver", "ast", "/bad.json"],
            files={"/bad.json": bad_ast},
            max_steps=20000000)
        self.assertEqual(res["exit"], 1)
        self.assertEqual(res["stdout"], b"")
        self.assertIn(b"stage1: error: ast is not canonical JSON", res["stderr"])
        # IR envelope mismatch and usage/missing-file errors.
        res = elf_emulator.run_elf(
            ast_driver.read_bytes(),
            argv=["stage1_driver", "ir", "/bad.json"],
            files={"/bad.json": ast_bytes},
            max_steps=20000000)
        self.assertEqual(res["exit"], 1)
        self.assertEqual(res["stdout"], b"")
        self.assertIn(b"ir canonical envelope prefix mismatch", res["stderr"])
        res = elf_emulator.run_elf(ast_driver.read_bytes(), argv=["stage1_driver"],
                                   max_steps=100000)
        self.assertEqual(res["exit"], 2)
        self.assertIn(b"usage: stage1_driver", res["stderr"])
        res = elf_emulator.run_elf(
            ast_driver.read_bytes(),
            argv=["stage1_driver", "ast", "/missing.json"],
            files={}, max_steps=100000)
        self.assertEqual(res["exit"], 1)
        self.assertIn(b"file not found", res["stderr"])
        # Driver-side fixpoint failure on two differing artifacts.
        res = elf_emulator.run_elf(
            ast_driver.read_bytes(),
            argv=["stage1_driver", "fixpoint", "ast", "/a", "/b"],
            files={"/a": ast_bytes, "/b": ir_bytes},
            max_steps=20000000)
        self.assertEqual(res["exit"], 1)
        self.assertEqual(res["stdout"], b"")
        self.assertIn(b"fixpoint mismatch", res["stderr"])
        # ELF driver validates and rejects a tampered W^X segment flag.
        res = elf_emulator.run_elf(
            elf_driver.read_bytes(),
            argv=["stage1_elf_driver", "elf", "/p.elf"],
            files={"/p.elf": elf_bytes},
            max_steps=20000000)
        self.assertEqual(res["exit"], 0)
        self.assertTrue(res["stdout"].startswith(b"elf-ok bytes="))
        tampered = bytearray(elf_bytes)
        tampered[68:72] = (7).to_bytes(4, "little")
        res = elf_emulator.run_elf(
            elf_driver.read_bytes(),
            argv=["stage1_elf_driver", "elf", "/p.elf"],
            files={"/p.elf": bytes(tampered)},
            max_steps=20000000)
        self.assertEqual(res["exit"], 1)
        self.assertEqual(res["stdout"], b"")
        self.assertIn(b"RX then RW", res["stderr"])
        res = elf_emulator.run_elf(elf_driver.read_bytes(),
                                   argv=["stage1_elf_driver"],
                                   max_steps=100000)
        self.assertEqual(res["exit"], 2)
        self.assertIn(b"usage: stage1_elf_driver", res["stderr"])


class BootstrapContractTrap(Exception):
    def __init__(self, ins):
        super().__init__(f"contract trap {ins['kind']} in {ins['function']}")
        self.code = "R0004"
        self.kind = ins["kind"]
        self.function = ins["function"]
        self.index = ins["index"]


def run_bootstrap_ir(ir_doc, entry, args):
    funcs = {it["name"]: it for it in ir_doc["items"] if it["kind"] == "fn"}

    def const_value(ins):
        lit = ins["literal"]
        if ins["type"] == "i32":
            return int(lit, 0)
        if ins["type"] == "bool":
            return lit == "true"
        if ins["type"] == "str":
            return json.loads(lit)
        raise AssertionError(f"unsupported const type {ins['type']}")

    globals_ = {}
    for it in ir_doc["items"]:
        if it["kind"] != "global":
            continue
        stack = []
        for ins in it["init"]:
            if ins["op"] == "const":
                stack.append(const_value(ins))
            else:
                raise AssertionError(f"unsupported global init op {ins['op']}")
        globals_[it["name"]] = stack[-1]

    def eval_bin(op, a, b):
        return {
            "add": lambda: a + b, "sub": lambda: a - b,
            "mul": lambda: a * b, "div": lambda: int(a / b),
            "mod": lambda: a - int(a / b) * b,
            "eq": lambda: a == b, "ne": lambda: a != b,
            "lt": lambda: a < b, "le": lambda: a <= b,
            "gt": lambda: a > b, "ge": lambda: a >= b,
        }[op]()

    def run_fn(name, fn_args):
        fn = funcs[name]
        nslots = len(fn["params"]) + len(fn["locals"])
        slots = [0] * nslots
        for i, value in enumerate(fn_args):
            slots[i] = value
        stack = []
        out = []
        labels = {}
        for pc, ins in enumerate(fn["instrs"]):
            if ins["op"] == "label":
                labels[ins["label"]] = pc
        pc = 0
        while pc < len(fn["instrs"]):
            ins = fn["instrs"][pc]
            op = ins["op"]
            if op == "label":
                pass
            elif op == "const":
                stack.append(const_value(ins))
            elif op == "load_local":
                stack.append(slots[ins["slot"]])
            elif op == "store_local":
                slots[ins["slot"]] = stack.pop()
            elif op == "load_global":
                stack.append(globals_[ins["name"]])
            elif op == "store_global":
                globals_[ins["name"]] = stack.pop()
            elif op == "binary":
                b = stack.pop()
                a = stack.pop()
                stack.append(eval_bin(ins["operator"], a, b))
            elif op == "unary":
                a = stack.pop()
                if ins["operator"] == "not":
                    stack.append(not a)
                elif ins["operator"] == "neg":
                    stack.append(-a)
                else:
                    raise AssertionError(f"unsupported unary {ins['operator']}")
            elif op == "contract_check":
                cond = stack.pop()
                if not cond:
                    raise BootstrapContractTrap(ins)
            elif op == "pop":
                stack.pop()
            elif op == "jz":
                cond = stack.pop()
                if not cond:
                    pc = labels[ins["label"]]
                    continue
            elif op == "jmp":
                pc = labels[ins["label"]]
                continue
            elif op == "call":
                cargs = [stack.pop() for _ in range(ins["args"])][::-1]
                result, call_out = run_fn(ins["name"], cargs)
                if call_out:
                    out.append(call_out)
                if ins["type"] != "void":
                    stack.append(result)
            elif op == "call_builtin":
                cargs = [stack.pop() for _ in range(ins["args"])][::-1]
                if ins["name"] == "print_str":
                    out.append(cargs[0])
                elif ins["name"] == "print_nl":
                    out.append("\n")
                else:
                    raise AssertionError(f"unsupported builtin {ins['name']}")
            elif op == "ret":
                if ins["type"] == "void":
                    return None, "".join(out)
                return stack.pop(), "".join(out)
            else:
                raise AssertionError(f"unsupported IR op {op}")
            pc += 1
        raise AssertionError(f"function {name} fell off end")

    return run_fn(entry, args)


if __name__ == "__main__":
    unittest.main(verbosity=2)
