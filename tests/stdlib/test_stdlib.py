#!/usr/bin/env python3
"""Stdlib typecheck/ownership/execution tests for the Lang scaffold.

Run from anywhere with:

    python3 tests/stdlib/test_stdlib.py

Execution tests import namespaced stdlib modules (`import std::math;`,
`math::gcd_i32(...)`) and run the drivers through both the VM and the native
build pipeline. The standalone `idioms_*.lore` programs are run directly as
single-module programs.
"""

import json
import os
import shutil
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


def vm_available():
    proc = run_lang("version", "--json")
    return bool(json.loads(proc.stdout).get("vm_available"))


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
                "http.lore",
                "io.lore",
                "json.lore",
                "math.lore",
                "net.lore",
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
                "verify.lore",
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

    def test_api_inventory_report_and_doc_sync(self):
        script = LANG_DIR / "scripts" / "stdlib-api-inventory.py"
        with make_temp_dir() as tmp:
            out1 = Path(tmp) / "inventory1.json"
            out2 = Path(tmp) / "inventory2.json"
            for out in (out1, out2):
                proc = subprocess.run(
                    [sys.executable, str(script), "--json", str(out)],
                    cwd=str(LANG_DIR),
                    text=True,
                    stdout=subprocess.PIPE,
                    stderr=subprocess.PIPE,
                )
                self.assertEqual(proc.returncode, 0, proc.stderr)
            self.assertEqual(out1.read_bytes(), out2.read_bytes())
            report = json.loads(out1.read_text(encoding="utf-8"))
        scan = report["scan"]
        entries = report["entries"]
        self.assertEqual(report["schema_version"], 1)
        self.assertEqual(scan["matched_suffixed"], len(entries))
        deprecated = [e for e in entries if e["status"] == "deprecated"]
        active = [e for e in entries if e["status"] == "active-justified"]
        self.assertEqual(scan["deprecated_wrappers"], len(deprecated))
        self.assertEqual(scan["active_justified"], len(active))
        self.assertEqual(len(deprecated) + len(active), len(entries))
        ids = [(e["module"], e["name"]) for e in entries]
        self.assertEqual(len(ids), len(set(ids)))
        for entry in entries:
            self.assertTrue(entry["justification"])
            self.assertIn(entry["kind"], ("width", "arity", "width+arity"))
            if entry["status"] == "deprecated":
                self.assertEqual(entry["category"], "deprecated-wrapper")
                self.assertTrue(entry["migration"])
            else:
                self.assertNotEqual(entry["category"], "deprecated-wrapper")
                self.assertIsNone(entry["migration"])
        check = subprocess.run(
            [sys.executable, str(script), "--check-doc",
             str(LANG_DIR / "docs" / "stdlib.md")],
            cwd=str(LANG_DIR),
            text=True,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
        )
        self.assertEqual(check.returncode, 0, check.stderr)


class StdlibExecutionTest(unittest.TestCase):
    # module -> (driver file, expected stdout, expected process exit code)
    DRIVERS = {
        "prelude": ("driver_prelude.lore", "4\ntrue\nfalse\n", 0),
        "prelude_combinators": ("driver_prelude_combinators.lore", "d1|t2d24\ntrue\nfalse\n12\n11\n8\n5\ncb\n", 0),
        "core": (
            "driver_core.lore",
            "10\n20\n4294967295\n18446744073709551615\n",
            0,
        ),
        "math": ("driver_math.lore", "6\n42\n1024\n24\n1000\ntrue\n", 0),
        "text": ("driver_text.lore", "5\ntrue\ntrue\n", 0),
        "collections": ("driver_collections.lore", "12\n11\n25\ntrue\n", 0),
        "heap_containers": ("driver_heap_containers.lore", "9\ntrue\n", 0),
        "generic_containers": (
            "driver_generic_containers.lore",
            "70\n5330\n763\ntrue\n",
            0,
        ),
        "hash_containers": (
            "driver_hash_containers.lore",
            "60\ntrue\nhash-containers-ok\n",
            0,
        ),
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
            "Hi\n3\n486921\n486921\nfalse\ntrue\nHi\nfalse\n\n"
            "a%20b\na%20b%2F\nfalse\ntrue\na b c\nfalse\n\n",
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
            "true\n""false\n""false\n"
            "true\n""false\n""7\n"
            "{\"a\":[1,2],\"b\":\"x y\"}\n""\"a\\\"b\\\\c\\n\"\n""{\"name\":\"a\\\"b\\n\",\"n\":-7}\n"
            "[true,null,123]\n""{\n""  \"a\": [\n"
            "    1,\n""    2\n""  ],\n"
            "  \"b\": {\n""    \"c\": true\n""  }\n"
            "}\n""[]\n""true\n"
            "true\n""61c3a9f09f98800a\n""false\n"
            "\\\"/\b\f""\n""\t\n"
            "true\n""0\n""53\n"
            "8\n""object\n""true\n"
            "false\n""true\n""5\n"
            "-2.5e+3\n""true\n""null\n"
            "780ac3a9\n""object\n""a\n"
            "-1\n""invalid\n""{\"a\":[1,-2.5e+3,true,null,\"x\\né\"],\"b\":{}}\n"
            "{\n""  \"a\": [\n""    1,\n"
            "    -2.5e+3,\n""    true,\n""    null,\n"
            "    \"x\\né\"\n""  ],\n""  \"b\": {}\n"
            "}\n""true\n""{\"a\":[1,-2.5e+3,true,null,\"x\\né\"],\"b\":{}}\n"
            "true\n""f09f9880\n""22f09f988022\n"
            "false\n""1\n""9\n"
            "syntax error\n""true\n""false\n"
            "5\n""7\n""4\n"
            "2\n""4\n""1\n"
            "2\n""0\n""6\n"
            "32\n""true\n""33\n"
            "true\n""[\"hi\",true,-7]\n""[\n"
            " \"hi\",\n"" true,\n"" -7\n"
            "]\n""true\n""{\"arr\":[\"hi\",true,-7],\"nil\":null}\n"
            "false\n""5\n""false\n"
            "9\n""false\n""3\n"
            "255\n""7\n""256\n"
            "1\n""65536\n""8\n"
            "65536\n",
            0,
        ),
        "csv": (
            "driver_csv.lore",
            "2\n2\n1,2\n3\nb,c\nb\"c\na,b\n"
            "a,\"b,c\",\"d\"\"e\"\nplain,\"q\"\"q\"\n"
            "2\na,\"b\nc\",d\nb\nc\nfalse\nb\nc\n1,2,3\ntrue\n",
            0,
        ),
        "regex": (
            "driver_regex.lore",
            'true\nfalse\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\nfalse\ntrue\ntrue\nfalse\ntrue\ntrue\n3\n5\nfalse\n-1\ntrue\n2\n2\n8\n2\n5\n5\n8\n3\n1\n1\n2\n1\n4\n3\n4\n0\n1\n1\n4\n-1\n0\ntrue\n7\n9\n1\ntrue\n3\n4\n2\ntrue\ntrue\ntrue\n1\n5\ntrue\nfalse\ntrue\ntrue\nfalse\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\n0\n0\ntrue\n0\ntrue\nfalse\ntrue\n1\n0\n1\n2\n1\n2\n0\n0\n2\nunsupported regex feature\n5\n0\n3\n1\n4\n45\nfalse\nfalse\n6\nfalse\n6\n',
            0,
        ),
        "containers": (
            "driver_containers.lore",
            "3\n60\n1\n-1\n30,10\n2\nfalse\ntrue\n3\n71\n300\ntrue\nfalse\n2\n44\n3\ntrue\nfalse\n2\n3\n10000000004\n1\nfalse\n9999999997\ntrue\n3\n15\n9\n77\n1\nfalse\n2\n2\n3\ntrue\nfalse\n2\n33\n-1\n-1\n",
            0,
        ),
        "unicode": (
            "driver_unicode.lore",
            "true\n5\n233\nf09f9880\nfalse\nfalse\n\u00e9llo\nABC\u00e9\nabc\n-1\nhi\nbcd\n2\n4\n\nU+00E9\n-1\n0\n1\n1\n\u00e0\u00e9\n\u00c9\ntrue\ntrue\ntrue\n1\n2\n3\n1\n1\n-1\n3\ne\u0301\nx\ntrue\n5\n1\n3\n4\n0\ntrue\nfalse\n\u00c9lan\naBc1\ne\u0301\nfalse\ntrue\n-1\n1\nfalse\n0\n",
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
            "fa61fe62fe630064\naaaaaaabbbcccd\ntrue\ntrue\ntrue\ntrue\ntrue\nfalse\nfalse\n-30\n0\ntrue\ntrue\ntrue\nfalse\nabracadabra abracadabra abracadabra\n0200000002610200\n-17\ncb48cdc9c957c024cbf38b7252904900\ntrue\ntrue\ntrue\ntrue\ntrue\nhello hello hello hello world world world\ntrue\ntrue\nhello hello hello hello world world world\nfalse\nfalse\ntrue\ntrue\n1f8b08000000000000ffcb48cdc9c9574026cbf38b72520026e65a8117000000\ntrue\nfalse\ntrue\noptional fields ok\ntrue\noptional fields ok\nfalse\nfalse\nfalse\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\nfalse\nfalse\nfalse\ntrue\nfirst second\nfalse\n3\nfalse\nfalse\ntrue\nthe quick brown fox jumps over the lazy dog again\nfalse\nfalse\n4\ntrue\ntrue\ntrue\ntrue\ntrue\nhello stream\nfalse\n2\ntrue\ntrue\ntrue\ntrue\nhello stream\n2\n",
            0,
        ),
        "compress_more": (
            "driver_compress_more.lore",
            "true\n2\ntrue\ntrue\ntrue\ntrue\n0\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\n1\n2\n1\ntrue\nabc\n3\n2\n4\ntrue\n",
            0,
        ),
        "compress_stream": (
            "driver_compress_stream.lore",
            "true\n59\ntrue\ntrue\n59\ntrue\ntrue\ntrue\n2\n2\n3\n5\n1\n"
            "true\n4\ntrue\n33\ntrue\ntrue\n3\n2\n1\ntrue\ntrue\ntrue\n1\n1\n2\n4\n",
            0,
        ),
        "blake3": (
            "driver_blake3.lore",
            "af1349b9f5f9a1a6a0404dea36dcc9499bcb25c9adc112b7cc9a93cae41f3262\n6437b3ac38465133ffb63b75273a8db548c558465d79db03fd359c6cd5bd9d85\ntrue\ntrue\ntrue\ntrue\n3d1403ef9b0c80dfc220a5998b99af37862a2b9d941a9805af801f5bef52cea7\ntrue\n6437b3ac38465133ffb63b75273a8db548c558465d79db03fd359c6cd5bd9d85\ntrue\n92b2b75604ed3c761f9d6f62392c8a9227ad0ea3f09573e783f1498a4ed60d26\n2cc39783c223154fea8dfb7c1b1660f2ac2dcbd1c1de8277b0b0dd39b7e50d7d\n357dc55de0c7e382c900fd6e320acc04146be01db6a8ce7210b7189bd664ea69\neffaa245f065fbf82ac186839a249707c3bddf6d3fdda22d1b95a3c970379bcb\n\nfalse\n",
            0,
        ),
        "blake3_more": (
            "driver_blake3_more.lore",
            "true\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\nfalse\ntrue\ntrue\ntrue\ntrue\ntrue\nfalse\ntrue\nfalse\n",
            0,
        ),
        "blake3_stream": (
            "driver_blake3_stream.lore",
            "af1349b9f5f9a1a6a0404dea36dcc9499bcb25c9adc112b7cc9a93cae41f3262\n6437b3ac38465133ffb63b75273a8db548c558465d79db03fd359c6cd5bd9d85\ntrue\ntrue\nfalse\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\nfalse\nfalse\n",
            0,
        ),
        "toml": (
            "driver_toml.lore",
            'true\nfalse\nfalse\ntrue\ntrue\nfalse\nlore\n1000\ntrue\n[1, 2, 3]\nlocalhost\n8080\n1\nserver\na\nbé\n"a b" = "q\\"x"\n\nn = -7\n\n[t]\n\n["x", "y"]\n-9223372036854775808\ntrue\n1.5\n-200.05\n-inf\nfalse\n1\n2\n3\n4\nfalse\ntrue\nfalse\nfalse\nfalse\ntrue\n1\n2\n[\n  1, # one\n  [3, 4],\n]\n{ k = 3, p = { z = "q" } }\ntrue\nfalse\nfalse\nfalse\nfalse\ntrue\ntrue\n2\n1\nb\n2\n5\ntrue\n1.5\n"b"\nfalse 4 2:1 6\nfalse 5 3:2 11\nfalse 6 2:1 6\nfalse 5 2:2 9\nfalse 2 1:7 6\nfalse 3 1:10 9\nfalse 1 1:7 6\nfalse 4 1:14 13\nfalse\ntrue\ntrue\nlore\n-7\n3.5\nlocalhost\n{x = 1, y = "z"}\n2\n2\n2\nitems\npi = 3.141592653\n\n{}\n{a = 1}\n[[t]]\n\n',
            0,
        ),
        "toml_more": (
            "driver_toml_more.lore",
            "true\nline1\nline2\nline3\nraw\\ntext\nquick brown\nabc\"\nabc''\n\nlead\nfalse\nfalse\nfalse\nfalse\nfalse 3 1:13 12\nfalse 3 1:5 4\nfalse 3 1:13 12\ntrue\n3735928559\n493\n165\n9223372036854775807\nfalse\nfalse 2 1:22 21\nfalse 2 1:7 6\nfalse 2 1:8 7\nfalse 2 1:7 6\nfalse 2 1:7 6\nfalse 2 1:9 8\n3735928559\n493\n5\n0\n0xff\n0o10\n0b101\n-1\ntrue\n3\n16\nq\n16\ntrue\n9\nfalse\nfalse\ntrue\nb\n4\n6\n0\n2\n1\n3\n5\n6\n7\n0\ntrue 2 3\n0\n2\n1\n0\n0\ntrue\ntrue\ntrue\ntrue\ntrue\n255\n8\n5\n-7\n",
            0,
        ),
        "json_stream": (
            "driver_json_stream.lore",
            'ok {"a":[1,-2.5e+3,true,null,"x\\né😀"],"b":{}}\nok {"a":[1,-2.5e+3,true,null,"x\\né😀"],"b":{}}\nok {"a":[1,-2.5e+3,true,null,"x\\né😀"],"b":{}}\nok {"a":[1,-2.5e+3,true,null,"x\\né😀"],"b":{}}\nok [1,2,{"k":"v"}]\nok true\nok false\nok null\nok 0\nok -0.25e-2\nok -0\nok "\\\\\\"/\\b\\f\\n\\r\\t"\nok []\ntrue\ntruefalse\ntrue\ntruetrue\ntrue7\ntrue{"a":1}\nerr 1@0\nerr 1@3\nerr 1@1\nerr 1@3\nerr 1@3\nerr 1@7\nerr 1@7\nerr 5@7\nerr 5@7\nerr 2@0\nerr 2@0\nerr 2@0\nerr 4@2\nerr 4@4\nerr 4@1\nerr 3@0\nerr 3@0\nerr 3@0\nerr 3@0\nerr 1@0\nerr 4@4\nerr 1@2\nerr 1@5\nok [[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[0]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]\nerr 6@32\ntrue0\n13\nfalse1\ntruetrue{"x":3}\nfalse48\ntrue\ntrue0\ntruehi\nfalse10\ntrue-42\ntrue9223372036854775807\nfalse12\n13\n13\ntrue18446744073709551615\n13\n12\ntruetrue\ntruefalse\ntrue0\n9\n9\n9\ntruex\n11\n11\n9\n9\n9\n11\n11\nmissing object key\nindex out of range\ninteger out of range\nnumber is not an integer\n55\n',
            0,
        ),
        "json_stream_large": (
            "driver_json_stream_large.lore",
            "true\ntrue\ntrue 65537 0\nfalse 8 65536\n",
            0,
        ),
        "toml_dom": (
            "driver_toml_dom.lore",
            "dom 152 3 42 7 1:6 4103\n",
            0,
        ),
        "toml_schema_grow": (
            "driver_toml_schema_grow.lore",
            "rec true 0  -1 0:0\n"
            "long false 5 a.b.name 17 3:8\n"
            "item false 3 items[1].code 61 6:8\n"
            "miss false 1 **.name -1 0:0\n"
            "map false 5 env.nested.V 32 4:5\n"
            "dtok true 0  -1 0:0\n"
            "frac false 3 t 4 1:5\n"
            "off false 3 t 4 1:5\n"
            "kind false 2 t 4 1:5\n"
            "bad false 7 t -1 0:0\n"
            "combo false 3 events[1].when 57 4:8\n",
            0,
        ),
        "toml_ast": (
            "driver_toml_ast.lore",
            'true\n0\ntable\n27\nlore\ntrue\ntable\n0x10\nlocalhost\n2\nb\neu\narray\n2\ny\n5\narray\n3\ntrue\ntrue\ninvalid\ntrue\nname = "lore"\ncount = 7\nratio = 1.5\nenabled = true\narr = [1, "two", { k = 3 }]\n[nested]\ndotted = 0x10\n[server]\nhost = "localhost"\ntags = ["a", "b"]\n[server.meta]\nregion = "eu"\n[[products]]\nname = "x"\n[[products.reviews]]\nstars = 5\n[[products]]\nname = "y"\ntrue\ntrue\ntruetrue\ntrue2true\ntruetruetruetruetruetruetruetruetruetruetrue1\n',
            0,
        ),
        "toml_schema": (
            "driver_toml_schema.lore",
            '16\ntrue 0 0 -1  -1 0:0\nfalse 1 0 0 missing -1 0:0\nfalse 2 0 0 name 7 1:8\nfalse 3 0 0 count 8 1:9\nfalse 4 0 0 name 7 1:8\nfalse 5 0 0 name 7 1:8\nfalse 4 0 0 tags 7 1:8\nfalse 5 0 0 tags 7 1:8\nfalse 3 0 0 products[0].reviews[0].stars 53 4:9\nfalse 2 0 0 products 11 1:12\nfalse 7 0 0 products[ -1 0:0\nfalse 6 2 -1  5 1:6\nfalse 6 4 -1  6 2:1\nfalse 6 6 -1  6 2:1\ntrue 0 0 -1  -1 0:0\ntrue 0 0 -1  -1 0:0\nfalse32\n',
            0,
        ),
        "csv_config": (
            "driver_csv_config.lore",
            'true/0/0/0/0\ntrue/0/0/0/0/false/a,"b,c","d""e"/\na|b,c|d"e\ntrue/0/16/0/0/false/"x\ny",z/\nx\ny|z\ntrue/0/24/0/0/true//\ntrue/0/0/0/0/false/a;\'b;c\';\'it\\\'s\'/\nb;c|it\'s\ntrue/0/17/0/0/false/x;\'y\\\'z\';q/\ny\'z|q\nfalse/4/3/1/4/true//\ntrue/0/0/0/0/false/"a\\"b""c",d/\na"b"c\nfalse/5/2/1/3/true//\nfalse/5/2/1/3/true//\nfalse/3/1/1/2/true//\ntrue/0/0/0/0/false/ok/\nfalse/4/6/2/4/true//\nfalse/2/8/2/5/true//\nfalse/6/3/1/4\ntrue/0/0/0/0\nfalse/7/3/1/4\nfalse/6/1/1/2\ntrue/0/0/0/0\nfalse/6/1/1/2\ntrue/0/8/0/0/false/1;Ada/id;name\nname|Ada\ntrue/0/14/0/0/false/2;Bob/id;name\ntrue/0/20/0/0/true//id;name\ntrue/0/11/0/0/true//col1,col2\ntrue/0/0/0/0/true//\nfalse/2/10/3/1/true//\nfalse/1/0/1/1/true//\nfalse/1/0/1/1\nfalse/1/0/1/1\nfalse/1/0/1/1\ntrue/0/0/0/0/false/a;b/\ntrue/0/4/0/0/false/c;d/\ntrue/0/7/0/0/false/v1,v2/h1,h2\ntrue/0/0/0/0\nb,c|d"e|line\nbreak\ntrue/0/0/0/0\nx;y|it\'s|multi\nline\n2000|2000|h1,h2\n',
            0,
        ),
        "csv_writer": (
            "driver_csv_writer.lore",
            'a,"b,c","d""e","line\\nbreak"\\nplain,\\n\n'
            'a,"b,c","d""e"\n13,10:\n17\ntrue\nempty-row-ok\n',
            0,
        ),
        "json_writer": (
            "driver_json_writer.lore",
            '{"a":[1,-2,true,null,"x\\n\\"é"],"nested":{"k":false},'
            '"big":18446744073709551615,"neg":-9223372036854775808,'
            '"num":-0.25e-2}\ntrue\n{\n  "x": [\n    1,\n    {\n'
            '      "y": true\n    }\n  ],\n  "z": []\n}\n{\n"a": 1\n}\n'
            '14\n14\n14\n6@32\n',
            0,
        ),
        "json_dom_limits": (
            "driver_json_dom_limits.lore",
            'true true false 15 3 1\nfalse 15 0\nfalse 15\nfalse 8 262144\ntrue 4096\n',
            0,
        ),
        "json_dom": (
            "driver_json_dom.lore",
            '9 true true\n65 301 11\n{"name":"lore","ok":true,"arr":["x",-0.0e+1,null,{"k":false}],"n":7,"nil":null}\n{"a":[1,-2.5e+3,true,false,null,"x\\né"],"b":{}}\n"😀"\ntrue true true true 6 32\n6 64 6 511 7 8\n15 16 8 262144\njson size limit exceeded\nmalformed UTF-8 in string\n2\n',
            0,
        ),
        "regex_more": (
            "driver_regex_more.lore",
            'true\ntrue\ntrue\n3 7 8 10\ntrue\ntrue\ntrue\n8@7\n1\n1\ntrue\ntrue\nfalse\ntrue\ntrue\ntrue\ntrue\n0@0\n0\n1\n1\n2\n0@0\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\n1@5\n0@0\n0\n5\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\nduplicate group name\n',
            0,
        ),
        "regex_unicode": (
            "driver_regex_unicode.lore",
            "true\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\n1@0\n1@0\n1@0\n1\n1\n1\n2@0\n1\n1\n5@0\n5\n1\n1\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\n",
            0,
        ),
        "toml_stream": (
            "driver_toml_stream.lore",
            'true\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\n10\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\n4103\n2:4097\ntrue\ntrue\ntrue\ntrue\ntrue\n',
            0,
        ),
        "toml_schema_ext": (
            "driver_toml_schema_ext.lore",
            'true 0 -1  -1 0:0\nfalse 11 0 color 8 1:9\nfalse 2 0 color 8 1:9\nfalse 7 0 color -1 0:0\nfalse 7 0 color -1 0:0\ntrue 0 -1  -1 0:0\nfalse 4 1 env.HOME 11 1:12\nfalse 5 0 env 6 1:7\nfalse 2 0 env 6 1:7\nfalse 2 1 env.HOME 11 1:12\ntrue 0 -1  -1 0:0\ntrue 0 -1  -1 0:0\nfalse 3 0 "*" 6 1:7\nfalse 1 0 "*" -1 0:0\ntrue 0 -1  -1 0:0\nfalse 10 0 m.Ab 9 2:6\nfalse 5 0 m.abcde 12 2:9\ntrue 0 -1  -1 0:0\ntrue 0 -1  -1 0:0\nfalse 2 0 dt 5 1:6\nfalse 2 0 dt 5 1:6\nfalse 7 0 dt -1 0:0\ntrue 0 -1  -1 0:0\nfalse 3 0 d 4 1:5\nfalse 3 0 d 4 1:5\nfalse 2 0 d 4 1:5\nfalse 7 0 d -1 0:0\nfalse 7 0 d -1 0:0\ntrue 0 -1  -1 0:0\ntrue 0 -1  -1 0:0\nfalse 12 -1 server.port 53 4:15\nfalse 6 -1  40 4:2\nfalse 4 1 name 7 1:8\nfalse 13 1 name -1 0:0\nfalse 14 0 0\ntrue 0 -1 1\ntrue 0 -1 1\ntrue 0 -1 2\ntrue 0 -1  -1 0:0\nfalse 3 0 n 4 1:5\ntrue 0 -1  -1 0:0\nfalse 3 1 n 4 1:5\nfalse 3 0 n 4 1:5\nfalse 14 0 0\nfalse 14 0 0\ntrue 0 -1 2\nfalse 14 0 0\nfalse 15 0 0\nb = 2\n[a]\ny = [true, false]\nz = 1\n[t1]\nx = 0x10\n[t2]\nk = "v"\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\n',
            0,
        ),
        "toml_schema_more": (
            "driver_toml_schema_more.lore",
            'true 0 0 -1  -1 0:0\n'
            'false 3 0 0 v 4 1:5\n'
            'false 3 0 0 v 4 1:5\n'
            'false 3 0 0 v 4 1:5\n'
            'false 3 0 0 v 4 1:5\n'
            'false 2 0 0 v 4 1:5\n'
            'true 0 0 -1  -1 0:0\n'
            'false 7 0 0 v -1 0:0\n'
            'false 7 0 0 v -1 0:0\n'
            'false 10 0 0 name 7 1:8\n'
            'true 0 0 -1  -1 0:0\n'
            'false 8 0 0 name 0 0:0\n'
            'false 8 0 0 name 0 0:0\n'
            'false 4 0 0 name 7 1:8\n'
            'false 5 0 0 name 7 1:8\n'
            'false 10 0 0 name 7 1:8\n'
            'false 9 0 0 val 6 1:7\n'
            'false 1 0 0 "missing.key" -1 0:0\n'
            'false 2 0 0 "a.b" 8 1:9\n'
            'true 0 0 -1  -1 0:0\n'
            'true 0 0 -1  -1 0:0\n'
            'false 10 0 0 "a.b".c 8 1:9\n'
            'true 0 0 -1  -1 0:0\n'
            'false 7 0 0 "unterminated -1 0:0\n'
            'false 7 0 0 a. -1 0:0\n'
            'false 7 0 0 a[1] -1 0:0\n'
            'false 7 0 0 a[]x -1 0:0\n'
            'false 7 0 0  -1 0:0\n',
            0,
        ),
        "proptest": (
            "driver_proptest.lore",
            'bdd732262feb6e95\ntrue\ntrue\ntrue\nchecks=64 failures=0\n1\n100\n3\n0\n8\ntrue\n-4767286540954276203\n10\n5\ntrue\n-25\nchecks=5 failures=3\n-3\n12\ntrue\n5\n10\nstart=100; try=50:accept; try=25:accept; try=13:accept; try=7:accept; try=4:reject; try=6:accept; try=3:reject; try=5:accept; try=3:reject; try=4:reject; final=5; steps=10\n-7\n42\n8\n0\ntrue\nseed=42 samples=8 checks=8 failures=0 first_failure_index=-1 first_failure_value=0 shrunk_value=5 shrink_steps=10 trace=start=100; try=50:accept; try=25:accept; try=13:accept; try=7:accept; try=4:reject; try=6:accept; try=3:reject; try=5:accept; try=3:reject; try=4:reject; final=5; steps=10\nseed=7 checks=64 failures=0\nseed=42 samples=8 checks=8 failures=1 first_failure_index=3 first_failure_value=-34 shrunk_value=5 shrink_steps=10 trace=start=100; try=50:accept; try=25:accept; try=13:accept; try=7:accept; try=4:reject; try=6:accept; try=3:reject; try=5:accept; try=3:reject; try=4:reject; final=5; steps=10\ntrue\n7\n',
            0,
        ),
        "proptest_more": (
            "driver_proptest_more.lore",
            'kind=1;lo=0;hi=0;min=0;max=0\nkind=2;lo=0;hi=255;min=0;max=0\nkind=3;lo=-16;hi=16;min=0;max=0\nkind=3;lo=10;hi=10;min=0;max=0\nkind=4;lo=0;hi=0;min=2;max=4\nkind=5;lo=0;hi=0;min=0;max=2\nkind=6;lo=7;hi=7;min=0;max=0\n1/bool\ninvalid\ntrue\n-16\n182\n0\n196\n2\ngk\n1\n4e\nsome:7,some:7,none,some:7,some:7,some:7,none,some:7,\n2:FT\n0,1,2,/done=true\n5:-2,-1,0,1,2,\ntrue/0\n4:none,some:7,some:8,some:9,\n13:,a,b,c,aa,ab,ac,ba,bb,bc,ca,cb,cc,\n50\nfalse\n50\nabc\n0\nfalse\nfalse/0\ntrue/1/42/3/input.x/5/range\n5/10\nok=false code=1 seed=42 sample_index=3 path=input.x value=5 shrunk=5 shrink_steps=10 trace=start=100; try=50:accept; try=25:accept; try=13:accept; try=7:accept; try=4:reject; try=6:accept; try=3:reject; try=5:accept; try=3:reject; try=4:reject; final=5; steps=10 detail=range\nfalse/2\nok=false code=2 seed=7 sample_index=2 path=xs value=9 shrunk=9 shrink_steps=0 trace= detail=bounds\ntrue/3/2\nfalsefalse\n',
            0,
        ),
        "verify": (
            "driver_verify.lore",
            '0/bounds/monotonic/linear/sorted/unique/map/vector/argument/contract\ntruefalsetrue\nok=true error=ok code=0 index=-1 left=0 right=0 detail=\nok=false error=bounds code=1 index=-1 left=0 right=1 detail=below-lo\nok=false error=bounds code=1 index=-1 left=9 right=5 detail=above-hi\nok=false error=argument code=8 index=-1 left=5 right=1 detail=empty-range\nok=true error=ok code=0 index=-1 left=0 right=0 detail=\nok=false error=bounds code=1 index=-1 left=11 right=9 detail=above-hi\nok=true error=ok code=0 index=-1 left=0 right=0 detail=\nok=false error=contract code=9 index=-1 left=0 right=0 detail=bad-detail\nok=true error=ok code=0 index=-1 left=0 right=0 detail=\nok=true error=ok code=0 index=-1 left=0 right=0 detail=\nok=false error=contract code=9 index=-1 left=1 right=0 detail=implication\nok=true error=ok code=0 index=-1 left=0 right=0 detail=\nok=false error=contract code=9 index=-1 left=4 right=5 detail=refinement\nok=true error=ok code=0 index=-1 left=0 right=0 detail=\nok=false error=contract code=9 index=-1 left=8 right=9 detail=refinement\nok=true error=ok code=0 index=-1 left=0 right=0 detail=\nok=false error=bounds code=1 index=1 left=9 right=8 detail=above-hi\nok=false error=argument code=8 index=-1 left=1 right=4 detail=arguments\nok=false error=argument code=8 index=-1 left=5 right=1 detail=arguments\nok=true error=ok code=0 index=-1 left=0 right=0 detail=\nok=true error=ok code=0 index=-1 left=0 right=0 detail=\nok=false error=monotonic code=2 index=2 left=3 right=2 detail=direction\nok=true error=ok code=0 index=-1 left=0 right=0 detail=\nok=false error=sorted code=4 index=1 left=4 right=3 detail=order\nok=false error=sorted code=4 index=2 left=2 right=1 detail=order\nok=true error=ok code=0 index=-1 left=0 right=0 detail=\nok=false error=unique code=5 index=2 left=1 right=1 detail=duplicate\nok=true error=ok code=0 index=-1 left=0 right=0 detail=\nok=false error=linear code=3 index=2 left=8 right=9 detail=step\nok=true error=ok code=0 index=-1 left=0 right=0 detail=\nok=false error=argument code=8 index=-1 left=-1 right=0 detail=negative-count\nok=true error=ok code=0 index=-1 left=0 right=0 detail=\nok=false error=bounds code=1 index=2 left=9 right=4 detail=above-hi\nok=true error=ok code=0 index=-1 left=0 right=0 detail=\nok=false error=monotonic code=2 index=3 left=9 right=4 detail=direction\nok=true error=ok code=0 index=-1 left=0 right=0 detail=\nok=false error=sorted code=4 index=3 left=9 right=4 detail=order\nok=true error=ok code=0 index=-1 left=0 right=0 detail=\nok=false error=unique code=5 index=2 left=1 right=1 detail=duplicate\nok=true error=ok code=0 index=-1 left=0 right=0 detail=\nok=false error=vector code=7 index=-1 left=99 right=0 detail=length\nok=true error=ok code=0 index=-1 left=0 right=0 detail=\nok=true error=ok code=0 index=-1 left=0 right=0 detail=\nok=true error=ok code=0 index=-1 left=0 right=0 detail=\nok=false error=map code=6 index=-1 left=1 right=0 detail=length-mismatch\nok=false error=map code=6 index=0 left=9 right=0 detail=state\nok=false error=map code=6 index=1 left=5 right=5 detail=duplicate-key\nok=true error=ok code=0 index=-1 left=0 right=0 detail=\nok=false error=map code=6 index=-1 left=1 right=0 detail=length-mismatch\nverify-ok\n',
            0,
        ),
        "time": (
            "driver_time.lore",
            "true\nfalse\n29\n61\n1970-01-01\n2024-02-29\n4\n4\n1970-01-01T00:00:00Z\n1969-12-31T23:59:59Z\n2024-02-29T00:00:00Z\n1969-12-31\n2000/3\n23\ntrue\ntrue\n0\n1709210096\ntrue\ntrue\n",
            0,
        ),
        "net_v6": (
            "driver_net_v6.lore",
            ':: => 0 ::\n::1 => 0 ::1\n0:0:0:0:0:0:0:0 => 0 ::\n2001:db8::1 => 0 2001:db8::1\n2001:0db8:0000:0000:0000:0000:0000:0001 => 0 2001:db8::1\n2001:db8:0:0:1:0:0:1 => 0 2001:db8::1:0:0:1\n2001:db8:0:0:0:1:0:0 => 0 2001:db8::1:0:0\nFE80::ABCD => 0 fe80::abcd\n1:2:3:4:5:6:7:8 => 0 1:2:3:4:5:6:7:8\n1:: => 0 1::\n::ffff:127.0.0.1 => 0 ::ffff:127.0.0.1\n::ffff:192.0.2.128 => 0 ::ffff:192.0.2.128\n::ffff:999.1.1.1 => -22\n1.2.3.4 => -22\n => -22\n: => -22\n::: => -22\n1::2::3 => -22\n1:2:3:4:5:6:7:8:9 => -22\n12345::1 => -22\n2001:db8::1:2:3:4:5:6 => -22\nlocalhost => -97\n[::1] => -97\nfe80::1%lo => -97\n-1:: => -97\n::1\n::\n::ffff:127.0.0.1\n0\ntrue\n-22\n-22\nfalse\n-22\n-22\n0\n0\ntrue\n-110\n-22\n-22\n-22\n0\ntrue\n10\n10\nhello-tcp6\n5\n5\npong6\n0\n0\n0\n0\ntrue\n4\n4\nudp6\n::1\ntrue\n5\nback6\n-22\n-7\n-22\n-22\n-110\n-22\n-22\n-7\n0\n0\n0\n0\n0\ntrue\n4\n4\ndual\n4\nback\n0\n0\n0\n0\n5\n5\nv4in6\n::ffff:127.0.0.1\n0\ntrue\n6\nreply4\n0\n0\n-22\n-22\n-22\n24\n234\n255\n-22\n0\n',
            0,
        ),
        "net": (
            "driver_net.lore",
            '0\ntrue\n127.0.0.1\n-22\n-22\n-97\n-97\n-22\n0\n-22\nfalse\ntrue\n-22\n0\n0\ntrue\n-110\n0\ntrue\n9\n9\nhello tcp\n4\n4\npong\n-22\n0\n0\n-22\n0\n0\ntrue\n8\n8\nudp ping\ntrue\ntrue\n8\n8\nudp pong\ntrue\ntrue\n-110\n-110\n-22\n-7\n0\n-22\n0\n0\n0\n',
            0,
        ),
        "net_unix_dns": (
            "driver_net_unix_dns.lore",
            "net-unix-dns-ok\n",
            0,
        ),
        "http": (
            "driver_http.lore",
            "http-ok\n",
            0,
        ),
        "os": (
            "driver_os.lore",
            "true\ntrue\ntrue\ntrue\ntrue\ntrue\n9\ntrue\nhello os!\n0\nfalse\ntrue\ntrue\ntrue\n",
            0,
        ),
        "os_fs": (
            "driver_os_fs.lore",
            '0\n-17\ntrue\nfalse\ntrue\n-2\n5\n6\n11\nhello world\n11\nhello world\n0\nfalse\nhello world\n1\nhello world!\n0\n-2\n-2\n-2\n-2\n-21\n7\n0\n0\nprocess-ok\n0\n-2\ntrue\n3\ntrue\n-22\ntrue\n137\n0\n0\nfalse\n-2\n',
            0,
        ),
        "os_fd": (
            "driver_os_fd.lore",
            '0\n-2\n-2\n-9\ntrue\n6\n2\n0\n-9\n0\n4\nabcd\n0\n2\ncd\n4\n0\n1\n4\n0\n-9\n0\n384\n0\n2\n0\n-17\n8\nfile.bin\n3\n1\n-22\n0\n0\n1\n0\n1\nnested\n-20\n-2\n-2\n0\ntrue\ntrue\n8\npipe-ok\n0\n-2\ntrue\ninput-data\n0\ntrue\n0\ntrue\ntrue\n0\ntrue\ntrue\n-22\ntrue\nerr\n0\n0\n1\n2\nio-ok\n6\n0\nfalse\n-22\n',
            0,
        ),
        "io_traits": (
            "driver_io_traits.lore",
            'false\n4\nabcd!\n\nabcd!\n6\n\n5\nfalse\n5\nx=7!\n\n2\n3\n42+ok\n42+ok\nA\n3\nB\n2\nC\nabc\n3\ntrue\nfalse\n6\n3\ndef\ntrue\nxy\nfalse\ntrue\ntrue\n\n0\n',
            0,
        ),
        "time_more": (
            "driver_time_more.lore",
            'true\nfalse\nfalse\ntrue\nfalse\ntrue\n0\n1709164800\n1969/12/31\n4\n4\nThu\n\n03:04:05\n+00:00\n+05:30\n-05:00\n1970-01-01T05:30:00+05:30\n1969-12-31T18:59:59-05:00\ntrue/2024/2/29\nfalse\nfalse\nfalse\nfalse\ntrue/2024/2/29/12/34/56\n1709210096\nfalse\nfalse\nfalse\n60\n1970-02-01\n7\ntrue\ntrue\ntrue\ntrue\n',
            0,
        ),
        "os_exit": ("driver_os_exit.lore", "before-exit\n", 7),
        "sync": (
            "driver_sync.lore",
            "true\n5\ntrue\n9\ntrue\n4\ntrue\n6\ntrue\n",
            0,
        ),
        "tasks": (
            "driver_tasks.lore",
            "42\n9000000001\ntrue\n",
            0,
        ),
        "regex_ext": (
            "driver_regex_ext.lore",
            'true\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\nfalse\n64\n1@3\n1@3\n1@6\n1@0\n0\ntrue\ntrue\n',
            0,
        ),
        "zstd_stream": (
            "driver_zstd_stream.lore",
            'true\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\n2\n5\n1\ntrue\n1\ntrue\n2\n',
            0,
        ),
        "csv_feed": (
            "driver_csv_feed.lore",
            'true\n|a,b\n1\ntrue\n|"c,d","e""f\ng\nh",i\n1\ntrue\n|last\n1\ntrue\nid,name|1,Ada\nid,name|2,"Bob\nJr"\nid,name\nid,name|3,Linus\n1\ntrue\ntrue\n0\ntrue\n|x;\'it\\\'s\';\'a\\nb\'\n|y;\'z\\\'q\';\n2\ntrue\n0\n|\n|\n2\n0\ntrue 2 1:5\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\n"a\\"b\\\\c","x"\n"line\nbreak"\ntrue"a\\"b\\\\c","x"|a"b\\c|x\ntrue\n"q""e\\\\s\\\\"\ntrue\ntrue\ntrue\ntrue\n',
            0,
        ),
        "toml_builder": (
            "driver_toml_builder.lore",
            'true\ntrue\ntrue\ndt = 2024-02-29T12:30:00Z\nf = 1.5\nitems = [{ k = "v" }, { k = 7 }, ["z"]]\nn = -42\nname = "lore"\nok = true\nxs = [1, 2, "x", 2.5, false, 07:30:00]\n[server]\nhost = "localhost"\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\na = 1\narr = [1, 2]\nb = "two"\ntrue\ntrue\ntrue\ntrue\ntrue 0 -1  -1 0:0\ntrue 0 -1  -1 0:0\nfalse 3 0 l 4 1:5\nfalse 3 0 l 4 1:5\nfalse 2 0 l 4 1:5\nfalse 2 0 l 4 1:5\nfalse 7 0 l -1 0:0\nfalse 7 0 t -1 0:0\ntrue 0 -1  -1 0:0\nfalse 3 0 t 4 1:5\nfalse 3 0 t 4 1:5\nfalse 2 0 t 4 1:5\ntrue\ntrue\n',
            0,
        ),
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

    def test_gzip_interop_with_python(self):
        import gzip
        import io

        text = "hello hello hello world"
        src = (
            "import std::compress;\n"
            "import std::encoding;\n"
            "fn main() -> i32 {\n"
            '  print_str(encoding::hex_encode(compress::gzip_compress("' + text + '")));\n'
            "  print_nl();\n"
            "  return 0;\n"
            "}\n"
        )
        with make_temp_dir() as tmp:
            path = Path(tmp) / "gzip_emit.lore"
            path.write_text(src, encoding="utf-8")
            proc = run_lang("run", path)
            self.assertEqual(proc.returncode, 0, proc.stderr)
            self.assertEqual(gzip.decompress(bytes.fromhex(proc.stdout.strip())),
                             text.encode())

            buf = io.BytesIO()
            with gzip.GzipFile(filename="name.txt", mode="wb", fileobj=buf,
                               mtime=0, compresslevel=0) as gz:
                gz.write(text.encode())
            named = buf.getvalue()
            stored = gzip.compress(text.encode(), compresslevel=0, mtime=0)

            def lore_bytes(data):
                return "".join(f"\\x{b:02x}" for b in data)

            dec = (
                "import std::compress;\n"
                "fn main() -> i32 {\n"
                f'  str named = "{lore_bytes(named)}";\n'
                f'  str stored = "{lore_bytes(stored)}";\n'
                "  print_bool(compress::gzip_is_valid(named));\n"
                "  print_nl();\n"
                "  print_str(compress::gzip_decompress(named));\n"
                "  print_nl();\n"
                "  print_bool(compress::gzip_is_valid(stored));\n"
                "  print_nl();\n"
                "  print_str(compress::gzip_decompress(stored));\n"
                "  print_nl();\n"
                "  return 0;\n"
                "}\n"
            )
            dpath = Path(tmp) / "gzip_dec.lore"
            dpath.write_text(dec, encoding="utf-8")
            dproc = run_lang("run", dpath)
            self.assertEqual(dproc.returncode, 0, dproc.stderr)
            self.assertEqual(dproc.stdout,
                             f"true\n{text}\ntrue\n{text}\n")

    def _run_lore_native(self, tmp, name, source):
        path = Path(tmp) / f"{name}.lore"
        path.write_text(source, encoding="utf-8")
        exe = Path(tmp) / name
        bld = run_lang("build", path, "-o", exe)
        self.assertEqual(bld.returncode, 0, f"build failed:\n{bld.stdout}{bld.stderr}")
        proc = subprocess.run(
            [str(exe)], text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE
        )
        self.assertEqual(proc.returncode, 0, f"run failed:\n{proc.stdout}{proc.stderr}")
        return proc.stdout

    def test_compress_dynamic_huffman_python_interop(self):
        import gzip
        import random
        import zlib

        def lore_bytes(data):
            return "".join(f"\\x{b:02x}" for b in data)

        rnd = random.Random(1)
        samples = [
            b"",
            b"a",
            b"abc",
            b"hello hello hello world world world",
            bytes(range(256)),
            bytes(rnd.randrange(32, 127) for _ in range(200)),
            (b"the quick brown fox jumps over the lazy dog. " * 7),
        ]
        decode_cases = []
        have_dynamic = False
        for data in samples:
            for level in (1, 6, 9):
                z = zlib.compress(data, level)
                if len(z) >= 3 and ((z[2] >> 1) & 3) == 2:
                    have_dynamic = True
                decode_cases.append(("z", z, data))
            g = gzip.compress(data, compresslevel=6, mtime=0)
            if len(g) >= 11 and ((g[10] >> 1) & 3) == 2:
                have_dynamic = True
            decode_cases.append(("g", g, data))
        for strategy in (zlib.Z_FIXED, zlib.Z_HUFFMAN_ONLY, zlib.Z_RLE):
            co = zlib.compressobj(9, zlib.DEFLATED, 15, 8, strategy)
            z = co.compress(samples[5]) + co.flush()
            decode_cases.append(("z", z, samples[5]))
        self.assertTrue(have_dynamic, "expected at least one dynamic Huffman vector")

        encode_data = [
            b"",
            b"aaaaaaaabbbcccd",
            b"hello hello hello world world world",
            bytes(range(256)),
            bytes(rnd.randrange(256) for _ in range(160)),
            b"the quick brown fox jumps over the lazy dog. " * 4,
        ]
        lines = [
            "import std::compress;",
            "import std::encoding;",
            "fn main() -> i32 {",
        ]
        for i, (kind, comp, _) in enumerate(decode_cases):
            lines.append(f'  str c{i} = "{lore_bytes(comp)}";')
            if kind == "z":
                lines.append(f"  print_bool(compress::zlib_is_valid(c{i}));")
                lines.append("  print_nl();")
                lines.append(f"  print_str(encoding::hex_encode(compress::zlib_decompress(c{i})));")
                lines.append("  print_nl();")
            else:
                lines.append(f"  print_bool(compress::gzip_is_valid(c{i}));")
                lines.append("  print_nl();")
                lines.append(f"  print_str(encoding::hex_encode(compress::gzip_decompress(c{i})));")
                lines.append("  print_nl();")
        for i, data in enumerate(encode_data):
            lines.append(f'  str d{i} = "{lore_bytes(data)}";')
            lines.append(f"  print_str(encoding::hex_encode(compress::deflate_dynamic_encode(d{i})));")
            lines.append("  print_nl();")
            lines.append(f"  print_str(encoding::hex_encode(compress::zlib_compress_dynamic(d{i})));")
            lines.append("  print_nl();")
            lines.append(f"  print_str(encoding::hex_encode(compress::gzip_compress_dynamic(d{i})));")
            lines.append("  print_nl();")
        lines.extend(["  return 0;", "}"])
        with make_temp_dir() as tmp:
            out = self._run_lore_native(
                tmp, "compress_dynamic", "\n".join(lines) + "\n"
            )
        got = out.splitlines()
        pos = 0
        for kind, comp, data in decode_cases:
            self.assertEqual(got[pos], "true", f"validity failed for {kind} {comp.hex()}")
            self.assertEqual(got[pos + 1], data.hex(), f"decode mismatch for {kind} {comp.hex()}")
            pos += 2
        for data in encode_data:
            raw = bytes.fromhex(got[pos])
            z = bytes.fromhex(got[pos + 1])
            g = bytes.fromhex(got[pos + 2])
            self.assertEqual((raw[0] >> 1) & 3, 2, "dynamic encoder did not emit BTYPE=10")
            raw_dec = zlib.decompressobj(-15)
            self.assertEqual(raw_dec.decompress(raw) + raw_dec.flush(), data)
            self.assertEqual(zlib.decompress(z), data)
            self.assertEqual(gzip.decompress(g), data)
            pos += 3
        self.assertEqual(pos, len(got))

    def test_compress_concat_gzip_and_malformed_errors(self):
        import gzip
        import io
        import zlib

        def lore_bytes(data):
            return "".join(f"\\x{b:02x}" for b in data)

        buf = io.BytesIO()
        with gzip.GzipFile(filename="part.txt", mode="wb", fileobj=buf, mtime=0) as gz:
            gz.write(b"first member")
        named = buf.getvalue()
        concat = named + gzip.compress(b"", mtime=0) + gzip.compress(b"last", mtime=0)
        single = gzip.compress(b"hello hello hello", mtime=0)
        z_ok = zlib.compress(b"hello hello hello", 9)

        bad_gz = {
            "bad_crc_second": concat[:-5] + bytes([concat[-5] ^ 0xff]) + concat[-4:],
            "bad_size_first": single[:-1] + bytes([single[-1] ^ 0xff]),
            "trunc_header": single[:5],
            "trunc_payload": single[:-10],
            "trunc_trailer": single[:-1],
            "trailing": single + b"x",
            "reserved_flag": single[:3] + bytes([single[3] | 0xe0]) + single[4:],
            "second_bad_header": named + b"\x1f\x8b\x08",
        }
        bad_z = {
            "bad_adler": z_ok[:-1] + bytes([z_ok[-1] ^ 0xff]),
            "trunc_z": z_ok[:-2],
            "trailing_z": z_ok + b"\x00",
            "bad_header": b"\x78\x00" + z_ok[2:],
        }
        z_dict = zlib.compressobj(6, zlib.DEFLATED, 15, 8, 0, b"dict")
        with_dict = z_dict.compress(b"dict payload") + z_dict.flush()
        bad_z["fdict_without_dict"] = with_dict

        raw_bad = [
            b"\x07",  # reserved BTYPE=3
            b"\x05\x00\x92\x04",  # oversubscribed code-length tree
            b"\x05\x00\x02\x24",  # repeat-previous code at index 0
            b"\x03",  # truncated fixed block before EOB
            b"\x01\x00\x00\x00\x00\x00",  # stored block LEN/NLEN mismatch
        ]
        lines = [
            "import std::compress;",
            "import std::encoding;",
            "fn main() -> i32 {",
            f'  str concat = "{lore_bytes(concat)}";',
            "  print_bool(compress::gzip_is_valid(concat));",
            "  print_nl();",
            "  print_str(encoding::hex_encode(compress::gzip_decompress(concat)));",
            "  print_nl();",
        ]
        for name, data in bad_gz.items():
            lines.append(f'  str g_{name} = "{lore_bytes(data)}";')
            lines.append(f"  print_bool(compress::gzip_is_valid(g_{name}));")
            lines.append("  print_nl();")
            lines.append(f"  print_bool(compress::gzip_decompress_checked(g_{name}).error != compress::COMPRESS_OK);")
            lines.append("  print_nl();")
        for name, data in bad_z.items():
            lines.append(f'  str z_{name} = "{lore_bytes(data)}";')
            lines.append(f"  print_bool(compress::zlib_is_valid(z_{name}));")
            lines.append("  print_nl();")
            lines.append(f"  print_bool(compress::zlib_decompress_checked(z_{name}).error != compress::COMPRESS_OK);")
            lines.append("  print_nl();")
        for i, data in enumerate(raw_bad):
            lines.append(f'  str r{i} = "{lore_bytes(data)}";')
            lines.append(f"  print_bool(compress::deflate_fixed_is_valid(r{i}));")
            lines.append("  print_nl();")
        lines.extend(["  return 0;", "}"])
        with make_temp_dir() as tmp:
            out = self._run_lore_native(
                tmp, "compress_malformed", "\n".join(lines) + "\n"
            )
        got = out.splitlines()
        self.assertEqual(got[0], "true")
        self.assertEqual(got[1], b"first memberlast".hex())
        pos = 2
        for _ in bad_gz:
            self.assertEqual(got[pos], "false")
            self.assertEqual(got[pos + 1], "true")
            pos += 2
        for _ in bad_z:
            self.assertEqual(got[pos], "false")
            self.assertEqual(got[pos + 1], "true")
            pos += 2
        for _ in raw_bad:
            self.assertEqual(got[pos], "false")
            pos += 1
        self.assertEqual(pos, len(got))

    def test_compress_preset_dictionary_and_streaming(self):
        import gzip
        import zlib

        def lore_bytes(data):
            return "".join(f"\\x{b:02x}" for b in data)

        dictionary = b"common prefix words: the quick brown fox jumps over "
        py_dict_co = zlib.compressobj(9, zlib.DEFLATED, 15, 8, 0, dictionary)
        py_dict_stream = py_dict_co.compress(
            b"the quick brown fox jumps over the lazy dog"
        ) + py_dict_co.flush()
        plain = b"hello streaming hello streaming hello"
        z_plain = zlib.compress(plain, 9)
        g_plain = gzip.compress(plain, compresslevel=9, mtime=0)
        cuts = [0, 1, 2, 5, len(z_plain) - 1, len(z_plain)]
        gc = [0, 1, 8, 10, len(g_plain) - 9, len(g_plain)]

        lines = [
            "import std::compress;",
            "import std::encoding;",
            "fn main() -> i32 {",
            f'  str dict = "{lore_bytes(dictionary)}";',
            f'  str py = "{lore_bytes(py_dict_stream)}";',
            "  print_bool(compress::zlib_is_valid_dict(py, dict));",
            "  print_nl();",
            "  print_str(encoding::hex_encode(compress::zlib_decompress_dict(py, dict)));",
            "  print_nl();",
            "  print_i32(compress::zlib_decompress_dict_checked(py, \"wrong\").error);",
            "  print_nl();",
            "  print_bool(compress::zlib_is_valid(py));",
            "  print_nl();",
            f'  str data = "{lore_bytes(b"the quick brown fox jumps over the lazy dog")}";',
            "  str zd = compress::zlib_compress_dict(data, dict);",
            "  print_bool(compress::zlib_is_valid_dict(zd, dict));",
            "  print_nl();",
            "  print_str(encoding::hex_encode(compress::zlib_decompress_dict(zd, dict)));",
            "  print_nl();",
            "  print_i32(compress::zlib_decompress_dict_checked(zd, dict).error);",
            "  print_nl();",
            f'  str plain = "{lore_bytes(plain)}";',
            f'  str z = "{lore_bytes(z_plain)}";',
            f'  str g = "{lore_bytes(g_plain)}";',
            "  str ze = compress::zlib_compress(plain);",
            "  print_bool(ze == compress::zlib_compress(plain));",
            "  print_nl();",
            "  str ge = compress::gzip_compress(plain);",
            "  print_bool(ge == compress::gzip_compress(plain));",
            "  print_nl();",
        ]
        for idx, cut in enumerate(cuts):
            lines.append(
                f"  compress::ZlibDecoder dz{idx} = compress::zlib_decoder_init();"
            )
            lines.append(
                f'  dz{idx} = compress::zlib_decoder_update(dz{idx}, "{lore_bytes(z_plain[:cut])}");'
            )
            lines.append(
                f'  dz{idx} = compress::zlib_decoder_update(dz{idx}, "{lore_bytes(z_plain[cut:])}");'
            )
            lines.append(f"  print_bool(compress::zlib_decoder_final(dz{idx}) == plain);")
            lines.append("  print_nl();")
        for idx, cut in enumerate(gc):
            lines.append(
                f"  compress::GzipDecoder dg{idx} = compress::gzip_decoder_init();"
            )
            lines.append(
                f'  dg{idx} = compress::gzip_decoder_update(dg{idx}, "{lore_bytes(g_plain[:cut])}");'
            )
            lines.append(
                f'  dg{idx} = compress::gzip_decoder_update(dg{idx}, "{lore_bytes(g_plain[cut:])}");'
            )
            lines.append(f"  print_bool(compress::gzip_decoder_final(dg{idx}) == plain);")
            lines.append("  print_nl();")
        # Streaming compressor split equivalence (including dict state).
        lines.extend([
            '  compress::ZlibEncoder ez = compress::zlib_encoder_init();',
            '  ez = compress::zlib_encoder_update(ez, "hello ");',
            '  ez = compress::zlib_encoder_update(ez, "streaming hello streaming hello");',
            '  print_bool(compress::zlib_decompress(compress::zlib_encoder_final(ez)) == plain);',
            '  print_nl();',
            '  compress::ZlibEncoder ezd = compress::zlib_encoder_init_dict(dict);',
            '  ezd = compress::zlib_encoder_update(ezd, "the quick brown fox ");',
            '  ezd = compress::zlib_encoder_update(ezd, "jumps over the lazy dog");',
            '  print_bool(compress::zlib_decompress_dict(compress::zlib_encoder_final(ezd), dict) == data);',
            '  print_nl();',
            '  compress::GzipEncoder eg = compress::gzip_encoder_init();',
            '  eg = compress::gzip_encoder_update(eg, "hello streaming ");',
            '  eg = compress::gzip_encoder_update(eg, "hello streaming hello");',
            '  print_bool(compress::gzip_decompress(compress::gzip_encoder_final(eg)) == plain);',
            '  print_nl();',
            '  return 0;',
            '}',
        ])
        with make_temp_dir() as tmp:
            out = self._run_lore_native(
                tmp, "compress_stream_dict", "\n".join(lines) + "\n"
            )
        got = out.splitlines()
        self.assertEqual(got[0], "true")
        self.assertEqual(got[1], b"the quick brown fox jumps over the lazy dog".hex())
        self.assertEqual(got[2], str(4))  # COMPRESS_ERR_DICTIONARY
        self.assertEqual(got[3], "false")
        self.assertEqual(got[4], "true")
        self.assertEqual(got[5], b"the quick brown fox jumps over the lazy dog".hex())
        self.assertEqual(got[6], "0")
        self.assertEqual(got[7], "true")
        self.assertEqual(got[8], "true")
        pos = 9
        for _ in cuts:
            self.assertEqual(got[pos], "true")
            pos += 1
        for _ in gc:
            self.assertEqual(got[pos], "true")
            pos += 1
        self.assertEqual(got[pos:], ["true", "true", "true"])

        # Python must decode the Lang preset-dictionary stream too.
        lines = [
            "import std::compress;",
            "import std::encoding;",
            "fn main() -> i32 {",
            f'  str dict = "{lore_bytes(dictionary)}";',
            f'  str data = "{lore_bytes(b"the quick brown fox jumps over the lazy dog")}";',
            "  print_str(encoding::hex_encode(compress::zlib_compress_dict(data, dict)));",
            "  print_nl();",
            "  return 0;",
            "}",
        ]
        with make_temp_dir() as tmp:
            zout = self._run_lore_native(
                tmp, "compress_dict_emit", "\n".join(lines) + "\n"
            ).strip()
        zd = bytes.fromhex(zout)
        self.assertEqual(zd[0], 0x78)
        self.assertEqual(zd[1] & 0x20, 0x20)
        self.assertEqual(zd[2:6], zlib.adler32(dictionary).to_bytes(4, "big"))
        dec = zlib.decompressobj(zdict=dictionary)
        self.assertEqual(
            dec.decompress(zd) + dec.flush(),
            b"the quick brown fox jumps over the lazy dog",
        )

    def _lore_bytes_esc(self, data):
        return "".join(f"\\x{b:02x}" for b in data)

    def test_compress_optimal_block_selection_and_online_streaming(self):
        import gzip as pygzip
        import random
        import zlib

        rnd = random.Random(7)
        samples = [
            b"",
            bytes(range(256)),
            b"the quick brown fox jumps over the lazy dog. " * 10,
            bytes(rnd.randrange(256) for _ in range(300)),
            b"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
        ]
        lines = [
            "import std::compress;",
            "import std::encoding;",
            "import std::text;",
            "fn main() -> i32 {",
        ]
        for i, data in enumerate(samples):
            lines.append(f'  str s{i} = "{self._lore_bytes_esc(data)}";')
            lines.append(f"  print_str(encoding::hex_encode(compress::deflate_encode(s{i})));")
            lines.append("  print_nl();")
            lines.append(f"  print_str(encoding::hex_encode(compress::deflate_dynamic_encode(s{i})));")
            lines.append("  print_nl();")
            lines.append(f"  print_str(encoding::hex_encode(compress::deflate_fixed_encode(s{i})));")
            lines.append("  print_nl();")
            lines.append(f"  print_bool(compress::deflate_encode(s{i}) == compress::deflate_encode(s{i}));")
            lines.append("  print_nl();")
            lines.append(f"  print_bool(compress::deflate_fixed_decode(compress::deflate_encode(s{i})) == s{i});")
            lines.append("  print_nl();")
            lines.append(f"  print_str(encoding::hex_encode(compress::zlib_compress(s{i})));")
            lines.append("  print_nl();")
            lines.append(f"  print_str(encoding::hex_encode(compress::gzip_compress(s{i})));")
            lines.append("  print_nl();")
        lines.extend([
            '  str sk = "";',
            "  i64 sx = 12345i64;",
            "  i32 si = 0;",
            "  while si < 2000 {",
            "    sx = (sx * 1103515245i64 + 12345i64) & 2147483647i64;",
            "    i32 sr = ((sx >> 16i64) & 255i64) as i32;",
            "    u8 sb = 0u8;",
            "    if sr < 128 { sb = 97u8; }",
            "    else if sr < 192 { sb = 98u8; }",
            "    else if sr < 224 { sb = 99u8; }",
            "    else if sr < 240 { sb = 100u8; }",
            "    else if sr < 248 { sb = 101u8; }",
            "    else if sr < 252 { sb = 102u8; }",
            "    else if sr < 254 { sb = 103u8; }",
            "    else { sb = 104u8; }",
            "    sk = str_concat(sk, encoding::byte_to_str(sb));",
            "    si = si + 1;",
            "  }",
            "  print_i32(str_len(compress::deflate_dynamic_encode(sk)) as i32);",
            "  print_nl();",
            "  print_i32(str_len(compress::deflate_fixed_encode(sk)) as i32);",
            "  print_nl();",
            "  print_i32(str_len(compress::deflate_encode(sk)) as i32);",
            "  print_nl();",
            "  return 0;",
            "}",
        ])
        with make_temp_dir() as tmp:
            out = self._run_lore_native(tmp, "compress_optimal", "\n".join(lines) + "\n")
        got = out.splitlines()
        pos = 0
        for data in samples:
            opt = bytes.fromhex(got[pos])
            dyn = bytes.fromhex(got[pos + 1])
            fix = bytes.fromhex(got[pos + 2])
            det = got[pos + 3]
            rt = got[pos + 4]
            z = bytes.fromhex(got[pos + 5])
            g = bytes.fromhex(got[pos + 6])
            pos += 7
            self.assertEqual(det, "true")
            self.assertEqual(rt, "true")
            self.assertEqual(((dyn[0] >> 1) & 3), 2)
            opt_type = (opt[0] >> 1) & 3
            self.assertIn(opt_type, (0, 1, 2))
            self.assertLessEqual(len(opt), len(dyn))
            self.assertLessEqual(len(opt), len(fix))
            raw = zlib.decompressobj(-15)
            self.assertEqual(raw.decompress(opt) + raw.flush(), data)
            self.assertEqual(zlib.decompress(z), data)
            self.assertEqual(pygzip.decompress(g), data)
        # Stored block selected for incompressible byte ramps/random data.
        self.assertEqual((bytes.fromhex(got[7 * 1])[0] >> 1) & 3, 0)
        self.assertEqual((bytes.fromhex(got[7 * 3])[0] >> 1) & 3, 0)
        # Dynamic encoder beats fixed Huffman on a skewed 2000-byte stream.
        skew_dyn = int(got[pos])
        skew_fix = int(got[pos + 1])
        skew_opt = int(got[pos + 2])
        pos += 3
        self.assertLess(skew_dyn, skew_fix)
        self.assertLessEqual(skew_opt, skew_dyn)

        chunks = [b"", b"hello ", b"streaming ", b"", b"hello streaming hello", b"x"]
        full_data = b"".join(chunks)
        dictionary = b"common prefix words: the quick brown fox jumps over "
        dchunks = [b"common ", b"prefix words: the quick ",
                   b"brown fox jumps over the lazy dog"]
        ddata = b"".join(dchunks)
        lines = [
            "import std::compress;",
            "import std::encoding;",
            "fn main() -> i32 {",
            '  compress::ZlibEncoder ez = compress::zlib_encoder_init();',
            "  print_str(encoding::hex_encode(compress::zlib_encoder_output(ez)));",
            "  print_nl();",
        ]
        for chunk in chunks:
            lines.append(f'  ez = compress::zlib_encoder_update(ez, "{self._lore_bytes_esc(chunk)}");')
            lines.append("  print_str(encoding::hex_encode(compress::zlib_encoder_output(ez)));")
            lines.append("  print_nl();")
        lines.extend([
            "  str zfinal = compress::zlib_encoder_final(ez);",
            "  print_str(encoding::hex_encode(zfinal));",
            "  print_nl();",
            "  print_bool(zfinal == compress::zlib_encoder_final(ez));",
            "  print_nl();",
            '  compress::GzipEncoder eg = compress::gzip_encoder_init();',
            "  print_str(encoding::hex_encode(compress::gzip_encoder_output(eg)));",
            "  print_nl();",
        ])
        for chunk in chunks:
            lines.append(f'  eg = compress::gzip_encoder_update(eg, "{self._lore_bytes_esc(chunk)}");')
            lines.append("  print_str(encoding::hex_encode(compress::gzip_encoder_output(eg)));")
            lines.append("  print_nl();")
        lines.extend([
            "  str gfinal = compress::gzip_encoder_final(eg);",
            "  print_str(encoding::hex_encode(gfinal));",
            "  print_nl();",
            "  print_bool(gfinal == compress::gzip_encoder_final(eg));",
            "  print_nl();",
            f'  str dict = "{self._lore_bytes_esc(dictionary)}";',
            "  compress::ZlibEncoder ed = compress::zlib_encoder_init_dict(dict);",
            "  print_str(encoding::hex_encode(compress::zlib_encoder_output(ed)));",
            "  print_nl();",
        ])
        for chunk in dchunks:
            lines.append(f'  ed = compress::zlib_encoder_update(ed, "{self._lore_bytes_esc(chunk)}");')
            lines.append("  print_str(encoding::hex_encode(compress::zlib_encoder_output(ed)));")
            lines.append("  print_nl();")
        lines.extend([
            "  str dfinal = compress::zlib_encoder_final(ed);",
            "  print_str(encoding::hex_encode(dfinal));",
            "  print_nl();",
            "  print_bool(compress::zlib_decompress_dict(dfinal, dict) == " +
            f'"{self._lore_bytes_esc(ddata)}");',
            "  print_nl();",
            "  print_str(encoding::hex_encode(compress::zlib_encoder_final(compress::zlib_encoder_init())));",
            "  print_nl();",
            "  print_str(encoding::hex_encode(compress::gzip_encoder_final(compress::gzip_encoder_init())));",
            "  print_nl();",
            "  return 0;",
            "}",
        ])
        with make_temp_dir() as tmp:
            out = self._run_lore_native(tmp, "compress_online", "\n".join(lines) + "\n")
        got = out.splitlines()
        pos = 0

        def take_stream(nchunks):
            nonlocal pos
            snaps = [bytes.fromhex(got[pos + i]) for i in range(nchunks + 2)]
            pos += nchunks + 2
            final = snaps[-1]
            for snap in snaps[:-1]:
                self.assertTrue(final.startswith(snap))
            self.assertTrue(any(len(s) > len(snaps[0]) and len(s) < len(final)
                                for s in snaps[1:-1]))
            return snaps, final

        zsnaps, zfinal = take_stream(len(chunks))
        self.assertEqual(zsnaps[0], b"\x78\x01")
        self.assertEqual(got[pos], "true")
        pos += 1
        dec = zlib.decompressobj()
        prev = 0
        decoded = b""
        for snap in zsnaps[1:]:
            decoded += dec.decompress(zfinal[prev:len(snap)])
            prev = len(snap)
        decoded += dec.decompress(zfinal[prev:]) + dec.flush()
        self.assertEqual(decoded, full_data)
        self.assertEqual(zlib.decompress(zfinal), full_data)

        gsnaps, gfinal = take_stream(len(chunks))
        self.assertEqual(len(gsnaps[0]), 10)
        self.assertEqual(got[pos], "true")
        pos += 1
        dec = zlib.decompressobj(16 + zlib.MAX_WBITS)
        prev = 0
        decoded = b""
        for snap in gsnaps[1:]:
            decoded += dec.decompress(gfinal[prev:len(snap)])
            prev = len(snap)
        decoded += dec.decompress(gfinal[prev:]) + dec.flush()
        self.assertEqual(decoded, full_data)
        self.assertEqual(pygzip.decompress(gfinal), full_data)

        dsnaps, dfinal = take_stream(len(dchunks))
        self.assertEqual(got[pos], "true")
        pos += 1
        dec = zlib.decompressobj(zdict=dictionary)
        prev = 0
        decoded = b""
        for snap in dsnaps[1:]:
            decoded += dec.decompress(dfinal[prev:len(snap)])
            prev = len(snap)
        decoded += dec.decompress(dfinal[prev:]) + dec.flush()
        self.assertEqual(decoded, ddata)

        zempty = bytes.fromhex(got[pos])
        gempty = bytes.fromhex(got[pos + 1])
        self.assertEqual(zlib.decompress(zempty), b"")
        self.assertEqual(pygzip.decompress(gempty), b"")

    def test_zstd_bounded_subset_interop_and_fail_loud(self):
        from compression import zstd

        samples = [
            b"",
            b"hello zstd",
            b"a" * 200,
            bytes(range(256)),
            b"the quick brown fox jumps over the lazy dog. " * 8,
        ]
        py_raw = zstd.compress(b"abc")
        py_comp = zstd.compress(b"hello world " * 20)
        # Confirm Python produced one raw-block and one compressed-block frame.
        self.assertEqual((py_raw[6] >> 1) & 3, 0)
        self.assertEqual((py_comp[6] >> 1) & 3, 2)
        crafted = [
            (b"bad!", 1),
            (b"\x28\xb5\x2f\xfd", 2),
            (b"\x28\xb5\x2f\xfd\x00\x00\x05\x00\x00", 1),
            (b"\x28\xb5\x2f\xfd\x04\x00", 2),
            (b"\x28\xb5\x2f\xfd\x21\x01", 4),
            (b"\x28\xb5\x2f\xfd\xe0\x00\x00\x00\x00\x00\x00\x00\x00\x07\x00\x00", 1),
            (b"\x28\xb5\x2f\xfd\xe0\x63\x00\x00\x00\x00\x00\x00\x00\x19\x00\x00abc", 1),
            (b"\x28\xb5\x2f\xfd\xe0\x03\x00\x00\x00\x00\x00\x00\x00\x19\x00\x00ab", 2),
        ]
        # Valid externally crafted raw/RLE frames (including non-single segment).
        ext_frames = [
            (b"\x28\xb5\x2f\xfd\x00\x00\x19\x00\x00abc", b"abc"),
            (b"\x28\xb5\x2f\xfd\xe0\x05\x00\x00\x00\x00\x00\x00\x00\x2b\x00\x00z", b"zzzzz"),
        ]
        lines = [
            "import std::compress;",
            "import std::encoding;",
            "import std::text;",
            "fn main() -> i32 {",
        ]
        for i, data in enumerate(samples):
            lines.append(f'  str s{i} = "{self._lore_bytes_esc(data)}";')
            lines.append(f"  print_str(encoding::hex_encode(compress::zstd_compress(s{i})));")
            lines.append("  print_nl();")
        lines.append(f'  str py_raw = "{self._lore_bytes_esc(py_raw)}";')
        lines.append(f'  str py_comp = "{self._lore_bytes_esc(py_comp)}";')
        lines.extend([
            "  print_bool(compress::zstd_is_valid(py_raw));",
            "  print_nl();",
            "  print_str(encoding::hex_encode(compress::zstd_decompress(py_raw)));",
            "  print_nl();",
            "  compress::CompressResult pc = compress::zstd_decompress_checked(py_comp);",
            "  print_bool(pc.ok);",
            "  print_nl();",
            "  print_i32(pc.error);",
            "  print_nl();",
            '  print_bool(pc.data == text::repeat("hello world ", 20usize));',
            "  print_nl();",
        ])
        for i, (frame, _) in enumerate(crafted):
            lines.append(f'  str cf{i} = "{self._lore_bytes_esc(frame)}";')
            lines.append(f"  compress::CompressResult cr{i} = compress::zstd_decompress_checked(cf{i});")
            lines.append(f"  print_bool(cr{i}.ok);")
            lines.append("  print_nl();")
            lines.append(f"  print_i32(cr{i}.error);")
            lines.append("  print_nl();")
        for i, (frame, _) in enumerate(ext_frames):
            lines.append(f'  str ef{i} = "{self._lore_bytes_esc(frame)}";')
            lines.append(f"  print_bool(compress::zstd_is_valid(ef{i}));")
            lines.append("  print_nl();")
            lines.append(f"  print_str(encoding::hex_encode(compress::zstd_decompress(ef{i})));")
            lines.append("  print_nl();")
        lines.extend([
            '  str tr = str_concat(compress::zstd_compress("abc"), "x");',
            "  print_i32(compress::zstd_decompress_checked(tr).error);",
            "  print_nl();",
            '  str big = text::repeat("abcdefghijklmnopqrstuvwxyz0123456789", 4000usize);',
            "  print_bool(compress::zstd_roundtrips(big));",
            "  print_nl();",
            "  print_bool(str_len(compress::zstd_decompress(compress::zstd_compress(big))) == str_len(big));",
            "  print_nl();",
            "  return 0;",
            "}",
        ])
        with make_temp_dir() as tmp:
            out = self._run_lore_native(tmp, "zstd_subset", "\n".join(lines) + "\n")
        got = out.splitlines()
        pos = 0
        for data in samples:
            frame = bytes.fromhex(got[pos])
            pos += 1
            self.assertEqual(zstd.decompress(frame), data)
        self.assertEqual(got[pos], "true")
        pos += 1
        self.assertEqual(bytes.fromhex(got[pos]), b"abc")
        pos += 1
        self.assertEqual(got[pos], "true")
        self.assertEqual(got[pos + 1], "0")
        self.assertEqual(got[pos + 2], "true")
        pos += 3
        for _, err in crafted:
            self.assertEqual(got[pos], "false")
            self.assertEqual(got[pos + 1], str(err))
            pos += 2
        for _, expected in ext_frames:
            self.assertEqual(got[pos], "true")
            self.assertEqual(bytes.fromhex(got[pos + 1]), expected)
            pos += 2
        self.assertEqual(got[pos], "5")
        self.assertEqual(got[pos + 1], "true")
        self.assertEqual(got[pos + 2], "true")
        pos += 3
        self.assertEqual(pos, len(got))

    def test_blake3_xof_full_tree_vectors(self):
        vectors = {
            1024: (
                "71c7a224be567fb9acd2c32f87359835322cf9241b9c01f247fff2b4bdabf644",
                "71c7a224be567fb9acd2c32f87359835322cf9241b9c01f247fff2b4bdabf644"
                "1e1b27cba95c7ea185719bf7ffd811024abff430bf61a5f5a2378230a1479711",
            ),
            1025: (
                "71b7ce25ca2144dcf4d7ed561d8a526bb7f7adaf8d10a124540d82bf113678c9",
                "71b7ce25ca2144dcf4d7ed561d8a526bb7f7adaf8d10a124540d82bf113678c9"
                "34ae5c3b7c31df443fc09ea04e5ea771fe1898d5757e6a39af659522f56d8118",
            ),
            2048: (
                "07e9639e695a0a52a3d1feacac07e455f8dead34fa4d2545c734b4b36ed1fe92",
                "07e9639e695a0a52a3d1feacac07e455f8dead34fa4d2545c734b4b36ed1fe92"
                "7ac365c365f7b0e28e0b23bf055511bc43efe8b7a7f1dbdcb1b1feb4124340a3",
            ),
            262144: (
                "388eb171008b5c630b20ab8b6687fa5665005802c70c82c84832276c8cee8163",
                "388eb171008b5c630b20ab8b6687fa5665005802c70c82c84832276c8cee8163"
                "e51ac710237e22edd0a1d8737e802f4e41f5a950036eaa9c02c721d0229fa870",
            ),
            262145: (
                "555378f1347b1707ccc37e9db8c2135bef7a2e1518d21570db56b3f78c7646d8",
                "555378f1347b1707ccc37e9db8c2135bef7a2e1518d21570db56b3f78c7646d8"
                "c298954645b931850cff581af4e7fbb33dcfb2d370af13f583a851ce4074df61",
            ),
        }
        lines = [
            "import std::blake3;",
            "import std::encoding;",
            "import std::text;",
            "fn main() -> i32 {",
            '  str key = "whats the Elvish word for friend";',
            '  str ctx = "BLAKE3 2019-12-27 16:29:52 test vectors context";',
        ]
        lines.extend([
            '  str b1024 = text::repeat("x", 1024usize);',
            '  str b1025 = str_concat(b1024, "x");',
            '  str b2048 = str_concat(b1024, b1024);',
            '  str b262144 = text::repeat(b1024, 256usize);',
            '  str b262145 = str_concat(b262144, "x");',
        ])
        names = {1024: "b1024", 1025: "b1025", 2048: "b2048",
                 262144: "b262144", 262145: "b262145"}
        for n in vectors:
            var = names[n]
            lines.append(f"  print_str(blake3::blake3_full_hex({var}));")
            lines.append("  print_nl();")
            lines.append(f"  print_str(blake3::blake3_full_xof_hex({var}, 64usize));")
            lines.append("  print_nl();")
            lines.append(f"  print_bool(blake3::blake3_supported_len({var}));")
            lines.append("  print_nl();")
            lines.append(f"  str bounded{n} = blake3::blake3_hex({var});")
            lines.append(f'  print_bool(bounded{n} != "" && bounded{n} == blake3::blake3_full_hex({var}));')
            lines.append("  print_nl();")
        lines.extend([
            '  str xl = b262145;',
            "  print_str(blake3::blake3_keyed_full_hex(key, xl));",
            "  print_nl();",
            "  print_str(blake3::blake3_derive_full_hex(ctx, xl));",
            "  print_nl();",
            "  print_bool(blake3::blake3_hex(xl) == \"\");",
            "  print_nl();",
            "  print_bool(blake3::blake3_keyed_full_hex(\"short\", xl) == \"\");",
            "  print_nl();",
            "  str xo = blake3::blake3_full_xof_raw(xl, 130usize);",
            "  print_bool(encoding::hex_encode(text::slice(xo, 70usize, 40usize)) =="
            " encoding::hex_encode(blake3::blake3_full_xof_seek_raw(xl, 70usize, 40usize)));",
            "  print_nl();",
            "  print_bool(blake3::blake3_full_verify_hex(blake3::blake3_full_hex(xl), xl));",
            "  print_nl();",
            "  return 0;",
            "}",
        ])
        with make_temp_dir() as tmp:
            out = self._run_lore_native(tmp, "blake3_full", "\n".join(lines) + "\n")
        got = out.splitlines()
        pos = 0
        for n, (h, xof) in vectors.items():
            self.assertEqual(got[pos], h)
            self.assertEqual(got[pos + 1], xof)
            self.assertEqual(got[pos + 2], "true" if n <= 262144 else "false")
            self.assertEqual(got[pos + 3], "true" if n <= 262144 else "false")
            pos += 4
        self.assertEqual(got[pos], "98187b6c7ae8730e8488fb4960ce755679eb75c55bfa7a09b800c6e8613c91bc")
        self.assertEqual(got[pos + 1], "e875226f74c6f507eac5e21d651682d4f5fc776aae54f1c91e7c5c34d1e15c37")
        self.assertEqual(got[pos + 2], "true")
        self.assertEqual(got[pos + 3], "true")
        self.assertEqual(got[pos + 4], "true")
        self.assertEqual(got[pos + 5], "true")
        pos += 6
        self.assertEqual(pos, len(got))

    def test_blake3_stream_unbounded_and_python_interop(self):
        import ctypes
        import ctypes.util

        lib = ctypes.CDLL(ctypes.util.find_library("blake3"))
        lib.blake3_hasher_init.argtypes = [ctypes.c_void_p]
        lib.blake3_hasher_update.argtypes = [
            ctypes.c_void_p, ctypes.c_void_p, ctypes.c_size_t
        ]
        lib.blake3_hasher_finalize.argtypes = [
            ctypes.c_void_p, ctypes.c_void_p, ctypes.c_size_t
        ]
        lib.blake3_hasher_init_keyed.argtypes = [ctypes.c_void_p, ctypes.c_void_p]
        lib.blake3_hasher_init_derive_key.argtypes = [
            ctypes.c_void_p, ctypes.c_char_p
        ]

        def b3(data, out_len=32, key=None, ctx=None):
            h = (ctypes.c_uint8 * 2048)()
            if key is not None:
                lib.blake3_hasher_init_keyed(h, ctypes.c_char_p(key))
            elif ctx is not None:
                lib.blake3_hasher_init_derive_key(h, ctx.encode())
            else:
                lib.blake3_hasher_init(h)
            inp = ctypes.c_char_p(data)
            lib.blake3_hasher_update(h, inp, len(data))
            out = (ctypes.c_uint8 * out_len)()
            lib.blake3_hasher_finalize(h, out, out_len)
            return bytes(out)

        N = 300000  # > 256 KiB bounded stream cap
        unit65 = bytes((i * 37 + 7) % 251 for i in range(65))
        data65 = (unit65 * ((N + 64) // 65))[:N]
        unit1025 = bytes((i * 53 + 11) % 251 for i in range(1025))
        data1025 = (unit1025 * ((N + 1024) // 1025))[:N]
        key = b"0123456789abcdef0123456789abcdef"
        ctx = "lore blake3 stream interop context"
        esc = self._lore_bytes_esc
        lines = [
            "import std::blake3;",
            "import std::encoding;",
            "import std::text;",
            "fn make_unit(n: i32, mul: i32, add: i32) -> str {",
            '  str u = "";',
            "  i32 i = 0;",
            "  while i < n {",
            "    u = str_concat(u, encoding::byte_to_str(((i * mul + add) % 251) as u8));",
            "    i = i + 1;",
            "  }",
            "  return u;",
            "}",
            "fn main() -> i32 {",
            f'  str key = "{key.decode()}";',
            f'  str ctx = "{ctx}";',
            "  str u65 = make_unit(65, 37, 7);",
            "  blake3::Blake3Stream s65 = blake3::blake3_stream_init();",
            "  i32 i = 0;",
            f"  while i < {N // 65} {{",
            "    blake3::blake3_stream_update(&mut s65, u65);",
            "    i = i + 1;",
            "  }",
            f"  blake3::blake3_stream_update(&mut s65, text::slice(u65, 0usize, {N % 65}usize));",
            "  print_str(blake3::blake3_stream_final_hex(&s65));",
            "  print_nl();",
            "  print_str(blake3::blake3_stream_final_xof_hex(&s65, 64usize));",
            "  print_nl();",
            "  print_bool(blake3::blake3_stream_verify_hex(&s65, blake3::blake3_stream_final_hex(&s65)));",
            "  print_nl();",
            "  print_bool(!blake3::blake3_stream_verify_hex(&s65, \"00\"));",
            "  print_nl();",
            "  blake3::blake3_stream_free(s65);",
            "  blake3::Blake3Stream k65 = blake3::blake3_stream_keyed_init(key);",
            "  i = 0;",
            f"  while i < {N // 65} {{",
            "    blake3::blake3_stream_update(&mut k65, u65);",
            "    i = i + 1;",
            "  }",
            f"  blake3::blake3_stream_update(&mut k65, text::slice(u65, 0usize, {N % 65}usize));",
            "  print_str(blake3::blake3_stream_final_hex(&k65));",
            "  print_nl();",
            "  blake3::blake3_stream_free(k65);",
            "  blake3::Blake3Stream d65 = blake3::blake3_stream_derive_init(ctx);",
            "  i = 0;",
            f"  while i < {N // 65} {{",
            "    blake3::blake3_stream_update(&mut d65, u65);",
            "    i = i + 1;",
            "  }",
            f"  blake3::blake3_stream_update(&mut d65, text::slice(u65, 0usize, {N % 65}usize));",
            "  print_str(blake3::blake3_stream_final_hex(&d65));",
            "  print_nl();",
            "  blake3::blake3_stream_free(d65);",
            "  str u1025 = make_unit(1025, 53, 11);",
            "  blake3::Blake3Stream s1025 = blake3::blake3_stream_init();",
            "  i = 0;",
            f"  while i < {N // 1025} {{",
            "    blake3::blake3_stream_update(&mut s1025, u1025);",
            "    i = i + 1;",
            "  }",
            f"  blake3::blake3_stream_update(&mut s1025, text::slice(u1025, 0usize, {N % 1025}usize));",
            "  print_str(blake3::blake3_stream_final_hex(&s1025));",
            "  print_nl();",
            f'  print_bool(blake3::blake3_stream_verify_hex(&s1025, "{b3(data1025).hex()}"));',
            "  print_nl();",
            "  blake3::blake3_stream_free(s1025);",
            "  return 0;",
            "}",
        ]
        with make_temp_dir() as tmp:
            out = self._run_lore_native(tmp, "blake3_stream_big", "\n".join(lines) + "\n")
        got = out.splitlines()
        expected = [
            b3(data65).hex(),
            b3(data65, 64).hex(),
            "true",
            "true",
            b3(data65, 32, key=key).hex(),
            b3(data65, 32, ctx=ctx).hex(),
            b3(data1025).hex(),
        ]
        self.assertEqual(got[:7], expected)
        self.assertEqual(got[7], "true")
        self.assertEqual(len(got), 8)

    def test_streaming_decompression_chunk_boundaries_and_failures(self):
        import gzip
        import io
        import zlib

        esc = self._lore_bytes_esc
        data = b"hello streaming decompression hello streaming decompression"
        samples = []
        z0 = zlib.compress(data, 0)
        zf = zlib.compressobj(9, zlib.DEFLATED, 15, 8, zlib.Z_FIXED)
        zfixed = zf.compress(data) + zf.flush()
        zdyn = zlib.compress(data, 9)
        samples.append(("z_stored", z0, data))
        samples.append(("z_fixed", zfixed, data))
        samples.append(("z_dyn", zdyn, data))
        dictionary = b"common prefix dictionary words"
        co = zlib.compressobj(9, zlib.DEFLATED, 15, 8, 0, dictionary)
        zdict = co.compress(b"common prefix payload") + co.flush()
        samples.append(("z_dict", zdict, b"common prefix payload"))

        g_single = gzip.compress(data, compresslevel=9, mtime=0)
        buf = io.BytesIO()
        with gzip.GzipFile(filename="name.txt", mode="wb", fileobj=buf,
                           compresslevel=6, mtime=0) as gz:
            gz.write(b"first member stream ")
        g1 = buf.getvalue()
        g2 = gzip.compress(b"second member", compresslevel=9, mtime=0)
        gcat = g1 + g2
        samples.append(("g_single", g_single, data))
        samples.append(("g_named", g1, b"first member stream "))
        samples.append(("g_concat", gcat,
                        b"first member stream second member"))

        bad_adler = zdyn[:-1] + bytes([zdyn[-1] ^ 0xff])
        bad_gz_crc = g_single[:-8] + bytes([g_single[-8] ^ 0xff]) + g_single[-7:]
        bad_gz_size = g_single[:-4] + bytes([g_single[-4] ^ 0xff]) + g_single[-3:]
        reserved_gz = g_single[:3] + bytes([g_single[3] | 0xe0]) + g_single[4:]

        lines = [
            "import std::compress;",
            "import std::text;",
            "fn is_prefix(p: str, full: str) -> bool {",
            "  if str_len(p) > str_len(full) { return false; }",
            "  if str_len(p) == 0usize { return true; }",
            "  return text::slice(full, 0usize, str_len(p)) == p;",
            "}",
            "fn main() -> i32 {",
        ]
        expected = []
        for name, frame, plain in samples:
            lines.append(f'  str {name}_f = "{esc(frame)}";')
            lines.append(f'  str {name}_p = "{esc(plain)}";')
            is_z = name.startswith("z_")
            dec_ty = "ZlibDecoder" if is_z else "GzipDecoder"
            if name == "z_dict":
                init_expr = "compress::zlib_decoder_init_dict(\"common prefix dictionary words\")"
            elif is_z:
                init_expr = "compress::zlib_decoder_init()"
            else:
                init_expr = "compress::gzip_decoder_init()"
            lines.extend([
                f"  compress::{dec_ty} {name}_d = {init_expr};",
                f"  bool {name}_ok = true;",
                f"  i32 {name}_last = 0;",
                f"  i32 {name}_i = 0;",
                f"  while {name}_i < (str_len({name}_f) as i32) {{",
                f"    {name}_d = compress::{'zlib' if is_z else 'gzip'}_decoder_update({name}_d, text::slice({name}_f, {name}_i as usize, 1usize));",
                f"    str {name}_got = compress::{'zlib' if is_z else 'gzip'}_decoder_output({name}_d);",
                f"    if !is_prefix({name}_got, {name}_p) {{ {name}_ok = false; }}",
                f"    if str_len({name}_got) < ({name}_last as usize) {{ {name}_ok = false; }}",
                f"    {name}_last = str_len({name}_got) as i32;",
                f"    {name}_i = {name}_i + 1;",
                "  }",
                f"  print_bool({name}_ok);",
                "  print_nl();",
                f"  print_bool(compress::{'zlib' if is_z else 'gzip'}_decoder_is_valid({name}_d));",
                "  print_nl();",
                f"  print_bool(compress::{'zlib' if is_z else 'gzip'}_decoder_final({name}_d) == {name}_p);",
                "  print_nl();",
                # Feed payload before trailer only and verify output is complete.
                f"  compress::{dec_ty} {name}_m = {init_expr};",
                f"  {name}_m = compress::{'zlib' if is_z else 'gzip'}_decoder_update({name}_m, text::slice({name}_f, 0usize, str_len({name}_f) - {4 if is_z else 8}usize));",
                f"  print_bool(compress::{'zlib' if is_z else 'gzip'}_decoder_output({name}_m) == {name}_p);",
                "  print_nl();",
                f"  compress::CompressResult {name}_r = compress::{'zlib' if is_z else 'gzip'}_decoder_finish({name}_m);",
                "  print_bool(!" + f"{name}_r.ok && {name}_r.error == compress::COMPRESS_ERR_TRUNCATED);",
                "  print_nl();",
            ])
            expected.extend(["true", "true", "true", "true", "true"])

        failures = [
            ("z_bad_adler", "ZlibDecoder", "compress::zlib_decoder_init()", bad_adler,
             "compress::zlib_decoder_finish", "compress::COMPRESS_ERR_CHECKSUM"),
            ("z_trunc", "ZlibDecoder", "compress::zlib_decoder_init()", zdyn[:-2],
             "compress::zlib_decoder_finish", "compress::COMPRESS_ERR_TRUNCATED"),
            ("z_trail", "ZlibDecoder", "compress::zlib_decoder_init()", zdyn + b"x",
             "compress::zlib_decoder_finish", "compress::COMPRESS_ERR_TRAILING"),
            ("z_mal", "ZlibDecoder", "compress::zlib_decoder_init()", b"\x78\x00",
             "compress::zlib_decoder_finish", "compress::COMPRESS_ERR_MALFORMED"),
            ("z_nodict", "ZlibDecoder", "compress::zlib_decoder_init()", zdict,
             "compress::zlib_decoder_finish", "compress::COMPRESS_ERR_DICTIONARY"),
            ("g_crc", "GzipDecoder", "compress::gzip_decoder_init()", bad_gz_crc,
             "compress::gzip_decoder_finish", "compress::COMPRESS_ERR_CHECKSUM"),
            ("g_size", "GzipDecoder", "compress::gzip_decoder_init()", bad_gz_size,
             "compress::gzip_decoder_finish", "compress::COMPRESS_ERR_CHECKSUM"),
            ("g_trunc", "GzipDecoder", "compress::gzip_decoder_init()", b"\x1f\x8b",
             "compress::gzip_decoder_finish", "compress::COMPRESS_ERR_TRUNCATED"),
            ("g_res", "GzipDecoder", "compress::gzip_decoder_init()", reserved_gz,
             "compress::gzip_decoder_finish", "compress::COMPRESS_ERR_MALFORMED"),
            ("g_trail", "GzipDecoder", "compress::gzip_decoder_init()", g_single + b"garbagegarbage",
             "compress::gzip_decoder_finish", "compress::COMPRESS_ERR_MALFORMED"),
        ]
        for name, ty, init_expr, frame, fin, code in failures:
            lines.extend([
                f'  str {name}_f = "{esc(frame)}";',
                f"  compress::{ty} {name}_d = {init_expr};",
                f"  {name}_d = compress::{'zlib' if ty == 'ZlibDecoder' else 'gzip'}_decoder_update({name}_d, {name}_f);",
                f"  compress::CompressResult {name}_r = {fin}({name}_d);",
                f"  print_bool(!{name}_r.ok && {name}_r.error == {code});",
                "  print_nl();",
            ])
            expected.append("true")
        # Streaming output is available even when the checksum trailer fails.
        lines.extend([
            f'  str badout_f = "{esc(bad_adler)}";',
            f'  str badout_p = "{esc(data)}";',
            "  compress::ZlibDecoder badout_d = compress::zlib_decoder_init();",
            "  badout_d = compress::zlib_decoder_update(badout_d, badout_f);",
            "  print_bool(compress::zlib_decoder_output(badout_d) == badout_p);",
            "  print_nl();",
            "  print_i32(compress::zlib_decoder_error(badout_d));",
            "  print_nl();",
            "  return 0;",
            "}",
        ])
        expected.extend(["true", "3"])
        with make_temp_dir() as tmp:
            out = self._run_lore_native(
                tmp, "compress_stream_boundaries", "\n".join(lines) + "\n"
            )
        self.assertEqual(out.splitlines(), expected)

    def test_zstd_compressed_literal_subset_and_fail_closed(self):
        from compression import zstd

        def esc(data):
            return self._lore_bytes_esc(data)

        # RLE literal section compressed block, single-segment with FCS=100.
        lh = bytes([((100 & 15) << 4) | 4 | 1, 100 >> 4])
        payload = lh + b"a" + bytes([0])
        h = 1 | (2 << 1) | (len(payload) << 3)
        rle_frame = bytes([0x28, 0xb5, 0x2f, 0xfd, 0x20, 100]) + h.to_bytes(3, "little") + payload
        self.assertEqual(zstd.decompress(rle_frame), b"a" * 100)

        # Raw literal section compressed block (non-single, no content size).
        lits = b"hello world "
        payload = bytes([0x60]) + lits + bytes([0])
        h = 1 | (2 << 1) | (len(payload) << 3)
        raw_frame = bytes([0x28, 0xb5, 0x2f, 0xfd, 0x00, 0x00]) + h.to_bytes(3, "little") + payload
        self.assertEqual(zstd.decompress(raw_frame), lits)

        # Unsupported compressed literals (Huffman type=2), nonzero sequences,
        # checksum, dictionary, malformed and truncated.
        comp_lit = bytes([0x28, 0xb5, 0x2f, 0xfd, 0x00, 0x00,
                          0x1d, 0x00, 0x00, 0x06, 0x00, 0x00, 0x00, 0x00])
        seq_frame = bytes([0x28, 0xb5, 0x2f, 0xfd, 0x00, 0x00]) + h.to_bytes(3, "little") + payload[:-1] + bytes([1])
        malformed_frame = bytes([0x28, 0xb5, 0x2f, 0xfd, 0x00, 0x00,
                                 0x15, 0x00, 0x00, 0x28, 0x68])  # claims 5 literals, only 1
        truncated_frame = raw_frame[:-3]
        trailing_frame = raw_frame + b"x"
        checksum_frame = bytes([0x28, 0xb5, 0x2f, 0xfd, 0x24, 0x00])
        dict_frame = bytes([0x28, 0xb5, 0x2f, 0xfd, 0x21, 0x01])

        lines = [
            "import std::compress;",
            "import std::text;",
            "fn main() -> i32 {",
            f'  str rf = "{esc(rle_frame)}";',
            "  print_bool(compress::zstd_is_valid(rf));",
            "  print_nl();",
            '  print_bool(compress::zstd_decompress(rf) == text::repeat("a", 100usize));',
            "  print_nl();",
            f'  str wf = "{esc(raw_frame)}";',
            "  print_bool(compress::zstd_is_valid(wf));",
            "  print_nl();",
            '  print_bool(compress::zstd_decompress(wf) == "hello world ");',
            "  print_nl();",
            "  print_i32(compress::zstd_decompress_checked(",
            f'    "{esc(comp_lit)}").error);',
            "  print_nl();",
            "  print_i32(compress::zstd_decompress_checked(",
            f'    "{esc(seq_frame)}").error);',
            "  print_nl();",
            "  print_i32(compress::zstd_decompress_checked(",
            f'    "{esc(checksum_frame)}").error);',
            "  print_nl();",
            "  print_i32(compress::zstd_decompress_checked(",
            f'    "{esc(dict_frame)}").error);',
            "  print_nl();",
            "  print_i32(compress::zstd_decompress_checked(",
            f'    "{esc(malformed_frame)}").error);',
            "  print_nl();",
            "  print_i32(compress::zstd_decompress_checked(",
            f'    "{esc(truncated_frame)}").error);',
            "  print_nl();",
            "  print_i32(compress::zstd_decompress_checked(",
            f'    "{esc(trailing_frame)}").error);',
            "  print_nl();",
            "  return 0;",
            "}",
        ]
        with make_temp_dir() as tmp:
            out = self._run_lore_native(tmp, "zstd_comp_literal", "\n".join(lines) + "\n")
        self.assertEqual(out.splitlines(), [
            "true", "true", "true", "true",
            "1", "1", "2", "4", "1", "2", "5",
        ])


    def test_zstd_compressed_blocks_huffman_fse_interop_and_parity(self):
        import random
        from compression import zstd

        def fnv1a_64(data):
            h = 14695981039346656037
            for b in data:
                h ^= b
                h = (h * 1099511628211) & 0xFFFFFFFFFFFFFFFF
            return h

        def parse_blocks(frame):
            pos = 4
            fhd = frame[pos]
            pos += 1
            single = (fhd >> 5) & 1
            fcs_flag = (fhd >> 6) & 3
            dict_flag = fhd & 3
            if not single:
                pos += 1
            if dict_flag:
                pos += [0, 1, 2, 4][dict_flag]
            if fcs_flag == 0 and single:
                pos += 1
            elif fcs_flag == 1:
                pos += 2
            elif fcs_flag == 2:
                pos += 4
            elif fcs_flag == 3:
                pos += 8
            out = []
            while True:
                h = int.from_bytes(frame[pos:pos + 3], "little")
                pos += 3
                last = h & 1
                bt = (h >> 1) & 3
                bs = h >> 3
                start = pos
                payload = frame[pos:pos + bs]
                pos += bs
                out.append((last, bt, payload, start))
                if last:
                    break
            return out

        def lit_parts(payload):
            b0 = payload[0]
            lt = b0 & 3
            sf = (b0 >> 2) & 3
            if sf in (0, 1):
                lhc = int.from_bytes(payload[:3], "little")
                hl = 3
                lit_size = (lhc >> 4) & 0x3FF
                lit_csize = (lhc >> 14) & 0x3FF
            elif sf == 2:
                lhc = int.from_bytes(payload[:4], "little")
                hl = 4
                lit_size = (lhc >> 4) & 0x3FFF
                lit_csize = (lhc >> 18) & 0x3FFF
            else:
                lhc = int.from_bytes(payload[:4], "little")
                hl = 5
                lit_size = (lhc >> 4) & 0x3FFFF
                lit_csize = (lhc >> 22) + (payload[4] << 10)
            content = payload[hl:hl + lit_csize]
            hb = content[0]
            if hb >= 128:
                tree = 1 + ((hb - 127) + 1) // 2
            else:
                tree = 1 + hb
            return lt, sf, lit_size, content, content[tree:]

        def lit_hdr(lt, sf, lit_size, lit_csize):
            if sf in (0, 1):
                lhc = lt | (sf << 2) | (lit_size << 4) | (lit_csize << 14)
                return lhc.to_bytes(3, "little")
            if sf == 2:
                lhc = lt | (sf << 2) | (lit_size << 4) | (lit_csize << 18)
                return lhc.to_bytes(4, "little")
            lhc = (lt | (3 << 2) | (lit_size << 4) | (lit_csize << 22)) & 0xFFFFFFFF
            return lhc.to_bytes(4, "little") + bytes([lit_csize >> 10])

        def encode_frame(block_payloads, fcs):
            if fcs <= 255:
                out = bytes([0x28, 0xB5, 0x2F, 0xFD, 0x20, fcs])
            else:
                out = bytes([0x28, 0xB5, 0x2F, 0xFD, 0x60]) + (fcs - 256).to_bytes(2, "little")
            for i, payload in enumerate(block_payloads):
                last = 1 if i == len(block_payloads) - 1 else 0
                h = (len(payload) << 3) | (2 << 1) | last
                out += h.to_bytes(3, "little") + payload
            return out

        rnd = random.Random(7)
        samples = [
            b"",
            b"a",
            b"abc",
            b"hello world " * 20,
            bytes(range(256)) * 4,
            b"aaabbbcccdddeee" * 30,
            bytes(rnd.choice(b"abcdefghijklmnopqrstuvwxyz ") for _ in range(1100)),
            b"".join((bytes([i % 251]) * rnd.randrange(1, 20)) +
                     bytes(rnd.choice(b"xyz") for _ in range(rnd.randrange(1, 10)))
                     for i in range(40)),
        ]
        frames = []
        for data in samples:
            frames.append((zstd.compress(data, level=1), data))
        frames.append((zstd.compress(samples[6], level=9), samples[6]))
        frames.append((zstd.compress(samples[6], level=19), samples[6]))

        # Multi-block sequence frame whose second block repeats the previous
        # predefined FSE tables (Repeat_Mode) and carries repeat offsets.
        big_data = b"Lorem ipsum dolor sit amet, consectetur adipiscing elit. " * 3000
        big_frame = zstd.compress(big_data, level=1)
        blocks = parse_blocks(big_frame)
        self.assertEqual(len(blocks), 2)
        p2 = blocks[1][2]
        b0 = p2[0]
        sf = (b0 >> 2) & 3
        if sf in (0, 2):
            hl = 1
            lit_size = b0 >> 3
        elif sf == 1:
            hl = 2
            lit_size = ((b0 >> 4) | (p2[1] << 4))
        else:
            hl = 3
            lit_size = ((b0 >> 4) | (p2[1] << 4) | (p2[2] << 12))
        cur = hl + lit_size
        self.assertEqual(p2[cur], 1)
        modes_pos = cur + 1
        self.assertEqual(p2[modes_pos], 0)
        arr = bytearray(big_frame)
        arr[blocks[1][3] + modes_pos] = 0xFC
        repeat_frame = bytes(arr)
        self.assertEqual(zstd.decompress(repeat_frame), big_data)
        frames.append((repeat_frame, big_data))

        # Treeless literal block reusing the previous compressed block's
        # Huffman table (with the same streams re-encoded as a second block).
        base_frame = zstd.compress(samples[6], level=1)
        base_blocks = parse_blocks(base_frame)
        lt, sf, lit_size, content, streams = lit_parts(base_blocks[0][2])
        self.assertEqual(lt, 2)
        self.assertEqual(sf, 2)
        block1 = lit_hdr(2, sf, lit_size, len(content)) + content + bytes([0])
        block2 = lit_hdr(3, sf, lit_size, len(streams)) + streams + bytes([0])
        frame1 = encode_frame([block1], lit_size)
        expected_lits = zstd.decompress(frame1)
        self.assertEqual(len(expected_lits), lit_size)
        treeless_frame = encode_frame([block1, block2], 2 * lit_size)
        self.assertEqual(zstd.decompress(treeless_frame), expected_lits + expected_lits)
        frames.append((treeless_frame, expected_lits + expected_lits))

        # Treeless without a previous tree and Repeat_Mode without previous
        # sequence tables are malformed and fail closed.
        bad_treeless = encode_frame([block2], lit_size)
        p1 = blocks[0][2]
        b1 = p1[0]
        sf1 = (b1 >> 2) & 3
        if sf1 in (0, 2):
            hl1 = 1
            ls1 = b1 >> 3
        elif sf1 == 1:
            hl1 = 2
            ls1 = ((b1 >> 4) | (p1[1] << 4))
        else:
            hl1 = 3
            ls1 = ((b1 >> 4) | (p1[1] << 4) | (p1[2] << 12))
        c1 = hl1 + ls1
        self.assertEqual(p1[c1], 1)
        bad_repeat_arr = bytearray(big_frame)
        bad_repeat_arr[blocks[0][3] + c1 + 1] = 0xFC
        bad_repeat = bytes(bad_repeat_arr)
        fail_cases = [(bad_treeless, 1), (bad_repeat, 1)]

        lines = [
            "import std::compress;",
            "import std::hash;",
            "import std::text;",
            "fn main() -> i32 {",
        ]
        big_index = -1
        for i, (frame, data) in enumerate(frames):
            lines.append(f'  str zf{i} = "{self._lore_bytes_esc(frame)}";')
            lines.append(f"  compress::CompressResult zr{i} = compress::zstd_decompress_checked(zf{i});")
            lines.append(f"  print_bool(zr{i}.ok);")
            lines.append("  print_nl();")
            lines.append(f"  print_i32(zr{i}.error);")
            lines.append("  print_nl();")
            if len(data) > 20000:
                big_index = i
                lines.append(
                    f'  print_bool(zr{i}.data == text::repeat('
                    '"Lorem ipsum dolor sit amet, consectetur adipiscing elit. ", '
                    '3000usize));'
                )
            else:
                lines.append(f"  print_u64(hash::fnv1a_64(zr{i}.data));")
            lines.append("  print_nl();")
        for i, (frame, _) in enumerate(fail_cases):
            lines.append(f'  str bf{i} = "{self._lore_bytes_esc(frame)}";')
            lines.append(f"  compress::CompressResult br{i} = compress::zstd_decompress_checked(bf{i});")
            lines.append(f"  print_bool(br{i}.ok);")
            lines.append("  print_nl();")
            lines.append(f"  print_i32(br{i}.error);")
            lines.append("  print_nl();")
        lines.extend(["  return 0;", "}"])
        source = "\n".join(lines) + "\n"
        with make_temp_dir() as tmp:
            path = Path(tmp) / "zstd_compressed_parity.lore"
            path.write_text(source, encoding="utf-8")
            vm = run_lang("run", path)
            self.assertEqual(vm.returncode, 0, vm.stderr)
            native = self._run_lore_native(tmp, "zstd_compressed_parity", source)
        self.assertEqual(vm.stdout, native)
        got = vm.stdout.splitlines()
        pos = 0
        for i, (frame, data) in enumerate(frames):
            self.assertEqual(got[pos], "true")
            self.assertEqual(got[pos + 1], "0")
            if i == big_index:
                self.assertEqual(got[pos + 2], "true")
            else:
                self.assertEqual(got[pos + 2], str(fnv1a_64(data)))
            pos += 3
        for _, err in fail_cases:
            self.assertEqual(got[pos], "false")
            self.assertEqual(got[pos + 1], str(err))
            pos += 2

    def test_zstd_encoder_sequences_checksum_and_python_interop(self):
        import random
        from compression import zstd

        def lore_expr(data):
            if not data:
                return '""'
            chunks = [data[i:i + 1000] for i in range(0, len(data), 1000)]
            parts = [f'"{self._lore_bytes_esc(c)}"' for c in chunks]
            expr = parts[0]
            for part in parts[1:]:
                expr = f"str_concat({expr}, {part})"
            return expr

        def parse_blocks(frame):
            pos = 4
            fhd = frame[pos]
            pos += 1
            single = (fhd >> 5) & 1
            fcs_flag = (fhd >> 6) & 3
            if not single:
                pos += 1
            if fcs_flag == 0 and single:
                pos += 1
            elif fcs_flag == 1:
                pos += 2
            elif fcs_flag == 2:
                pos += 4
            elif fcs_flag == 3:
                pos += 8
            blocks = []
            while True:
                h = int.from_bytes(frame[pos:pos + 3], "little")
                pos += 3
                last = h & 1
                bt = (h >> 1) & 3
                bs = h >> 3
                payload = frame[pos:pos + bs]
                pos += bs
                blocks.append((bt, payload))
                if last:
                    break
            return fhd, blocks, pos

        rnd = random.Random(7)
        huff_weights = [50 if i < 2 else (10 if i < 20 else 1) for i in range(128)]
        huff1 = bytes(rnd.choices(range(128), weights=huff_weights, k=500))
        max128 = bytes(
            rnd.choices(
                range(129),
                weights=[40 if i in (0, 128) else (8 if i < 30 else 1) for i in range(129)],
                k=1100,
            )
        )
        many_seqs = b"".join(
            b"common" + bytes([i % 251]) for i in range(150)
        )
        high = bytes(range(150, 256)) * 2 + b"pattern" * 10
        samples = [
            b"",
            b"a" * 100,
            b"hello world " * 20,
            huff1,
            max128,
            many_seqs,
            high,
        ]
        expected_types = {
            1: "rle",
            2: "compressed",
            3: "huff1",
            4: "huff4",
            5: "compressed",
        }
        lines = [
            "import std::compress;",
            "import std::encoding;",
            "import std::text;",
            "fn main() -> i32 {",
        ]
        for i, data in enumerate(samples):
            lines.append(f"  str s{i} = {lore_expr(data)};")
            lines.append(f"  str f{i} = compress::zstd_compress(s{i});")
            lines.append(f"  print_str(encoding::hex_encode(f{i}));")
            lines.append("  print_nl();")
            lines.append(f"  print_bool(compress::zstd_decompress(f{i}) == s{i});")
            lines.append("  print_nl();")

        chk_data = b"hello checksummed " * 20
        chk_frame = zstd.compress(
            chk_data,
            options={zstd.CompressionParameter.checksum_flag: 1},
        )
        chk_bad = bytearray(chk_frame)
        chk_bad[-1] ^= 1
        plain_abc = zstd.compress(b"abc")
        plain_def = zstd.compress(b"def")
        checksum_cases = [
            (chk_frame, 0, True),
            (bytes(chk_bad), 3, False),
            (chk_frame[:-1], 2, False),
            (b"\x50\x2a\x4d\x18\x00\x00\x00\x00", 0, True),
            (plain_abc + plain_def, 0, True),
            (plain_abc + b"x", 5, False),
            (b"\x28\xb5\x2f\xfd\x21\x01", 4, False),
        ]
        for i, (frame, _err, _ok) in enumerate(checksum_cases):
            lines.append(f'  str c{i} = "{self._lore_bytes_esc(frame)}";')
            lines.append(f"  compress::CompressResult cr{i} = compress::zstd_decompress_checked(c{i});")
            lines.append(f"  print_bool(cr{i}.ok);")
            lines.append("  print_nl();")
            lines.append(f"  print_i32(cr{i}.error);")
            lines.append("  print_nl();")
        lines.extend([
            '  str chk_data = text::repeat("hello checksummed ", 20usize);',
            "  print_bool(compress::zstd_decompress(c0) == chk_data);",
            "  print_nl();",
            "  return 0;",
            "}",
        ])
        source = "\n".join(lines) + "\n"
        with make_temp_dir() as tmp:
            path = Path(tmp) / "zstd_encoder_parity.lore"
            path.write_text(source, encoding="utf-8")
            vm = run_lang("run", path)
            self.assertEqual(vm.returncode, 0, vm.stderr)
            native = self._run_lore_native(tmp, "zstd_encoder_parity", source)
        self.assertEqual(vm.stdout, native)
        got = vm.stdout.splitlines()
        pos = 0
        for i, data in enumerate(samples):
            frame = bytes.fromhex(got[pos])
            pos += 1
            self.assertEqual(got[pos], "true")
            pos += 1
            self.assertTrue(len(frame) >= 5 and frame[4] & 4, "checksum flag missing")
            self.assertEqual(zstd.decompress(frame), data)
            fhd, blocks, _end = parse_blocks(frame)
            kind = expected_types.get(i)
            if kind == "rle":
                self.assertEqual(blocks[0][0], 1)
            elif kind == "compressed":
                self.assertTrue(any(bt == 2 for bt, _ in blocks))
            elif kind in ("huff4", "huff1"):
                self.assertEqual(blocks[0][0], 2)
                lit0 = blocks[0][1][0]
                self.assertEqual(lit0 & 3, 2)
                self.assertEqual((lit0 >> 2) & 3, 3 if kind == "huff4" else 0)
            if i == len(samples) - 1:
                self.assertTrue(any(bt == 2 for bt, _ in blocks))
        for i, (_frame, err, ok) in enumerate(checksum_cases):
            self.assertEqual(got[pos], "true" if ok else "false")
            self.assertEqual(got[pos + 1], str(err))
            pos += 2
        self.assertEqual(got[pos], "true")
        pos += 1
        self.assertEqual(pos, len(got))

        # Large native round-trip: multi-block LZ77 across 8192-byte block
        # boundaries, binary repeated input, incompressible raw fallback, and
        # sizes around the encoder block boundary.
        large_rand = bytes(rnd.randrange(256) for _ in range(5000))
        large_lines = [
            "import std::compress;",
            "import std::encoding;",
            "import std::text;",
            "fn main() -> i32 {",
            '  str big = text::repeat("Lorem ipsum dolor sit amet, consectetur adipiscing elit. ", 1000usize);',
            "  str binraw = text::repeat(\"\\x00\\x01\\x02\\x03\\x04\\x05\\x06\\x07\\x08\\x09\\x0a\\x0b\\x0c\\x0d\\x0e\\x0f\\x10\\x11\\x12\\x13\\x14\\x15\\x16\\x17\\x18\\x19\\x1a\\x1b\\x1c\\x1d\\x1e\\x1f\\x20\\x21\\x22\\x23\\x24\\x25\\x26\\x27\\x28\\x29\\x2a\\x2b\\x2c\\x2d\\x2e\\x2f\\x30\\x31\\x32\\x33\\x34\\x35\\x36\\x37\\x38\\x39\\x3a\\x3b\\x3c\\x3d\\x3e\\x3f\\x40\\x41\\x42\\x43\\x44\\x45\\x46\\x47\\x48\\x49\\x4a\\x4b\\x4c\\x4d\\x4e\\x4f\\x50\\x51\\x52\\x53\\x54\\x55\\x56\\x57\\x58\\x59\\x5a\\x5b\\x5c\\x5d\\x5e\\x5f\\x60\\x61\\x62\\x63\\x64\\x65\\x66\\x67\\x68\\x69\\x6a\\x6b\\x6c\\x6d\\x6e\\x6f\\x70\\x71\\x72\\x73\\x74\\x75\\x76\\x77\\x78\\x79\\x7a\\x7b\\x7c\\x7d\\x7e\\x7f\\x80\\x81\\x82\\x83\\x84\\x85\\x86\\x87\\x88\\x89\\x8a\\x8b\\x8c\\x8d\\x8e\\x8f\\x90\\x91\\x92\\x93\\x94\\x95\\x96\\x97\\x98\\x99\\x9a\\x9b\\x9c\\x9d\\x9e\\x9f\\xa0\\xa1\\xa2\\xa3\\xa4\\xa5\\xa6\\xa7\\xa8\\xa9\\xaa\\xab\\xac\\xad\\xae\\xaf\\xb0\\xb1\\xb2\\xb3\\xb4\\xb5\\xb6\\xb7\\xb8\\xb9\\xba\\xbb\\xbc\\xbd\\xbe\\xbf\\xc0\\xc1\\xc2\\xc3\\xc4\\xc5\\xc6\\xc7\\xc8\\xc9\\xca\\xcb\\xcc\\xcd\\xce\\xcf\\xd0\\xd1\\xd2\\xd3\\xd4\\xd5\\xd6\\xd7\\xd8\\xd9\\xda\\xdb\\xdc\\xdd\\xde\\xdf\\xe0\\xe1\\xe2\\xe3\\xe4\\xe5\\xe6\\xe7\\xe8\\xe9\\xea\\xeb\\xec\\xed\\xee\\xef\\xf0\\xf1\\xf2\\xf3\\xf4\\xf5\\xf6\\xf7\\xf8\\xf9\\xfa\\xfb\\xfc\\xfd\\xfe\\xff\", 40usize);",
            "  str e8191 = str_concat(text::repeat(\"0123456789abcdef\", 511usize), \"0123456789abcde\");",
            "  str e8192 = text::repeat(\"0123456789abcdef\", 512usize);",
            "  str e8193 = str_concat(e8192, \"z\");",
            "  str rand5 = " + lore_expr(large_rand) + ";",
            "  str bigf = compress::zstd_compress(big);",
            "  str binframe = compress::zstd_compress(binraw);",
            "  str e1f = compress::zstd_compress(e8191);",
            "  str e2f = compress::zstd_compress(e8192);",
            "  str e3f = compress::zstd_compress(e8193);",
            "  str rf = compress::zstd_compress(rand5);",
            "  print_str(encoding::hex_encode(bigf)); print_nl();",
            "  print_str(encoding::hex_encode(binframe)); print_nl();",
            "  print_str(encoding::hex_encode(e1f)); print_nl();",
            "  print_str(encoding::hex_encode(e2f)); print_nl();",
            "  print_str(encoding::hex_encode(e3f)); print_nl();",
            "  print_str(encoding::hex_encode(rf)); print_nl();",
            "  print_bool(compress::zstd_roundtrips(big)); print_nl();",
            "  print_bool(compress::zstd_roundtrips(binraw)); print_nl();",
            "  print_bool(compress::zstd_roundtrips(e8191)); print_nl();",
            "  print_bool(compress::zstd_roundtrips(e8192)); print_nl();",
            "  print_bool(compress::zstd_roundtrips(e8193)); print_nl();",
            "  print_bool(compress::zstd_roundtrips(rand5)); print_nl();",
            "  return 0;",
            "}",
        ]
        large_source = "\n".join(large_lines) + "\n"
        with make_temp_dir() as tmp:
            out = self._run_lore_native(tmp, "zstd_encoder_large", large_source)
        large_got = out.splitlines()
        large_data = [
            b"Lorem ipsum dolor sit amet, consectetur adipiscing elit. " * 1000,
            bytes(range(256)) * 40,
            b"0123456789abcdef" * 511 + b"0123456789abcde",
            b"0123456789abcdef" * 512,
            b"0123456789abcdef" * 512 + b"z",
            large_rand,
        ]
        for i, expected in enumerate(large_data):
            frame = bytes.fromhex(large_got[i])
            decoded = zstd.decompress(frame)
            self.assertEqual(decoded, expected)
            self.assertTrue(frame[4] & 4)
            _fhd, blocks, _end = parse_blocks(frame)
            if i in (0, 1):
                self.assertGreaterEqual(len(blocks), 2)
                self.assertLess(len(frame), len(expected) // 4)
            elif i in (2, 3, 4):
                self.assertGreaterEqual(len(blocks), 1)
        self.assertEqual(large_got[6:], ["true"] * 6)

    def test_zstd_concatenated_skippable_frames_interop_and_errors(self):
        from compression import zstd

        def skip(payload, magic=0x50):
            return (
                bytes([magic])
                + b"\x2a\x4d\x18"
                + len(payload).to_bytes(4, "little")
                + payload
            )

        empty = zstd.compress(b"")
        abc = zstd.compress(b"abc")
        def_frame = zstd.compress(b"def")
        comp_data = b"hello world " * 60
        comp = zstd.compress(comp_data, level=9)
        chk_data = b"checksum frame payload " * 40
        chk = zstd.compress(
            chk_data,
            options={zstd.CompressionParameter.checksum_flag: 1},
        )
        chk_bad_arr = bytearray(chk)
        chk_bad_arr[-1] ^= 1
        chk_bad = bytes(chk_bad_arr)
        chk_bad_first_arr = bytearray(chk)
        chk_bad_first_arr[-4] ^= 1
        chk_bad_first = bytes(chk_bad_first_arr)
        big1 = b"first big frame " * 600
        big2 = b"second big payload " * 450
        big1f = zstd.compress(big1, level=1)
        big2f = zstd.compress(big2, level=19)
        valid_cases = [
            (abc + def_frame, b"abcdef"),
            (
                empty
                + skip(b"meta")
                + abc
                + skip(b"", 0x5A)
                + comp
                + skip(b"tail" * 300, 0x5F)
                + def_frame,
                b"abc" + comp_data + b"def",
            ),
            (skip(b"leading") + chk, chk_data),
            (skip(b"only"), b""),
            (skip(b"", 0x50) + skip(b"", 0x51), b""),
            (
                abc + abc + empty + chk + zstd.compress(b"z"),
                b"abcabc" + chk_data + b"z",
            ),
            (skip(b"pre") + big1f + skip(b"between") + big2f, big1 + big2),
            (
                b"".join(skip(bytes([i])) + zstd.compress(b"x") for i in range(12)),
                b"x" * 12,
            ),
        ]
        for frame, expected in valid_cases:
            self.assertEqual(zstd.decompress(frame), expected)
        error_cases = [
            (chk_bad, 3),
            (abc + chk_bad, 3),
            (chk_bad + abc, 3),
            (abc + chk_bad_first, 3),
            (abc + def_frame + b"x", 5),
            (abc + def_frame + b"bad!", 5),
            (abc + b"xy", 5),
            (abc + b"\x28\xb5\x2f\xfd", 2),
            (abc + b"\x28\xb5", 2),
            (abc + b"\x50\x2a\x4d\x18", 2),
            (abc + skip(b"ok")[:-1], 2),
            (b"\x50\x2a\x4d\x18", 2),
            (b"\x50\x2a\x4d\x18\x05\x00\x00\x00ab", 2),
            (b"\x50\x2a\x4d\x18\xff\xff\xff\xff", 2),
            (b"\x50\x2a\x4d\x19\x00\x00\x00\x00", 1),
            (b"\x50\x2a\x4d", 2),
            (abc + zstd.compress(b"bad")[:-1], 2),
            (abc + chk_bad + skip(b"tail"), 3),
        ]
        lines = [
            "import std::compress;",
            "import std::encoding;",
            "fn main() -> i32 {",
        ]
        for i, (frame, _expected) in enumerate(valid_cases):
            lines.append(f'  str v{i} = "{self._lore_bytes_esc(frame)}";')
            lines.append(f"  print_bool(compress::zstd_is_valid(v{i}));")
            lines.append("  print_nl();")
            lines.append(f"  print_str(encoding::hex_encode(compress::zstd_decompress(v{i})));")
            lines.append("  print_nl();")
        for i, (frame, _err) in enumerate(error_cases):
            lines.append(f'  str e{i} = "{self._lore_bytes_esc(frame)}";')
            lines.append(f"  compress::CompressResult ec{i} = compress::zstd_decompress_checked(e{i});")
            lines.append(f"  print_bool(ec{i}.ok);")
            lines.append("  print_nl();")
            lines.append(f"  print_i32(ec{i}.error);")
            lines.append("  print_nl();")
        lines.extend([
            "  compress::CompressResult pref = compress::zstd_decompress_checked(e1);",
            '  print_bool(pref.data == str_concat("abc", text::repeat("checksum frame payload ", 40usize)));',
            "  print_nl();",
            "  return 0;",
            "}",
        ])
        lines.insert(2, "import std::text;")
        source = "\n".join(lines) + "\n"
        with make_temp_dir() as tmp:
            path = Path(tmp) / "zstd_concat_skip.lore"
            path.write_text(source, encoding="utf-8")
            vm = run_lang("run", path)
            self.assertEqual(vm.returncode, 0, vm.stderr)
            native = self._run_lore_native(tmp, "zstd_concat_skip", source)
        self.assertEqual(vm.stdout, native)
        got = vm.stdout.splitlines()
        pos = 0
        for _frame, expected in valid_cases:
            self.assertEqual(got[pos], "true")
            self.assertEqual(bytes.fromhex(got[pos + 1]), expected)
            pos += 2
        for _frame, err in error_cases:
            self.assertEqual(got[pos], "false")
            self.assertEqual(got[pos + 1], str(err))
            pos += 2
        self.assertEqual(got[pos], "true")
        pos += 1
        self.assertEqual(pos, len(got))

    def test_zstd_dictionary_and_repeat_offset_encoder_interop(self):
        from compression import zstd

        def esc(data):
            return self._lore_bytes_esc(data)

        def highbit32(v):
            return v.bit_length() - 1

        def build_fse(norm, max_sym, alog):
            ts = 1 << alog
            mask = ts - 1
            symtab = [0] * ts
            nexts = [0] * 256
            high = ts - 1
            total = 0
            for sym in range(max_sym + 1):
                n = norm[sym]
                if n == -1:
                    symtab[high] = sym
                    high -= 1
                    nexts[sym] = 1
                    total += 1
                elif n >= 0:
                    nexts[sym] = n
                    total += n
                else:
                    raise AssertionError(f"bad norm {n}")
            if total != ts:
                raise AssertionError("bad FSE total")
            step = (ts >> 1) + (ts >> 3) + 3
            pos = 0
            for sym in range(max_sym + 1):
                n = norm[sym]
                if n > 0:
                    for _ in range(n):
                        while pos > high:
                            pos = (pos + step) & mask
                        symtab[pos] = sym
                        pos = (pos + step) & mask
                        while pos > high:
                            pos = (pos + step) & mask
            if pos != 0:
                raise AssertionError("bad FSE placement")
            cells = [0] * ts
            for u in range(ts):
                sym = symtab[u]
                ns = nexts[sym]
                nexts[sym] = ns + 1
                nb = alog - highbit32(ns)
                base = (ns << nb) - ts
                cells[u] = sym | (nb << 8) | (base << 16)
            return cells, alog

        norm_ll = [
            4, 3, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 1, 1, 1,
            2, 2, 2, 2, 2, 2, 2, 2, 2, 3, 2, 1, 1, 1, 1, 1,
            -1, -1, -1, -1,
        ] + [0] * (256 - 36)
        norm_ml = [
            1, 4, 3, 2, 2, 2, 2, 2, 2, 1, 1, 1, 1, 1, 1, 1,
            1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
            1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
            -1, -1, -1, -1, -1, -1, -1,
        ] + [0] * (256 - 53)
        norm_of = [
            1, 1, 1, 1, 1, 1, 2, 2, 2, 1, 1, 1, 1, 1, 1, 1,
            1, 1, 1, 1, 1, 1, 1, 1, -1, -1, -1, -1, -1,
        ] + [0] * (256 - 29)

        def ll_bits(sym):
            if sym <= 15:
                return 0
            if sym <= 19:
                return 1
            if sym <= 21:
                return 2
            if sym <= 23:
                return 3
            if sym == 24:
                return 4
            if sym == 25:
                return 6
            return sym - 19

        def ml_bits(sym):
            if sym <= 31:
                return 0
            if sym <= 35:
                return 1
            if sym <= 37:
                return 2
            if sym <= 39:
                return 3
            if sym <= 41:
                return 4
            if sym == 42:
                return 5
            return sym - 36

        def lit_section_len(payload):
            b0 = payload[0]
            lt = b0 & 3
            sf = (b0 >> 2) & 3
            if lt in (0, 1):
                if sf in (0, 2):
                    regen = b0 >> 3
                    hl = 1
                elif sf == 1:
                    regen = (b0 >> 4) | (payload[1] << 4)
                    hl = 2
                else:
                    regen = (b0 >> 4) | (payload[1] << 4) | (payload[2] << 12)
                    hl = 3
                return hl + (regen if lt == 0 else 1)
            if sf in (0, 1):
                lhc = int.from_bytes(payload[:3], "little")
                hl = 3
                lit_csize = (lhc >> 14) & 1023
            elif sf == 2:
                lhc = int.from_bytes(payload[:4], "little")
                hl = 4
                lit_csize = (lhc >> 18) & 16383
            else:
                lhc = int.from_bytes(payload[:4], "little")
                hl = 5
                lit_csize = (lhc >> 22) + (payload[4] << 10)
            return hl + lit_csize

        class Rev:
            def __init__(self, data):
                n = len(data)
                self.s = data
                hb = highbit32(data[-1])
                self.pos = n - 1
                self.bit = hb - 1
                self.remaining = (n - 1) * 8 + hb
                self.overflow = False
                if self.bit < 0:
                    self.pos -= 1
                    self.bit = 7

            def read(self, count):
                v = 0
                for _ in range(count):
                    if self.remaining == 0 or self.pos < 0:
                        self.overflow = True
                        return v
                    bit = (self.s[self.pos] >> self.bit) & 1
                    v = (v << 1) | bit
                    self.bit -= 1
                    if self.bit < 0:
                        self.pos -= 1
                        self.bit = 7
                    self.remaining -= 1
                return v

        def offset_symbols(frame):
            pos = 4
            fhd = frame[pos]
            pos += 1
            single = (fhd >> 5) & 1
            fcs_flag = (fhd >> 6) & 3
            if not single:
                pos += 1
            if fcs_flag == 0 and single:
                pos += 1
            elif fcs_flag == 1:
                pos += 2
            elif fcs_flag == 2:
                pos += 4
            elif fcs_flag == 3:
                pos += 8
            symbols = []
            while True:
                h = int.from_bytes(frame[pos:pos + 3], "little")
                pos += 3
                last = h & 1
                bt = (h >> 1) & 3
                bs = h >> 3
                payload = frame[pos:pos + bs]
                pos += bs
                if bt == 2:
                    sp = lit_section_len(payload)
                    b0 = payload[sp]
                    sp += 1
                    if b0 < 128:
                        nseq = b0
                    elif b0 < 255:
                        nseq = ((b0 - 128) << 8) + payload[sp]
                        sp += 1
                    else:
                        nseq = payload[sp] + (payload[sp + 1] << 8) + 32512
                        sp += 2
                    if nseq:
                        modes = payload[sp]
                        sp += 1
                        if (modes & 3) != 0:
                            raise AssertionError("unexpected block modes")
                        if ((modes >> 6) & 3) != 0 or ((modes >> 4) & 3) != 0 or ((modes >> 2) & 3) != 0:
                            raise AssertionError("expected predefined tables")
                        ll = build_fse(norm_ll, 35, 6)
                        ml = build_fse(norm_ml, 52, 6)
                        of = build_fse(norm_of, 31, 5)
                        rev = Rev(payload[sp:])
                        sll = rev.read(ll[1])
                        sof = rev.read(of[1])
                        sml = rev.read(ml[1])
                        for si in range(nseq):
                            cll = ll[0][sll]
                            cof = of[0][sof]
                            cml = ml[0][sml]
                            s_of = cof & 255
                            s_ll = cll & 255
                            s_ml = cml & 255
                            symbols.append(s_of)
                            for bits in (s_of, ml_bits(s_ml), ll_bits(s_ll)):
                                if bits:
                                    rev.read(bits)
                            if si != nseq - 1:
                                lv = rev.read((cll >> 8) & 15)
                                mv = rev.read((cml >> 8) & 15)
                                ov = rev.read((cof >> 8) & 15)
                                sll = (cll >> 16) + lv
                                sml = (cml >> 16) + mv
                                sof = (cof >> 16) + ov
                        if rev.overflow or rev.remaining != 0:
                            raise AssertionError("sequence bitstream not consumed")
                if last:
                    break
            return symbols

        dbytes = b"hello dictionary content " * 10
        dict_obj = zstd.ZstdDict(dbytes, is_raw=True)
        dict_data = b"hello dictionary content hello"
        py_dict_frame = zstd.compress(
            dict_data,
            zstd_dict=dict_obj,
            options={zstd.CompressionParameter.checksum_flag: 1},
        )
        wrong_dict = b"unrelated wrong dictionary material " * 8
        wrong_obj = zstd.ZstdDict(wrong_dict, is_raw=True)
        self.assertNotEqual(
            zstd.decompress(py_dict_frame, zstd_dict=dict_obj), b""
        )
        with self.assertRaises(zstd.ZstdError):
            zstd.decompress(py_dict_frame, zstd_dict=wrong_obj)
        long_dict = bytes((i * 37 + 11) % 251 for i in range(9000))
        long_target = long_dict[8500:8700]
        long_obj = zstd.ZstdDict(long_dict, is_raw=True)
        long_frame = zstd.compress(
            long_target,
            zstd_dict=long_obj,
            options={zstd.CompressionParameter.checksum_flag: 1},
        )
        self.assertEqual(zstd.decompress(long_frame, zstd_dict=long_obj), long_target)
        cap_dict = b"Z" * (131072 - len(dbytes)) + dbytes
        self.assertEqual(len(cap_dict), 131072)
        cap_obj = zstd.ZstdDict(cap_dict, is_raw=True)
        cap_frame = zstd.compress(
            dict_data,
            zstd_dict=cap_obj,
            options={zstd.CompressionParameter.checksum_flag: 1},
        )
        self.assertEqual(zstd.decompress(cap_frame, zstd_dict=cap_obj), dict_data)
        rep0_data = b"".join(b"ABCD" + bytes([65 + i % 20]) for i in range(40))
        rep1_data = b"ABCDEABCDE" + b"x" * 6 + b"ABCDEABCDE"
        rep2_data = b"ZZZZxxxxxxxx" + b"Z" * 12
        dict_id1 = bytes([0x28, 0xB5, 0x2F, 0xFD, 0x21, 0x01])
        dict_id2 = bytes([0x28, 0xB5, 0x2F, 0xFD, 0x62, 0x34, 0x12])
        dict_id3 = bytes([0x28, 0xB5, 0x2F, 0xFD, 0x63, 1, 2, 3, 4])
        dict_zero = bytes([0x28, 0xB5, 0x2F, 0xFD, 0x21, 0x00])
        dict_trunc = bytes([0x28, 0xB5, 0x2F, 0xFD, 0x23, 0x01, 0x02])
        plain_abc = zstd.compress(b"abc")
        skip = b"\x50\x2a\x4d\x18\x02\x00\x00\x00ok"
        lines = [
            "import std::compress;",
            "import std::encoding;",
            "import std::text;",
            "fn main() -> i32 {",
            f'  str pd = "{esc(py_dict_frame)}";',
            f'  str d = "{esc(dbytes)}";',
            f'  str wd = "{esc(wrong_dict)}";',
            "  compress::CompressResult pdr = compress::zstd_decompress_dict_checked(pd, d);",
            "  print_bool(pdr.ok); print_nl(); print_i32(pdr.error); print_nl();",
            f'  print_bool(pdr.data == "{esc(dict_data)}"); print_nl();',
            "  compress::CompressResult pdw = compress::zstd_decompress_dict_checked(pd, wd);",
            "  print_bool(pdw.ok); print_nl(); print_i32(pdw.error); print_nl();",
            "  compress::CompressResult pdn = compress::zstd_decompress_dict_checked(pd, \"\");",
            "  print_bool(pdn.ok); print_nl(); print_i32(pdn.error); print_nl();",
            "  print_bool(compress::zstd_is_valid_dict(pd, d)); print_nl();",
            f'  str ld = "{esc(long_dict)}";',
            f'  str lf = "{esc(long_frame)}";',
            "  compress::CompressResult lr = compress::zstd_decompress_dict_checked(lf, ld);",
            "  print_bool(lr.ok); print_nl(); print_i32(lr.error); print_nl();",
            f'  print_bool(lr.data == "{esc(long_target)}"); print_nl();',
            '  str capd = str_concat(text::repeat("Z", 130822usize), d);',
            '  str overd = str_concat(capd, "extra");',
            f'  str cf = "{esc(cap_frame)}";',
            "  compress::CompressResult cr = compress::zstd_decompress_dict_checked(cf, capd);",
            "  print_bool(cr.ok); print_nl(); print_i32(cr.error); print_nl();",
            f'  print_bool(cr.data == "{esc(dict_data)}"); print_nl();',
            "  compress::CompressResult orr = compress::zstd_decompress_dict_checked(cf, overd);",
            "  print_bool(orr.ok); print_nl(); print_i32(orr.error); print_nl();",
            f'  print_bool(compress::zstd_compress_dict("{esc(dict_data)}", overd) == ""); print_nl();',
            f'  str ours = compress::zstd_compress_dict("{esc(dict_data)}", d);',
            "  print_str(encoding::hex_encode(ours)); print_nl();",
            "  print_bool(compress::zstd_is_valid_dict(ours, d)); print_nl();",
            f'  print_bool(compress::zstd_decompress_dict(ours, d) == "{esc(dict_data)}"); print_nl();',
            "  compress::CompressResult ow = compress::zstd_decompress_dict_checked(ours, wd);",
            "  print_bool(ow.ok); print_nl(); print_i32(ow.error); print_nl();",
            "  compress::CompressResult on = compress::zstd_decompress_checked(ours);",
            "  print_bool(on.ok); print_nl(); print_i32(on.error); print_nl();",
            "  print_bool(compress::zstd_decompress_dict(cf, capd) == \"" + esc(dict_data) + "\"); print_nl();",
            f'  str catd = str_concat(str_concat(ours, "{esc(skip)}"), pd);',
            "  compress::CompressResult cdr = compress::zstd_decompress_dict_checked(catd, d);",
            "  print_bool(cdr.ok); print_nl(); print_i32(cdr.error); print_nl();",
            f'  print_bool(cdr.data == "{esc(dict_data + dict_data)}"); print_nl();',
            f'  str pdid1 = "{esc(dict_id1)}";',
            f'  str pdid2 = "{esc(dict_id2)}";',
            f'  str pdid3 = "{esc(dict_id3)}";',
            f'  str pdzero = "{esc(dict_zero)}";',
            f'  str pdtrunc = "{esc(dict_trunc)}";',
        ]
        for tag in ("pdid1", "pdid2", "pdid3", "pdzero", "pdtrunc"):
            lines.extend([
                f"  compress::CompressResult pr_{tag} = compress::zstd_decompress_checked({tag});",
                f"  print_bool(pr_{tag}.ok); print_nl(); print_i32(pr_{tag}.error); print_nl();",
                f"  compress::CompressResult dr_{tag} = compress::zstd_decompress_dict_checked({tag}, d);",
                f"  print_bool(dr_{tag}.ok); print_nl(); print_i32(dr_{tag}.error); print_nl();",
            ])
        lines.extend([
            f'  str catid = str_concat(pd, "{esc(dict_id1)}");',
            "  compress::CompressResult cid = compress::zstd_decompress_dict_checked(catid, d);",
            "  print_bool(cid.ok); print_nl(); print_i32(cid.error); print_nl();",
            "  print_bool(cid.data == \"" + esc(dict_data) + "\"); print_nl();",
            f'  str rep0 = "{esc(rep0_data)}";',
            f'  str rep1 = "{esc(rep1_data)}";',
            f'  str rep2 = "{esc(rep2_data)}";',
            "  str f0 = compress::zstd_compress(rep0);",
            "  str f1 = compress::zstd_compress(rep1);",
            "  str f2 = compress::zstd_compress(rep2);",
            "  print_str(encoding::hex_encode(f0)); print_nl();",
            "  print_str(encoding::hex_encode(f1)); print_nl();",
            "  print_str(encoding::hex_encode(f2)); print_nl();",
            "  print_bool(compress::zstd_decompress(f0) == rep0); print_nl();",
            "  print_bool(compress::zstd_decompress(f1) == rep1); print_nl();",
            "  print_bool(compress::zstd_decompress(f2) == rep2); print_nl();",
            f'  str abc = "{esc(plain_abc)}";',
            "  compress::CompressResult er = compress::zstd_decompress_dict_checked(abc, \"\");",
            "  print_bool(er.ok); print_nl(); print_i32(er.error); print_nl();",
            "  print_bool(compress::zstd_compress_dict(\"\", d) == compress::zstd_compress(\"\")); print_nl();",
            "  return 0;",
            "}",
        ])
        source = "\n".join(lines) + "\n"
        with make_temp_dir() as tmp:
            path = Path(tmp) / "zstd_dict_repeat.lore"
            path.write_text(source, encoding="utf-8")
            vm = run_lang("run", path)
            self.assertEqual(vm.returncode, 0, vm.stderr)
            native = self._run_lore_native(tmp, "zstd_dict_repeat", source)
        self.assertEqual(vm.stdout, native)
        got = vm.stdout.splitlines()
        pos = 0

        def take(n=1):
            nonlocal pos
            out = got[pos:pos + n]
            pos += n
            return out

        self.assertEqual(take(3), ["true", "0", "true"])
        self.assertEqual(take(2), ["false", "3"])
        self.assertEqual(take(2), ["false", "1"])
        self.assertEqual(take(), ["true"])
        self.assertEqual(take(3), ["true", "0", "true"])
        self.assertEqual(take(3), ["true", "0", "true"])
        self.assertEqual(take(2), ["false", "6"])
        self.assertEqual(take(), ["true"])
        ours_hex = take()[0]
        self.assertEqual(take(), ["true"])
        self.assertEqual(take(), ["true"])
        self.assertEqual(take(2), ["false", "3"])
        self.assertEqual(take(2), ["false", "1"])
        self.assertEqual(take(), ["true"])
        self.assertEqual(take(3), ["true", "0", "true"])
        expected_direct = [
            ["false", "4", "false", "4"],
            ["false", "4", "false", "4"],
            ["false", "4", "false", "4"],
            ["false", "1", "false", "1"],
            ["false", "2", "false", "2"],
        ]
        for expected in expected_direct:
            self.assertEqual(take(4), expected)
        self.assertEqual(take(3), ["false", "4", "true"])
        f0_hex, f1_hex, f2_hex = take(3)
        self.assertEqual(take(3), ["true", "true", "true"])
        self.assertEqual(take(2), ["true", "0"])
        self.assertEqual(take(), ["true"])
        self.assertEqual(pos, len(got))

        self.assertEqual(zstd.decompress(bytes.fromhex(ours_hex), zstd_dict=dict_obj), dict_data)
        self.assertEqual(ours_hex != "", True)
        for frame_hex, data in [
            (f0_hex, rep0_data),
            (f1_hex, rep1_data),
            (f2_hex, rep2_data),
        ]:
            frame = bytes.fromhex(frame_hex)
            self.assertEqual(zstd.decompress(frame), data)
            syms = offset_symbols(frame)
            self.assertTrue(any(sym in (0, 1) for sym in syms))
        syms1 = offset_symbols(bytes.fromhex(f1_hex))
        self.assertIn(1, syms1)
        syms0 = offset_symbols(bytes.fromhex(f0_hex))
        self.assertIn(0, syms0)
        syms2 = offset_symbols(bytes.fromhex(f2_hex))
        self.assertEqual(syms2.count(0), 2)

    def test_csv_writer_python_interop(self):
        import csv
        import io

        def lore_bytes(data):
            return "".join(f"\\x{b:02x}" for b in data)

        rows = [
            ["a", "b,c", 'd"e', "line\nbreak", "é", ""],
            ["plain", ""],
        ]
        lines = [
            "import std::csv;",
            "fn main() -> i32 {",
            "  csv::CsvWriter w = csv::csv_writer_new();",
            '  str out = "";',
            '  csv::CsvWriteResult r = csv::csv_writer_field(&mut w, "a");',
            "  out = str_concat(out, r.chunk);",
            '  r = csv::csv_writer_field(&mut w, "b,c");',
            "  out = str_concat(out, r.chunk);",
            '  r = csv::csv_writer_field(&mut w, "d\\"e");',
            "  out = str_concat(out, r.chunk);",
            '  r = csv::csv_writer_field(&mut w, "line\\nbreak");',
            "  out = str_concat(out, r.chunk);",
            '  r = csv::csv_writer_field(&mut w, "é");',
            "  out = str_concat(out, r.chunk);",
            '  r = csv::csv_writer_field(&mut w, "");',
            "  out = str_concat(out, r.chunk);",
            "  out = str_concat(out, csv::csv_writer_end_row(&mut w).chunk);",
            '  r = csv::csv_writer_field(&mut w, "plain");',
            "  out = str_concat(out, r.chunk);",
            '  r = csv::csv_writer_field(&mut w, "");',
            "  out = str_concat(out, r.chunk);",
            "  out = str_concat(out, csv::csv_writer_end_row(&mut w).chunk);",
            "  print_str(out);",
            "  return 0;",
            "}",
        ]
        with make_temp_dir() as tmp:
            out = self._run_lore_native(tmp, "csv_writer_interop", "\n".join(lines) + "\n")
        self.assertEqual(list(csv.reader(io.StringIO(out))), rows)

        # Custom delimiter/quote/CRLF output decoded by Python.
        lines = [
            "import std::csv;",
            "fn main() -> i32 {",
            "  csv::CsvWriter w = csv::csv_writer_configured(59u8, 39u8, true).writer;",
            '  str out = "";',
            '  out = str_concat(out, csv::csv_writer_field(&mut w, "x;y").chunk);',
            '  out = str_concat(out, csv::csv_writer_field(&mut w, "it\'s").chunk);',
            "  out = str_concat(out, csv::csv_writer_end_row(&mut w).chunk);",
            "  assert(str_len(out) >= 2usize && out[str_len(out) - 2usize] == 13u8 && out[str_len(out) - 1usize] == 10u8);",
            "  print_str(out);",
            "  return 0;",
            "}",
        ]
        with make_temp_dir() as tmp:
            out = self._run_lore_native(tmp, "csv_writer_custom", "\n".join(lines) + "\n")
        self.assertEqual(
            list(csv.reader(io.StringIO(out), delimiter=";", quotechar="'")),
            [["x;y", "it's"]],
        )

        # Python csv.writer output parsed by Lang's streaming CSV reader.
        buf = io.StringIO()
        writer = csv.writer(buf, lineterminator="\n")
        py_rows = [["h1", "h,2", 'q"q'], ["multi\nline", ""]]
        writer.writerows(py_rows)
        py_csv = buf.getvalue()
        lines = [
            "import std::csv;",
            "fn main() -> i32 {",
            f'  str text = "{lore_bytes(py_csv.encode())}";',
            "  csv::CsvReader r = csv::csv_reader_new(text);",
            "  while true {",
            "    csv::CsvRead rd = csv::csv_reader_next(r);",
            "    if rd.done { break; }",
            "    print_i32(csv::field_count(rd.record));",
            '    print_str(":");',
            "    print_str(csv::field_at(rd.record, 0));",
            '    print_str("|");',
            "    print_str(csv::field_at(rd.record, 1));",
            '    print_str("|");',
            "    print_str(csv::field_at(rd.record, 2));",
            "    print_nl();",
            "    r = rd.next;",
            "  }",
            "  return 0;",
            "}",
        ]
        with make_temp_dir() as tmp:
            out = self._run_lore_native(tmp, "csv_python_parse", "\n".join(lines) + "\n")
        self.assertEqual(
            out,
            '3:h1|h,2|q"q\n2:multi\nline||\n',
        )


    def test_csv_config_python_interop(self):
        import csv as pycsv
        import io

        def lore_bytes(data):
            return "".join(f"\\x{b:02x}" for b in data)

        def run_both(tmp, name, source):
            path = Path(tmp) / f"{name}.lore"
            path.write_text(source, encoding="utf-8")
            vm = run_lang("run", path)
            self.assertEqual(vm.returncode, 0, vm.stderr)
            native = self._run_lore_native(tmp, name, source)
            self.assertEqual(vm.stdout, native)
            return vm.stdout

        # Python custom dialect (delimiter/quote/escapechar/no doubling/CRLF)
        # parsed by the configured strict Lang reader and compared field-by-field.
        rows = [
            ["x;y", "it's", "multi\nline", "back\\slash", "", "é"],
            ["a", "b", "c", "d", "e", "f"],
        ]
        buf = io.StringIO()
        pycsv.writer(
            buf, delimiter=";", quotechar="'", escapechar="\\",
            doublequote=False, quoting=pycsv.QUOTE_ALL,
            lineterminator="\r\n",
        ).writerows(rows)
        py_custom = buf.getvalue().encode("utf-8")
        source = "\n".join([
            "import std::csv;",
            "fn main() -> i32 {",
            f'  str text = "{lore_bytes(py_custom)}";',
            "  csv::CsvConfig cfg = csv::csv_config_new();",
            "  cfg.delimiter = 59u8;",
            "  cfg.quote = 39u8;",
            "  cfg.escape = 92u8;",
            "  cfg.double_quote = false;",
            "  cfg.newline = csv::CSV_EOL_CRLF;",
            "  csv::CsvReaderInit init = csv::csv_reader_configured(text, cfg);",
            "  assert(init.ok);",
            "  csv::CsvReader r = init.reader;",
            "  while true {",
            "    csv::CsvRead rd = csv::csv_reader_next(r);",
            "    assert(rd.ok);",
            "    if rd.done { break; }",
            "    i32 cnt = csv::field_count_with(rd.record, cfg);",
            "    print_i32(cnt);",
            '    print_str(":");',
            "    i32 j = 0;",
            "    while j < cnt {",
            '      if j > 0 { print_str("|"); }',
            "      print_str(csv::field_at_with(rd.record, j, cfg));",
            "      j = j + 1;",
            "    }",
            "    print_nl();",
            "    r = rd.next;",
            "  }",
            "  return 0;",
            "}",
            "",
        ])
        expected = "".join(
            f"{len(row)}:" + "|".join(row) + "\n" for row in rows
        )
        with make_temp_dir() as tmp:
            self.assertEqual(run_both(tmp, "csv_config_custom", source), expected)

            # Python default writer output with CRLF header + multiline parsed
            # by strict default config with header handling enabled.
            rows2 = [
                ["id", "value", "note"],
                ["1", "a,b", "line\nbreak"],
                ["2", 'q"q', ""],
            ]
            buf = io.StringIO()
            pycsv.writer(buf, lineterminator="\r\n").writerows(rows2)
            py_default = buf.getvalue().encode("utf-8")
            source = "\n".join([
                "import std::csv;",
                "fn main() -> i32 {",
                f'  str text = "{lore_bytes(py_default)}";',
                "  csv::CsvConfig cfg = csv::csv_config_new();",
                "  cfg.header = true;",
                "  csv::CsvReaderInit init = csv::csv_reader_configured(text, cfg);",
                "  assert(init.ok);",
                "  csv::CsvReader r = init.reader;",
                "  bool first = true;",
                "  while true {",
                "    csv::CsvRead rd = csv::csv_reader_next(r);",
                "    assert(rd.ok);",
                "    if first {",
                "      print_str(rd.header);",
                "      print_nl();",
                "      first = false;",
                "    }",
                "    if rd.done { break; }",
                "    i32 cnt = csv::field_count_with(rd.record, cfg);",
                "    print_i32(cnt);",
                '    print_str(":");',
                "    i32 j = 0;",
                "    while j < cnt {",
                '      if j > 0 { print_str("|"); }',
                "      print_str(csv::field_at_with(rd.record, j, cfg));",
                "      j = j + 1;",
                "    }",
                "    print_nl();",
                "    r = rd.next;",
                "  }",
                "  return 0;",
                "}",
                "",
            ])
            exp_lines = ["id,value,note\n"]
            for row in rows2[1:]:
                exp_lines.append(f"{len(row)}:" + "|".join(row) + "\n")
            self.assertEqual(
                run_both(tmp, "csv_config_header", source), "".join(exp_lines)
            )

            # Malformed-quoting/newline diagnostics: Python computes the exact
            # expected byte offset and 1-based line/column for each case.
            cases = [
                ("default", b'a"b,c\n', 3, 1),
                ("default", b'ok\n"a"x,b\n', 4, 6),
                ("default", b'a,b\n"c,d', 2, 8),
                ("escape", b'"a\\', 5, 2),
                ("nodouble", b'"a""b",c\n', 4, 3),
                ("lf", b'a,b\r\n', 6, 3),
                ("crlf", b'a,b\n', 7, 3),
                ("default", b'a\rb\n', 6, 1),
                ("default", b'"a"x', 4, 3),
            ]
            case_lines = [
                "import std::csv;",
                "fn main() -> i32 {",
                "  csv::CsvConfig cfg = csv::csv_config_new();",
            ]
            exp_case = []
            for idx, (kind, data, code, offset) in enumerate(cases):
                case_lines.append("  cfg = csv::csv_config_new();")
                if kind == "escape":
                    case_lines.append("  cfg.escape = 92u8;")
                elif kind == "nodouble":
                    case_lines.append("  cfg.double_quote = false;")
                elif kind == "lf":
                    case_lines.append("  cfg.newline = csv::CSV_EOL_LF;")
                elif kind == "crlf":
                    case_lines.append("  cfg.newline = csv::CSV_EOL_CRLF;")
                case_lines.append(
                    f'  csv::CsvStatus st{idx} = csv::csv_validate('
                    f'"{lore_bytes(data)}", cfg);'
                )
                case_lines.extend([
                    f"  print_i32(st{idx}.code);",
                    '  print_str(":");',
                    f"  print_i32(st{idx}.offset as i32);",
                    '  print_str(":");',
                    f"  print_i32(st{idx}.line);",
                    '  print_str(":");',
                    f"  print_i32(st{idx}.column);",
                    "  print_nl();",
                ])
                last_nl = data.rfind(b"\n", 0, offset)
                line = data[:offset].count(b"\n") + 1
                col = offset - last_nl
                exp_case.append(f"{code}:{offset}:{line}:{col}\n")
            case_lines.extend(["  return 0;", "}", ""])
            self.assertEqual(
                run_both(tmp, "csv_config_errors", "\n".join(case_lines)),
                "".join(exp_case),
            )

            # Large (>64 KiB) streaming input plus a malformed tail offset.
            big_src = r"""import std::csv;
import std::text;
fn main() -> i32 {
  str big = text::repeat("h1,h2\r\n", 1);
  str rec = str_concat("x,\"", text::repeat("y\nz", 40));
  rec = str_concat(rec, "\"\r\n");
  big = str_concat(big, text::repeat(rec, 523));
  csv::CsvConfig cfg = csv::csv_config_new();
  cfg.header = true;
  csv::CsvReaderInit init = csv::csv_reader_configured(big, cfg);
  csv::CsvReader r = init.reader;
  i32 rows = 0;
  i32 chars = 0;
  str h = "";
  while true {
    csv::CsvRead rd = csv::csv_reader_next(r);
    assert(rd.ok);
    if h == "" { h = rd.header; }
    if rd.done { break; }
    rows = rows + 1;
    if rows == 1 {
      assert(csv::field_count_with(rd.record, cfg) == 2);
      assert(csv::field_at_with(rd.record, 1, cfg) ==
             text::repeat("y\nz", 40));
    }
    chars = chars + str_len(rd.record) as i32;
    r = rd.next;
  }
  print_i32(rows);
  print_str("|");
  print_i32(chars);
  print_str("|");
  print_str(h);
  print_nl();
  str bad = str_concat(big, "\"unterminated\n");
  csv::CsvStatus st = csv::csv_validate(bad, csv::csv_config_new());
  print_i32(st.code);
  print_str("|");
  print_i32(st.offset as i32);
  print_nl();
  return 0;
}
"""
            rec_len = len(b'x,"') + 40 * len(b"y\nz") + len(b'"\r\n')
            big_len = len(b"h1,h2\r\n") + 523 * rec_len
            bad_len = big_len + len(b'"unterminated\n')
            record_sum = 523 * (rec_len - 2)
            self.assertGreater(big_len, 65536)
            self.assertEqual(
                run_both(tmp, "csv_config_large", big_src),
                f"523|{record_sum}|h1,h2\n2|{bad_len}\n",
            )

    def test_json_writer_python_interop(self):
        import json as pyjson

        lines = [
            "import std::json;",
            "fn main() -> i32 {",
            "  json::JsonWriter w = json::writer_new();",
            '  str out = "";',
            '  out = str_concat(out, json::writer_begin_object(&mut w).chunk);',
            '  out = str_concat(out, json::writer_key(&mut w, "text").chunk);',
            '  out = str_concat(out, json::writer_string(&mut w, "line\\n\\"é\\\\").chunk);',
            '  out = str_concat(out, json::writer_key(&mut w, "arr").chunk);',
            '  out = str_concat(out, json::writer_begin_array(&mut w).chunk);',
            '  out = str_concat(out, json::writer_i64(&mut w, -7i64).chunk);',
            '  out = str_concat(out, json::writer_number(&mut w, "-2.5e+3").chunk);',
            '  out = str_concat(out, json::writer_bool(&mut w, true).chunk);',
            '  out = str_concat(out, json::writer_null(&mut w).chunk);',
            '  out = str_concat(out, json::writer_begin_array(&mut w).chunk);',
            '  out = str_concat(out, json::writer_end_array(&mut w).chunk);',
            '  out = str_concat(out, json::writer_begin_object(&mut w).chunk);',
            '  out = str_concat(out, json::writer_end_object(&mut w).chunk);',
            '  out = str_concat(out, json::writer_end_array(&mut w).chunk);',
            '  out = str_concat(out, json::writer_key(&mut w, "u").chunk);',
            '  out = str_concat(out, json::writer_u64(&mut w, 18446744073709551615u64).chunk);',
            '  out = str_concat(out, json::writer_end_object(&mut w).chunk);',
            "  assert(json::writer_finish(&mut w).ok);",
            "  print_str(out);",
            "  print_nl();",
            "  json::JsonWriter pw = json::writer_new_pretty(2);",
            '  str pout = "";',
            '  pout = str_concat(pout, json::writer_begin_object(&mut pw).chunk);',
            '  pout = str_concat(pout, json::writer_key(&mut pw, "k").chunk);',
            '  pout = str_concat(pout, json::writer_begin_array(&mut pw).chunk);',
            '  pout = str_concat(pout, json::writer_string(&mut pw, "v").chunk);',
            '  pout = str_concat(pout, json::writer_bool(&mut pw, false).chunk);',
            '  pout = str_concat(pout, json::writer_end_array(&mut pw).chunk);',
            '  pout = str_concat(pout, json::writer_end_object(&mut pw).chunk);',
            "  assert(json::writer_finish(&mut pw).ok);",
            "  print_str(pout);",
            "  return 0;",
            "}",
        ]
        with make_temp_dir() as tmp:
            out = self._run_lore_native(tmp, "json_writer_interop", "\n".join(lines) + "\n")
        compact, pretty = out.split("\n", 1)
        expected = {
            "text": 'line\n"é\\',
            "arr": [-7, -2.5e3, True, None, [], {}],
            "u": 18446744073709551615,
        }
        self.assertEqual(pyjson.loads(compact), expected)
        self.assertEqual(pyjson.loads(pretty), {"k": ["v", False]})
        self.assertIn("\n  \"k\": [\n", pretty)


    def test_regex_python_interop(self):
        import re

        cases = [
            (r"(a+)(b+)", r"(a+)(b+)", "xxaaabbb"),
            (r"(?P<y>[0-9]{4})-(?P<m>[0-9]{2})", r"(?P<y>[0-9]{4})-(?P<m>[0-9]{2})", "on 2024-07!"),
            (r"foo(?=bar)", r"foo(?=bar)", "xxfoobar"),
            (r"foo(?!bar)", r"foo(?!bar)", "xxfoobaz"),
            (r"(?=(a+))a+b", r"(?=(a+))a+b", "aaab"),
            (r"\p{alpha}+", r"[A-Za-z]+", "12abc34"),
            (r"\p{digit}+", r"[0-9]+", "ab123"),
            (r"\P{digit}+", r"[^0-9]+", "abc12"),
            (r"[\p{alpha}\d]+", r"[A-Za-z0-9]+", "!!a1Z??"),
            (r"(a)|(b)", r"(a)|(b)", "b"),
            (r"z+", r"z+", "abc"),
            (r"a{2,4}?", r"a{2,4}?", "aaaaa"),
            (r"(?P<w>[A-Za-z]+)-(?P=w)", r"(?P<w>[A-Za-z]+)-(?P=w)", "xab-ab"),
            (r"(?i)[a-z]+", r"(?i)[a-z]+", "xAbC"),
            (r"\u0061+", r"\u0061+", "baaa"),
            (r"\U00000061+", r"\U00000061+", "baaa"),
        ]
        lines = [
            "import std::regex;",
            "fn main() -> i32 {",
        ]
        for i, (pat, _, txt) in enumerate(cases):
            esc_pat = pat.replace("\\", "\\\\").replace('"', '\\"')
            esc_txt = txt.replace("\\", "\\\\").replace('"', '\\"')
            lines.append(f'  str p{i} = "{esc_pat}";')
            lines.append(f'  str t{i} = "{esc_txt}";')
            lines.append(f"  regex::MatchResult r{i} = regex::search(p{i}, t{i});")
            lines.append(f"  print_bool(r{i}.ok);")
            lines.append(f"  print_str(\" \");")
            lines.append(f"  print_bool(r{i}.found);")
            lines.append(f"  print_str(\" \");")
            lines.append(f"  print_i32(r{i}.start);")
            lines.append(f"  print_str(\" \");")
            lines.append(f"  print_i32(r{i}.end);")
            lines.append(f"  print_str(\" \");")
            lines.append(f"  print_i32(r{i}.group_count);")
            lines.append(f"  i32 g{i} = 1;")
            lines.append(f"  while g{i} <= r{i}.group_count {{")
            lines.append(f"    print_str(\" \");")
            lines.append(f"    print_i32(r{i}.starts[g{i}]);")
            lines.append(f"    print_str(\",\");")
            lines.append(f"    print_i32(r{i}.ends[g{i}]);")
            lines.append(f"    g{i} = g{i} + 1;")
            lines.append("  }")
            lines.append("  print_nl();")
        lines.extend(["  return 0;", "}"])
        with make_temp_dir() as tmp:
            out = self._run_lore_native(tmp, "regex_interop", "\n".join(lines) + "\n")
        got = out.splitlines()
        self.assertEqual(len(got), len(cases))
        for line, (_, py_pat, txt) in zip(got, cases):
            parts = line.split()
            self.assertEqual(parts[0], "true")
            m = re.search(py_pat, txt)
            if m is None:
                self.assertEqual(parts[1:4], ["false", "-1", "-1"])
                continue
            self.assertEqual(parts[1], "true")
            self.assertEqual(int(parts[2]), m.start())
            self.assertEqual(int(parts[3]), m.end())
            self.assertEqual(int(parts[4]), len(m.groups()))
            spans = parts[5:]
            for gi, g in enumerate(m.groups()):
                if g is None:
                    exp = "-1,-1"
                else:
                    exp = f"{m.start(gi + 1)},{m.end(gi + 1)}"
                self.assertEqual(spans[gi], exp)

    def test_regex_extended_unicode_lookbehind_python_interop(self):
        import re
        import unicodedata

        def esc(s):
            return (s.replace("\\", "\\\\").replace('"', '\\"')
                     .replace("\n", "\\n"))

        def run_both(tmp, name, source):
            path = Path(tmp) / f"{name}.lore"
            path.write_text(source, encoding="utf-8")
            vm = run_lang("run", path)
            self.assertEqual(vm.returncode, 0, vm.stderr)
            native = self._run_lore_native(tmp, name, source)
            self.assertEqual(vm.stdout, native)
            return vm.stdout

        # (pattern, text, expected bool or None for Python re span check)
        prop_cases = [
            (r"\p{Deseret}+", "\U00010400\U00010428", True),
            (r"\p{Deseret}+", "\U00010400x", False),
            (r"\p{Adlam}+", "\U0001E900\U0001E922", True),
            (r"\p{Osage}+", "\U000104B0\U000104D8", True),
            (r"\p{Han}+", "\U00020000\U0002A6DF", True),
            (r"\p{L}+", "\U00020000\U0001E900", True),
            (r"\p{S}+", "😀🚀", True),
            (r"\p{Cf}+", "\u200b\u200c", True),
            (r"\p{Lu}", "\U00010400", True),
            (r"\p{Ll}", "\U00010428", True),
            (r"\p{Armenian}+", "Աա", True),
            (r"\p{Tamil}+", "தமிழ்", True),
            (r"\p{Runic}+", "ᚠᚢᚦ", True),
            (r"\p{Cherokee}+", "ᏣᎳᎩꭰ", True),
            (r"(?i)ß", "SS", True),
            (r"(?i)ß", "ss", True),
            (r"(?i)ß", "ß", True),
            (r"(?i)ẞ", "ss", True),
            (r"(?i)Straße", "STRASSE", True),
            (r"(?i)ﬃ", "FFI", True),
            (r"(?i)ﬄ", "FFL", True),
            (r"(?i)ﬆ", "ST", True),
            (r"(?i)(?<w>ß)-\k<w>", "ß-SS", True),
            (r"(?i)(?<w>ss)-\k<w>", "SS-ß", True),
            (r"(?i)(?<w>ss)-\k<w>", "SS-S", False),
            (r"(?<=foo)bar", "xxfoobar", None),
            (r"(?<!foo)bar", "xxbar", None),
            (r"(?<!foo)bar", "xxfoobar", None),
            (r"(?<=é)à", "xéà", None),
            (r"(?<=a+)(b)", "aaab", (3, 4)),
            (r"(?<=(?<=a)b)c", "abc", (2, 3)),
        ]
        for pat, text, expected in prop_cases:
            if expected is True and pat.startswith(r"\p{"):
                name = pat[3:-2]
                ch = text[0]
                cat = unicodedata.category(ch)
                if name == "Deseret":
                    self.assertIn("DESERET", unicodedata.name(ch))
                elif name == "Adlam":
                    self.assertIn("ADLAM", unicodedata.name(ch))
                elif name == "Osage":
                    self.assertIn("OSAGE", unicodedata.name(ch))
                elif name == "Han":
                    self.assertIn("CJK", unicodedata.name(ch))
                elif name == "L":
                    self.assertTrue(cat.startswith("L"))
                elif name == "S":
                    self.assertTrue(cat.startswith("S"))
                elif name == "Cf":
                    self.assertEqual(cat, "Cf")
                elif name == "Lu":
                    self.assertEqual(cat, "Lu")
                elif name == "Ll":
                    self.assertEqual(cat, "Ll")
            if pat.startswith("(?i)") and "ß" in pat:
                self.assertTrue("straße".casefold() == "strasse")
        search_classes = {}
        for pat, text, expected in prop_cases:
            if expected is None:
                search_classes[(pat, text)] = "re"
            elif isinstance(expected, tuple):
                search_classes[(pat, text)] = "fixed"
        lines = [
            "import std::regex;",
            "fn main() -> i32 {",
        ]
        for i, (pat, text, _) in enumerate(prop_cases):
            lines.append(f'  str p{i} = "{esc(pat)}";')
            lines.append(f'  str t{i} = "{esc(text)}";')
            if (pat, text) in search_classes:
                lines.append(f"  regex::MatchResult r{i} = regex::search(p{i}, t{i});")
                lines.append(f"  print_bool(r{i}.ok);")
                lines.append("  print_str(\" \");")
                lines.append(f"  print_bool(r{i}.found);")
                lines.append("  print_str(\" \");")
                lines.append(f"  print_i32(r{i}.start);")
                lines.append("  print_str(\" \");")
                lines.append(f"  print_i32(r{i}.end);")
            else:
                lines.append(f"  print_bool(regex::full_match(p{i}, t{i}));")
            lines.append("  print_nl();")
        lines.extend(["  return 0;", "}"])
        source = "\n".join(lines) + "\n"
        with make_temp_dir() as tmp:
            out = run_both(tmp, "regex_ext_interop", source)
        got = out.splitlines()
        self.assertEqual(len(got), len(prop_cases))
        for line, (pat, text, expected) in zip(got, prop_cases):
            if (pat, text) in search_classes:
                parts = line.split()
                self.assertEqual(parts[0], "true")
                if search_classes[(pat, text)] == "re":
                    m = re.search(pat, text)
                    if m is None:
                        self.assertEqual(parts[1:], ["false", "-1", "-1"])
                    else:
                        self.assertEqual(parts[1], "true")
                        self.assertEqual(
                            int(parts[2]),
                            len(text[:m.start()].encode("utf-8")))
                        self.assertEqual(
                            int(parts[3]),
                            len(text[:m.end()].encode("utf-8")))
                else:
                    st, en = expected
                    self.assertEqual(parts[1:], ["true", str(st), str(en)])
            else:
                if pat.startswith("(?i)") and "ß" in pat:
                    expected = True
                self.assertEqual(line, "true" if expected else "false", (pat, text))
        self.assertEqual(
            "Straße".casefold() == "strasse" and "ﬃ".casefold() == "ffi", True
        )

    def test_zstd_streaming_python_interop(self):
        from compression import zstd

        data = (b"streaming-zstd-interop-payload-0123456789\n" * 18)
        data2 = b"second-frame-" + b"xyz" * 40
        py_frames = [
            zstd.compress(data, level=1),
            zstd.compress(data,
                          options={zstd.CompressionParameter.checksum_flag: 1}),
            zstd.compress(data2, level=1),
            zstd.compress(data, level=1) + zstd.compress(data2, level=1),
        ]
        skip = b"\x50\x2a\x4d\x18\x03\x00\x00\x00abc"
        lines = [
            "import std::compress;",
            "import std::encoding;",
            "import std::text;",
            "fn main() -> i32 {",
            f'  str data = "{self._lore_bytes_esc(data)}";',
            f'  str data2 = "{self._lore_bytes_esc(data2)}";',
            "  compress::ZstdEncoder e = compress::zstd_encoder_init();",
            "  usize off = 0usize;",
            "  while off < str_len(data) {",
            "    usize take = 61usize;",
            "    if take > str_len(data) - off { take = str_len(data) - off; }",
            "    e = compress::zstd_encoder_update(e, text::slice(data, off, take));",
            "    off = off + take;",
            "  }",
            "  print_str(encoding::hex_encode(compress::zstd_encoder_final(e)));",
            "  print_nl();",
            f'  str skip = "{self._lore_bytes_esc(skip)}";',
        ]
        for i, frame in enumerate(py_frames):
            lines.append(f'  str f{i} = "{self._lore_bytes_esc(frame)}";')
            if i == 3:
                lines.append(f'  str all{i} = str_concat(str_concat(f{i}, skip), "{self._lore_bytes_esc(py_frames[1])}");')
                lines.append(f"  compress::ZstdDecoder d{i} = compress::zstd_decoder_init();")
                lines.append(f"  usize p{i} = 0usize;")
                lines.append(f"  while p{i} < str_len(all{i}) {{")
                lines.append(f"    d{i} = compress::zstd_decoder_update(d{i}, text::slice(all{i}, p{i}, 1usize));")
                lines.append(f"    p{i} = p{i} + 1usize;")
                lines.append("  }")
                lines.append(f"  compress::CompressResult r{i} = compress::zstd_decoder_finish(d{i});")
                lines.append(f"  print_bool(r{i}.ok);")
                lines.append("  print_str(\" \");")
                lines.append(f"  print_i32(r{i}.error);")
                lines.append("  print_str(\" \");")
                lines.append(f"  print_str(encoding::hex_encode(r{i}.data));")
            else:
                lines.append(f"  compress::ZstdDecoder d{i} = compress::zstd_decoder_init();")
                lines.append(f"  compress::ZstdDecoder d{i}b = compress::zstd_decoder_update(d{i}, text::slice(f{i}, 0usize, 3usize));")
                lines.append(f"  compress::CompressResult r{i} = compress::zstd_decoder_finish(compress::zstd_decoder_update(d{i}b, text::slice(f{i}, 3usize, str_len(f{i}) - 3usize)));")
                lines.append(f"  print_bool(r{i}.ok);")
                lines.append("  print_str(\" \");")
                lines.append(f"  print_i32(r{i}.error);")
                lines.append("  print_str(\" \");")
                lines.append(f"  print_str(encoding::hex_encode(r{i}.data));")
            lines.append("  print_nl();")
        lines.extend(["  return 0;", "}"])
        source = "\n".join(lines) + "\n"
        with make_temp_dir() as tmp:
            path = Path(tmp) / "zstd_stream_interop.lore"
            path.write_text(source, encoding="utf-8")
            vm = run_lang("run", path)
            self.assertEqual(vm.returncode, 0, vm.stderr)
            native = self._run_lore_native(tmp, "zstd_stream_interop", source)
            self.assertEqual(vm.stdout, native)
            out = vm.stdout
        got = out.splitlines()
        self.assertEqual(len(got), 5)
        our_frame = bytes.fromhex(got[0])
        self.assertEqual(zstd.decompress(our_frame), data)
        self.assertEqual(bytes.fromhex(got[1].split()[2]), data)
        self.assertEqual(got[1].split()[:2], ["true", "0"])
        self.assertEqual(bytes.fromhex(got[2].split()[2]), data)
        self.assertEqual(got[2].split()[:2], ["true", "0"])
        self.assertEqual(bytes.fromhex(got[3].split()[2]), data2)
        self.assertEqual(bytes.fromhex(got[4].split()[2]),
                         data + data2 + data)

    def test_csv_feed_and_writer_policy_python_interop(self):
        import csv as pycsv
        import io

        def run_both(tmp, name, source):
            path = Path(tmp) / f"{name}.lore"
            path.write_text(source, encoding="utf-8")
            vm = run_lang("run", path)
            self.assertEqual(vm.returncode, 0, vm.stderr)
            native = self._run_lore_native(tmp, name, source)
            self.assertEqual(vm.stdout, native)
            return vm.stdout

        rows = [
            ["x;y", "it's", "multi\nline", "back\\slash", "é", ""],
            ["a", "b,c", 'q"q', "end"],
        ]
        buf = io.StringIO()
        pycsv.writer(
            buf, delimiter=";", quotechar="'", escapechar="\\",
            doublequote=False, quoting=pycsv.QUOTE_ALL,
            lineterminator="\r\n",
        ).writerows(rows)
        py_csv = buf.getvalue().encode("utf-8")
        source = "\n".join([
            "import std::csv;",
            "fn main() -> i32 {",
            f'  str text = "{self._lore_bytes_esc(py_csv)}";',
            "  csv::CsvConfig cfg = csv::csv_config_new();",
            "  cfg.delimiter = 59u8;",
            "  cfg.quote = 39u8;",
            "  cfg.escape = 92u8;",
            "  cfg.double_quote = false;",
            "  cfg.newline = csv::CSV_EOL_CRLF;",
            "  csv::CsvFeedInit init = csv::csv_feed_new(cfg);",
            "  assert(init.ok);",
            "  csv::CsvFeedReader f = init.reader;",
            "  usize off = 0usize;",
            "  while off < str_len(text) {",
            "    assert(csv::csv_feed_update(&mut f, text[off..]).ok);",
            "    while true {",
            "      csv::CsvFeedRead rd = csv::csv_feed_next(&mut f);",
            "      assert(rd.ok);",
            "      if !rd.available { break; }",
            "      i32 cnt = csv::field_count_with(rd.record, cfg);",
            "      print_i32(cnt);",
            '      print_str(":");',
            "      i32 j = 0;",
            "      while j < cnt {",
            '        if j > 0 { print_str("|"); }',
            "        print_str(csv::field_at_with(rd.record, j, cfg));",
            "        j = j + 1;",
            "      }",
            "      print_nl();",
            "    }",
            "    off = off + 1usize;",
            "  }",
            "  assert(csv::csv_feed_finish(&mut f).ok);",
            "  while true {",
            "    csv::CsvFeedRead rd = csv::csv_feed_next(&mut f);",
            "    assert(rd.ok);",
            "    if rd.done { break; }",
            "    if rd.available {",
            "      print_str(\"late:\"); print_str(rd.record); print_nl();",
            "    }",
            "  }",
            "  return 0;",
            "}",
            "",
        ])
        # Replace the slice shorthand with supported text::slice import use.
        source = source.replace("text[off..]", "text::slice(text, off, 1usize)")
        source = source.replace("import std::csv;", "import std::csv;\nimport std::text;")
        expected_rows = "".join(
            f"{len(r)}:" + "|".join(r) + "\n" for r in rows
        )
        with make_temp_dir() as tmp:
            self.assertEqual(run_both(tmp, "csv_feed_py", source), expected_rows)

            # Lang writer escape policy output parsed by Python csv.reader.
            def lore_lit(v):
                return '"' + (v.replace("\\", "\\\\")
                              .replace('"', '\\"')
                              .replace("\n", "\\n")) + '"'

            wlines = [
                "import std::csv;",
                "import std::encoding;",
                "fn main() -> i32 {",
                "  csv::CsvWriteInit wi = csv::csv_writer_configured_policy(",
                "    59u8, 39u8, 92u8, false, true, true);",
                "  assert(wi.ok);",
                "  csv::CsvWriter w = wi.writer;",
                "  str out = \"\";",
            ]
            for row in rows:
                for val in row:
                    wlines.append(
                        f"  out = str_concat(out, csv::csv_writer_field(&mut w, {lore_lit(val)}).chunk);")
                wlines.append(
                    "  out = str_concat(out, csv::csv_writer_end_row(&mut w).chunk);")
            wlines.extend([
                "  print_str(encoding::hex_encode(out));",
                "  print_nl();",
                "  return 0;",
                "}",
                "",
            ])
            source = "\n".join(wlines)
            hex_out = run_both(tmp, "csv_writer_policy_py", source).strip()
        emitted = bytes.fromhex(hex_out).decode("utf-8")
        got_rows = list(pycsv.reader(
            io.StringIO(emitted), delimiter=";", quotechar="'",
            escapechar="\\", doublequote=False, quoting=pycsv.QUOTE_ALL,
        ))
        self.assertEqual(got_rows, rows)

    def test_toml_dom_builder_python_interop(self):
        import datetime as pydt
        import tomllib

        lines = [
            "import std::toml;",
            "import std::encoding;",
            "fn main() -> i32 {",
            "  toml::TomlDom d = toml::dom_new_table();",
            "  assert(toml::dom_table_put_string(&mut d, 0, \"name\", \"lore\").ok);",
            "  assert(toml::dom_table_put_integer(&mut d, 0, \"n\", -42i64).ok);",
            "  assert(toml::dom_table_put_float(&mut d, 0, \"f\", \"1.5\").ok);",
            "  assert(toml::dom_table_put_bool(&mut d, 0, \"ok\", true).ok);",
            "  assert(toml::dom_table_put_datetime(&mut d, 0, \"dt\",",
            "    \"2024-02-29T12:30:00Z\").ok);",
            "  assert(toml::dom_table_put_datetime(&mut d, 0, \"ld\", \"2024-02-29\").ok);",
            "  toml::TomlDomNodeResult t = toml::dom_table_put_table(&mut d, 0, \"server\");",
            "  assert(t.ok);",
            "  assert(toml::dom_table_put_string(&mut d, t.node, \"host\", \"localhost\").ok);",
            "  toml::TomlDomNodeResult a = toml::dom_table_put_array(&mut d, 0, \"xs\");",
            "  assert(a.ok);",
            "  assert(toml::dom_array_append_integer(&mut d, a.node, 1i64).ok);",
            "  assert(toml::dom_array_append_string(&mut d, a.node, \"x\").ok);",
            "  toml::TomlDomNodeResult items = toml::dom_table_put_array(&mut d, 0, \"items\");",
            "  assert(items.ok);",
            "  toml::TomlDomNodeResult it = toml::dom_array_append_table(&mut d, items.node);",
            "  assert(it.ok);",
            "  assert(toml::dom_table_put_string(&mut d, it.node, \"k\", \"v\").ok);",
            "  str canonical = toml::dom_write_canonical(&d);",
            "  print_str(encoding::hex_encode(canonical));",
            "  print_nl();",
            "  toml::Schema sc = toml::schema_new();",
            "  toml::SchemaAdd sa = toml::schema_add(sc,",
            "    toml::schema_local_datetime_range(\"l\", true,",
            "      \"2024-01-01T00:00:00\", \"2024-01-01T12:00:00.5\"));",
            "  assert(sa.ok); sc = sa.schema;",
            "  str[4] docs = [",
            "    \"l = 2024-01-01T06:00:00.25\\n\",",
            "    \"l = 2024-01-01T12:00:00.5\\n\",",
            "    \"l = 2024-01-01T12:00:00.51\\n\",",
            "    \"l = 2024-01-01T06:00:00Z\\n\"",
            "  ];",
            "  i32 i = 0;",
            "  while i < 4 {",
            "    toml::SchemaResult r = toml::validate_schema(docs[i], sc);",
            "    print_bool(r.ok); print_str(\" \"); print_i32(r.code); print_nl();",
            "    i = i + 1;",
            "  }",
            "  return 0;",
            "}",
            "",
        ]
        source = "\n".join(lines) + "\n"
        with make_temp_dir() as tmp:
            path = Path(tmp) / "toml_builder_interop.lore"
            path.write_text(source, encoding="utf-8")
            vm = run_lang("run", path)
            self.assertEqual(vm.returncode, 0, vm.stderr)
            native = self._run_lore_native(tmp, "toml_builder_interop", source)
            self.assertEqual(vm.stdout, native)
            out = vm.stdout
        first, rest = out.split("\n", 1)
        canonical = bytes.fromhex(first).decode("utf-8")
        doc = tomllib.loads(canonical)
        self.assertEqual(doc["name"], "lore")
        self.assertEqual(doc["n"], -42)
        self.assertEqual(doc["f"], 1.5)
        self.assertIs(doc["ok"], True)
        self.assertEqual(doc["dt"], pydt.datetime(2024, 2, 29, 12, 30,
                                                  tzinfo=pydt.timezone.utc))
        self.assertEqual(doc["ld"], pydt.date(2024, 2, 29))
        self.assertEqual(doc["server"]["host"], "localhost")
        self.assertEqual(doc["xs"], [1, "x"])
        self.assertEqual(doc["items"], [{"k": "v"}])
        lo = pydt.datetime(2024, 1, 1, 0, 0, 0)
        hi = pydt.datetime(2024, 1, 1, 12, 0, 0, 500000)
        docs = [
            pydt.datetime(2024, 1, 1, 6, 0, 0, 250000),
            hi,
            pydt.datetime(2024, 1, 1, 12, 0, 0, 510000),
        ]
        expected = []
        for d in docs:
            ok = lo <= d <= hi
            expected.append("true 0" if ok else "false 3")
        expected.append("false 2")
        self.assertEqual(rest.splitlines(), expected)

    def test_proptest_strategy_python_interop(self):
        import itertools

        mask = (1 << 64) - 1

        def splitmix64(state):
            z = (state + 0x9E3779B97F4A7C15) & mask
            z = ((z ^ (z >> 30)) * 0xBF58476D1CE4E5B9) & mask
            z = ((z ^ (z >> 27)) * 0x94D049BB133111EB) & mask
            return (z ^ (z >> 31)) & mask

        def sample_u64(seed, index):
            state = (seed + ((index & mask) * 0x9E3779B97F4A7C15)) & mask
            return splitmix64(state)

        def sample_i32(seed, index):
            raw = sample_u64(seed, index) & 0xFFFFFFFF
            return raw - (1 << 32) if raw >= (1 << 31) else raw

        def sample_range_i32(seed, index, lo, hi):
            if hi < lo:
                return lo
            span = (hi - lo + 1) & mask
            return lo + (sample_u64(seed, index) % span)

        def sample_ascii_str(seed, index, length):
            out = []
            for count in range(max(length, 0)):
                c = sample_u64(seed, index * 64 + count) & 255
                pick = c % 63
                if pick < 26:
                    out.append(chr(97 + pick))
                elif pick < 52:
                    out.append(chr(65 + pick - 26))
                elif pick < 62:
                    out.append(chr(48 + pick - 52))
                else:
                    out.append("_")
            return "".join(out)

        cases = [(42, 0), (7, 3), (9, 2), (11, 4), (123456789, 17)]
        lines = [
            "import std::proptest;",
            "import std::format;",
            "import std::prelude;",
            "fn main() -> i32 {",
            "  proptest::Strategy opt = proptest::strategy_option_i32(-5, 5);",
        ]
        expected = []
        for seed, idx in cases:
            lines.extend([
                f"  print_str(format::u64_to_str(proptest::sample_u64({seed}u64, {idx})));",
                "  print_nl();",
                f"  print_i32(proptest::sample_i32({seed}u64, {idx}));",
                "  print_nl();",
                f"  print_i32(proptest::sample_range_i32({seed}u64, {idx}, -10, 10));",
                "  print_nl();",
                f"  print_u32(proptest::sample_byte({seed}u64, {idx}) as u32);",
                "  print_nl();",
                f"  print_str(proptest::sample_ascii_str({seed}u64, {idx}, 5));",
                "  print_nl();",
                f"  print_bool(prelude::is_some(proptest::strategy_generate_option_i32(opt, {seed}u64, {idx})));",
                "  print_str(\":\");",
                f"  print_i32(prelude::unwrap_or_i32(proptest::strategy_generate_option_i32(opt, {seed}u64, {idx}), -999));",
                "  print_nl();",
            ])
            expected.append(str(sample_u64(seed, idx)))
            expected.append(str(sample_i32(seed, idx)))
            expected.append(str(sample_range_i32(seed, idx, -10, 10)))
            expected.append(str(sample_u64(seed, idx) & 255))
            expected.append(sample_ascii_str(seed, idx, 5))
            none = (sample_u64(seed, idx) & 3) == 0
            if none:
                expected.append("false:-999")
            else:
                val = sample_range_i32(seed, idx, -5, 5)
                expected.append(f"true:{val}")
        lines.extend([
            "  proptest::Exhaustive ex = proptest::exhaust_ascii_str(2, 100);",
            "  while !proptest::exhaust_done(ex) {",
            "    print_str(proptest::exhaust_value_str(ex));",
            "    print_nl();",
            "    ex = proptest::exhaust_next(ex);",
            "  }",
            "  return 0;",
            "}",
        ])
        for length in range(3):
            for chars in itertools.product("abc", repeat=length):
                expected.append("".join(chars))
        src = "\n".join(lines) + "\n"
        expected_text = "\n".join(expected) + "\n"
        with make_temp_dir() as tmp:
            path = Path(tmp) / "proptest_interop.lore"
            path.write_text(src, encoding="utf-8")
            vm = run_lang("run", path)
            self.assertEqual(vm.returncode, 0, vm.stderr)
            self.assertEqual(vm.stdout, expected_text)
            native = self._run_lore_native(tmp, "proptest_interop_native", src)
            self.assertEqual(native, expected_text)

    def test_verify_invariants_python_interop(self):
        ok_tuple = (0, -1, 0, 0)

        def bounds(arr, count, lo, hi):
            if count < 0 or lo > hi:
                return (8, -1, lo, hi)
            for i in range(count):
                v = arr[i]
                if v < lo:
                    return (1, i, v, lo)
                if v > hi:
                    return (1, i, v, hi)
            return ok_tuple

        def monotonic(arr, count):
            if count < 0:
                return (8, -1, count, 0)
            direction = 0
            for i in range(1, count):
                prev, cur = arr[i - 1], arr[i]
                if cur > prev:
                    if direction < 0:
                        return (2, i, prev, cur)
                    direction = 1
                elif cur < prev:
                    if direction > 0:
                        return (2, i, prev, cur)
                    direction = -1
            return ok_tuple

        def sorted_asc(arr, count):
            if count < 0:
                return (8, -1, count, 0)
            for i in range(1, count):
                if arr[i] < arr[i - 1]:
                    return (4, i, arr[i - 1], arr[i])
            return ok_tuple

        def unique(arr, count):
            if count < 0:
                return (8, -1, count, 0)
            for i in range(count):
                for j in range(i):
                    if arr[i] == arr[j]:
                        return (5, i, arr[j], arr[i])
            return ok_tuple

        def linear(arr, count):
            if count < 0:
                return (8, -1, count, 0)
            if count <= 2:
                return ok_tuple
            first = arr[0]
            delta = arr[1] - first
            for i in range(2, count):
                expected = first + i * delta
                if arr[i] != expected:
                    return (3, i, expected, arr[i])
            return ok_tuple

        def range_i32(v, lo, hi):
            if lo > hi:
                return (8, -1, lo, hi)
            if v < lo:
                return (1, -1, v, lo)
            if v > hi:
                return (1, -1, v, hi)
            return ok_tuple

        datasets = [
            ([1, 2, 3, 4], 4, 1, 4),
            ([4, 3, 2, 1], 4, 1, 4),
            ([1, 3, 2, 4], 4, 1, 4),
            ([1, 2, 1, 4], 4, 1, 4),
            ([2, 5, 8, 11], 4, 2, 11),
            ([2, 5, 9, 11], 4, 2, 11),
            ([5, 5, 5, 5], 4, 5, 5),
            ([1, 0, 0, 0], 1, 1, 1),
            ([2, 1, 4, 3], 4, 2, 3),
            ([1, 2, 3, 4], -1, 1, 4),
        ]
        lines = [
            "import std::verify;",
            "fn emit(r: verify::VerifyResult) {",
            "  print_i32(verify::result_code(r));",
            "  print_str(\",\");",
            "  print_i32(verify::result_index(r));",
            "  print_str(\",\");",
            "  print_i64(verify::result_left(r));",
            "  print_str(\",\");",
            "  print_i64(verify::result_right(r));",
            "  print_nl();",
            "}",
            "fn main() -> i32 {",
        ]
        expected = []
        for idx, (arr, count, lo, hi) in enumerate(datasets):
            padded = arr + [0] * (4 - len(arr))
            lines.append(
                f"  i32[4] a{idx} = [" + ", ".join(str(x) for x in padded) + "];"
            )
            lines.extend([
                f"  emit(verify::check_bounds_i32(&a{idx}, {count}, {lo}, {hi}));",
                f"  emit(verify::check_monotonic_i32(&a{idx}, {count}));",
                f"  emit(verify::check_sorted_i32(&a{idx}, {count}));",
                f"  emit(verify::check_unique_i32(&a{idx}, {count}));",
                f"  emit(verify::check_linear_i32(&a{idx}, {count}));",
            ])
            for result in (
                bounds(arr, count, lo, hi),
                monotonic(arr, count),
                sorted_asc(arr, count),
                unique(arr, count),
                linear(arr, count),
            ):
                expected.append(",".join(str(x) for x in result))
        range_cases = [(3, 1, 5), (0, 1, 5), (9, 1, 5), (0, 5, 1), (-2, -2, 0)]
        for v, lo, hi in range_cases:
            lines.append(f"  emit(verify::check_range_i32({v}, {lo}, {hi}));")
            expected.append(",".join(str(x) for x in range_i32(v, lo, hi)))
        lines.extend([
            '  emit(verify::check_contract(true, "ok"));',
            '  emit(verify::check_contract(false, "bad"));',
            "  emit(verify::check_implies(false, false));",
            "  emit(verify::check_implies(true, true));",
            "  emit(verify::check_implies(true, false));",
            "  emit(verify::check_refines_i32(4, 4));",
            "  emit(verify::check_refines_i32(4, 5));",
            "  emit(verify::check_refines_i64(8i64, 8i64));",
            "  emit(verify::check_refines_i64(8i64, 9i64));",
            "  return 0;",
            "}",
        ])
        for result in (
            (0, -1, 0, 0),
            (9, -1, 0, 0),
            (0, -1, 0, 0),
            (0, -1, 0, 0),
            (9, -1, 1, 0),
            (0, -1, 0, 0),
            (9, -1, 4, 5),
            (0, -1, 0, 0),
            (9, -1, 8, 9),
        ):
            expected.append(",".join(str(x) for x in result))
        src = "\n".join(lines) + "\n"
        expected_text = "\n".join(expected) + "\n"
        with make_temp_dir() as tmp:
            path = Path(tmp) / "verify_interop.lore"
            path.write_text(src, encoding="utf-8")
            vm = run_lang("run", path)
            self.assertEqual(vm.returncode, 0, vm.stderr)
            self.assertEqual(vm.stdout, expected_text)
            native = self._run_lore_native(tmp, "verify_interop_native", src)
            self.assertEqual(native, expected_text)


    def test_os_fd_process_temp_parity(self):
        with make_temp_dir() as tmp:
            base = str(Path(tmp) / "work")
            src = f"""import std::os;
import std::io;
import std::text;
fn main() -> i32 {{
  str dir = "{base}";
  os::remove_tree(dir);
  os::mkdir(dir);
  str f = text::concat(dir, "/marker");
  os::Fd fd = os::fd_open_write(f);
  os::fd_write_all(fd, "python-check");
  os::fd_close(fd);
  os::chmod(f, 384);
  str sub = text::concat(dir, "/sub");
  os::mkdir(sub);
  os::file_write(text::concat(sub, "/junk"), "j");
  os::remove_tree(sub);
  str ln = text::concat(dir, "/leftover-link");
  os::symlink("marker", ln);
  os::Fd r = os::fd_open_read(f);
  os::FdRead rr = os::fd_read(r, 64);
  os::fd_close(r);
  print_str(rr.data); print_nl();
  print_bool(os::stat(f).mode as i32 == 384); print_nl();
  print_bool(!os::file_exists(sub)); print_nl();
  os::LinkRead lr = os::readlink(ln);
  print_str(lr.target); print_nl();
  os::Pipe p = os::pipe();
  i32 pid = os::spawn_io("/bin/echo", "vm-native-aarch64\\0", -1,
                         os::fd_raw(p.write_fd), -1);
  os::fd_close(p.write_fd);
  os::FdRead pr = os::fd_read(p.read_fd, 64);
  os::fd_close(p.read_fd);
  print_str(pr.data);
  print_i32(os::wait(pid)); print_nl();
  os::EnvOverrides ov = os::env_overrides_set(os::env_overrides_new(),
                                              "LANG_PARITY", "ok");
  os::Pipe ep = os::pipe();
  i32 eid = os::spawn_ex("/bin/sh", "-c\\0echo $LANG_PARITY\\0", -1,
                         os::fd_raw(ep.write_fd), -1, "", ov);
  io::write_bool_line(eid > 0);
  os::fd_close(ep.write_fd);
  os::FdRead er = os::fd_read(ep.read_fd, 64);
  os::fd_close(ep.read_fd);
  print_str(er.data);
  print_i32(os::wait(eid)); print_nl();
  os::spawn_io("/definitely/missing/prog", "", -1, -1, -1);
  return 0;
}}
"""
            expected = ("python-check\ntrue\ntrue\nmarker\nvm-native-aarch64\n"
                        "0\ntrue\nok\n0\n")
            path = Path(tmp) / "os_fd_parity.lore"
            path.write_text(src, encoding="utf-8")
            vm = run_lang("run", path)
            self.assertEqual(vm.returncode, 0, vm.stderr)
            self.assertEqual(vm.stdout, expected)
            exe = Path(tmp) / "os_fd_parity_x64"
            bld = run_lang("build", path, "-o", exe)
            self.assertEqual(bld.returncode, 0, bld.stdout + bld.stderr)
            native = subprocess.run(
                [str(exe)], text=True, stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
            )
            self.assertEqual(native.returncode, 0, native.stderr)
            self.assertEqual(native.stdout, expected)
            self.assertEqual(Path(base, "marker").read_bytes(),
                             b"python-check")
            self.assertEqual(os.stat(Path(base, "marker")).st_mode & 0o777,
                             0o600)
            self.assertEqual(os.readlink(Path(base, "leftover-link")),
                             "marker")
            self.assertFalse(Path(base, "sub").exists())

            clang = shutil.which("clang")
            qemu = shutil.which("qemu-aarch64-static") or shutil.which(
                "qemu-aarch64")
            if clang and qemu:
                arm_exe = Path(tmp) / "os_fd_parity_a64"
                arm_bld = run_lang(
                    "build", "--backend=arm64", "--runtime=shared",
                    path, "-o", arm_exe,
                )
                self.assertEqual(
                    arm_bld.returncode, 0,
                    arm_bld.stdout + arm_bld.stderr,
                )
                arm = subprocess.run(
                    [qemu, str(arm_exe)], text=True,
                    stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                )
                self.assertEqual(arm.returncode, 0, arm.stderr)
                self.assertEqual(arm.stdout, expected)

    def test_net_python_tcp_udp_loopback_interop(self):
        import socket
        import time
        import threading

        src = r"""import std::net;
import std::os;
import std::io;

fn parse_port() -> i32 {
  return io::sr_parse_i32(io::sr_new(os::env("LANG_NET_PORT"))).value;
}

fn main() -> i32 provide { net::Net } {
  str role = os::env("LANG_NET_ROLE");
  i32 port = parse_port();
  if role == "tcp_client" {
    net::Socket s = net::socket(net::KIND_TCP);
    i32 rc = net::connect(s, net::IPV4_LOOPBACK, port, 5000);
    if rc != 0 {
      print_str("connect-fail");
      print_nl();
      net::close(s);
      return 1;
    }
    i64 sent = net::send_all(s, "hello-tcp", 5000);
    if sent != 9i64 {
      net::close(s);
      return 2;
    }
    net::RecvResult r = net::recv(s, 64, 5000);
    print_str("recv:");
    print_str(r.data);
    print_nl();
    net::close(s);
    if r.status != 7 {
      return 3;
    }
    return 0;
  }
  if role == "tcp_server" {
    net::Socket s = net::socket(net::KIND_TCP);
    if net::bind(s, net::IPV4_LOOPBACK, port) != 0 {
      print_str("bind-fail");
      print_nl();
      net::close(s);
      return 1;
    }
    if net::listen(s, 8) != 0 {
      net::close(s);
      return 2;
    }
    net::Socket c = net::accept(s, 5000);
    if !net::is_open(c) {
      net::close(s);
      return 3;
    }
    net::RecvResult r = net::recv(c, 64, 5000);
    print_str("got:");
    print_str(r.data);
    print_nl();
    i64 sent = net::send_all(c, "bye-tcp", 5000);
    net::close(c);
    net::close(s);
    if r.status != 9 || sent != 7i64 {
      return 4;
    }
    return 0;
  }
  if role == "udp_client" {
    net::Socket s = net::socket(net::KIND_UDP);
    i64 sent = net::send_to(s, net::IPV4_LOOPBACK, port, "hello-udp", 5000);
    if sent != 9i64 {
      net::close(s);
      return 1;
    }
    net::RecvFromResult r = net::recv_from(s, 64, 5000);
    print_str("recv:");
    print_str(r.data);
    print_str(":");
    print_str(net::format_ipv4(r.addr));
    print_nl();
    net::close(s);
    if r.status != 7 || r.addr != net::IPV4_LOOPBACK {
      return 2;
    }
    return 0;
  }
  if role == "udp_server" {
    net::Socket s = net::socket(net::KIND_UDP);
    if net::bind(s, net::IPV4_LOOPBACK, port) != 0 {
      print_str("bind-fail");
      print_nl();
      net::close(s);
      return 1;
    }
    net::RecvFromResult r = net::recv_from(s, 64, 5000);
    if r.status != 9 {
      net::close(s);
      return 2;
    }
    print_str("got:");
    print_str(r.data);
    print_nl();
    i64 sent = net::send_to(s, r.addr, r.port, "bye-udp", 5000);
    net::close(s);
    if sent != 7i64 {
      return 3;
    }
    return 0;
  }
  return 9;
}
"""
        with make_temp_dir() as tmp:
            tmp = Path(tmp)
            path = tmp / "net_interop.lore"
            path.write_text(src, encoding="utf-8")
            backends = [("vm", None)]
            native = tmp / "net_interop_native"
            bld = run_lang("build", path, "-o", native)
            self.assertEqual(bld.returncode, 0, bld.stdout + bld.stderr)
            backends.append(("native", native))
            clang = shutil.which("clang")
            qemu = shutil.which("qemu-aarch64-static") or shutil.which(
                "qemu-aarch64")
            if clang and qemu:
                arm_exe = tmp / "net_interop_a64"
                arm_bld = run_lang(
                    "build", "--backend=arm64", "--runtime=shared",
                    path, "-o", arm_exe,
                )
                self.assertEqual(arm_bld.returncode, 0,
                                 arm_bld.stdout + arm_bld.stderr)
                backends.append(("arm64", arm_exe))

            def invoke(backend, exe, role, port):
                env = dict(os.environ)
                env["LANG_NET_ROLE"] = role
                env["LANG_NET_PORT"] = str(port)
                if backend == "vm":
                    return [str(BIN), "run", str(path)], env
                if backend == "native":
                    return [str(exe)], env
                return [qemu, str(exe)], env

            def run_sync(backend, exe, role, port):
                cmd, env = invoke(backend, exe, role, port)
                return subprocess.run(
                    cmd, cwd=str(LANG_DIR), env=env, text=True,
                    stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                    timeout=30,
                )

            for backend, exe in backends:
                # TCP client -> Python server.
                ls = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
                ls.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
                ls.bind(("127.0.0.1", 0))
                ls.listen(1)
                port = ls.getsockname()[1]
                errs = []

                def serve_tcp():
                    try:
                        ls.settimeout(10)
                        conn, _ = ls.accept()
                        conn.settimeout(5)
                        data = conn.recv(64)
                        if data != b"hello-tcp":
                            raise AssertionError(f"tcp server got {data!r}")
                        conn.sendall(b"bye-tcp")
                        conn.close()
                    except Exception as exc:  # noqa: BLE001
                        errs.append(exc)
                    finally:
                        ls.close()

                t = threading.Thread(target=serve_tcp)
                t.start()
                proc = run_sync(backend, exe, "tcp_client", port)
                t.join(timeout=15)
                self.assertEqual(errs, [], f"{backend} tcp server: {errs}")
                self.assertEqual(proc.returncode, 0,
                                 f"{backend} tcp_client: {proc.stdout}{proc.stderr}")
                self.assertEqual(proc.stdout, "recv:bye-tcp\n")

                # UDP client -> Python server.
                us = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
                us.bind(("127.0.0.1", 0))
                uport = us.getsockname()[1]
                uerrs = []

                def serve_udp():
                    try:
                        us.settimeout(10)
                        data, addr = us.recvfrom(64)
                        if data != b"hello-udp":
                            raise AssertionError(f"udp server got {data!r}")
                        us.sendto(b"bye-udp", addr)
                    except Exception as exc:  # noqa: BLE001
                        uerrs.append(exc)
                    finally:
                        us.close()

                ut = threading.Thread(target=serve_udp)
                ut.start()
                uproc = run_sync(backend, exe, "udp_client", uport)
                ut.join(timeout=15)
                self.assertEqual(uerrs, [], f"{backend} udp server: {uerrs}")
                self.assertEqual(uproc.returncode, 0,
                                 f"{backend} udp_client: {uproc.stdout}{uproc.stderr}")
                self.assertEqual(uproc.stdout, "recv:bye-udp:127.0.0.1\n")

                # Python client -> Lore TCP server.
                ts = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
                ts.bind(("127.0.0.1", 0))
                tport = ts.getsockname()[1]
                ts.close()
                cmd, env = invoke(backend, exe, "tcp_server", tport)
                p = subprocess.Popen(
                    cmd, cwd=str(LANG_DIR), env=env, text=True,
                    stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                )
                deadline = time.time() + 10.0
                conn = None
                while time.time() < deadline:
                    try:
                        conn = socket.create_connection(
                            ("127.0.0.1", tport), timeout=0.5)
                        break
                    except OSError:
                        time.sleep(0.02)
                if conn is None:
                    p.kill()
                    out, err = p.communicate(timeout=10)
                    self.fail(f"{backend} tcp_server not reachable: {out}{err}")
                conn.settimeout(5)
                conn.sendall(b"hello-tcp")
                reply = conn.recv(64)
                conn.close()
                out, err = p.communicate(timeout=10)
                self.assertEqual(reply, b"bye-tcp", f"{backend} tcp reply")
                self.assertEqual(p.returncode, 0,
                                 f"{backend} tcp_server: {out}{err}")
                self.assertEqual(out, "got:hello-tcp\n")

                # Python client -> Lore UDP server.
                ps = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
                ps.bind(("127.0.0.1", 0))
                pport = ps.getsockname()[1]
                ps.close()
                cmd, env = invoke(backend, exe, "udp_server", pport)
                up = subprocess.Popen(
                    cmd, cwd=str(LANG_DIR), env=env, text=True,
                    stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                )
                uc = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
                uc.settimeout(0.1)
                deadline = time.time() + 10.0
                ureply = None
                while time.time() < deadline:
                    try:
                        uc.sendto(b"hello-udp", ("127.0.0.1", pport))
                    except OSError:
                        pass
                    try:
                        ureply, _ = uc.recvfrom(64)
                        break
                    except socket.timeout:
                        continue
                uc.close()
                if ureply is None:
                    up.kill()
                    out, err = up.communicate(timeout=10)
                    self.fail(f"{backend} udp_server no reply: {out}{err}")
                out, err = up.communicate(timeout=10)
                self.assertEqual(ureply, b"bye-udp", f"{backend} udp reply")
                self.assertEqual(up.returncode, 0,
                                 f"{backend} udp_server: {out}{err}")
                self.assertEqual(out, "got:hello-udp\n")

    def test_net_ipv6_dual_stack_loopback_interop(self):
        import socket
        import threading
        import time

        src = r"""import std::net;
import std::os;
import std::io;

fn parse_port() -> i32 {
  return io::sr_parse_i32(io::sr_new(os::env("LANG_NET6_PORT"))).value;
}

fn main() -> i32 provide { net::Net } {
  str role = os::env("LANG_NET6_ROLE");
  i32 port = parse_port();
  if role == "v6_tcp_client" {
    net::Socket s = net::socket_v6(net::KIND_TCP);
    if net::connect_v6(s, net::ipv6_loopback(), port, 5000) != 0 {
      print_str("connect-fail");
      print_nl();
      net::close(s);
      return 1;
    }
    if net::send_all(s, "hello-tcp6", 5000) != 10i64 {
      net::close(s);
      return 2;
    }
    net::RecvResult r = net::recv(s, 64, 5000);
    print_str("recv:");
    print_str(r.data);
    print_nl();
    net::close(s);
    if r.status != 8 {
      return 3;
    }
    return 0;
  }
  if role == "v6_tcp_server" {
    net::Socket s = net::socket_v6(net::KIND_TCP);
    if net::bind_v6(s, net::ipv6_loopback(), port) != 0 {
      print_str("bind-fail");
      print_nl();
      net::close(s);
      return 1;
    }
    if net::listen(s, 8) != 0 {
      net::close(s);
      return 2;
    }
    net::Socket c = net::accept(s, 5000);
    if !net::is_open(c) {
      net::close(s);
      return 3;
    }
    net::RecvResult r = net::recv(c, 64, 5000);
    print_str("got:");
    print_str(r.data);
    print_nl();
    i64 sent = net::send_all(c, "bye-tcp6", 5000);
    net::close(c);
    net::close(s);
    if r.status != 10 || sent != 8i64 {
      return 4;
    }
    return 0;
  }
  if role == "v6_udp_client" {
    net::Socket s = net::socket_v6(net::KIND_UDP);
    i64 sent = net::send_to_v6(s, net::ipv6_loopback(), port, "hello-udp6", 5000);
    if sent != 10i64 {
      net::close(s);
      return 1;
    }
    net::RecvFrom6Result r = net::recv_from_v6(s, 64, 5000);
    print_str("recv:");
    print_str(r.data);
    print_str(":");
    print_str(net::format_ipv6(r.addr));
    print_nl();
    net::close(s);
    if r.status != 8 || r.addr.hi != 0u64 || r.addr.lo != 1u64 {
      return 2;
    }
    return 0;
  }
  if role == "v6_udp_server" {
    net::Socket s = net::socket_v6(net::KIND_UDP);
    if net::bind_v6(s, net::ipv6_loopback(), port) != 0 {
      print_str("bind-fail");
      print_nl();
      net::close(s);
      return 1;
    }
    net::RecvFrom6Result r = net::recv_from_v6(s, 64, 5000);
    if r.status != 10 {
      net::close(s);
      return 2;
    }
    print_str("got:");
    print_str(r.data);
    print_nl();
    i64 sent = net::send_to_v6(s, r.addr, r.port, "bye-udp6", 5000);
    net::close(s);
    if sent != 8i64 {
      return 3;
    }
    return 0;
  }
  if role == "dual_tcp_server" {
    net::Socket s = net::socket_v6(net::KIND_TCP);
    if net::bind_v6(s, net::ipv6_any(), port) != 0 {
      print_str("bind-fail");
      print_nl();
      net::close(s);
      return 1;
    }
    if net::listen(s, 8) != 0 {
      net::close(s);
      return 2;
    }
    net::Socket c = net::accept(s, 5000);
    if !net::is_open(c) {
      net::close(s);
      return 3;
    }
    net::RecvResult r = net::recv(c, 64, 5000);
    print_str("got:");
    print_str(r.data);
    print_nl();
    i64 sent = net::send_all(c, "v4-out", 5000);
    net::close(c);
    net::close(s);
    if r.status != 5 || sent != 6i64 {
      return 4;
    }
    return 0;
  }
  if role == "dual_udp_server" {
    net::Socket s = net::socket_v6(net::KIND_UDP);
    if net::bind_v6(s, net::ipv6_any(), port) != 0 {
      print_str("bind-fail");
      print_nl();
      net::close(s);
      return 1;
    }
    net::RecvFrom6Result r = net::recv_from_v6(s, 64, 5000);
    if r.status != 6 {
      net::close(s);
      return 2;
    }
    print_str("got:");
    print_str(r.data);
    print_str(":");
    print_str(net::format_ipv6(r.addr));
    print_nl();
    net::Ipv4 mapped = net::ipv6_to_ipv4_mapped(r.addr);
    i64 sent = net::send_to_v6(s, r.addr, r.port, "v4-reply", 5000);
    net::close(s);
    if sent != 8i64 {
      return 3;
    }
    if mapped.status != 0 || mapped.addr != net::IPV4_LOOPBACK {
      return 4;
    }
    return 0;
  }
  return 9;
}
"""
        with make_temp_dir() as tmp:
            tmp = Path(tmp)
            path = tmp / "net6_interop.lore"
            path.write_text(src, encoding="utf-8")
            backends = [("vm", None)]
            native = tmp / "net6_interop_native"
            bld = run_lang("build", path, "-o", native)
            self.assertEqual(bld.returncode, 0, bld.stdout + bld.stderr)
            backends.append(("native", native))
            clang = shutil.which("clang")
            qemu = shutil.which("qemu-aarch64-static") or shutil.which(
                "qemu-aarch64")
            if clang and qemu:
                arm_exe = tmp / "net6_interop_a64"
                arm_bld = run_lang(
                    "build", "--backend=arm64", "--runtime=shared",
                    path, "-o", arm_exe,
                )
                self.assertEqual(arm_bld.returncode, 0,
                                 arm_bld.stdout + arm_bld.stderr)
                backends.append(("arm64", arm_exe))

            def invoke(backend, exe, role, port):
                env = dict(os.environ)
                env["LANG_NET6_ROLE"] = role
                env["LANG_NET6_PORT"] = str(port)
                if backend == "vm":
                    return [str(BIN), "run", str(path)], env
                if backend == "native":
                    return [str(exe)], env
                return [qemu, str(exe)], env

            def run_sync(backend, exe, role, port):
                cmd, env = invoke(backend, exe, role, port)
                return subprocess.run(
                    cmd, cwd=str(LANG_DIR), env=env, text=True,
                    stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                    timeout=30,
                )

            def free_port6(bind_addr, sock_type):
                probe = socket.socket(socket.AF_INET6, sock_type)
                probe.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
                probe.bind((bind_addr, 0))
                port = probe.getsockname()[1]
                probe.close()
                return port

            def start_process(backend, exe, role, port):
                cmd, env = invoke(backend, exe, role, port)
                return subprocess.Popen(
                    cmd, cwd=str(LANG_DIR), env=env, text=True,
                    stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                )

            def connect_retry6(port, timeout=10.0):
                deadline = time.time() + timeout
                while time.time() < deadline:
                    conn = socket.socket(socket.AF_INET6, socket.SOCK_STREAM)
                    conn.settimeout(0.5)
                    try:
                        conn.connect(("::1", port))
                        return conn
                    except OSError:
                        conn.close()
                        time.sleep(0.02)
                return None

            def connect_retry4(port, timeout=10.0):
                deadline = time.time() + timeout
                while time.time() < deadline:
                    try:
                        return socket.create_connection(
                            ("127.0.0.1", port), timeout=0.5)
                    except OSError:
                        time.sleep(0.02)
                return None

            for backend, exe in backends:
                # IPv6 TCP client -> Python IPv6 server.
                ls = socket.socket(socket.AF_INET6, socket.SOCK_STREAM)
                ls.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
                ls.bind(("::1", 0))
                ls.listen(1)
                port = ls.getsockname()[1]
                errs = []

                def serve_tcp6():
                    try:
                        ls.settimeout(10)
                        conn, _ = ls.accept()
                        conn.settimeout(5)
                        data = conn.recv(64)
                        if data != b"hello-tcp6":
                            raise AssertionError(f"tcp6 server got {data!r}")
                        conn.sendall(b"bye-tcp6")
                        conn.close()
                    except Exception as exc:  # noqa: BLE001
                        errs.append(exc)
                    finally:
                        ls.close()

                t = threading.Thread(target=serve_tcp6)
                t.start()
                proc = run_sync(backend, exe, "v6_tcp_client", port)
                t.join(timeout=15)
                self.assertEqual(errs, [], f"{backend} tcp6 server: {errs}")
                self.assertEqual(proc.returncode, 0,
                                 f"{backend} v6_tcp_client: "
                                 f"{proc.stdout}{proc.stderr}")
                self.assertEqual(proc.stdout, "recv:bye-tcp6\n")

                # IPv6 UDP client -> Python IPv6 server.
                us = socket.socket(socket.AF_INET6, socket.SOCK_DGRAM)
                us.bind(("::1", 0))
                uport = us.getsockname()[1]
                uerrs = []

                def serve_udp6():
                    try:
                        us.settimeout(10)
                        data, addr = us.recvfrom(64)
                        if data != b"hello-udp6":
                            raise AssertionError(f"udp6 server got {data!r}")
                        us.sendto(b"bye-udp6", addr)
                    except Exception as exc:  # noqa: BLE001
                        uerrs.append(exc)
                    finally:
                        us.close()

                ut = threading.Thread(target=serve_udp6)
                ut.start()
                uproc = run_sync(backend, exe, "v6_udp_client", uport)
                ut.join(timeout=15)
                self.assertEqual(uerrs, [], f"{backend} udp6 server: {uerrs}")
                self.assertEqual(uproc.returncode, 0,
                                 f"{backend} v6_udp_client: "
                                 f"{uproc.stdout}{uproc.stderr}")
                self.assertEqual(uproc.stdout, "recv:bye-udp6:::1\n")

                # Python IPv6 client -> Lore IPv6 TCP server.
                tport = free_port6("::1", socket.SOCK_STREAM)
                p = start_process(backend, exe, "v6_tcp_server", tport)
                conn = connect_retry6(tport)
                if conn is None:
                    p.kill()
                    out, err = p.communicate(timeout=10)
                    self.fail(f"{backend} v6_tcp_server not reachable: {out}{err}")
                conn.settimeout(5)
                conn.sendall(b"hello-tcp6")
                reply = conn.recv(64)
                conn.close()
                out, err = p.communicate(timeout=10)
                self.assertEqual(reply, b"bye-tcp6", f"{backend} tcp6 reply")
                self.assertEqual(p.returncode, 0,
                                 f"{backend} v6_tcp_server: {out}{err}")
                self.assertEqual(out, "got:hello-tcp6\n")

                # Python IPv6 UDP client -> Lore IPv6 UDP server.
                uport = free_port6("::1", socket.SOCK_DGRAM)
                up = start_process(backend, exe, "v6_udp_server", uport)
                uc = socket.socket(socket.AF_INET6, socket.SOCK_DGRAM)
                uc.settimeout(0.1)
                deadline = time.time() + 10.0
                ureply = None
                while time.time() < deadline:
                    try:
                        uc.sendto(b"hello-udp6", ("::1", uport))
                    except OSError:
                        pass
                    try:
                        ureply, _ = uc.recvfrom(64)
                        break
                    except socket.timeout:
                        continue
                uc.close()
                if ureply is None:
                    up.kill()
                    out, err = up.communicate(timeout=10)
                    self.fail(f"{backend} v6_udp_server no reply: {out}{err}")
                out, err = up.communicate(timeout=10)
                self.assertEqual(ureply, b"bye-udp6", f"{backend} udp6 reply")
                self.assertEqual(up.returncode, 0,
                                 f"{backend} v6_udp_server: {out}{err}")
                self.assertEqual(out, "got:hello-udp6\n")

                # Python IPv4 client -> Lore dual-stack TCP server.
                dport = free_port6("::", socket.SOCK_STREAM)
                dp = start_process(backend, exe, "dual_tcp_server", dport)
                dc = connect_retry4(dport)
                if dc is None:
                    dp.kill()
                    out, err = dp.communicate(timeout=10)
                    self.fail(f"{backend} dual_tcp_server not reachable: "
                              f"{out}{err}")
                dc.settimeout(5)
                dc.sendall(b"v4-in")
                dreply = dc.recv(64)
                dc.close()
                out, err = dp.communicate(timeout=10)
                self.assertEqual(dreply, b"v4-out", f"{backend} dual tcp reply")
                self.assertEqual(dp.returncode, 0,
                                 f"{backend} dual_tcp_server: {out}{err}")
                self.assertEqual(out, "got:v4-in\n")

                # Python IPv4 UDP client -> Lore dual-stack UDP server.
                duport = free_port6("::", socket.SOCK_DGRAM)
                dup = start_process(backend, exe, "dual_udp_server", duport)
                duc = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
                duc.settimeout(0.1)
                deadline = time.time() + 10.0
                dureply = None
                while time.time() < deadline:
                    try:
                        duc.sendto(b"v4-udp", ("127.0.0.1", duport))
                    except OSError:
                        pass
                    try:
                        dureply, _ = duc.recvfrom(64)
                        break
                    except socket.timeout:
                        continue
                duc.close()
                if dureply is None:
                    dup.kill()
                    out, err = dup.communicate(timeout=10)
                    self.fail(f"{backend} dual_udp_server no reply: {out}{err}")
                out, err = dup.communicate(timeout=10)
                self.assertEqual(dureply, b"v4-reply", f"{backend} dual udp reply")
                self.assertEqual(dup.returncode, 0,
                                 f"{backend} dual_udp_server: {out}{err}")
                self.assertEqual(out, "got:v4-udp:::ffff:127.0.0.1\n")

    def test_net_unix_socket_loopback_interop(self):
        import socket
        import threading
        import time

        src = r"""import std::net;
import std::os;

fn main() -> i32 provide { net::Net } {
  str role = os::env("LANG_UNIX_ROLE");
  str path = os::env("LANG_UNIX_PATH");
  str cpath = os::env("LANG_UNIX_CLIENT_PATH");
  if role == "stream_client" {
    net::Socket s = net::socket_unix(net::KIND_TCP);
    if !net::is_open(s) {
      return 1;
    }
    if net::connect_unix(s, path, 5000) != 0 {
      net::close(s);
      return 2;
    }
    if net::send_all(s, "hello-unix", 5000) != 10i64 {
      net::close(s);
      return 3;
    }
    net::RecvResult r = net::recv(s, 64, 5000);
    net::close(s);
    print_str("recv:");
    print_str(r.data);
    print_nl();
    if r.status != 9 {
      return 4;
    }
    return 0;
  }
  if role == "stream_server" {
    net::unix_unlink(path);
    net::Socket s = net::socket_unix(net::KIND_TCP);
    if !net::is_open(s) {
      return 1;
    }
    if net::bind_unix(s, path) != 0 || net::listen(s, 8) != 0 {
      net::close(s);
      net::unix_unlink(path);
      return 2;
    }
    net::Socket c = net::accept(s, 5000);
    if !net::is_open(c) {
      net::close(s);
      net::unix_unlink(path);
      return 3;
    }
    net::RecvResult r = net::recv(c, 64, 5000);
    print_str("got:");
    print_str(r.data);
    print_nl();
    i64 sent = net::send_all(c, "bye-unix", 5000);
    net::close(c);
    net::close(s);
    net::unix_unlink(path);
    if r.status != 10 || sent != 8i64 {
      return 4;
    }
    return 0;
  }
  if role == "dgram_client" {
    net::unix_unlink(cpath);
    net::Socket s = net::socket_unix(net::KIND_UDP);
    if !net::is_open(s) {
      return 1;
    }
    if net::bind_unix(s, cpath) != 0 {
      net::close(s);
      return 2;
    }
    if net::connect_unix(s, path, 5000) != 0 {
      net::close(s);
      net::unix_unlink(cpath);
      return 3;
    }
    if net::send(s, "unix-dgram", 5000) != 10i64 {
      net::close(s);
      net::unix_unlink(cpath);
      return 4;
    }
    net::RecvResult r = net::recv(s, 64, 5000);
    net::close(s);
    net::unix_unlink(cpath);
    print_str("recv:");
    print_str(r.data);
    print_nl();
    if r.status != 10 {
      return 5;
    }
    return 0;
  }
  if role == "dgram_server" {
    net::unix_unlink(path);
    net::Socket s = net::socket_unix(net::KIND_UDP);
    if !net::is_open(s) {
      return 1;
    }
    if net::bind_unix(s, path) != 0 {
      net::close(s);
      net::unix_unlink(path);
      return 2;
    }
    net::RecvResult r = net::recv(s, 64, 5000);
    print_str("got:");
    print_str(r.data);
    print_nl();
    if r.status != 10 {
      net::close(s);
      net::unix_unlink(path);
      return 3;
    }
    if net::connect_unix(s, cpath, 5000) != 0 {
      net::close(s);
      net::unix_unlink(path);
      return 4;
    }
    i64 sent = net::send(s, "bye-dgram", 5000);
    net::close(s);
    net::unix_unlink(path);
    if sent != 9i64 {
      return 5;
    }
    return 0;
  }
  return 9;
}
"""
        with make_temp_dir() as tmp:
            tmp = Path(tmp)
            path = tmp / "unix_interop.lore"
            path.write_text(src, encoding="utf-8")
            backends = [("vm", None)]
            native = tmp / "unix_interop_native"
            bld = run_lang("build", path, "-o", native)
            self.assertEqual(bld.returncode, 0, bld.stdout + bld.stderr)
            backends.append(("native", native))
            clang = shutil.which("clang")
            qemu = shutil.which("qemu-aarch64-static") or shutil.which(
                "qemu-aarch64")
            if clang and qemu:
                arm_exe = tmp / "unix_interop_a64"
                arm_bld = run_lang(
                    "build", "--backend=arm64", "--runtime=shared",
                    path, "-o", arm_exe,
                )
                self.assertEqual(arm_bld.returncode, 0,
                                 arm_bld.stdout + arm_bld.stderr)
                backends.append(("arm64", arm_exe))

            def invoke(backend, exe, role, sock, client_sock=""):
                env = dict(os.environ)
                env["LANG_UNIX_ROLE"] = role
                env["LANG_UNIX_PATH"] = str(sock)
                env["LANG_UNIX_CLIENT_PATH"] = str(client_sock)
                if backend == "vm":
                    return [str(BIN), "run", str(path)], env
                if backend == "native":
                    return [str(exe)], env
                return [qemu, str(exe)], env

            def run_sync(backend, exe, role, sock, client_sock=""):
                cmd, env = invoke(backend, exe, role, sock, client_sock)
                return subprocess.run(
                    cmd, cwd=str(LANG_DIR), env=env, text=True,
                    stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                    timeout=30,
                )

            def wait_path(p):
                deadline = time.time() + 10.0
                while time.time() < deadline:
                    if p.exists():
                        return True
                    time.sleep(0.01)
                return False

            for backend, exe in backends:
                spath = tmp / f"{backend}_stream.sock"
                if spath.exists():
                    spath.unlink()
                self.assertLess(len(str(spath)), 108)

                # Lore AF_UNIX stream client -> Python server.
                ls = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
                ls.bind(str(spath))
                ls.listen(1)
                errs = []

                def serve_stream():
                    try:
                        ls.settimeout(10)
                        conn, _ = ls.accept()
                        conn.settimeout(5)
                        data = conn.recv(64)
                        if data != b"hello-unix":
                            raise AssertionError(f"unix server got {data!r}")
                        conn.sendall(b"pong-unix")
                        conn.close()
                    except Exception as exc:  # noqa: BLE001
                        errs.append(exc)
                    finally:
                        ls.close()

                t = threading.Thread(target=serve_stream)
                t.start()
                proc = run_sync(backend, exe, "stream_client", spath)
                t.join(timeout=15)
                self.assertEqual(errs, [], f"{backend} unix stream: {errs}")
                self.assertEqual(proc.returncode, 0,
                                 f"{backend} unix client: {proc.stdout}{proc.stderr}")
                self.assertEqual(proc.stdout, "recv:pong-unix\n")
                if spath.exists():
                    spath.unlink()

                # Python client -> Lore AF_UNIX stream server.
                cmd, env = invoke(backend, exe, "stream_server", spath)
                p = subprocess.Popen(
                    cmd, cwd=str(LANG_DIR), env=env, text=True,
                    stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                )
                if not wait_path(spath):
                    p.kill()
                    out, err = p.communicate(timeout=10)
                    self.fail(f"{backend} unix server not ready: {out}{err}")
                conn = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
                conn.settimeout(5)
                deadline = time.time() + 10.0
                while True:
                    try:
                        conn.connect(str(spath))
                        break
                    except OSError:
                        if time.time() >= deadline:
                            conn.close()
                            p.kill()
                            out, err = p.communicate(timeout=10)
                            self.fail(f"{backend} unix server connect failed: "
                                      f"{out}{err}")
                        time.sleep(0.01)
                conn.sendall(b"hello-unix")
                reply = conn.recv(64)
                conn.close()
                out, err = p.communicate(timeout=10)
                self.assertEqual(reply, b"bye-unix", f"{backend} unix reply")
                self.assertEqual(p.returncode, 0,
                                 f"{backend} unix server: {out}{err}")
                self.assertEqual(out, "got:hello-unix\n")
                if spath.exists():
                    spath.unlink()

                # Lore AF_UNIX datagram client -> Python server.
                dpath = tmp / f"{backend}_dgram.sock"
                cpath = tmp / f"{backend}_dgram_client.sock"
                for qp in (dpath, cpath):
                    if qp.exists():
                        qp.unlink()
                us = socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM)
                us.bind(str(dpath))
                uerrs = []

                def serve_dgram():
                    try:
                        us.settimeout(10)
                        data, addr = us.recvfrom(64)
                        if data != b"unix-dgram":
                            raise AssertionError(f"unix dgram got {data!r}")
                        if not addr:
                            raise AssertionError("unix dgram missing source")
                        us.sendto(b"pong-dgram", addr)
                    except Exception as exc:  # noqa: BLE001
                        uerrs.append(exc)
                    finally:
                        us.close()

                ut = threading.Thread(target=serve_dgram)
                ut.start()
                uproc = run_sync(backend, exe, "dgram_client", dpath, cpath)
                ut.join(timeout=15)
                self.assertEqual(uerrs, [], f"{backend} unix dgram: {uerrs}")
                self.assertEqual(uproc.returncode, 0,
                                 f"{backend} unix dgram client: "
                                 f"{uproc.stdout}{uproc.stderr}")
                self.assertEqual(uproc.stdout, "recv:pong-dgram\n")
                for qp in (dpath, cpath):
                    if qp.exists():
                        qp.unlink()

                # Python AF_UNIX datagram client -> Lore server.
                cmd, env = invoke(backend, exe, "dgram_server", dpath, cpath)
                dp = subprocess.Popen(
                    cmd, cwd=str(LANG_DIR), env=env, text=True,
                    stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                )
                if not wait_path(dpath):
                    dp.kill()
                    out, err = dp.communicate(timeout=10)
                    self.fail(f"{backend} unix dgram server not ready: {out}{err}")
                dc = socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM)
                dc.bind(str(cpath))
                dc.settimeout(10)
                dc.sendto(b"unix-dgram", str(dpath))
                dreply, _ = dc.recvfrom(64)
                dc.close()
                out, err = dp.communicate(timeout=10)
                self.assertEqual(dreply, b"bye-dgram",
                                 f"{backend} unix dgram server reply")
                self.assertEqual(dp.returncode, 0,
                                 f"{backend} unix dgram server: {out}{err}")
                self.assertEqual(out, "got:unix-dgram\n")
                for qp in (dpath, cpath):
                    if qp.exists():
                        qp.unlink()

    def test_net_dns_resolution_loopback_interop(self):
        import socket
        import struct
        import threading

        qtype_a = 1
        qtype_aaaa = 28

        def encode_name(name):
            out = b""
            for label in name.rstrip(".").split("."):
                if label:
                    out += bytes([len(label)]) + label.encode("ascii")
            return out + b"\x00"

        def parse_query(pkt):
            if len(pkt) < 12:
                return None
            qid, flags, qd, an, ns, ar = struct.unpack_from("!HHHHHH", pkt, 0)
            pos = 12
            labels = []
            while pos < len(pkt):
                length = pkt[pos]
                pos += 1
                if length == 0:
                    break
                if length & 0xc0:
                    return None
                labels.append(pkt[pos:pos + length].decode("ascii", "replace"))
                pos += length
            if pos + 4 > len(pkt):
                return None
            qtype, qclass = struct.unpack_from("!HH", pkt, pos)
            pos += 4
            return qid, qd, qtype, qclass, ".".join(labels), pkt[12:pos]

        def make_response(query, transport):
            parsed = parse_query(query)
            if parsed is None:
                return None
            qid, qd, qtype, qclass, name, question = parsed
            if name == "slow.test":
                return None
            if name == "bad.test":
                flags = 0x8180
                header = struct.pack("!HHHHHH", (qid + 1) & 0xffff,
                                     flags, 1, 0, 0, 0)
                return header + question
            tc_names = {"trunc.test", "tcptc.test"}
            if transport == "udp" and name in tc_names:
                header = struct.pack("!HHHHHH", qid, 0x8380, 1, 0, 0, 0)
                return header + question
            if transport == "tcp" and name == "tcptc.test":
                header = struct.pack("!HHHHHH", qid, 0x8380, 1, 0, 0, 0)
                return header + question
            rcodes = {"nx.test": 3, "fail.test": 2, "refused.test": 5}
            if name in rcodes:
                header = struct.pack("!HHHHHH", qid,
                                     0x8180 | rcodes[name], 1, 0, 0, 0)
                return header + question
            if name == "nodata.test":
                header = struct.pack("!HHHHHH", qid, 0x8180, 1, 0, 0, 0)
                return header + question
            answers = {
                "alpha.test": {
                    qtype_a: bytes([10, 20, 30, 40]),
                    qtype_aaaa: bytes.fromhex(
                        "20010db8000000000000000000000001"),
                },
                "trunc.test": {qtype_a: bytes([10, 1, 2, 3])},
                "svc.corp.test": {qtype_a: bytes([10, 9, 8, 7])},
                "svc": {qtype_a: bytes([10, 4, 4, 4])},
            }
            if name not in answers:
                header = struct.pack("!HHHHHH", qid, 0x8183, 1, 0, 0, 0)
                return header + question
            rdata = answers[name].get(qtype)
            if rdata is None:
                header = struct.pack("!HHHHHH", qid, 0x8180, 1, 0, 0, 0)
                return header + question
            answer = (b"\xc0\x0c" + struct.pack("!HHIH", qtype, 1, 60,
                                                len(rdata)) + rdata)
            header = struct.pack("!HHHHHH", qid, 0x8180, 1, 1, 0, 0)
            return header + question + answer

        src = r"""import std::net;
import std::os;
import std::io;

fn main() -> i32 provide { net::Net } {
  i32 port = io::sr_parse_i32(io::sr_new(os::env("LANG_DNS_PORT"))).value;
  net::DnsConfig cfg = net::dns_config_default();
  assert(net::dns_config_add_server(&mut cfg, net::IPV4_LOOPBACK, port) == 0);
  assert(net::dns_config_set_limits(&mut cfg, 1000, 1, 1) == 0);

  net::Ipv4 a = net::resolve_ipv4(cfg, "alpha.test");
  assert(a.status == 0 && net::format_ipv4(a.addr) == "10.20.30.40");
  net::Ipv6 a6 = net::resolve_ipv6(cfg, "alpha.test");
  assert(a6.status == 0 && net::format_ipv6(a6.addr) == "2001:db8::1");
  assert(net::resolve_ipv4(cfg, "nx.test").status == net::ERR_DNS_NXDOMAIN);
  assert(net::resolve_ipv4(cfg, "fail.test").status ==
         net::ERR_DNS_SERVFAIL);
  assert(net::resolve_ipv4(cfg, "refused.test").status ==
         net::ERR_DNS_REFUSED);
  assert(net::resolve_ipv4(cfg, "nodata.test").status ==
         net::ERR_DNS_NO_DATA);
  assert(net::resolve_ipv4(cfg, "bad.test").status ==
         net::ERR_DNS_PROTOCOL);

  net::Ipv4 tc = net::resolve_ipv4(cfg, "trunc.test");
  assert(tc.status == 0 && net::format_ipv4(tc.addr) == "10.1.2.3");
  assert(net::resolve_ipv4(cfg, "tcptc.test").status ==
         net::ERR_DNS_TRUNCATED);

  net::DnsConfig to = net::dns_config_default();
  assert(net::dns_config_add_server(&mut to, net::IPV4_LOOPBACK, port) == 0);
  assert(net::dns_config_set_limits(&mut to, 100, 1, 1) == 0);
  assert(net::resolve_ipv4(to, "slow.test").status == net::ERR_TIMEOUT);

  net::DnsConfig sr = net::dns_config_default();
  assert(net::dns_config_add_server(&mut sr, net::IPV4_LOOPBACK, port) == 0);
  assert(net::dns_config_set_limits(&mut sr, 1000, 1, 2) == 0);
  assert(net::dns_config_add_search(&mut sr, "corp.test") == 0);
  assert(net::dns_config_add_search(&mut sr, "other.test") == 0);
  net::Ipv4 sv = net::resolve_ipv4(sr, "svc");
  assert(sv.status == 0 && net::format_ipv4(sv.addr) == "10.9.8.7");
  net::Ipv4 abs = net::resolve_ipv4(sr, "svc.");
  assert(abs.status == 0 && net::format_ipv4(abs.addr) == "10.4.4.4");

  net::DnsConfig hs = net::dns_config_default();
  assert(net::dns_config_add_server(&mut hs, net::IPV4_LOOPBACK, port) == 0);
  assert(net::dns_config_set_limits(&mut hs, 1000, 1, 1) == 0);
  str hosts = str_concat(
      "10.77.77.77 host.test alias.test\n",
      "2001:db8::77 v6host.test\n");
  assert(net::dns_config_set_hosts(&mut hs, hosts) == 0);
  net::Ipv4 hv = net::resolve_ipv4(hs, "host.test");
  assert(hv.status == 0 && net::format_ipv4(hv.addr) == "10.77.77.77");
  net::Ipv4 ha = net::resolve_ipv4(hs, "alias.test");
  assert(ha.status == 0 && net::format_ipv4(ha.addr) == "10.77.77.77");
  net::Ipv6 h6 = net::resolve_ipv6(hs, "v6host.test");
  assert(h6.status == 0 && net::format_ipv6(h6.addr) == "2001:db8::77");
  net::Ipv4 fallback = net::resolve_ipv4(hs, "alpha.test");
  assert(fallback.status == 0 &&
         net::format_ipv4(fallback.addr) == "10.20.30.40");
  print_str("dns-loopback-ok\n");
  return 0;
}
"""
        with make_temp_dir() as tmp:
            tmp = Path(tmp)
            path = tmp / "dns_interop.lore"
            path.write_text(src, encoding="utf-8")
            backends = [("vm", None)]
            native = tmp / "dns_interop_native"
            bld = run_lang("build", path, "-o", native)
            self.assertEqual(bld.returncode, 0, bld.stdout + bld.stderr)
            backends.append(("native", native))
            clang = shutil.which("clang")
            qemu = shutil.which("qemu-aarch64-static") or shutil.which(
                "qemu-aarch64")
            if clang and qemu:
                arm_exe = tmp / "dns_interop_a64"
                arm_bld = run_lang(
                    "build", "--backend=arm64", "--runtime=shared",
                    path, "-o", arm_exe,
                )
                self.assertEqual(arm_bld.returncode, 0,
                                 arm_bld.stdout + arm_bld.stderr)
                backends.append(("arm64", arm_exe))

            for backend, exe in backends:
                tcp = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
                tcp.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
                tcp.bind(("127.0.0.1", 0))
                port = tcp.getsockname()[1]
                tcp.listen(8)
                udp = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
                udp.bind(("127.0.0.1", port))
                stop = threading.Event()
                errs = []

                def serve_udp():
                    try:
                        udp.settimeout(0.2)
                        while not stop.is_set():
                            try:
                                data, addr = udp.recvfrom(4096)
                            except socket.timeout:
                                continue
                            resp = make_response(data, "udp")
                            if resp is not None:
                                udp.sendto(resp, addr)
                    except Exception as exc:  # noqa: BLE001
                        if not (stop.is_set() and isinstance(exc, OSError)):
                            errs.append(exc)

                def serve_tcp():
                    try:
                        tcp.settimeout(0.2)
                        while not stop.is_set():
                            try:
                                conn, _ = tcp.accept()
                            except socket.timeout:
                                continue
                            with conn:
                                conn.settimeout(2)
                                hdr = b""
                                while len(hdr) < 2:
                                    chunk = conn.recv(2 - len(hdr))
                                    if not chunk:
                                        break
                                    hdr += chunk
                                if len(hdr) != 2:
                                    continue
                                mlen = struct.unpack("!H", hdr)[0]
                                query = b""
                                while len(query) < mlen:
                                    chunk = conn.recv(mlen - len(query))
                                    if not chunk:
                                        break
                                    query += chunk
                                if len(query) != mlen:
                                    continue
                                resp = make_response(query, "tcp")
                                if resp is not None:
                                    conn.sendall(struct.pack("!H", len(resp)) +
                                                 resp)
                    except Exception as exc:  # noqa: BLE001
                        if not (stop.is_set() and isinstance(exc, OSError)):
                            errs.append(exc)

                ut = threading.Thread(target=serve_udp)
                tt = threading.Thread(target=serve_tcp)
                ut.start()
                tt.start()
                try:
                    if backend == "vm":
                        cmd = [str(BIN), "run", str(path)]
                    elif backend == "native":
                        cmd = [str(exe)]
                    else:
                        cmd = [qemu, str(exe)]
                    env = dict(os.environ)
                    env["LANG_DNS_PORT"] = str(port)
                    proc = subprocess.run(
                        cmd, cwd=str(LANG_DIR), env=env, text=True,
                        stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                        timeout=30,
                    )
                finally:
                    stop.set()
                    tcp.close()
                    udp.close()
                    ut.join(timeout=5)
                    tt.join(timeout=5)
                self.assertEqual(errs, [], f"{backend} dns server: {errs}")
                self.assertEqual(proc.returncode, 0,
                                 f"{backend} dns client: "
                                 f"{proc.stdout}{proc.stderr}")
                self.assertEqual(proc.stdout, "dns-loopback-ok\n")

    def test_http_client_loopback_interop(self):
        import socketserver
        import threading
        import time

        src = r"""import std::http;
import std::net;
import std::os;
import std::io;
import std::text;

fn base_url() -> str {
  return str_concat("http://127.0.0.1:", os::env("LANG_HTTP_PORT"));
}

fn err_status(url: str, timeout_ms: i32) -> i32 needs { net::Net } {
  return http::get(url, timeout_ms).status;
}

fn main() -> i32 provide { net::Net } {
  str base = base_url();
  str host = str_concat("127.0.0.1:", os::env("LANG_HTTP_PORT"));

  str echo_url = str_concat(base, "/echo?x=1");
  http::Request req = http::request_get(echo_url, 5000);
  assert(http::request_add_header(&mut req, "X-Client", "abc") == http::OK);
  http::Response r = http::fetch(req);
  assert(http::response_ok(r) && r.code == 200 && r.minor == 1);
  assert(http::response_header_count(r) == 3);
  assert(http::response_header_get(r, "content-type").value == "text/plain");
  assert(http::response_header_get(r, "x-echo").value == "yes");
  assert(http::response_header_at(r, 0).name == "Content-Type");
  str exp = "method=GET\ntarget=/echo?x=1\nhost=";
  exp = str_concat(exp, host);
  exp = str_concat(exp, "\nxclient=abc\ncl=\nbody=\n");
  assert(r.body == exp);
  print_str("get-ok"); print_nl();

  http::Response head_r = http::head(str_concat(base, "/head"), 5000);
  assert(head_r.status == http::OK && head_r.code == 200);
  assert(head_r.body == "");
  assert(http::response_header_get(head_r, "content-length").value == "123");
  assert(http::response_header_get(head_r, "x-head").value == "on");
  print_str("head-ok"); print_nl();

  http::Request post_req = http::request_post(
      str_concat(base, "/echo?p=1"), "post-body-123", 5000);
  assert(http::request_add_header(&mut post_req, "X-Client", "abc") ==
         http::OK);
  http::Response post_r = http::fetch(post_req);
  assert(post_r.status == http::OK && post_r.code == 200);
  str pexp = "method=POST\ntarget=/echo?p=1\nhost=";
  pexp = str_concat(pexp, host);
  pexp = str_concat(pexp, "\nxclient=abc\ncl=13\nbody=post-body-123\n");
  assert(post_r.body == pexp);
  print_str("post-ok"); print_nl();

  http::Response chunk_r = http::get(str_concat(base, "/chunked"), 5000);
  assert(chunk_r.status == http::OK && chunk_r.code == 200);
  assert(chunk_r.body == "hello world");
  assert(http::response_header_get(chunk_r, "transfer-encoding").value ==
         "chunked");
  print_str("chunked-ok"); print_nl();

  http::Response close_r = http::get(str_concat(base, "/close"), 5000);
  assert(close_r.status == http::OK && close_r.code == 200);
  assert(close_r.body == "close-body");
  assert(http::response_header_get(close_r, "x-mode").value == "close");
  print_str("close-ok"); print_nl();

  http::Response r204 = http::get(str_concat(base, "/status204"), 5000);
  assert(r204.status == http::OK && r204.code == 204 && r204.body == "");
  assert(http::response_header_get(r204, "content-length").value == "99");
  http::Response redir = http::get(str_concat(base, "/redirect"), 5000);
  assert(redir.status == http::OK && redir.code == 302 && redir.body == "");
  assert(http::response_header_get(redir, "location").value == "/get?a=1");
  print_str("status-ok"); print_nl();

  http::Response large = http::get(str_concat(base, "/large"), 5000);
  assert(large.status == http::OK && large.code == 200);
  assert(str_len(large.body) == 200000usize);
  assert(large.body[0usize] == 97u8 &&
         large.body[199999usize] == 97u8);
  http::Response largec = http::get(str_concat(base, "/large_chunked"), 5000);
  assert(largec.status == http::OK && largec.code == 200);
  assert(str_len(largec.body) == 200000usize);
  assert(largec.body[0usize] == 97u8 &&
         largec.body[199999usize] == 97u8);
  print_str("large-ok"); print_nl();

  i32 okcount = 0;
  i32 i = 0;
  while i < 8 {
    http::Response rr = http::get(str_concat(base, "/get?a=1"), 5000);
    if rr.status == http::OK && rr.code == 200 && rr.body == "hello" {
      okcount = okcount + 1;
    }
    i = i + 1;
  }
  assert(okcount == 8);
  print_str("repeat-ok"); print_nl();

  assert(err_status(str_concat(base, "/over_head"), 5000) == http::ERR_TOO_LARGE);
  assert(err_status(str_concat(base, "/over_close"), 5000) == http::ERR_TOO_LARGE);
  assert(err_status(str_concat(base, "/over_chunk"), 5000) == http::ERR_TOO_LARGE);
  assert(err_status(str_concat(base, "/bad_status"), 5000) == http::ERR_PROTOCOL);
  assert(err_status(str_concat(base, "/bad_header"), 5000) == http::ERR_PROTOCOL);
  assert(err_status(str_concat(base, "/dup_cl"), 5000) == http::ERR_PROTOCOL);
  assert(err_status(str_concat(base, "/cl_te"), 5000) == http::ERR_PROTOCOL);
  assert(err_status(str_concat(base, "/te_gzip"), 5000) == http::ERR_UNSUPPORTED);
  assert(err_status(str_concat(base, "/truncated"), 5000) == http::ERR_PROTOCOL);
  assert(err_status(str_concat(base, "/bad_chunk"), 5000) == http::ERR_PROTOCOL);
  assert(err_status(str_concat(base, "/huge_line"), 5000) == http::ERR_TOO_LARGE);
  assert(err_status(str_concat(base, "/partial_header"), 5000) == http::ERR_PROTOCOL);
  assert(err_status(str_concat(base, "/slow_head"), 100) == http::ERR_TIMEOUT);
  assert(err_status(str_concat(base, "/slow_body"), 100) == http::ERR_TIMEOUT);
  print_str("errors-ok"); print_nl();

  assert(http::get("https://127.0.0.1/", 5000).status ==
         http::ERR_UNSUPPORTED);
  assert(http::get("http://localhost/", 5000).status ==
         http::ERR_UNSUPPORTED);
  print_str("http-live-ok"); print_nl();
  return 0;
}
"""

        expected = (
            "get-ok\nhead-ok\npost-ok\nchunked-ok\nclose-ok\nstatus-ok\n"
            "large-ok\nrepeat-ok\nerrors-ok\nhttp-live-ok\n"
        )

        class HttpHandler(socketserver.BaseRequestHandler):
            def handle(self):
                conn = self.request
                conn.settimeout(5)
                try:
                    data = b""
                    while b"\r\n\r\n" not in data:
                        chunk = conn.recv(4096)
                        if not chunk:
                            return
                        data += chunk
                        if len(data) > 100000:
                            return
                    head, rest = data.split(b"\r\n\r\n", 1)
                    lines = head.split(b"\r\n")
                    parts = lines[0].decode("latin1").split(" ")
                    if len(parts) != 3:
                        conn.sendall(b"HTTP/1.1 400 Bad\r\nContent-Length: 0\r\n\r\n")
                        return
                    method, target, version = parts
                    headers = {}
                    for ln in lines[1:]:
                        if b":" not in ln:
                            conn.sendall(b"HTTP/1.1 400 Bad\r\nContent-Length: 0\r\n\r\n")
                            return
                        k, v = ln.split(b":", 1)
                        headers[k.decode("latin1").lower()] = \
                            v.decode("latin1").strip()
                    port = self.server.server_address[1]
                    if (version != "HTTP/1.1" or
                            headers.get("host") != f"127.0.0.1:{port}" or
                            headers.get("connection", "").lower() != "close"):
                        conn.sendall(b"HTTP/1.1 400 Bad\r\nContent-Length: 0\r\n\r\n")
                        return
                    cl = int(headers.get("content-length", "0") or "0")
                    while len(rest) < cl:
                        chunk = conn.recv(4096)
                        if not chunk:
                            break
                        rest += chunk
                    body_in = rest[:cl]
                    path = target.split("?", 1)[0]

                    def respond(status, reason, hdrs, body,
                                resp_version="HTTP/1.1"):
                        out = [f"{resp_version} {status} {reason}\r\n".encode()]
                        for k, v in hdrs:
                            out.append(f"{k}: {v}\r\n".encode())
                        out.append(b"\r\n")
                        out.append(body)
                        conn.sendall(b"".join(out))

                    if path == "/echo":
                        out = (
                            f"method={method}\ntarget={target}\n"
                            f"host={headers.get('host', '')}\n"
                            f"xclient={headers.get('x-client', '')}\n"
                            f"cl={headers.get('content-length', '')}\n"
                            f"body={body_in.decode('latin1')}\n"
                        ).encode()
                        respond(200, "OK", [
                            ("Content-Type", "text/plain"),
                            ("X-Echo", "yes"),
                            ("Content-Length", str(len(out))),
                        ], out)
                    elif path == "/get":
                        respond(200, "OK", [
                            ("Content-Type", "text/plain"),
                            ("X-Test", "yes"),
                            ("Content-Length", "5"),
                        ], b"hello")
                    elif path == "/head":
                        respond(200, "OK", [
                            ("Content-Length", "123"),
                            ("X-Head", "on"),
                        ], b"")
                    elif path == "/chunked":
                        conn.sendall(
                            b"HTTP/1.1 200 OK\r\n"
                            b"Content-Type: text/plain\r\n"
                            b"Transfer-Encoding: chunked\r\n\r\n"
                            b"5\r\nhello\r\n1;x=y\r\n \r\n5\r\nworld\r\n"
                            b"0\r\nX-Trailer: t\r\n\r\n"
                        )
                    elif path == "/close":
                        conn.sendall(
                            b"HTTP/1.0 200 OK\r\nX-Mode: close\r\n\r\n"
                            b"close-body"
                        )
                    elif path == "/status204":
                        conn.sendall(
                            b"HTTP/1.1 204 No Content\r\n"
                            b"Content-Length: 99\r\n\r\n"
                        )
                    elif path == "/redirect":
                        respond(302, "Found", [
                            ("Location", "/get?a=1"),
                            ("Content-Length", "0"),
                        ], b"")
                    elif path == "/large":
                        respond(200, "OK", [
                            ("Content-Type", "application/octet-stream"),
                            ("Content-Length", "200000"),
                        ], b"a" * 200000)
                    elif path == "/large_chunked":
                        out = [b"HTTP/1.1 200 OK\r\n"
                               b"Transfer-Encoding: chunked\r\n\r\n"]
                        for part in (b"a" * 70000, b"a" * 70000,
                                     b"a" * 60000):
                            out.append(f"{len(part):x}\r\n".encode())
                            out.append(part)
                            out.append(b"\r\n")
                        out.append(b"0\r\n\r\n")
                        conn.sendall(b"".join(out))
                    elif path == "/over_head":
                        conn.sendall(
                            b"HTTP/1.1 200 OK\r\n"
                            b"Content-Length: 1048577\r\n\r\n"
                        )
                    elif path == "/over_close":
                        conn.sendall(b"HTTP/1.0 200 OK\r\n\r\n")
                        try:
                            conn.sendall(b"a" * 1048577)
                        except OSError:
                            pass
                    elif path == "/over_chunk":
                        conn.sendall(
                            b"HTTP/1.1 200 OK\r\n"
                            b"Transfer-Encoding: chunked\r\n\r\n100001\r\n"
                        )
                    elif path == "/bad_status":
                        conn.sendall(
                            b"HTTP/2.0 200 OK\r\nContent-Length: 0\r\n\r\n"
                        )
                    elif path == "/bad_header":
                        conn.sendall(
                            b"HTTP/1.1 200 OK\r\nNoColon\r\n\r\n"
                        )
                    elif path == "/dup_cl":
                        conn.sendall(
                            b"HTTP/1.1 200 OK\r\nContent-Length: 1\r\n"
                            b"Content-Length: 1\r\n\r\na"
                        )
                    elif path == "/cl_te":
                        conn.sendall(
                            b"HTTP/1.1 200 OK\r\nContent-Length: 1\r\n"
                            b"Transfer-Encoding: chunked\r\n\r\n"
                        )
                    elif path == "/te_gzip":
                        conn.sendall(
                            b"HTTP/1.1 200 OK\r\n"
                            b"Transfer-Encoding: gzip\r\n\r\n"
                        )
                    elif path == "/truncated":
                        conn.sendall(
                            b"HTTP/1.1 200 OK\r\nContent-Length: 10\r\n\r\nabc"
                        )
                    elif path == "/bad_chunk":
                        conn.sendall(
                            b"HTTP/1.1 200 OK\r\n"
                            b"Transfer-Encoding: chunked\r\n\r\nzz\r\n\r\n"
                        )
                    elif path == "/huge_line":
                        conn.sendall(
                            b"HTTP/1.1 200 OK\r\nX-Big: " + b"a" * 17000 +
                            b"\r\n\r\n"
                        )
                    elif path == "/partial_header":
                        conn.sendall(b"HTTP/1.1 200")
                    elif path == "/slow_head":
                        time.sleep(0.4)
                        try:
                            respond(200, "OK", [
                                ("Content-Length", "2"),
                            ], b"ok")
                        except OSError:
                            pass
                    elif path == "/slow_body":
                        try:
                            conn.sendall(
                                b"HTTP/1.1 200 OK\r\n"
                                b"Content-Length: 5\r\n\r\n"
                            )
                            time.sleep(0.4)
                            conn.sendall(b"hello")
                        except OSError:
                            pass
                    else:
                        respond(404, "Not Found", [
                            ("Content-Length", "0"),
                        ], b"")
                except OSError:
                    pass

        class HttpServer(socketserver.ThreadingTCPServer):
            allow_reuse_address = True
            daemon_threads = True

        server = HttpServer(("127.0.0.1", 0), HttpHandler)
        port = server.server_address[1]
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            with make_temp_dir() as tmp:
                tmp = Path(tmp)
                path = tmp / "http_interop.lore"
                path.write_text(src, encoding="utf-8")
                backends = [("vm", None)]
                native = tmp / "http_interop_native"
                bld = run_lang("build", path, "-o", native)
                self.assertEqual(bld.returncode, 0,
                                 bld.stdout + bld.stderr)
                backends.append(("native", native))
                clang = shutil.which("clang")
                qemu = shutil.which("qemu-aarch64-static") or shutil.which(
                    "qemu-aarch64")
                if clang and qemu:
                    arm_exe = tmp / "http_interop_a64"
                    arm_bld = run_lang(
                        "build", "--backend=arm64", "--runtime=shared",
                        path, "-o", arm_exe,
                    )
                    self.assertEqual(arm_bld.returncode, 0,
                                     arm_bld.stdout + arm_bld.stderr)
                    backends.append(("arm64", arm_exe))

                for backend, exe in backends:
                    env = dict(os.environ)
                    env["LANG_HTTP_PORT"] = str(port)
                    if backend == "vm":
                        cmd = [str(BIN), "run", str(path)]
                    elif backend == "native":
                        cmd = [str(exe)]
                    else:
                        cmd = [qemu, str(exe)]
                    proc = subprocess.run(
                        cmd, cwd=str(LANG_DIR), env=env, text=True,
                        stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                        timeout=60,
                    )
                    self.assertEqual(
                        proc.returncode, 0,
                        f"{backend} http client failed: "
                        f"{proc.stdout}{proc.stderr}",
                    )
                    self.assertEqual(proc.stdout, expected,
                                     f"{backend} http client stdout")
        finally:
            server.shutdown()
            server.server_close()

    def test_http_client_features_loopback_interop(self):
        import gzip as gzip_mod
        import socketserver
        import threading
        import zlib

        src = r"""import std::http;
import std::net;
import std::os;

fn base_url() -> str {
  return str_concat("http://127.0.0.1:", os::env("LANG_HTTP_PORT"));
}

fn same_host_client(hops: i32) -> http::Client {
  http::ClientOptions o = http::client_options_default();
  assert(http::client_options_set_redirects(&mut o,
      http::redirect_policy_same_host(hops)) == http::OK);
  return http::client_new(o);
}

fn prefixed_client(hops: i32, prefix: str) -> http::Client {
  http::ClientOptions o = http::client_options_default();
  assert(http::client_options_set_redirects(&mut o,
      http::redirect_policy_new(hops, true, prefix)) == http::OK);
  return http::client_new(o);
}

fn decoded_client(max_bytes: i32) -> http::Client {
  http::ClientOptions o = http::client_options_default();
  assert(http::client_options_set_decode(&mut o, true, max_bytes) ==
         http::OK);
  return http::client_new(o);
}

fn cookie_client() -> http::Client {
  http::ClientOptions o = http::client_options_default();
  assert(http::client_options_set_cookies(&mut o, true) == http::OK);
  return http::client_new(o);
}

fn proxy_client(proxy: str) -> http::Client {
  http::ClientOptions o = http::client_options_default();
  assert(http::client_options_set_proxy(&mut o, proxy) == http::OK);
  return http::client_new(o);
}

fn do_fetch(c: view mut http::Client, path: str) -> http::Response needs { net::Net } {
  return http::client_fetch(c,
      http::request_get(str_concat(base_url(), path), 5000));
}

fn main() -> i32 provide { net::Net } {
  str b = base_url();

  // Redirect policy: multi-hop, single-hop, max hops, loops, safety checks.
  http::Client rc = same_host_client(3);
  http::Response r1 = do_fetch(&mut rc, "/redir1");
  assert(r1.status == http::OK && r1.code == 200 && r1.body == "final");
  print_str("redirect-multi-ok"); print_nl();

  http::Client r1c = same_host_client(1);
  http::Response r1bad = do_fetch(&mut r1c, "/redir1");
  assert(r1bad.status == http::ERR_REDIRECT);
  http::Response r1ok = do_fetch(&mut r1c, "/redir2");
  assert(r1ok.status == http::OK && r1ok.body == "final");
  print_str("redirect-max-ok"); print_nl();

  http::Client loopc = same_host_client(2);
  assert(do_fetch(&mut loopc, "/loop").status == http::ERR_REDIRECT);
  assert(do_fetch(&mut loopc, "/crossport").status == http::ERR_REDIRECT);
  assert(do_fetch(&mut loopc, "/crosshost").status == http::ERR_REDIRECT);
  assert(do_fetch(&mut loopc, "/tohttps").status == http::ERR_UNSUPPORTED);
  assert(do_fetch(&mut loopc, "/relative").status == http::ERR_REDIRECT);
  assert(do_fetch(&mut loopc, "/dup_loc").status == http::ERR_REDIRECT);
  http::Response nol = do_fetch(&mut loopc, "/noloc");
  assert(nol.status == http::OK && nol.code == 302);
  print_str("redirect-safety-ok"); print_nl();

  http::Client pc = prefixed_client(3, "/ok");
  assert(do_fetch(&mut pc, "/prefix/bad").status == http::ERR_REDIRECT);
  http::Response pok = do_fetch(&mut pc, "/prefix/good");
  assert(pok.status == http::OK && pok.body == "prefix-ok");
  print_str("redirect-prefix-ok"); print_nl();

  http::Response rp302 = http::client_fetch(&mut loopc,
      http::request_post(str_concat(b, "/redirpost"), "payload", 5000));
  assert(rp302.status == http::OK && rp302.body == "method=GET\nbody=\n");
  http::Response rp307 = http::client_fetch(&mut loopc,
      http::request_post(str_concat(b, "/redir307"), "payload", 5000));
  assert(rp307.status == http::OK &&
         rp307.body == "method=POST\nbody=payload\n");
  print_str("redirect-method-ok"); print_nl();

  // Compression decoding: gzip, deflate, chunked+gzip, strict failures.
  http::Client dc = decoded_client(1024);
  http::Response gz = do_fetch(&mut dc, "/gzip");
  assert(gz.status == http::OK && gz.body == "hello gzip");
  assert(http::response_header_get(gz, "content-encoding").value == "gzip");
  http::Response df = do_fetch(&mut dc, "/deflate");
  assert(df.status == http::OK && df.body == "hello deflate");
  http::Response gzc = do_fetch(&mut dc, "/gzip_chunked");
  assert(gzc.status == http::OK && gzc.body == "chunked gzip");
  http::Response id = do_fetch(&mut dc, "/identity_enc");
  assert(id.status == http::OK && id.body == "identity-body");
  assert(do_fetch(&mut dc, "/gzip_trunc").status == http::ERR_PROTOCOL);
  assert(do_fetch(&mut dc, "/gzip_bad").status == http::ERR_PROTOCOL);
  assert(do_fetch(&mut dc, "/deflate_trunc").status == http::ERR_PROTOCOL);
  assert(do_fetch(&mut dc, "/gzip_big").status == http::ERR_TOO_LARGE);
  assert(do_fetch(&mut dc, "/unknown_enc").status == http::ERR_UNSUPPORTED);
  assert(do_fetch(&mut dc, "/stacked_enc").status == http::ERR_UNSUPPORTED);
  http::Client plain = http::client_default();
  http::Response rawgz = do_fetch(&mut plain, "/gzip");
  assert(rawgz.status == http::OK && rawgz.body != "hello gzip" &&
         str_len(rawgz.body) > 0usize);
  print_str("decode-ok"); print_nl();

  // Cookie jar: session, path matching, expiry/deletion, invalid/secure.
  http::Client cc = cookie_client();
  assert(do_fetch(&mut cc, "/cookie/set").status == http::OK);
  http::Response ce1 = do_fetch(&mut cc, "/cookie/echo");
  assert(ce1.status == http::OK && ce1.body == "sid=abc");
  http::Response ce2 = do_fetch(&mut cc, "/cookie/expired");
  assert(ce2.status == http::OK);
  http::Response ce3 = do_fetch(&mut cc, "/cookie/echo");
  assert(ce3.status == http::OK && ce3.body == "sid=abc");
  assert(do_fetch(&mut cc, "/cookie/delete").status == http::OK);
  assert(do_fetch(&mut cc, "/cookie/echo").body == "");
  assert(do_fetch(&mut cc, "/cookie/maxage0").status == http::OK);
  assert(do_fetch(&mut cc, "/cookie/echo").body == "");
  assert(do_fetch(&mut cc, "/cookie/invalid").status == http::ERR_INVALID);
  assert(do_fetch(&mut cc, "/cookie/secure").status ==
         http::ERR_UNSUPPORTED);
  assert(do_fetch(&mut cc, "/cookie/baddomain").status ==
         http::ERR_INVALID);
  assert(do_fetch(&mut cc, "/cookie/echo").body == "");
  assert(do_fetch(&mut cc, "/cookie/multiple").status == http::OK);
  assert(do_fetch(&mut cc, "/cookie/echo").body == "a=1; b=2");
  assert(do_fetch(&mut cc, "/sub/set").status == http::OK);
  assert(do_fetch(&mut cc, "/sub/echo").body == "a=1; b=2; p=1");
  assert(do_fetch(&mut cc, "/other/echo").body == "a=1; b=2");
  print_str("cookie-ok"); print_nl();

  // Explicit numeric-IPv4 HTTP proxy uses absolute-form request targets.
  http::Client xc = proxy_client(b);
  http::Response xr = http::client_fetch(&mut xc,
      http::request_get("http://127.0.0.1:1/proxied", 5000));
  assert(xr.status == http::OK && xr.code == 200 &&
         xr.body == "target=http://127.0.0.1:1/proxied\n");
  print_str("proxy-ok"); print_nl();

  print_str("http-features-ok"); print_nl();
  return 0;
}
"""

        expected = (
            "redirect-multi-ok\nredirect-max-ok\nredirect-safety-ok\n"
            "redirect-prefix-ok\nredirect-method-ok\ndecode-ok\n"
            "cookie-ok\nproxy-ok\nhttp-features-ok\n"
        )

        class FeatureHandler(socketserver.BaseRequestHandler):
            def handle(self):
                conn = self.request
                conn.settimeout(5)
                try:
                    data = b""
                    while b"\r\n\r\n" not in data:
                        chunk = conn.recv(4096)
                        if not chunk:
                            return
                        data += chunk
                        if len(data) > 100000:
                            return
                    head, rest = data.split(b"\r\n\r\n", 1)
                    lines = head.split(b"\r\n")
                    parts = lines[0].decode("latin1").split(" ")
                    if len(parts) != 3:
                        return
                    method, target, version = parts
                    headers = {}
                    for ln in lines[1:]:
                        if b":" not in ln:
                            return
                        k, v = ln.split(b":", 1)
                        headers[k.decode("latin1").lower()] = \
                            v.decode("latin1").strip()
                    port = self.server.server_address[1]
                    if (version != "HTTP/1.1" or
                            headers.get("connection", "").lower() !=
                            "close"):
                        conn.sendall(
                            b"HTTP/1.1 400 Bad\r\nContent-Length: 0\r\n\r\n")
                        return
                    cl = int(headers.get("content-length", "0") or "0")
                    while len(rest) < cl:
                        chunk = conn.recv(4096)
                        if not chunk:
                            break
                        rest += chunk
                    body_in = rest[:cl]
                    if target.startswith("http://"):
                        after = target[len("http://"):]
                        slash = after.find("/")
                        path = "/" if slash < 0 else after[slash:]
                        path = path.split("?", 1)[0]
                    else:
                        path = target.split("?", 1)[0]

                    def respond(status, reason, hdrs, body):
                        out = [f"HTTP/1.1 {status} {reason}\r\n".encode()]
                        for k, v in hdrs:
                            out.append(f"{k}: {v}\r\n".encode())
                        out.append(b"\r\n")
                        out.append(body)
                        conn.sendall(b"".join(out))

                    def redirect(code, loc):
                        respond(code, "Redirect", [
                            ("Location", loc),
                            ("Content-Length", "0"),
                        ], b"")

                    if path == "/final":
                        respond(200, "OK", [("Content-Length", "5")],
                                b"final")
                    elif path == "/redir1":
                        redirect(302, "/redir2")
                    elif path == "/redir2":
                        redirect(302, "/final")
                    elif path == "/loop":
                        redirect(302, "/loop")
                    elif path == "/crossport":
                        redirect(302,
                                 f"http://127.0.0.1:{port + 1}/final")
                    elif path == "/crosshost":
                        redirect(302,
                                 f"http://127.0.0.2:{port}/final")
                    elif path == "/tohttps":
                        redirect(302,
                                 f"https://127.0.0.1:{port}/final")
                    elif path == "/relative":
                        redirect(302, "relative/path")
                    elif path == "/dup_loc":
                        respond(302, "Found", [
                            ("Location", "/final"),
                            ("Location", "/final"),
                            ("Content-Length", "0"),
                        ], b"")
                    elif path == "/noloc":
                        respond(302, "Found", [
                            ("Content-Length", "0"),
                        ], b"")
                    elif path == "/prefix/bad":
                        redirect(302, "/outside")
                    elif path == "/prefix/good":
                        redirect(302, "/ok/final")
                    elif path == "/ok/final":
                        respond(200, "OK", [("Content-Length", "9")],
                                b"prefix-ok")
                    elif path == "/redirpost":
                        redirect(302, "/echo")
                    elif path == "/redir307":
                        redirect(307, "/echo")
                    elif path == "/echo":
                        out = (f"method={method}\nbody="
                               f"{body_in.decode('latin1')}\n").encode()
                        respond(200, "OK", [
                            ("Content-Length", str(len(out))),
                        ], out)
                    elif path == "/gzip":
                        comp = gzip_mod.compress(b"hello gzip")
                        respond(200, "OK", [
                            ("Content-Encoding", "gzip"),
                            ("Content-Length", str(len(comp))),
                        ], comp)
                    elif path == "/deflate":
                        comp = zlib.compress(b"hello deflate")
                        respond(200, "OK", [
                            ("Content-Encoding", "deflate"),
                            ("Content-Length", str(len(comp))),
                        ], comp)
                    elif path == "/gzip_chunked":
                        comp = gzip_mod.compress(b"chunked gzip")
                        out = (b"HTTP/1.1 200 OK\r\n"
                               b"Content-Encoding: gzip\r\n"
                               b"Transfer-Encoding: chunked\r\n\r\n")
                        mid = len(comp) // 2
                        for piece in (comp[:mid], comp[mid:]):
                            out += f"{len(piece):x}\r\n".encode()
                            out += piece + b"\r\n"
                        out += b"0\r\n\r\n"
                        conn.sendall(out)
                    elif path == "/gzip_trunc":
                        comp = gzip_mod.compress(b"hello trunc")[:-3]
                        respond(200, "OK", [
                            ("Content-Encoding", "gzip"),
                            ("Content-Length", str(len(comp))),
                        ], comp)
                    elif path == "/gzip_bad":
                        ba = bytearray(gzip_mod.compress(b"hello bad"))
                        ba[-1] ^= 0xFF
                        comp = bytes(ba)
                        respond(200, "OK", [
                            ("Content-Encoding", "gzip"),
                            ("Content-Length", str(len(comp))),
                        ], comp)
                    elif path == "/deflate_trunc":
                        comp = zlib.compress(b"hello deflate trunc")[:-2]
                        respond(200, "OK", [
                            ("Content-Encoding", "deflate"),
                            ("Content-Length", str(len(comp))),
                        ], comp)
                    elif path == "/gzip_big":
                        comp = gzip_mod.compress(b"a" * 2048)
                        respond(200, "OK", [
                            ("Content-Encoding", "gzip"),
                            ("Content-Length", str(len(comp))),
                        ], comp)
                    elif path == "/unknown_enc":
                        respond(200, "OK", [
                            ("Content-Encoding", "br"),
                            ("Content-Length", "1"),
                        ], b"x")
                    elif path == "/stacked_enc":
                        comp = gzip_mod.compress(b"stacked")
                        respond(200, "OK", [
                            ("Content-Encoding", "gzip, deflate"),
                            ("Content-Length", str(len(comp))),
                        ], comp)
                    elif path == "/identity_enc":
                        respond(200, "OK", [
                            ("Content-Encoding", "identity"),
                            ("Content-Length", "13"),
                        ], b"identity-body")
                    elif path == "/cookie/set":
                        respond(200, "OK", [
                            ("Set-Cookie",
                             "sid=abc; Path=/; HttpOnly"),
                            ("Content-Length", "3"),
                        ], b"set")
                    elif path == "/cookie/echo" or path == "/sub/echo" \
                            or path == "/other/echo":
                        out = headers.get("cookie", "").encode("latin1")
                        respond(200, "OK", [
                            ("Content-Length", str(len(out))),
                        ], out)
                    elif path == "/cookie/expired":
                        respond(200, "OK", [
                            ("Set-Cookie",
                             "old=1; Path=/; Expires=Thu, 01 Jan 1970 "
                             "00:00:00 GMT"),
                            ("Content-Length", "2"),
                        ], b"ok")
                    elif path == "/cookie/delete":
                        respond(200, "OK", [
                            ("Set-Cookie",
                             "sid=; Path=/; Max-Age=0"),
                            ("Content-Length", "2"),
                        ], b"ok")
                    elif path == "/cookie/maxage0":
                        respond(200, "OK", [
                            ("Set-Cookie",
                             "m=1; Path=/; Max-Age=0"),
                            ("Content-Length", "2"),
                        ], b"ok")
                    elif path == "/cookie/invalid":
                        respond(200, "OK", [
                            ("Set-Cookie", "badcookie"),
                            ("Content-Length", "2"),
                        ], b"ok")
                    elif path == "/cookie/secure":
                        respond(200, "OK", [
                            ("Set-Cookie", "sec=1; Secure; Path=/"),
                            ("Content-Length", "2"),
                        ], b"ok")
                    elif path == "/cookie/baddomain":
                        respond(200, "OK", [
                            ("Set-Cookie",
                             "bd=1; Domain=127.0.0.2; Path=/"),
                            ("Content-Length", "2"),
                        ], b"ok")
                    elif path == "/cookie/multiple":
                        respond(200, "OK", [
                            ("Set-Cookie", "a=1; Path=/"),
                            ("Set-Cookie", "b=2; Path=/"),
                            ("Content-Length", "2"),
                        ], b"ok")
                    elif path == "/sub/set":
                        respond(200, "OK", [
                            ("Set-Cookie", "p=1; Path=/sub"),
                            ("Content-Length", "2"),
                        ], b"ok")
                    elif path == "/proxied":
                        out = f"target={target}\n".encode("latin1")
                        respond(200, "OK", [
                            ("Content-Length", str(len(out))),
                        ], out)
                    else:
                        respond(404, "Not Found", [
                            ("Content-Length", "0"),
                        ], b"")
                except OSError:
                    pass

        class FeatureServer(socketserver.ThreadingTCPServer):
            allow_reuse_address = True
            daemon_threads = True

        server = FeatureServer(("127.0.0.1", 0), FeatureHandler)
        port = server.server_address[1]
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            with make_temp_dir() as tmp:
                tmp = Path(tmp)
                path = tmp / "http_features.lore"
                path.write_text(src, encoding="utf-8")
                backends = [("vm", None)]
                native = tmp / "http_features_native"
                bld = run_lang("build", path, "-o", native)
                self.assertEqual(bld.returncode, 0,
                                 bld.stdout + bld.stderr)
                backends.append(("native", native))
                clang = shutil.which("clang")
                qemu = shutil.which("qemu-aarch64-static") or shutil.which(
                    "qemu-aarch64")
                if clang and qemu:
                    arm_exe = tmp / "http_features_a64"
                    arm_bld = run_lang(
                        "build", "--backend=arm64", "--runtime=shared",
                        path, "-o", arm_exe,
                    )
                    self.assertEqual(arm_bld.returncode, 0,
                                     arm_bld.stdout + arm_bld.stderr)
                    backends.append(("arm64", arm_exe))
                for backend, exe in backends:
                    env = dict(os.environ)
                    env["LANG_HTTP_PORT"] = str(port)
                    if backend == "vm":
                        cmd = [str(BIN), "run", str(path)]
                    elif backend == "native":
                        cmd = [str(exe)]
                    else:
                        cmd = [qemu, str(exe)]
                    proc = subprocess.run(
                        cmd, cwd=str(LANG_DIR), env=env, text=True,
                        stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                        timeout=60,
                    )
                    self.assertEqual(
                        proc.returncode, 0,
                        f"{backend} http features failed: "
                        f"{proc.stdout}{proc.stderr}",
                    )
                    self.assertEqual(proc.stdout, expected,
                                     f"{backend} http features stdout")
        finally:
            server.shutdown()
            server.server_close()

    def test_http_server_loopback_interop(self):
        import socket
        import time

        src = r"""import std::http;
import std::net;
import std::os;
import std::io;
import std::text;

fn repeat_a(n: i32) -> str {
  str chunk = "a";
  i32 d = 0;
  while d < 14 {
    str t = chunk;
    chunk = str_concat(t, t);
    d = d + 1;
  }
  str out = "";
  i32 left = n;
  while left >= 16384 {
    out = str_concat(out, chunk);
    left = left - 16384;
  }
  if left > 0 {
    out = str_concat(out, text::slice(chunk, 0usize, left as usize));
  }
  return out;
}

fn header_or(headers: str, name: str) -> str {
  http::Header h = http::header_get(headers, name);
  if h.status == http::OK {
    return h.value;
  }
  return "";
}

fn handle(method: str, target: str, path: str, headers: str, body: str,
          keep_alive: bool) -> str {
  if path == "/echo" {
    http::ServerResponse r = http::server_response_new(200);
    assert(http::server_response_add_header(&mut r, "Content-Type",
                                            "text/plain") == http::OK);
    str out = str_concat("method=", method);
    out = str_concat(out, "\ntarget=");
    out = str_concat(out, target);
    out = str_concat(out, "\nxclient=");
    out = str_concat(out, header_or(headers, "x-client"));
    out = str_concat(out, "\ncl=");
    out = str_concat(out, header_or(headers, "content-length"));
    out = str_concat(out, "\nbody=");
    out = str_concat(out, body);
    out = str_concat(out, "\n");
    assert(http::server_response_set_body(&mut r, out) == http::OK);
    http::BuildResult br = http::build_response(r, method, keep_alive);
    assert(br.status == http::OK);
    return br.bytes;
  }
  if path == "/head" {
    http::ServerResponse r = http::server_response_new(200);
    assert(http::server_response_add_header(&mut r, "X-Head", "on") ==
           http::OK);
    assert(http::server_response_set_body(&mut r, "abc") == http::OK);
    http::BuildResult br = http::build_response(r, method, keep_alive);
    assert(br.status == http::OK);
    return br.bytes;
  }
  if path == "/chunked" {
    http::ServerResponse r = http::server_response_new(200);
    assert(http::server_response_set_body(&mut r, "hello world") ==
           http::OK);
    assert(http::server_response_set_chunked(&mut r, true) == http::OK);
    http::BuildResult br = http::build_response(r, method, keep_alive);
    assert(br.status == http::OK);
    return br.bytes;
  }
  if path == "/large" || path == "/large_chunked" {
    str big = repeat_a(200000);
    http::ServerResponse r = http::server_response_new(200);
    assert(http::server_response_add_header(&mut r, "X-Large", "yes") ==
           http::OK);
    assert(http::server_response_set_body(&mut r, big) == http::OK);
    if path == "/large_chunked" {
      assert(http::server_response_set_chunked(&mut r, true) == http::OK);
    }
    http::BuildResult br = http::build_response(r, method, keep_alive);
    assert(br.status == http::OK);
    return br.bytes;
  }
  if path == "/status204" {
    http::ServerResponse r = http::server_response_new(204);
    http::BuildResult br = http::build_response(r, method, keep_alive);
    assert(br.status == http::OK);
    return br.bytes;
  }
  http::ServerResponse r = http::server_response_new(404);
  assert(http::server_response_set_body(&mut r, "missing") == http::OK);
  http::BuildResult br = http::build_response(r, method, keep_alive);
  assert(br.status == http::OK);
  return br.bytes;
}

fn main() -> i32 provide { net::Net } {
  str role = os::env("LANG_HTTP_SERVER_ROLE");
  i32 port = io::sr_parse_i32(
      io::sr_new(os::env("LANG_HTTP_SERVER_PORT"))).value;
  if role == "main" {
    net::Socket ls = http::listen("127.0.0.1", port, 8);
    if !net::is_open(ls) {
      print_str("listen-fail");
      print_nl();
      return 1;
    }
    http::ServeResult sr = http::serve(ls, 5000, 16, 4, handle);
    assert(sr.status == http::OK);
    assert(sr.accepted == 16);
    assert(sr.requests == 9);
    print_str("serve-ok");
    print_nl();
    return 0;
  }
  if role == "single" {
    net::Socket ls = http::listen("127.0.0.1", port, 8);
    if !net::is_open(ls) {
      print_str("listen-fail");
      print_nl();
      return 1;
    }
    net::Socket c = net::accept(ls, 5000);
    if !net::is_open(c) {
      net::close(ls);
      print_str("accept-fail");
      print_nl();
      return 2;
    }
    http::ServeResult sr = http::serve_connection(c, 5000, 1, handle);
    net::close(ls);
    assert(sr.status == http::OK);
    assert(sr.accepted == 1);
    assert(sr.requests == 1);
    print_str("single-ok");
    print_nl();
    return 0;
  }
  if role == "slow" {
    net::Socket ls = http::listen("127.0.0.1", port, 8);
    if !net::is_open(ls) {
      print_str("listen-fail");
      print_nl();
      return 1;
    }
    http::ServeResult sr = http::serve(ls, 1000, 1, 4, handle);
    assert(sr.status == http::OK);
    assert(sr.accepted == 1);
    assert(sr.requests == 0);
    print_str("slow-ok");
    print_nl();
    return 0;
  }
  return 9;
}
"""

        class Reader:
            def __init__(self, conn):
                self.conn = conn
                self.buf = b""

            def need(self, n):
                while len(self.buf) < n:
                    chunk = self.conn.recv(65536)
                    if not chunk:
                        raise EOFError("unexpected eof")
                    self.buf += chunk
                out = self.buf[:n]
                self.buf = self.buf[n:]
                return out

            def line(self):
                while b"\r\n" not in self.buf:
                    chunk = self.conn.recv(65536)
                    if not chunk:
                        raise EOFError("unexpected eof in line")
                    self.buf += chunk
                idx = self.buf.index(b"\r\n")
                out = self.buf[:idx]
                self.buf = self.buf[idx + 2:]
                return out

            def response(self, method="GET"):
                status_line = self.line().decode("latin1")
                parts = status_line.split(" ", 2)
                if len(parts) < 2 or parts[0] != "HTTP/1.1":
                    raise AssertionError(f"bad status line {status_line!r}")
                code = int(parts[1])
                headers = []
                while True:
                    ln = self.line()
                    if ln == b"":
                        break
                    k, v = ln.split(b":", 1)
                    headers.append((k.decode("latin1"),
                                    v.decode("latin1").strip()))
                hmap = {}
                for k, v in headers:
                    hmap.setdefault(k.lower(), []).append(v)
                body = b""
                if method != "HEAD" and code not in (204, 304):
                    te = hmap.get("transfer-encoding", [])
                    cl = hmap.get("content-length", [])
                    if te:
                        if te != ["chunked"]:
                            raise AssertionError(f"bad te {te!r}")
                        parts_b = []
                        while True:
                            line = self.line()
                            size_txt = line.split(b";", 1)[0]
                            size = int(size_txt, 16)
                            if size == 0:
                                while self.line() != b"":
                                    pass
                                break
                            parts_b.append(self.need(size))
                            if self.need(2) != b"\r\n":
                                raise AssertionError("bad chunk crlf")
                        body = b"".join(parts_b)
                    elif cl:
                        body = self.need(int(cl[0]))
                return code, hmap, body

        def connect_retry(port, deadline=10.0):
            end = time.time() + deadline
            while time.time() < end:
                try:
                    c = socket.create_connection(
                        ("127.0.0.1", port), timeout=1.0)
                    c.settimeout(5.0)
                    return c
                except OSError:
                    time.sleep(0.02)
            raise AssertionError("server not reachable")

        def free_port():
            s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
            s.bind(("127.0.0.1", 0))
            port = s.getsockname()[1]
            s.close()
            return port

        def start_server(cmd, env):
            return subprocess.Popen(
                cmd, cwd=str(LANG_DIR), env=env, text=True,
                stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            )

        def one_exchange(port, payload, method="GET"):
            c = connect_retry(port)
            try:
                c.sendall(payload)
                rd = Reader(c)
                code, headers, body = rd.response(method)
                return code, headers, body
            finally:
                c.close()

        def expect_eof(c):
            c.settimeout(5.0)
            try:
                data = c.recv(64)
            except ConnectionResetError:
                return
            if data:
                raise AssertionError(f"expected eof, got {data!r}")

        with make_temp_dir() as tmp:
            tmp = Path(tmp)
            path = tmp / "http_server_interop.lore"
            path.write_text(src, encoding="utf-8")
            backends = [("vm", None)]
            native = tmp / "http_server_interop_native"
            bld = run_lang("build", path, "-o", native)
            self.assertEqual(bld.returncode, 0, bld.stdout + bld.stderr)
            backends.append(("native", native))
            clang = shutil.which("clang")
            qemu = shutil.which("qemu-aarch64-static") or shutil.which(
                "qemu-aarch64")
            if clang and qemu:
                arm_exe = tmp / "http_server_interop_a64"
                arm_bld = run_lang(
                    "build", "--backend=arm64", "--runtime=shared",
                    path, "-o", arm_exe,
                )
                self.assertEqual(arm_bld.returncode, 0,
                                 arm_bld.stdout + arm_bld.stderr)
                backends.append(("arm64", arm_exe))

            def invoke(backend, exe, role, port):
                env = dict(os.environ)
                env["LANG_HTTP_SERVER_ROLE"] = role
                env["LANG_HTTP_SERVER_PORT"] = str(port)
                if backend == "vm":
                    cmd = [str(BIN), "run", str(path)]
                elif backend == "native":
                    cmd = [str(exe)]
                else:
                    cmd = [qemu, str(exe)]
                return cmd, env

            for backend, exe in backends:
                # Bounded server role: 16 sequential connections.
                port = free_port()
                cmd, env = invoke(backend, exe, "main", port)
                p = start_server(cmd, env)
                try:
                    # Connection 1: keep-alive GET then POST close.
                    c = connect_retry(port)
                    try:
                        c.sendall(
                            b"GET /echo?x=1 HTTP/1.1\r\n"
                            b"Host: 127.0.0.1\r\nX-Client: abc\r\n\r\n"
                        )
                        rd = Reader(c)
                        code, hdrs, body = rd.response()
                        self.assertEqual(code, 200)
                        self.assertEqual(hdrs["content-type"], ["text/plain"])
                        self.assertEqual(hdrs["connection"], ["keep-alive"])
                        self.assertEqual(
                            body,
                            b"method=GET\ntarget=/echo?x=1\n"
                            b"xclient=abc\ncl=\nbody=\n",
                        )
                        c.sendall(
                            b"POST /echo HTTP/1.1\r\n"
                            b"Host: 127.0.0.1\r\nX-Client: def\r\n"
                            b"Content-Length: 7\r\n"
                            b"Connection: close\r\n\r\nsecond!"
                        )
                        code, hdrs, body = rd.response()
                        self.assertEqual(code, 200)
                        self.assertEqual(hdrs["connection"], ["close"])
                        self.assertEqual(
                            body,
                            b"method=POST\ntarget=/echo\n"
                            b"xclient=def\ncl=7\nbody=second!\n",
                        )
                        expect_eof(c)
                    finally:
                        c.close()

                    # Connection 2: HEAD keeps Content-Length, no body.
                    code, hdrs, body = one_exchange(
                        port,
                        b"HEAD /head HTTP/1.1\r\nHost: 127.0.0.1\r\n"
                        b"Connection: close\r\n\r\n", "HEAD",
                    )
                    self.assertEqual(code, 200)
                    self.assertEqual(hdrs["content-length"], ["3"])
                    self.assertEqual(hdrs["x-head"], ["on"])
                    self.assertEqual(body, b"")

                    # Connection 3: chunked request body with extension/trailer.
                    code, hdrs, body = one_exchange(
                        port,
                        b"POST /echo HTTP/1.1\r\nHost: 127.0.0.1\r\n"
                        b"X-Client: chunk\r\nTransfer-Encoding: chunked\r\n"
                        b"Connection: close\r\n\r\n"
                        b"5\r\nhello\r\n6;ext=1\r\n world\r\n0\r\n"
                        b"X-T: t\r\n\r\n",
                    )
                    self.assertEqual(code, 200)
                    self.assertEqual(
                        body,
                        b"method=POST\ntarget=/echo\n"
                        b"xclient=chunk\ncl=\nbody=hello world\n",
                    )

                    # Connection 4: HTTP/1.0 defaults to close.
                    code, hdrs, body = one_exchange(
                        port, b"GET /echo HTTP/1.0\r\n\r\n")
                    self.assertEqual(code, 200)
                    self.assertEqual(hdrs["connection"], ["close"])
                    self.assertEqual(body, b"method=GET\ntarget=/echo\n"
                                             b"xclient=\ncl=\nbody=\n")

                    # Connection 5: chunked response body.
                    code, hdrs, body = one_exchange(
                        port,
                        b"GET /chunked HTTP/1.1\r\nHost: 127.0.0.1\r\n"
                        b"Connection: close\r\n\r\n",
                    )
                    self.assertEqual(code, 200)
                    self.assertEqual(hdrs["transfer-encoding"], ["chunked"])
                    self.assertEqual(body, b"hello world")

                    # Connections 6/7: 200 KB Content-Length and chunked.
                    code, hdrs, body = one_exchange(
                        port,
                        b"GET /large HTTP/1.1\r\nHost: 127.0.0.1\r\n"
                        b"Connection: close\r\n\r\n",
                    )
                    self.assertEqual(code, 200)
                    self.assertEqual(hdrs["content-length"], ["200000"])
                    self.assertEqual(hdrs["x-large"], ["yes"])
                    self.assertEqual(body, b"a" * 200000)

                    code, hdrs, body = one_exchange(
                        port,
                        b"GET /large_chunked HTTP/1.1\r\nHost: 127.0.0.1\r\n"
                        b"Connection: close\r\n\r\n",
                    )
                    self.assertEqual(code, 200)
                    self.assertEqual(hdrs["transfer-encoding"], ["chunked"])
                    self.assertEqual(body, b"a" * 200000)

                    # Connection 8: 204 no body/no framing.
                    code, hdrs, body = one_exchange(
                        port,
                        b"GET /status204 HTTP/1.1\r\nHost: 127.0.0.1\r\n"
                        b"Connection: close\r\n\r\n",
                    )
                    self.assertEqual(code, 204)
                    self.assertNotIn("content-length", hdrs)
                    self.assertNotIn("transfer-encoding", hdrs)
                    self.assertEqual(body, b"")

                    # Connections 9-16: malformed/large requests.
                    bad_cases = [
                        (b"garbage\r\n\r\n", 400),
                        (b"POST /echo HTTP/1.1\r\nHost: 127.0.0.1\r\n"
                         b"Content-Length: 1\r\nContent-Length: 1\r\n"
                         b"Connection: close\r\n\r\na", 400),
                        (b"POST /echo HTTP/1.1\r\nHost: 127.0.0.1\r\n"
                         b"Content-Length: 1\r\n"
                         b"Transfer-Encoding: chunked\r\n\r\n", 400),
                        (b"GET / HTTP/1.1\r\nConnection: close\r\n\r\n", 400),
                        (b"GET / HTTP/1.1\r\nHost: 127.0.0.1\r\n"
                         b"Transfer-Encoding: gzip\r\n\r\n", 501),
                        (b"GET / HTTP/1.1\r\nHost: 127.0.0.1\r\n"
                         b"X-Big: " + b"a" * 17000 + b"\r\n\r\n", 413),
                        (b"POST /echo HTTP/1.1\r\nHost: 127.0.0.1\r\n"
                         b"Content-Length: 1048577\r\n\r\n", 413),
                        (b"POST /echo HTTP/1.1\r\nHost: 127.0.0.1\r\n"
                         b"Transfer-Encoding: chunked\r\n"
                         b"Connection: close\r\n\r\nzz\r\n\r\n", 400),
                    ]
                    for payload, expected_code in bad_cases:
                        code, hdrs, body = one_exchange(port, payload)
                        self.assertEqual(
                            code, expected_code,
                            f"{backend} payload={payload[:60]!r}",
                        )
                        self.assertEqual(hdrs["connection"], ["close"])
                        self.assertEqual(body, b"")
                except Exception:
                    p.kill()
                    p.communicate(timeout=10)
                    raise

                out, err = p.communicate(timeout=20)
                self.assertEqual(p.returncode, 0,
                                 f"{backend} server main: {out}{err}")
                self.assertEqual(out, "serve-ok\n")

                # Single-connection serve_connection role.
                port = free_port()
                cmd, env = invoke(backend, exe, "single", port)
                p = start_server(cmd, env)
                code, hdrs, body = one_exchange(
                    port,
                    b"GET /echo?single=1 HTTP/1.1\r\n"
                    b"Host: 127.0.0.1\r\nConnection: close\r\n\r\n",
                )
                self.assertEqual(code, 200)
                self.assertEqual(
                    body,
                    b"method=GET\ntarget=/echo?single=1\n"
                    b"xclient=\ncl=\nbody=\n",
                )
                out, err = p.communicate(timeout=20)
                self.assertEqual(p.returncode, 0,
                                 f"{backend} server single: {out}{err}")
                self.assertEqual(out, "single-ok\n")

                # Timeout role: partial request times out and closes cleanly.
                port = free_port()
                cmd, env = invoke(backend, exe, "slow", port)
                p = start_server(cmd, env)
                c = connect_retry(port)
                try:
                    c.sendall(b"GET / HTTP/1.1\r\nHost: 127.0.0.1\r\n")
                    c.settimeout(5.0)
                    data = b""
                    while True:
                        try:
                            chunk = c.recv(64)
                        except ConnectionResetError:
                            break
                        if not chunk:
                            break
                        data += chunk
                    self.assertEqual(data, b"")
                finally:
                    c.close()
                out, err = p.communicate(timeout=20)
                self.assertEqual(p.returncode, 0,
                                 f"{backend} server slow: {out}{err}")
                self.assertEqual(out, "slow-ok\n")

    def test_http_keepalive_pipeline_loopback_interop(self):
        import socketserver
        import threading

        src = r"""import std::http;
import std::net;
import std::os;
import std::text;

fn base_url() -> str {
  return str_concat("http://127.0.0.1:", os::env("LANG_HTTP_PORT"));
}

fn path_req(path: str) -> http::Request {
  return http::request_get(str_concat(base_url(), path), 5000);
}

fn conn_id(r: http::Response) -> str {
  return http::response_header_get(r, "x-conn").value;
}

fn main() -> i32 provide { net::Net } {
  http::ClientOptions o = http::client_options_default();
  assert(http::client_options_set_keep_alive(&mut o, true, 4) == http::OK);
  http::Client c = http::client_new(o);
  assert(!http::client_connection_open(&c));
  http::Response r1 = http::client_fetch(&mut c, path_req("/one"));
  assert(r1.status == http::OK && r1.code == 200 && r1.body == "one");
  assert(http::client_connection_open(&c));
  str id1 = conn_id(r1);
  assert(str_len(id1) > 0usize);
  http::Response r2 = http::client_fetch(&mut c, path_req("/two"));
  assert(r2.status == http::OK && r2.code == 200 && r2.body == "two");
  assert(conn_id(r2) == id1);
  assert(http::client_connection_open(&c));

  http::Request[8] reqs = [
    path_req("/p1"), path_req("/p2"), path_req("/p3"),
    path_req("/unused"), path_req("/unused"), path_req("/unused"),
    path_req("/unused"), path_req("/unused"),
  ];
  http::PipelineBatch pb = http::client_pipeline(&mut c, reqs, 3);
  assert(pb.status == http::OK);
  assert(pb.responses[0].status == http::OK &&
         pb.responses[0].body == "p1");
  assert(pb.responses[1].status == http::OK &&
         pb.responses[1].body == "p2");
  assert(pb.responses[2].status == http::OK &&
         pb.responses[2].body == "p3");
  assert(conn_id(pb.responses[0]) == id1);
  assert(conn_id(pb.responses[1]) == id1);
  assert(conn_id(pb.responses[2]) == id1);
  assert(http::client_connection_open(&c));

  http::Response rc = http::client_fetch(&mut c, path_req("/close"));
  assert(rc.status == http::OK && rc.code == 200 && rc.body == "closed");
  assert(!http::client_connection_open(&c));
  http::Response rn = http::client_fetch(&mut c, path_req("/one"));
  assert(rn.status == http::OK && rn.code == 200 && rn.body == "one");
  assert(conn_id(rn) != id1);
  assert(http::client_connection_open(&c));
  assert(http::client_close(&mut c) == http::OK);
  assert(!http::client_connection_open(&c));

  http::Response ro = http::client_fetch(&mut c, path_req("/old"));
  assert(ro.status == http::OK && ro.code == 200 && ro.body == "old");
  assert(!http::client_connection_open(&c));

  http::ClientOptions bad = http::client_options_default();
  assert(http::client_options_set_keep_alive(&mut bad, true, 4) ==
         http::OK);
  assert(http::client_options_set_cookies(&mut bad, true) == http::OK);
  http::Client bc = http::client_new(bad);
  http::PipelineBatch bp = http::client_pipeline(&mut bc, reqs, 1);
  assert(bp.status == http::ERR_UNSUPPORTED);
  http::Client kc = http::client_default();
  http::PipelineBatch kp = http::client_pipeline(&mut kc, reqs, 1);
  assert(kp.status == http::ERR_INVALID);

  // Bounded pipeline failure: first response says Connection: close while
  // more responses are expected, so the batch and connection close fail-closed.
  http::ClientOptions po = http::client_options_default();
  assert(http::client_options_set_keep_alive(&mut po, true, 4) ==
         http::OK);
  http::Client pc = http::client_new(po);
  http::Request[8] closer = [
    path_req("/close"), path_req("/p1"), path_req("/unused"),
    path_req("/unused"), path_req("/unused"), path_req("/unused"),
    path_req("/unused"), path_req("/unused"),
  ];
  http::PipelineBatch pbad = http::client_pipeline(&mut pc, closer, 2);
  assert(pbad.status == http::ERR_PROTOCOL);
  assert(!http::client_connection_open(&pc));

  print_str("http-keepalive-ok");
  print_nl();
  return 0;
}
"""

        class Reader:
            def __init__(self, conn):
                self.conn = conn
                self.buf = b""

            def need(self, n):
                while len(self.buf) < n:
                    chunk = self.conn.recv(65536)
                    if not chunk:
                        raise EOFError("unexpected eof")
                    self.buf += chunk
                out = self.buf[:n]
                self.buf = self.buf[n:]
                return out

            def line(self):
                while b"\r\n" not in self.buf:
                    chunk = self.conn.recv(65536)
                    if not chunk:
                        raise EOFError("unexpected eof in line")
                    self.buf += chunk
                idx = self.buf.index(b"\r\n")
                out = self.buf[:idx]
                self.buf = self.buf[idx + 2:]
                return out

            def request(self):
                line = self.line().decode("latin1")
                parts = line.split(" ")
                if len(parts) != 3:
                    raise ValueError("bad request line")
                method, target, version = parts
                headers = {}
                while True:
                    ln = self.line()
                    if ln == b"":
                        break
                    k, v = ln.split(b":", 1)
                    headers[k.decode("latin1").lower()] = \
                        v.decode("latin1").strip()
                cl = int(headers.get("content-length", "0") or "0")
                body = self.need(cl) if cl else b""
                return method, target, version, headers, body

        class KeepAliveHandler(socketserver.BaseRequestHandler):
            def handle(self):
                conn = self.request
                conn.settimeout(5)
                with self.server.lock:
                    self.server.conn_seq += 1
                    cid = self.server.conn_seq
                rd = Reader(conn)
                try:
                    while True:
                        try:
                            method, target, version, headers, body = \
                                rd.request()
                        except (EOFError, OSError):
                            return
                        if (version != "HTTP/1.1" or
                                headers.get("host") !=
                                f"127.0.0.1:{self.server.server_address[1]}" or
                                headers.get("connection", "").lower() !=
                                "keep-alive"):
                            conn.sendall(
                                b"HTTP/1.1 400 Bad\r\n"
                                b"Connection: close\r\n"
                                b"Content-Length: 0\r\n\r\n")
                            return
                        path = target.split("?", 1)[0]
                        if path == "/old":
                            conn.sendall(
                                b"HTTP/1.0 200 OK\r\nContent-Length: 3\r\n\r\n"
                                b"old")
                            return
                        if path == "/close":
                            body_out = b"closed"
                            conn.sendall(
                                b"HTTP/1.1 200 OK\r\n"
                                + f"X-Conn: {cid}\r\n".encode()
                                + b"Connection: close\r\n"
                                + f"Content-Length: {len(body_out)}\r\n"
                                  .encode()
                                + b"\r\n" + body_out)
                            return
                        mapping = {
                            "/one": b"one",
                            "/two": b"two",
                            "/p1": b"p1",
                            "/p2": b"p2",
                            "/p3": b"p3",
                        }
                        if path in mapping:
                            body_out = mapping[path]
                            conn.sendall(
                                b"HTTP/1.1 200 OK\r\n"
                                + f"X-Conn: {cid}\r\n".encode()
                                + b"Connection: keep-alive\r\n"
                                + f"Content-Length: {len(body_out)}\r\n"
                                  .encode()
                                + b"\r\n" + body_out)
                        else:
                            conn.sendall(
                                b"HTTP/1.1 404 Not Found\r\n"
                                b"Connection: close\r\n"
                                b"Content-Length: 0\r\n\r\n")
                            return
                except OSError:
                    return

        class KeepAliveServer(socketserver.ThreadingTCPServer):
            allow_reuse_address = True
            daemon_threads = True

        server = KeepAliveServer(("127.0.0.1", 0), KeepAliveHandler)
        server.conn_seq = 0
        server.lock = threading.Lock()
        port = server.server_address[1]
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            with make_temp_dir() as tmp:
                tmp = Path(tmp)
                path = tmp / "http_keepalive.lore"
                path.write_text(src, encoding="utf-8")
                backends = [("vm", None)]
                native = tmp / "http_keepalive_native"
                bld = run_lang("build", path, "-o", native)
                self.assertEqual(bld.returncode, 0, bld.stdout + bld.stderr)
                backends.append(("native", native))
                clang = shutil.which("clang")
                qemu = shutil.which("qemu-aarch64-static") or shutil.which(
                    "qemu-aarch64")
                if clang and qemu:
                    arm_exe = tmp / "http_keepalive_a64"
                    arm_bld = run_lang(
                        "build", "--backend=arm64", "--runtime=shared",
                        path, "-o", arm_exe,
                    )
                    self.assertEqual(arm_bld.returncode, 0,
                                     arm_bld.stdout + arm_bld.stderr)
                    backends.append(("arm64", arm_exe))
                for backend, exe in backends:
                    env = dict(os.environ)
                    env["LANG_HTTP_PORT"] = str(port)
                    if backend == "vm":
                        cmd = [str(BIN), "run", str(path)]
                    elif backend == "native":
                        cmd = [str(exe)]
                    else:
                        cmd = [qemu, str(exe)]
                    proc = subprocess.run(
                        cmd, cwd=str(LANG_DIR), env=env, text=True,
                        stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                        timeout=60,
                    )
                    self.assertEqual(
                        proc.returncode, 0,
                        f"{backend} http keepalive failed: "
                        f"{proc.stdout}{proc.stderr}",
                    )
                    self.assertEqual(proc.stdout, "http-keepalive-ok\n",
                                     f"{backend} keepalive stdout")
        finally:
            server.shutdown()
            server.server_close()

    def test_http_concurrent_server_loopback_interop(self):
        import socket
        import threading
        import time

        src = r"""import std::http;
import std::net;
import std::os;
import std::io;
import std::sync;
import std::tasks;

global CONC_ACTIVE: atomic[i32] = atomic_new[i32](0);
global CONC_SAW: atomic[i32] = atomic_new[i32](0);
global DRAIN_SHUTDOWN: atomic[i32] = atomic_new[i32](0);

fn conc_handle(method: str, target: str, path: str, headers: str,
               body: str, keep_alive: bool) -> str {
  sync::atomic_i32_fetch_add(CONC_ACTIVE, 1, sync::ORDERING_ACQREL);
  if path == "/shutdown" {
    sync::atomic_i32_store(DRAIN_SHUTDOWN, 1, sync::ORDERING_RELEASE);
  }
  if path == "/sync" {
    i32 spins = 0;
    while spins < 100 {
      if sync::atomic_i32_load(CONC_ACTIVE, sync::ORDERING_ACQUIRE) >= 2 {
        sync::atomic_i32_store(CONC_SAW, 1, sync::ORDERING_RELEASE);
        break;
      }
      tasks::sleep_millis(10i64);
      spins = spins + 1;
    }
  }
  http::ServerResponse r = http::server_response_new(200);
  assert(http::server_response_add_header(&mut r, "X-Server", "conc") ==
         http::OK);
  assert(http::server_response_set_body(&mut r, "ok") == http::OK);
  http::BuildResult br = http::build_response_auto(
      r, method, keep_alive, 0i64, "ConcTest");
  assert(br.status == http::OK);
  sync::atomic_i32_fetch_sub(CONC_ACTIVE, 1, sync::ORDERING_ACQREL);
  return br.bytes;
}

fn main() -> i32 provide { net::Net } {
  str role = os::env("LANG_HTTP_CONC_ROLE");
  i32 port = io::sr_parse_i32(
      io::sr_new(os::env("LANG_HTTP_CONC_PORT"))).value;
  if role == "concurrent" {
    net::Socket ls = http::listen("127.0.0.1", port, 8);
    if !net::is_open(ls) {
      print_str("listen-fail");
      print_nl();
      return 1;
    }
    atomic[i32] shutdown = sync::atomic_i32(0);
    http::ServeResult sr = http::serve_concurrent(
        ls, 5000, 2, 1, 2, shutdown, conc_handle);
    io::write_str("conc status=");
    io::write_i32(sr.status);
    io::write_str(" accepted=");
    io::write_i32(sr.accepted);
    io::write_str(" requests=");
    io::write_i32(sr.requests);
    io::write_str(" saw=");
    io::write_i32(sync::atomic_i32_load(CONC_SAW,
                                        sync::ORDERING_ACQUIRE));
    print_nl();
    return 0;
  }
  if role == "drain" {
    net::Socket ls = http::listen("127.0.0.1", port, 8);
    if !net::is_open(ls) {
      print_str("listen-fail");
      print_nl();
      return 1;
    }
    http::ServeResult sr = http::serve_concurrent(
        ls, 800, 4, 4, 2, DRAIN_SHUTDOWN, conc_handle);
    io::write_str("drain status=");
    io::write_i32(sr.status);
    io::write_str(" accepted=");
    io::write_i32(sr.accepted);
    io::write_str(" requests=");
    io::write_i32(sr.requests);
    print_nl();
    return 0;
  }
  return 9;
}
"""

        class Reader:
            def __init__(self, conn):
                self.conn = conn
                self.buf = b""

            def line(self):
                while b"\r\n" not in self.buf:
                    chunk = self.conn.recv(65536)
                    if not chunk:
                        raise EOFError("unexpected eof in line")
                    self.buf += chunk
                idx = self.buf.index(b"\r\n")
                out = self.buf[:idx]
                self.buf = self.buf[idx + 2:]
                return out

            def response(self, method="GET"):
                status_line = self.line().decode("latin1")
                parts = status_line.split(" ", 2)
                if len(parts) < 2 or parts[0] != "HTTP/1.1":
                    raise AssertionError(f"bad status line {status_line!r}")
                code = int(parts[1])
                headers = {}
                while True:
                    ln = self.line()
                    if ln == b"":
                        break
                    k, v = ln.split(b":", 1)
                    headers[k.decode("latin1").lower()] = \
                        v.decode("latin1").strip()
                cl = int(headers.get("content-length", "0") or "0")
                body = self.buf[:cl]
                self.buf = self.buf[cl:]
                while len(body) < cl:
                    more = self.conn.recv(cl - len(body))
                    if not more:
                        raise AssertionError("truncated body")
                    body += more
                return code, headers, body

        def free_port():
            s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
            s.bind(("127.0.0.1", 0))
            port = s.getsockname()[1]
            s.close()
            return port

        def connect_retry(port, deadline=10.0):
            end = time.time() + deadline
            while time.time() < end:
                try:
                    c = socket.create_connection(
                        ("127.0.0.1", port), timeout=1.0)
                    c.settimeout(5.0)
                    return c
                except OSError:
                    time.sleep(0.02)
            raise AssertionError("server not reachable")

        def invoke(backend, exe, role, port):
            env = dict(os.environ)
            env["LANG_HTTP_CONC_ROLE"] = role
            env["LANG_HTTP_CONC_PORT"] = str(port)
            if backend == "vm":
                cmd = [str(BIN), "run", str(path)]
            elif backend == "native":
                cmd = [str(exe)]
            else:
                cmd = [qemu, str(exe)]
            return cmd, env

        with make_temp_dir() as tmp:
            tmp = Path(tmp)
            path = tmp / "http_conc.lore"
            path.write_text(src, encoding="utf-8")
            backends = [("vm", None)]
            native = tmp / "http_conc_native"
            bld = run_lang("build", path, "-o", native)
            self.assertEqual(bld.returncode, 0, bld.stdout + bld.stderr)
            backends.append(("native", native))
            clang = shutil.which("clang")
            qemu = shutil.which("qemu-aarch64-static") or shutil.which(
                "qemu-aarch64")
            if clang and qemu:
                arm_exe = tmp / "http_conc_a64"
                arm_bld = run_lang(
                    "build", "--backend=arm64", "--runtime=shared",
                    path, "-o", arm_exe,
                )
                self.assertEqual(arm_bld.returncode, 0,
                                 arm_bld.stdout + arm_bld.stderr)
                backends.append(("arm64", arm_exe))

            for backend, exe in backends:
                # Two simultaneous connections must be handled by two workers.
                port = free_port()
                cmd, env = invoke(backend, exe, "concurrent", port)
                p = subprocess.Popen(
                    cmd, cwd=str(LANG_DIR), env=env, text=True,
                    stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                )
                try:
                    results = [None, None]

                    def one(idx):
                        try:
                            c = connect_retry(port)
                            try:
                                c.sendall(
                                    b"GET /sync HTTP/1.1\r\n"
                                    b"Host: 127.0.0.1\r\n"
                                    b"Connection: close\r\n\r\n")
                                rd = Reader(c)
                                results[idx] = rd.response()
                            finally:
                                c.close()
                        except Exception as exc:
                            results[idx] = exc

                    threads = [threading.Thread(target=one, args=(i,))
                               for i in range(2)]
                    for t in threads:
                        t.start()
                    for t in threads:
                        t.join(timeout=15)
                    for r in results:
                        if isinstance(r, Exception):
                            raise AssertionError(
                                f"{backend} concurrent client error: {r}")
                        code, hdrs, body = r
                        self.assertEqual(code, 200)
                        self.assertEqual(body, b"ok")
                        self.assertEqual(hdrs.get("x-server"), "conc")
                        self.assertEqual(hdrs.get("server"), "ConcTest")
                        self.assertEqual(
                            hdrs.get("date"), "Thu, 01 Jan 1970 00:00:00 GMT")
                except Exception:
                    p.kill()
                    p.communicate(timeout=10)
                    raise
                out, err = p.communicate(timeout=20)
                self.assertEqual(p.returncode, 0,
                                 f"{backend} concurrent server: {out}{err}")
                self.assertEqual(
                    out, "conc status=0 accepted=2 requests=2 saw=1\n",
                    f"{backend} concurrent server output")

                # Graceful shutdown flag stops accept, closes keep-alive
                # connection after its request, and reports OK.
                port = free_port()
                cmd, env = invoke(backend, exe, "drain", port)
                p = subprocess.Popen(
                    cmd, cwd=str(LANG_DIR), env=env, text=True,
                    stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                )
                try:
                    c = connect_retry(port)
                    try:
                        c.sendall(
                            b"GET /shutdown HTTP/1.1\r\n"
                            b"Host: 127.0.0.1\r\n\r\n")
                        rd = Reader(c)
                        code, hdrs, body = rd.response()
                        self.assertEqual(code, 200)
                        self.assertEqual(body, b"ok")
                        self.assertEqual(hdrs.get("connection"),
                                         "keep-alive")
                        c.settimeout(3.0)
                        data = c.recv(64)
                        self.assertEqual(data, b"",
                                         f"{backend} expected eof on drain")
                    finally:
                        c.close()
                except Exception:
                    p.kill()
                    p.communicate(timeout=10)
                    raise
                out, err = p.communicate(timeout=20)
                self.assertEqual(p.returncode, 0,
                                 f"{backend} drain server: {out}{err}")
                self.assertEqual(
                    out, "drain status=0 accepted=1 requests=1\n",
                    f"{backend} drain server output")

    def test_net_http_effects_capability_enforced(self):
        with make_temp_dir() as tmp:
            tmp = Path(tmp)
            bad = tmp / "bad_net.lore"
            bad.write_text(
                "import std::net;\n"
                "fn main() -> i32 {\n"
                "  net::Socket s = net::socket(net::KIND_TCP);\n"
                "  net::close(s);\n"
                "  return 0;\n"
                "}\n", encoding="utf-8")
            proc = run_lang("check", bad)
            self.assertNotEqual(proc.returncode, 0)
            self.assertIn("E0370", proc.stdout + proc.stderr)
            self.assertIn("net__Net", proc.stdout + proc.stderr)

            bad_http = tmp / "bad_http.lore"
            bad_http.write_text(
                "import std::http;\n"
                "fn main() -> i32 {\n"
                "  return http::get(\"http://127.0.0.1/\", 100).status;\n"
                "}\n", encoding="utf-8")
            proc2 = run_lang("check", bad_http)
            self.assertNotEqual(proc2.returncode, 0)
            self.assertIn("E0370", proc2.stdout + proc2.stderr)

            pure = tmp / "pure_net.lore"
            pure.write_text(
                "import std::net;\n"
                "fn main() -> i32 {\n"
                "  net::Ipv4 ip = net::parse_ipv4(\"127.0.0.1\");\n"
                "  return ip.status;\n"
                "}\n", encoding="utf-8")
            proc3 = run_lang("check", pure)
            self.assertEqual(proc3.returncode, 0,
                             proc3.stdout + proc3.stderr)

            good = tmp / "good_net.lore"
            good.write_text(
                "import std::net;\n"
                "fn main() -> i32 provide { net::Net } {\n"
                "  net::Socket s = net::socket(net::KIND_TCP);\n"
                "  return net::close(s);\n"
                "}\n", encoding="utf-8")
            proc4 = run_lang("check", good)
            self.assertEqual(proc4.returncode, 0,
                             proc4.stdout + proc4.stderr)

    def test_namespaced_drivers_build(self):
        # Every stdlib module is native-buildable, including core/collections
        # array-returning helpers (fixed-size array returns landed).
        buildable = ["math", "text", "io", "prelude", "prelude_combinators", "testing",
                     "core", "collections", "format", "hash", "encoding",
                     "containers", "crypto", "json", "csv", "regex",
                     "unicode", "float", "compress", "compress_more",
                     "compress_stream", "blake3", "blake3_more",
                     "blake3_stream", "toml",
                     "toml_more", "json_stream", "json_stream_large",
                     "toml_ast", "toml_dom", "toml_schema_grow",
                     "toml_schema", "toml_schema_more",
                     "toml_stream", "toml_schema_ext",
                     "json_writer", "json_dom", "json_dom_limits", "csv_writer", "csv_config", "regex_more", "regex_unicode",
                     "regex_ext", "zstd_stream", "csv_feed", "toml_builder",
                     "proptest", "proptest_more", "verify", "time",
                     "time_more", "net", "net_v6", "net_unix_dns", "http", "os",
                     "os_exit", "os_fs", "os_fd", "io_traits", "heap_containers",
                     "generic_containers", "hash_containers", "sync", "tasks"]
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
                "fn main() -> i32 { return core::min(7, 3); }\n",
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

    def test_heap_container_oob_traps(self):
        src = (
            "import std::collections;\n"
            "fn main() -> i32 {\n"
            "  collections::HeapVecI32 v = collections::heap_vec_i32_new();\n"
            "  collections::heap_vec_i32_push(&mut v, 1);\n"
            "  print_i32(collections::heap_vec_i32_get(&v, 1));\n"
            "  collections::heap_vec_i32_free(v);\n"
            "  return 0;\n"
            "}\n"
        )
        with make_temp_dir() as tmp:
            path = Path(tmp) / "heap_oob.lore"
            path.write_text(src, encoding="utf-8")
            vm_proc = run_lang("run", path)
            self.assertNotEqual(vm_proc.returncode, 0)
            self.assertIn("R0001", vm_proc.stderr)
            exe = Path(tmp) / "heap_oob_bin"
            bld = run_lang("build", path, "-o", exe)
            self.assertEqual(bld.returncode, 0, bld.stderr)
            nat_proc = subprocess.run(
                [str(exe)], text=True, stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
            )
            self.assertNotEqual(nat_proc.returncode, 0)
            self.assertIn("R0001", nat_proc.stderr)

    def test_generic_container_oob_traps(self):
        sources = {
            "generic_vec_get_trap": (
                "import std::collections;\n"
                "fn main() -> i32 {\n"
                "  collections::HeapVec[i64] v = collections::heap_vec_new[i64](0i64);\n"
                "  collections::heap_vec_push[i64](&mut v, 1i64);\n"
                "  print_i64(collections::heap_vec_get[i64](&v, 1));\n"
                "  collections::heap_vec_free[i64](v);\n"
                "  return 0;\n"
                "}\n"
            ),
            "generic_vec_negative_trap": (
                "import std::collections;\n"
                "fn main() -> i32 {\n"
                "  collections::HeapVec[str] v = collections::heap_vec_new[str](\"\");\n"
                "  print_str(collections::heap_vec_get[str](&v, -1));\n"
                "  collections::heap_vec_free[str](v);\n"
                "  return 0;\n"
                "}\n"
            ),
            "generic_map_key_at_trap": (
                "import std::collections;\n"
                "fn main() -> i32 {\n"
                "  collections::HeapMap[str, i64] m =\n"
                "    collections::heap_map_new[str, i64](\"\", 0i64);\n"
                "  collections::heap_map_put[str, i64](&mut m, \"k\", 1i64);\n"
                "  print_i64(collections::heap_map_value_at[str, i64](&m, 1));\n"
                "  collections::heap_map_free[str, i64](m);\n"
                "  return 0;\n"
                "}\n"
            ),
            "generic_set_key_at_trap": (
                "import std::collections;\n"
                "fn main() -> i32 {\n"
                "  collections::HeapSet[i64] s = collections::heap_set_new[i64](0i64);\n"
                "  print_i64(collections::heap_set_key_at[i64](&s, 0));\n"
                "  collections::heap_set_free[i64](s);\n"
                "  return 0;\n"
                "}\n"
            ),
            "generic_arena_get_trap": (
                "import std::collections;\n"
                "fn main() -> i32 {\n"
                "  collections::Arena[u32] a = collections::arena_new[u32](0u32);\n"
                "  print_u32(collections::arena_get[u32](&a, 1));\n"
                "  collections::arena_free[u32](a);\n"
                "  return 0;\n"
                "}\n"
            ),
            "hash_map_key_at_trap": (
                "import std::collections;\n"
                "fn main() -> i32 {\n"
                "  collections::HashMap[i64, i64] m =\n"
                "    collections::hash_map_new[i64, i64](0i64, 0i64);\n"
                "  collections::hash_map_put[i64, i64](&mut m, 1i64, 2i64);\n"
                "  print_i64(collections::hash_map_key_at[i64, i64](&m, 1));\n"
                "  return 0;\n"
                "}\n"
            ),
            "hash_map_value_at_trap": (
                "import std::collections;\n"
                "fn main() -> i32 {\n"
                "  collections::HashMap[i32, i32] m =\n"
                "    collections::hash_map_new[i32, i32](0, 0);\n"
                "  print_i32(collections::hash_map_value_at[i32, i32](&m, -1));\n"
                "  return 0;\n"
                "}\n"
            ),
            "hash_set_key_at_trap": (
                "import std::collections;\n"
                "fn main() -> i32 {\n"
                "  collections::HashSet[i64] s = collections::hash_set_new[i64](0i64);\n"
                "  print_i64(collections::hash_set_key_at[i64](&s, 0));\n"
                "  return 0;\n"
                "}\n"
            ),
        }
        with make_temp_dir() as tmp:
            for name, src in sources.items():
                with self.subTest(case=name):
                    path = Path(tmp) / f"{name}.lore"
                    path.write_text(src, encoding="utf-8")
                    vm_proc = run_lang("run", path)
                    self.assertNotEqual(vm_proc.returncode, 0)
                    self.assertIn("R0001", vm_proc.stderr)
                    exe = Path(tmp) / f"{name}_bin"
                    bld = run_lang("build", path, "-o", exe)
                    self.assertEqual(bld.returncode, 0, bld.stderr)
                    nat_proc = subprocess.run(
                        [str(exe)], text=True, stdout=subprocess.PIPE,
                        stderr=subprocess.PIPE,
                    )
                    self.assertNotEqual(nat_proc.returncode, 0)
                    self.assertIn("R0001", nat_proc.stderr)

    def test_hash_container_unsupported_keys_fail_e0200(self):
        sources = {
            "hash_map_bool_key": (
                "import std::collections;\n"
                "fn main() -> i32 {\n"
                "  collections::HashMap[bool, i32] m =\n"
                "    collections::hash_map_new[bool, i32](false, 0);\n"
                "  collections::hash_map_free[bool, i32](m);\n"
                "  return 0;\n"
                "}\n"
            ),
            "hash_set_f64_key": (
                "import std::collections;\n"
                "fn main() -> i32 {\n"
                "  collections::HashSet[f64] s = collections::hash_set_new[f64](0.0);\n"
                "  collections::hash_set_free[f64](s);\n"
                "  return 0;\n"
                "}\n"
            ),
            "hash_map_struct_key": (
                "import std::collections;\n"
                "struct Key { x: i32 }\n"
                "fn main() -> i32 {\n"
                "  collections::HashMap[Key, i32] m =\n"
                "    collections::hash_map_new[Key, i32](Key(0), 0);\n"
                "  collections::hash_map_free[Key, i32](m);\n"
                "  return 0;\n"
                "}\n"
            ),
        }
        with make_temp_dir() as tmp:
            for name, src in sources.items():
                with self.subTest(case=name):
                    path = Path(tmp) / f"{name}.lore"
                    path.write_text(src, encoding="utf-8")
                    chk = run_lang("check", path)
                    self.assertNotEqual(chk.returncode, 0)
                    self.assertIn("E0200", chk.stderr)
                    self.assertIn("HashKey", chk.stderr)
                    vm_proc = run_lang("run", path)
                    self.assertNotEqual(vm_proc.returncode, 0)
                    self.assertIn("E0200", vm_proc.stderr)
                    exe = Path(tmp) / f"{name}_bin"
                    bld = run_lang("build", path, "-o", exe)
                    self.assertNotEqual(bld.returncode, 0)
                    self.assertIn("E0200", bld.stderr)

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
        self.assertIn("assert_eq_i32", proc.stderr)
        self.assertIn("expected=1 actual=2 diff=+1", proc.stderr)
        self.assertIn("driver_testing_fail.lore:", proc.stderr)
        # Native default reports the assertion helper frame and main frame;
        # the legacy VM's caller-span line is only present when built WITH_VM=1.
        if vm_available():
            vm_proc = run_lang("run", "--vm", TESTS / "driver_testing_fail.lore")
            self.assertIn("driver_testing_fail.lore:3:", vm_proc.stderr)

    def test_assertion_diff_diagnostics_vm_and_native(self):
        src = """\
import std::testing;
test "int diff" {
    testing::assert_eq_i32(7, 10);
}
test "str diff" {
    testing::assert_eq_str("hello", "hallo");
}
test "bytes diff" {
    testing::assert_eq_bytes("ab\\n", "ab\\t");
}
test "float diff" {
    testing::assert_eq_f64(1.5, 2.5);
}
test "bool diff" {
    testing::assert_eq_bool(true, false);
}
"""
        with make_temp_dir() as tmp:
            path = Path(tmp) / "assert_diffs.lore"
            path.write_text(src, encoding="utf-8")
            cases = [
                ("int diff", "assert_eq_i32", "expected=7 actual=10 diff=+3"),
                ("str diff", "assert_eq_str",
                 'expected="hello" actual="hallo"'),
                ("str diff", "first_diff=byte 1", "expected_byte=101('e')"),
                ("bytes diff", "assert_eq_bytes", "expected_byte=10('\\n')"),
                ("float diff", "assert_eq_f64", "expected=1.5 actual=2.5"),
                ("bool diff", "assert_eq_bool", "expected=true actual=false"),
            ]
            for flag in ("--vm", "--native"):
                with self.subTest(engine=flag):
                    proc = run_lang("test", flag, "--json", path)
                    if flag == "--vm" and not vm_available():
                        self.assertEqual(proc.returncode, 2, proc.stderr)
                        self.assertIn("VM engine is not available", proc.stderr)
                        continue
                    self.assertEqual(proc.returncode, 1, proc.stderr)
                    doc = json.loads(proc.stdout)
                    self.assertEqual(doc["failed"], 5)
                    self.assertEqual(len(doc["failures"]), 5)
                    joined = "\n".join(
                        f"{r['name']} {r['message']} {r['line']}:{r['column']}"
                        for r in doc["failures"])
                    self.assertEqual(
                        json.loads(proc.stdout), doc)
                    for name, a, b in cases:
                        with self.subTest(engine=flag, case=name):
                            self.assertIn(a, joined)
                            self.assertIn(b, joined)
                    for f in doc["failures"]:
                        self.assertGreater(f["line"], 0)
                        self.assertGreater(f["column"], 0)
                    self.assertIn("expected=7 actual=10 diff=+3", joined)
                    self.assertTrue("assertion failed" in joined or
                                    "assertion failed" in proc.stderr)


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
            'service Clock {}\n'
            'service Fs {}\n'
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
