#!/usr/bin/env python3
"""Stdlib typecheck/ownership/execution tests for the Lang scaffold.

Run from anywhere with:

    python3 tests/stdlib/test_stdlib.py

Execution tests import namespaced stdlib modules (`import std::math;`,
`math::gcd_i32(...)`) and run the drivers through both the VM and the native
build pipeline. The standalone `idioms_*.lore` programs are run directly as
single-module programs.
"""

import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
LANG_DIR = HERE.parent.parent
BIN = LANG_DIR / "build" / "lang"
STDLIB = LANG_DIR / "stdlib"
TESTS = HERE

TMP_ROOT = "/tmp/opencode"


def run_lang(*args):
    return subprocess.run(
        [str(BIN), *map(str, args)],
        cwd=str(LANG_DIR),
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
    )


def make_temp_dir():
    base = TMP_ROOT if os.path.isdir(TMP_ROOT) else None
    return tempfile.TemporaryDirectory(prefix="lang-stdlib-", dir=base)


class StdlibFilesTest(unittest.TestCase):
    def test_binary_exists(self):
        self.assertTrue(BIN.is_file(), f"missing built CLI: {BIN}")
        self.assertTrue(os.access(BIN, os.X_OK), f"CLI is not executable: {BIN}")

    def test_expected_modules_present(self):
        names = sorted(p.name for p in STDLIB.glob("*.lore"))
        self.assertEqual(
            names,
            [
                "blake3.lore",
                "collections.lore",
                "compress.lore",
                "core.lore",
                "crypto.lore",
                "csv.lore",
                "encoding.lore",
                "format.lore",
                "hash.lore",
                "io.lore",
                "json.lore",
                "math.lore",
                "os.lore",
                "prelude.lore",
                "proptest.lore",
                "regex.lore",
                "sync.lore",
                "tasks.lore",
                "testing.lore",
                "text.lore",
                "time.lore",
                "toml.lore",
                "unicode.lore",
            ],
        )

    def test_each_stdlib_file_checks_and_owns_clean(self):
        for path in sorted(STDLIB.glob("*.lore")):
            with self.subTest(module=path.name):
                chk = run_lang("check", path)
                self.assertEqual(
                    chk.returncode,
                    0,
                    f"check failed for {path.name}:\n{chk.stdout}{chk.stderr}",
                )
                own = run_lang("own", path)
                self.assertEqual(
                    own.returncode,
                    0,
                    f"own failed for {path.name}:\n{own.stdout}{own.stderr}",
                )


class StdlibExecutionTest(unittest.TestCase):
    # module -> (driver file, expected stdout, expected process exit code)
    DRIVERS = {
        "prelude": ("driver_prelude.lore", "4\ntrue\nfalse\n", 0),
        "core": (
            "driver_core.lore",
            "10\n20\n4294967295\n18446744073709551615\n",
            0,
        ),
        "math": ("driver_math.lore", "6\n42\n1024\n24\n1000\ntrue\n", 0),
        "text": ("driver_text.lore", "5\ntrue\ntrue\n", 0),
        "collections": ("driver_collections.lore", "12\n11\n25\ntrue\n", 0),
        "io": (
            "driver_io.lore",
            'ab\nline\n42\n-7\n9\n10\ntrue\n8\n3\nfalse\nx=7\ntrue\nx=7\ntrue8\ntrue\none\n5\n-42 99\ntrue\nlast\ntrue\ntrue\n-1\ntrue\n-42\n5\nfalse\n',
            0,
        ),
        "testing": ("driver_testing.lore", "testing-ok\n", 0),
        "format": (
            "driver_format.lore",
            "0\n-2147483648\n-9223372036854775808\n18446744073709551615\n"
            "4294967295\n0000beef\n0000000000000000\nab\ntruefalse\n"
            "00042\na-b\n",
            0,
        ),
        "hash": (
            "driver_hash.lore",
            '811c9dc5\ne40c292c\nbf9cf968\n1a47e90b\naf63dc4c8601ec8c\n85944171f73967e8\n00001505\nfde460be\ncbf43926\n11e60398\ntrue\n8618312879776256743\n3582672807\n193485963\n3421780262\n436929629\ntrue\n',
            0,
        ),
        "encoding": (
            "driver_encoding.lore",
            "486921\n\n15\n-1\n-1\n66\ntrue\nfalse\nfalse\n"
            "SGkh\nTWFu\nTWE=\nTQ==\nHi!\ntrue\nfalse\n"
            "a%20b%2Fc%3Fd%3De%26f~\na b/c?d=e&f~\nfalse\ntrue\n"
            "Hi\n3\n",
            0,
        ),
        "crypto": (
            "driver_crypto.lore",
            "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855\n"
            "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad\n"
            "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1\n"
            "true\n"
            "f7bc83f430538424b13298e6aa6fb143ef4d59a14946175997479dbc2d1a3cd8\n"
            "36513f3430b514e4a3f6cbee14a858f04bdeff3691a21ceb0da7a94cf64c870f\n",
            0,
        ),
        "json": (
            "driver_json.lore",
            "true\nfalse\nfalse\ntrue\nfalse\n7\n"
            "{\"a\":[1,2],\"b\":\"x y\"}\n"
            "\"a\\\"b\\\\c\\n\"\n"
            "{\"name\":\"a\\\"b\\n\",\"n\":-7}\n"
            "[true,null,123]\n",
            0,
        ),
        "csv": (
            "driver_csv.lore",
            "2\n2\n1,2\n3\nb,c\nb\"c\na,b\n"
            "a,\"b,c\",\"d\"\"e\"\nplain,\"q\"\"q\"\n",
            0,
        ),
        "regex": (
            "driver_regex.lore",
            "true\nfalse\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\nfalse\n",
            0,
        ),
        "containers": (
            "driver_containers.lore",
            "3\n60\n1\n-1\n30,10\n2\nfalse\ntrue\n3\n71\n300\ntrue\nfalse\n2\n44\n3\ntrue\nfalse\n2\n3\n10000000004\n1\nfalse\n9999999997\ntrue\n3\n15\n9\n77\n1\nfalse\n2\n2\n3\ntrue\nfalse\n2\n33\n-1\n-1\n",
            0,
        ),
        "unicode": (
            "driver_unicode.lore",
            "true\n5\n233\nf09f9880\nfalse\nfalse\n\u00e9llo\nABC\u00e9\nabc\n-1\nhi\nbcd\n2\n4\n\nU+00E9\n-1\n0\n1\n1\n\u00e0\u00e9\n\u00c9\ntrue\ntrue\ntrue\n1\n2\n3\n1\n1\n-1\n3\ne\u0301\nx\ntrue\n5\n1\n3\n4\n0\ntrue\nfalse\n\u00c9lan\naBc1\ne\u0301\n",
            0,
        ),
        "float": (
            "driver_float.lore",
            "0.0\n3.0\n-3.5\n0.1\n3.141592653\n1e20\n1.5e-10\nnan\n"
            "3.14\n2.35\n-0.500\n7\ntrue\ntrue\n",
            0,
        ),
        "compress": (
            "driver_compress.lore",
            "fa61fe62fe630064\naaaaaaabbbcccd\ntrue\ntrue\ntrue\ntrue\ntrue\nfalse\nfalse\n-30\n0\ntrue\ntrue\ntrue\nfalse\nabracadabra abracadabra abracadabra\n0200000002610200\n-17\ncb48cdc9c957c024cbf38b7252904900\ntrue\ntrue\ntrue\ntrue\ntrue\nhello hello hello hello world world world\ntrue\ntrue\nhello hello hello hello world world world\nfalse\nfalse\n",
            0,
        ),
        "blake3": (
            "driver_blake3.lore",
            "af1349b9f5f9a1a6a0404dea36dcc9499bcb25c9adc112b7cc9a93cae41f3262\n6437b3ac38465133ffb63b75273a8db548c558465d79db03fd359c6cd5bd9d85\ntrue\ntrue\ntrue\ntrue\n3d1403ef9b0c80dfc220a5998b99af37862a2b9d941a9805af801f5bef52cea7\ntrue\n6437b3ac38465133ffb63b75273a8db548c558465d79db03fd359c6cd5bd9d85\ntrue\n",
            0,
        ),
        "toml": (
            "driver_toml.lore",
            "true\nfalse\nfalse\nfalse\ntrue\nfalse\nlore\n1000\n"
            "true\n[1, 2, 3]\nlocalhost\n8080\n1\nserver\na\nb\u00e9\n"
            "\"a b\" = \"q\\\"x\"\n\nn = -7\n\n[t]\n\n"
            "[\"x\", \"y\"]\n-9223372036854775808\n",
            0,
        ),
        "proptest": (
            "driver_proptest.lore",
            "bdd732262feb6e95\ntrue\ntrue\ntrue\nchecks=64 failures=0\n"
            "1\n100\n3\n0\n8\ntrue\n",
            0,
        ),
        "time": (
            "driver_time.lore",
            "true\nfalse\n29\n61\n1970-01-01\n2024-02-29\n4\n4\n1970-01-01T00:00:00Z\n1969-12-31T23:59:59Z\n2024-02-29T00:00:00Z\n1969-12-31\n2000/3\n23\ntrue\ntrue\n0\n1709210096\ntrue\ntrue\n",
            0,
        ),
        "os": (
            "driver_os.lore",
            "true\ntrue\ntrue\ntrue\ntrue\ntrue\n9\ntrue\nhello os!\n0\nfalse\ntrue\ntrue\ntrue\n",
            0,
        ),
        "os_exit": ("driver_os_exit.lore", "before-exit\n", 7),
    }

    def test_namespaced_drivers_vm(self):
        for module, (driver_name, expected_out, expected_rc) in self.DRIVERS.items():
            with self.subTest(module=module):
                driver = TESTS / driver_name
                proc = run_lang("run", driver)
                self.assertEqual(
                    proc.returncode,
                    expected_rc,
                    f"run failed for {module}:\n{proc.stdout}{proc.stderr}",
                )
                self.assertEqual(proc.stdout, expected_out)

    def test_zlib_interop_with_python(self):
        import zlib

        text = "hello hello hello hello world world world"
        src = (
            "import std::compress;\n"
            "import std::encoding;\n"
            "fn main() -> i32 {\n"
            '  print_str(encoding::hex_encode(compress::zlib_compress("' + text + '")));\n'
            "  print_nl();\n"
            "  return 0;\n"
            "}\n"
        )
        with make_temp_dir() as tmp:
            path = Path(tmp) / "zlib_emit.lore"
            path.write_text(src, encoding="utf-8")
            proc = run_lang("run", path)
            self.assertEqual(proc.returncode, 0, proc.stderr)
            self.assertEqual(zlib.decompress(bytes.fromhex(proc.stdout.strip())),
                             text.encode())

            pyz = zlib.compress(text.encode(), 0)
            esc = "".join(f"\\x{b:02x}" for b in pyz)
            dec = (
                "import std::compress;\n"
                "fn main() -> i32 {\n"
                f'  str pyz = "{esc}";\n'
                "  print_bool(compress::zlib_is_valid(pyz));\n"
                "  print_nl();\n"
                "  print_str(compress::zlib_decompress(pyz));\n"
                "  print_nl();\n"
                "  return 0;\n"
                "}\n"
            )
            dpath = Path(tmp) / "zlib_dec.lore"
            dpath.write_text(dec, encoding="utf-8")
            dproc = run_lang("run", dpath)
            self.assertEqual(dproc.returncode, 0, dproc.stderr)
            self.assertEqual(dproc.stdout, "true\n" + text + "\n")

    def test_namespaced_drivers_build(self):
        # Every stdlib module is native-buildable, including core/collections
        # array-returning helpers (fixed-size array returns landed).
        buildable = ["math", "text", "io", "prelude", "testing",
                     "core", "collections", "format", "hash", "encoding",
                     "containers", "crypto", "json", "csv", "regex",
                     "unicode", "float", "compress", "blake3", "toml",
                     "proptest", "time", "os", "os_exit"]
        with make_temp_dir() as tmp:
            for module in buildable:
                driver_name, expected_out, expected_rc = self.DRIVERS[module]
                with self.subTest(module=module):
                    exe = Path(tmp) / f"{module}_driver"
                    bld = run_lang("build", TESTS / driver_name, "-o", exe)
                    self.assertEqual(
                        bld.returncode,
                        0,
                        f"build failed for {module}:\n{bld.stdout}{bld.stderr}",
                    )
                    proc = subprocess.run(
                        [str(exe)],
                        text=True,
                        stdout=subprocess.PIPE,
                        stderr=subprocess.PIPE,
                    )
                    self.assertEqual(proc.returncode, expected_rc)
                    self.assertEqual(proc.stdout, expected_out)

            # Importing core must not require lowering unrelated functions.
            core_driver = Path(tmp) / "core_min.lore"
            core_driver.write_text(
                "import std::core;\n"
                "fn main() -> i32 { return core::min_i32(7, 3); }\n",
                encoding="utf-8",
            )
            exe = Path(tmp) / "core_min"
            bld = run_lang("build", core_driver, "-o", exe)
            self.assertEqual(
                bld.returncode,
                0,
                f"build failed for core_min:\n{bld.stdout}{bld.stderr}",
            )
            proc = subprocess.run(
                [str(exe)], text=True, stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
            )
            self.assertEqual(proc.returncode, 3)

    def test_program_arguments_vm_and_native(self):
        with make_temp_dir() as tmp:
            src = Path(tmp) / "args.lore"
            src.write_text(
                "import std::os;\n"
                "import std::io;\n"
                "fn main() -> i32 {\n"
                "  io::write_i32_line(os::args_count());\n"
                "  io::write_line(os::arg(1));\n"
                "  io::write_line(os::arg(2));\n"
                "  io::write_line(os::arg(3));\n"
                "  return 0;\n"
                "}\n",
                encoding="utf-8",
            )
            args = ["alpha", "beta"]
            vm_run = subprocess.run(
                [str(BIN), "run", str(src), *args],
                cwd=str(LANG_DIR), text=True, stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
            )
            self.assertEqual(vm_run.returncode, 0, vm_run.stderr)
            self.assertEqual(vm_run.stdout, "3\nalpha\nbeta\n\n")
            exe = Path(tmp) / "args_bin"
            bld = run_lang("build", src, "-o", exe)
            self.assertEqual(bld.returncode, 0, f"{bld.stdout}{bld.stderr}")
            nat_run = subprocess.run(
                [str(exe), *args], text=True, stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
            )
            self.assertEqual(nat_run.returncode, 0, nat_run.stderr)
            self.assertEqual(nat_run.stdout, "3\nalpha\nbeta\n\n")

    def test_failing_assertion_exits_nonzero(self):
        proc = run_lang("run", TESTS / "driver_testing_fail.lore")
        self.assertNotEqual(proc.returncode, 0)
        self.assertIn("assertion failed", proc.stderr)


class ModuleLinkingTest(unittest.TestCase):
    def test_local_import_vm_and_build(self):
        with make_temp_dir() as tmp:
            root = Path(tmp)
            (root / "util.lore").write_text(
                "pub fn double(x: i32) -> i32 { return x * 2; }\n",
                encoding="utf-8",
            )
            (root / "dep.lore").write_text(
                "import util;\n"
                "pub fn quad(x: i32) -> i32 { return util::double(util::double(x)); }\n",
                encoding="utf-8",
            )
            main = root / "main.lore"
            main.write_text(
                "import dep;\n"
                "import std::io;\n"
                "fn main() -> i32 {\n"
                "  io::write_i32_line(dep::quad(4));\n"
                "  return 0;\n"
                "}\n",
                encoding="utf-8",
            )
            proc = run_lang("run", main)
            self.assertEqual(proc.returncode, 0, proc.stderr)
            self.assertEqual(proc.stdout, "16\n")

            exe = root / "main_bin"
            bld = run_lang("build", main, "-o", exe)
            self.assertEqual(bld.returncode, 0, f"{bld.stdout}{bld.stderr}")
            nproc = subprocess.run(
                [str(exe)], text=True, stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
            )
            self.assertEqual(nproc.returncode, 0)
            self.assertEqual(nproc.stdout, "16\n")

    def test_check_single_file_links_imports(self):
        for driver_name, _expected_out, _expected_rc in StdlibExecutionTest.DRIVERS.values():
            with self.subTest(module=driver_name):
                proc = run_lang("check", TESTS / driver_name, "--json")
                self.assertEqual(
                    proc.returncode,
                    0,
                    f"check failed for {driver_name}:\n{proc.stdout}{proc.stderr}",
                )

    def test_check_single_file_missing_and_cycle(self):
        with make_temp_dir() as tmp:
            root = Path(tmp)
            missing = root / "missing.lore"
            missing.write_text(
                "import nope::thing;\n"
                "fn main() -> i32 { return 0; }\n",
                encoding="utf-8",
            )
            proc = run_lang("check", missing, "--json")
            self.assertEqual(proc.returncode, 1)
            self.assertIn("E0341", proc.stdout)

            (root / "a.lore").write_text(
                "import b;\nfn main() -> i32 { return 0; }\n",
                encoding="utf-8",
            )
            (root / "b.lore").write_text(
                "import a;\nfn helper() -> i32 { return 1; }\n",
                encoding="utf-8",
            )
            proc = run_lang("check", root / "a.lore", "--json")
            self.assertEqual(proc.returncode, 1)
            self.assertIn("E0340", proc.stdout)

    def test_missing_import_and_cycle_diagnostics(self):
        with make_temp_dir() as tmp:
            root = Path(tmp)
            missing = root / "missing.lore"
            missing.write_text(
                "import std::does_not_exist;\n"
                "fn main() -> i32 { return 0; }\n",
                encoding="utf-8",
            )
            proc = run_lang("run", missing)
            self.assertEqual(proc.returncode, 1)
            self.assertIn("E0341", proc.stderr)

            (root / "a.lore").write_text(
                "import b;\nfn main() -> i32 { return 0; }\n",
                encoding="utf-8",
            )
            (root / "b.lore").write_text(
                "import a;\nfn helper() -> i32 { return 1; }\n",
                encoding="utf-8",
            )
            proc = run_lang("run", root / "a.lore")
            self.assertEqual(proc.returncode, 1)
            self.assertIn("E0340", proc.stderr)


class LanguageFeatureTest(unittest.TestCase):
    def test_casts_unchecked_and_keyword_cleanup(self):
        src = (
            'extern "lang" fn print_i32(x: i32);\n'
            'extern "lang" fn print_i64(x: i64);\n'
            'extern "lang" fn print_nl();\n'
            'fn helper() needs { Clock, Fs } { return; }\n'
            'fn main() -> i32 needs { Clock, Fs } {\n'
            '  helper();\n'
            '  i32 use = 7;\n'
            '  i32 needs = 3;\n'
            '  i32 provide = 1;\n'
            '  i64 big = (use as i64) + (needs as i64);\n'
            '  u8 byte = (provide as u8) + (44 as u8);\n'
            '  bool ok = (needs as i32) == 3;\n'
            '  f64 f = big as f64;\n'
            '  i32 back = f as i32;\n'
            '  unchecked "test-only justification" {\n'
            '    i32 x = back;\n'
            '    ok = ok && x == 10;\n'
            '  }\n'
            '  print_i64(big);\n'
            '  print_nl();\n'
            '  print_i32(byte as i32);\n'
            '  print_nl();\n'
            '  print_i32(ok as i32);\n'
            '  print_nl();\n'
            '  return 0;\n'
            '}\n'
        )
        expected = "10\n45\n1\n"
        with make_temp_dir() as tmp:
            path = Path(tmp) / "features.lore"
            path.write_text(src, encoding="utf-8")
            chk = run_lang("check", path)
            self.assertEqual(chk.returncode, 0, f"{chk.stdout}{chk.stderr}")
            own = run_lang("own", path)
            self.assertEqual(own.returncode, 0, f"{own.stdout}{own.stderr}")
            proc = run_lang("run", path)
            self.assertEqual(proc.returncode, 0, proc.stderr)
            self.assertEqual(proc.stdout, expected)
            exe = Path(tmp) / "features"
            bld = run_lang("build", path, "-o", exe)
            self.assertEqual(bld.returncode, 0, f"{bld.stdout}{bld.stderr}")
            nproc = subprocess.run(
                [str(exe)], text=True, stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
            )
            self.assertEqual(nproc.returncode, 0, nproc.stderr)
            self.assertEqual(nproc.stdout, expected)

    def test_builtin_type_cannot_be_redefined(self):
        with make_temp_dir() as tmp:
            path = Path(tmp) / "badtype.lore"
            path.write_text(
                "struct i32 { x: i32 }\n"
                "fn main() -> i32 { return 0; }\n",
                encoding="utf-8",
            )
            chk = run_lang("check", path)
            self.assertEqual(chk.returncode, 1)
            self.assertIn("E0100", chk.stdout + chk.stderr)


class StructConstructorTest(unittest.TestCase):
    def test_constructor_check_own_run_build(self):
        src = (
            "struct Point { x: i32, y: i32 }\n"
            "fn norm(p: Point) -> i32 { return p.x + p.y; }\n"
            "fn main() -> i32 {\n"
            "  Point p = Point(3, 4);\n"
            "  print_i32(norm(p));\n"
            "  print_nl();\n"
            "  return 0;\n"
            "}\n"
        )
        with make_temp_dir() as tmp:
            path = Path(tmp) / "ctor.lore"
            path.write_text(src, encoding="utf-8")
            chk = run_lang("check", path)
            self.assertEqual(chk.returncode, 0, f"{chk.stdout}{chk.stderr}")
            own = run_lang("own", path)
            self.assertEqual(own.returncode, 0, f"{own.stdout}{own.stderr}")
            proc = run_lang("run", path)
            self.assertEqual(proc.returncode, 0, proc.stderr)
            self.assertEqual(proc.stdout, "7\n")
            exe = Path(tmp) / "ctor"
            bld = run_lang("build", path, "-o", exe)
            self.assertEqual(bld.returncode, 0, f"{bld.stdout}{bld.stderr}")
            nproc = subprocess.run(
                [str(exe)], text=True, stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
            )
            self.assertEqual(nproc.returncode, 0, nproc.stderr)
            self.assertEqual(nproc.stdout, "7\n")

    def test_constructor_diagnostics(self):
        cases = [
            (
                "bad_arity.lore",
                "struct Point { x: i32, y: i32 }\n"
                "fn main() -> i32 { Point p = Point(1); return p.x; }\n",
                "E0201",
            ),
            (
                "bad_field.lore",
                "struct Point { x: i32, y: i32 }\n"
                "fn main() -> i32 { Point p = Point(1, true); return p.x; }\n",
                "E0200",
            ),
            (
                "enum_call.lore",
                "enum E { A, B }\n"
                "fn main() -> i32 { E e = E(1); return 0; }\n",
                "E0200",
            ),
        ]
        with make_temp_dir() as tmp:
            root = Path(tmp)
            for name, src, code in cases:
                with self.subTest(file=name):
                    path = root / name
                    path.write_text(src, encoding="utf-8")
                    chk = run_lang("check", path)
                    self.assertEqual(chk.returncode, 1)
                    self.assertIn(code, chk.stdout + chk.stderr)


class BuiltinPreludeSurfaceTest(unittest.TestCase):
    def test_check_accepts_undeclared_builtins(self):
        src = (
            "fn main() -> i32 {\n"
            "  i32 x = 1;\n"
            "  print_i32(x);\n"
            "  print_i64(x as i64);\n"
            "  print_u32(x as u32);\n"
            "  print_u64(x as u64);\n"
            "  print_bool(true);\n"
            "  print_nl();\n"
            "  eprint_str(\"e\");\n"
            "  eprint_nl();\n"
            "  assert(true);\n"
            "  usize n = str_len(\"abc\");\n"
            "  str s = str_concat(\"a\", \"b\");\n"
            "  return (n as i32) - 3 + (str_len(s) as i32) - 2;\n"
            "}\n"
        )
        with make_temp_dir() as tmp:
            path = Path(tmp) / "prelude_surface.lore"
            path.write_text(src, encoding="utf-8")
            chk = run_lang("check", path)
            self.assertEqual(chk.returncode, 0, f"{chk.stdout}{chk.stderr}")
            proc = run_lang("run", path)
            self.assertEqual(proc.returncode, 0, proc.stderr)
            self.assertEqual(proc.stdout, "1111true\n")
            self.assertIn("e", proc.stderr)

    def test_builtin_signature_errors(self):
        cases = [
            (
                "bad_arg.lore",
                'fn main() -> i32 { print_i32("x"); return 0; }\n',
                "E0200",
            ),
            (
                "bad_arity.lore",
                "fn main() -> i32 { print_nl(1); return 0; }\n",
                "E0201",
            ),
        ]
        with make_temp_dir() as tmp:
            root = Path(tmp)
            for name, src, code in cases:
                with self.subTest(file=name):
                    path = root / name
                    path.write_text(src, encoding="utf-8")
                    chk = run_lang("check", path)
                    self.assertEqual(chk.returncode, 1)
                    self.assertIn(code, chk.stdout + chk.stderr)


class IdiomsTest(unittest.TestCase):
    IDIOMS = {
        "idioms_loops_recursion.lore": ("55\n120\n43\n", 0, True),
        "idioms_arrays_strings.lore": ("30\n9\n37\n", 0, True),
        "idioms_enum_match.lore": ("10\n200\n", 0, True),
        "idioms_struct.lore": ("10\n14\n", 0, True),
    }

    def test_idioms(self):
        for name, (expected_out, expected_rc, check_clean) in self.IDIOMS.items():
            path = TESTS / name
            with self.subTest(file=name):
                if check_clean:
                    chk = run_lang("check", path)
                    self.assertEqual(
                        chk.returncode,
                        0,
                        f"check failed for {name}:\n{chk.stdout}{chk.stderr}",
                    )
                proc = run_lang("run", path)
                self.assertEqual(
                    proc.returncode,
                    expected_rc,
                    f"run failed for {name}:\n{proc.stdout}{proc.stderr}",
                )
                self.assertEqual(proc.stdout, expected_out)


if __name__ == "__main__":
    if not BIN.is_file():
        print(f"error: {BIN} not found; build the lang CLI first", file=sys.stderr)
        sys.exit(2)
    unittest.main(verbosity=2)
