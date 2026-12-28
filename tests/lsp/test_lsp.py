#!/usr/bin/env python3
"""End-to-end tests for the Lang LSP server (stdlib only).

Compiles a small stdio harness linking tests/lsp/driver.c with src/lsp/*.c,
src/frontend/*.c and src/tools/fmt.c under strict flags, then drives it over
framed JSON-RPC.
"""

import json
import os
import select
import shutil
import subprocess
import sys
import tempfile
import time

LANG_ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))

STRICT_FLAGS = [
    "-std=c11",
    "-Isrc",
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
    # Pre-existing frontend ast.c local shadow warning; keep warning but do not
    # fail the harness build on it.
    "-Wno-error=shadow",
]

VALID_URI = "file:///valid.lore"
BAD_URI = "file:///err_type_mismatch.lore"
SCRATCH_URI = "file:///scratch.lore"


def build_harness(out_path):
    frontend = sorted(
        os.path.join("src", "frontend", f)
        for f in os.listdir(os.path.join(LANG_ROOT, "src", "frontend"))
        if f.endswith(".c")
    )
    sources = [
        os.path.join("src", "lsp", "json.c"),
        os.path.join("src", "lsp", "lsp.c"),
        *frontend,
        os.path.join("src", "tools", "fmt.c"),
        os.path.join("tests", "lsp", "driver.c"),
    ]
    cmd = ["cc", *STRICT_FLAGS, *sources, "-o", out_path]
    san = os.environ.get("LSP_SANITIZE")
    if san:
        cmd[1:1] = [
            "-fsanitize=address,undefined",
            "-fno-omit-frame-pointer",
            "-g",
        ]
    res = subprocess.run(cmd, cwd=LANG_ROOT, capture_output=True, text=True)
    if res.returncode != 0:
        sys.stderr.write("build failed:\n" + " ".join(cmd) + "\n")
        sys.stderr.write(res.stdout + res.stderr)
        raise SystemExit(1)


def read_fixture(name):
    path = os.path.join(LANG_ROOT, "tests", "frontend", name)
    with open(path, "r", encoding="utf-8") as f:
        return f.read()


def utf16_col(text, index):
    return len(text[:index].encode("utf-16-le")) // 2


def position_of(text, needle, occurrence=0):
    """Return 0-based (line, utf16_character) of the given needle."""
    start = 0
    found = -1
    for _ in range(occurrence + 1):
        found = text.find(needle, start)
        if found < 0:
            raise AssertionError("needle not found: %r" % (needle,))
        start = found + 1
    line_start = text.rfind("\n", 0, found) + 1
    line = text.count("\n", 0, found)
    return line, utf16_col(text[line_start:], found - line_start)


class Client:
    def __init__(self, argv):
        self.proc = subprocess.Popen(
            argv,
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            bufsize=0,
        )
        self.fd = self.proc.stdout.fileno()
        self.buf = b""
        self.next_id = 1

    def send_raw(self, body):
        if isinstance(body, str):
            body = body.encode("utf-8")
        frame = (
            ("Content-Length: %d\r\n\r\n" % len(body)).encode("ascii") + body
        )
        self.proc.stdin.write(frame)
        self.proc.stdin.flush()

    def send(self, obj):
        self.send_raw(json.dumps(obj, ensure_ascii=False, separators=(",", ":")))

    def request(self, method, params=None):
        rid = self.next_id
        self.next_id += 1
        msg = {"jsonrpc": "2.0", "id": rid, "method": method}
        if params is not None:
            msg["params"] = params
        self.send(msg)
        resp = self.read_message()
        assert resp.get("id") == rid, (method, resp)
        return resp

    def notify(self, method, params=None):
        msg = {"jsonrpc": "2.0", "method": method}
        if params is not None:
            msg["params"] = params
        self.send(msg)

    def _fill(self, deadline):
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            raise TimeoutError("timed out waiting for LSP message")
        ready, _, _ = select.select([self.fd], [], [], remaining)
        if not ready:
            raise TimeoutError("timed out waiting for LSP message")
        chunk = os.read(self.fd, 65536)
        if not chunk:
            err = b""
            try:
                err = self.proc.stderr.read() or b""
            except Exception:
                pass
            raise EOFError("LSP server closed stdout; stderr=%r" % err)
        self.buf += chunk

    def read_message(self, timeout=10.0):
        deadline = time.monotonic() + timeout
        while b"\r\n\r\n" not in self.buf:
            self._fill(deadline)
        head, rest = self.buf.split(b"\r\n\r\n", 1)
        length = None
        for line in head.split(b"\r\n"):
            name, sep, value = line.partition(b":")
            if sep and name.strip().lower() == b"content-length":
                length = int(value.strip())
        assert length is not None, head
        while len(rest) < length:
            self._fill(deadline)
            rest = self.buf.split(b"\r\n\r\n", 1)[1]
        # Recompute cleanly in case _fill appended more bytes.
        head, rest = self.buf.split(b"\r\n\r\n", 1)
        body = rest[:length]
        self.buf = rest[length:]
        return json.loads(body.decode("utf-8"))

    def wait(self, timeout=5.0):
        try:
            self.proc.stdin.close()
        except Exception:
            pass
        return self.proc.wait(timeout=timeout)

    def close(self):
        if self.proc.poll() is None:
            self.proc.kill()
            self.proc.wait()
        for pipe in (self.proc.stdin, self.proc.stdout, self.proc.stderr):
            try:
                pipe.close()
            except Exception:
                pass


def assert_diag(msg, uri, code, line, char, end_line, end_char, version=None):
    assert msg["jsonrpc"] == "2.0", msg
    assert msg["method"] == "textDocument/publishDiagnostics", msg
    params = msg["params"]
    assert params["uri"] == uri, params
    if version is not None:
        assert params.get("version") == version, params
    diags = params["diagnostics"]
    assert len(diags) == 1, diags
    d = diags[0]
    assert d["code"] == code, d
    assert d["severity"] == 1, d
    assert d["source"] == "lang", d
    assert isinstance(d["message"], str) and d["message"], d
    rng = d["range"]
    assert rng["start"] == {"line": line, "character": char}, rng
    assert rng["end"] == {"line": end_line, "character": end_char}, rng
    return d


def test_full_session(binary):
    client = Client([binary])
    try:
        resp = client.request(
            "initialize",
            {"processId": None, "rootUri": None, "capabilities": {}},
        )
        assert resp.get("jsonrpc") == "2.0", resp
        result = resp["result"]
        caps = result["capabilities"]
        assert caps["textDocumentSync"] == 1, caps
        assert caps["hoverProvider"] is True, caps
        assert caps["definitionProvider"] is True, caps
        assert caps["documentSymbolProvider"] is True, caps
        assert caps["documentFormattingProvider"] is True, caps
        assert "completionProvider" in caps, caps
        client.notify("initialized", {})

        # Invalid document: type mismatch diagnostic with 0-based positions.
        bad_text = read_fixture("err_type_mismatch.lore")
        client.notify(
            "textDocument/didOpen",
            {
                "textDocument": {
                    "uri": BAD_URI,
                    "languageId": "lore",
                    "version": 1,
                    "text": bad_text,
                }
            },
        )
        msg = client.read_message()
        assert_diag(msg, BAD_URI, "E0200", 2, 11, 2, 23, version=1)

        # Valid document: empty diagnostics.
        valid_text = read_fixture("valid.lore")
        client.notify(
            "textDocument/didOpen",
            {
                "textDocument": {
                    "uri": VALID_URI,
                    "languageId": "lore",
                    "version": 1,
                    "text": valid_text,
                }
            },
        )
        msg = client.read_message()
        assert msg["method"] == "textDocument/publishDiagnostics", msg
        assert msg["params"]["uri"] == VALID_URI, msg["params"]
        assert msg["params"]["diagnostics"] == [], msg["params"]
        assert msg["params"].get("version") == 1

        # Hover on the top-level function name at its declaration.
        def_line, def_char = position_of(valid_text, "fn add")
        def_char += 3  # inside "add"
        resp = client.request(
            "textDocument/hover",
            {
                "textDocument": {"uri": VALID_URI},
                "position": {"line": def_line, "character": def_char},
            },
        )
        hover = resp["result"]
        assert hover is not None, resp
        assert hover["contents"]["kind"] == "markdown", hover
        assert "fn add" in hover["contents"]["value"], hover
        assert "i32" in hover["contents"]["value"], hover
        assert hover["range"]["start"]["line"] == def_line, hover
        assert hover["range"]["start"]["character"] == def_char, hover

        # Hover at a non-identifier position returns null deterministically.
        resp = client.request(
            "textDocument/hover",
            {
                "textDocument": {"uri": VALID_URI},
                "position": {"line": 0, "character": 0},
            },
        )
        assert resp["result"] is None, resp

        # Definition from a call site resolves to the function name.
        call_line, call_char = position_of(valid_text, "add(a, 5)")
        call_char += 1  # inside identifier
        resp = client.request(
            "textDocument/definition",
            {
                "textDocument": {"uri": VALID_URI},
                "position": {"line": call_line, "character": call_char},
            },
        )
        loc = resp["result"]
        assert loc is not None, resp
        assert loc["uri"] == VALID_URI, loc
        assert loc["range"]["start"] == {
            "line": def_line,
            "character": def_char,
        }, loc

        # Document symbols for top-level functions/structs/enums.
        resp = client.request(
            "textDocument/documentSymbol",
            {"textDocument": {"uri": VALID_URI}},
        )
        symbols = resp["result"]
        assert isinstance(symbols, list) and symbols, resp
        by_name = {s["name"]: s for s in symbols}
        assert "add" in by_name and by_name["add"]["kind"] == 12, by_name
        assert "Point" in by_name and by_name["Point"]["kind"] == 23, by_name
        assert "Shape" in by_name and by_name["Shape"]["kind"] == 10, by_name
        for s in symbols:
            assert s["range"]["start"]["line"] <= s["range"]["end"]["line"], s
            sel = s["selectionRange"]
            assert sel["start"]["line"] >= s["range"]["start"]["line"], s
        assert by_name["add"]["selectionRange"]["start"] == {
            "line": def_line,
            "character": def_char,
        }, by_name["add"]

        # Malformed JSON must produce a JSON-RPC parse error, not crash.
        client.send_raw(b"{not valid json")
        err = client.read_message()
        assert err.get("jsonrpc") == "2.0", err
        assert err.get("id") is None, err
        assert err["error"]["code"] == -32700, err

        # Non-object request -> Invalid Request.
        client.send([1, 2])
        err = client.read_message()
        assert err["error"]["code"] == -32600, err

        # Unknown request -> Method not found.
        resp = client.request("workspace/unknownMethod")
        assert resp["error"]["code"] == -32601, resp

        # Unknown notification is ignored: the next response matches its id.
        client.notify("workspace/didSomethingUnknown", {"x": 1})
        resp = client.request(
            "textDocument/definition",
            {
                "textDocument": {"uri": VALID_URI},
                "position": {"line": call_line, "character": call_char},
            },
        )
        assert resp["result"]["uri"] == VALID_URI, resp

        # didChange (full sync) fixes diagnostics to empty.
        fixed = "fn f() -> i32 {\n    return 0;\n}\n"
        client.notify(
            "textDocument/didChange",
            {
                "textDocument": {"uri": BAD_URI, "version": 2},
                "contentChanges": [{"text": fixed}],
            },
        )
        msg = client.read_message()
        assert msg["method"] == "textDocument/publishDiagnostics", msg
        assert msg["params"]["uri"] == BAD_URI, msg["params"]
        assert msg["params"].get("version") == 2, msg["params"]
        assert msg["params"]["diagnostics"] == [], msg["params"]

        # UTF-16 column conversion: emoji before the error expands by 1.
        unicode_bad = (
            "fn f() -> i32 {\n"
            "    /* \U0001F600 */ return \"bad\";\n"
            "}\n"
        )
        client.notify(
            "textDocument/didChange",
            {
                "textDocument": {"uri": BAD_URI, "version": 3},
                "contentChanges": [{"text": unicode_bad}],
            },
        )
        msg = client.read_message()
        assert_diag(msg, BAD_URI, "E0200", 1, 20, 1, 25, version=3)

        # didClose clears diagnostics.
        client.notify(
            "textDocument/didOpen",
            {
                "textDocument": {
                    "uri": SCRATCH_URI,
                    "languageId": "lore",
                    "version": 1,
                    "text": fixed,
                }
            },
        )
        msg = client.read_message()
        assert msg["params"]["uri"] == SCRATCH_URI, msg
        assert msg["params"]["diagnostics"] == [], msg
        client.notify(
            "textDocument/didClose", {"textDocument": {"uri": SCRATCH_URI}}
        )
        msg = client.read_message()
        assert msg["method"] == "textDocument/publishDiagnostics", msg
        assert msg["params"]["uri"] == SCRATCH_URI, msg["params"]
        assert msg["params"]["diagnostics"] == [], msg["params"]

        # Clean shutdown/exit.
        resp = client.request("shutdown")
        assert "result" in resp and resp["result"] is None, resp
        client.notify("exit")
        assert client.wait() == 0
    finally:
        client.close()


def test_exit_without_shutdown(binary):
    client = Client([binary])
    try:
        client.notify("exit")
        assert client.wait() == 1
    finally:
        client.close()


def test_oversized_content_length(binary):
    client = Client([binary])
    try:
        client.proc.stdin.write(b"Content-Length: 999999999\r\n\r\n")
        client.proc.stdin.flush()
        assert client.wait() != 0
    finally:
        client.close()


def test_missing_content_length(binary):
    client = Client([binary])
    try:
        client.proc.stdin.write(b"X-Unknown: 1\r\n\r\n")
        client.proc.stdin.flush()
        assert client.wait() != 0
    finally:
        client.close()



def lsp_offset(text, pos):
    """Convert an LSP {line, character} (UTF-16) position to a byte offset."""
    line = pos["line"]
    character = pos["character"]
    lines = text.splitlines(keepends=True)
    if line >= len(lines):
        return len(text)
    start = sum(len(l) for l in lines[:line])
    line_text = lines[line]
    # Drop line terminator when computing characters on that line.
    content = line_text.rstrip("\r\n")
    units = 0
    idx = 0
    while idx < len(content) and units < character:
        ch = content[idx]
        units += 2 if ord(ch) > 0xFFFF else 1
        idx += 1
    return start + len(content[:idx].encode("utf-8"))


def apply_text_edit(text, edit):
    start = lsp_offset(text, edit["range"]["start"])
    end = lsp_offset(text, edit["range"]["end"])
    return text[:start] + edit["newText"] + text[end:]


def test_formatting(binary):
    client = Client([binary])
    messy_uri = "file:///messy.lore"
    fixed_uri = "file:///fixed.lore"
    bad_uri = "file:///bad_format.lore"
    try:
        client.request("initialize", {"capabilities": {}})
        client.notify("initialized", {})

        messy = "fn messy( a:i32 ,b : i32)->i32{return a+b;}\n"
        client.notify(
            "textDocument/didOpen",
            {
                "textDocument": {
                    "uri": messy_uri,
                    "languageId": "lore",
                    "version": 1,
                    "text": messy,
                }
            },
        )
        msg = client.read_message()
        assert msg["method"] == "textDocument/publishDiagnostics", msg
        assert msg["params"]["diagnostics"] == [], msg["params"]

        resp = client.request(
            "textDocument/formatting",
            {
                "textDocument": {"uri": messy_uri},
                "options": {"tabSize": 4, "insertSpaces": True},
            },
        )
        edits = resp["result"]
        assert isinstance(edits, list) and len(edits) == 1, resp
        edit = edits[0]
        assert edit["range"]["start"] == {"line": 0, "character": 0}, edit
        formatted = edit["newText"]
        assert formatted != messy, (formatted, messy)
        assert "fn messy(a: i32, b: i32) -> i32" in formatted, formatted
        # Applying the full-document edit reproduces the formatter output.
        assert apply_text_edit(messy, edit) == formatted, edit
        assert formatted.endswith("\n"), formatted

        # Options are ignored deterministically (same result with tabSize 8).
        resp2 = client.request(
            "textDocument/formatting",
            {
                "textDocument": {"uri": messy_uri},
                "options": {"tabSize": 8, "insertSpaces": False},
            },
        )
        assert resp2["result"] == edits, (resp2, resp)

        # Already-formatted text produces no edits.
        client.notify(
            "textDocument/didOpen",
            {
                "textDocument": {
                    "uri": fixed_uri,
                    "languageId": "lore",
                    "version": 1,
                    "text": formatted,
                }
            },
        )
        msg = client.read_message()
        assert msg["params"]["uri"] == fixed_uri, msg
        assert msg["params"]["diagnostics"] == [], msg["params"]
        resp = client.request(
            "textDocument/formatting", {"textDocument": {"uri": fixed_uri}}
        )
        assert resp["result"] == [], resp

        # Formatting after didChange uses the updated buffer.
        updated = "fn g( x : i32 ) -> i32 { return x ; }\n"
        client.notify(
            "textDocument/didChange",
            {
                "textDocument": {"uri": messy_uri, "version": 2},
                "contentChanges": [{"text": updated}],
            },
        )
        msg = client.read_message()
        assert msg["params"]["uri"] == messy_uri, msg
        resp = client.request(
            "textDocument/formatting", {"textDocument": {"uri": messy_uri}}
        )
        edits = resp["result"]
        assert isinstance(edits, list) and len(edits) == 1, resp
        assert "fn g(x: i32) -> i32" in edits[0]["newText"], edits
        assert "messy" not in edits[0]["newText"], edits
        assert apply_text_edit(updated, edits[0]) == edits[0]["newText"]

        # Syntax errors do not crash formatting: empty edits or null.
        invalid = "fn broken( { return ;\n"
        client.notify(
            "textDocument/didOpen",
            {
                "textDocument": {
                    "uri": bad_uri,
                    "languageId": "lore",
                    "version": 1,
                    "text": invalid,
                }
            },
        )
        msg = client.read_message()
        assert msg["method"] == "textDocument/publishDiagnostics", msg
        resp = client.request(
            "textDocument/formatting", {"textDocument": {"uri": bad_uri}}
        )
        assert resp["result"] in ([], None), resp

        # Unknown document: null or empty, no error.
        resp = client.request(
            "textDocument/formatting",
            {"textDocument": {"uri": "file:///does_not_exist.lore"}},
        )
        assert "error" not in resp, resp
        assert resp["result"] in ([], None), resp

        client.request("shutdown")
        client.notify("exit")
        assert client.wait() == 0
    finally:
        client.close()


def test_completion(binary):
    client = Client([binary])
    valid_uri = "file:///completion.lore"
    try:
        client.request("initialize", {"capabilities": {}})
        client.notify("initialized", {})
        valid_text = read_fixture("valid.lore")
        client.notify(
            "textDocument/didOpen",
            {
                "textDocument": {
                    "uri": valid_uri,
                    "languageId": "lore",
                    "version": 1,
                    "text": valid_text,
                }
            },
        )
        msg = client.read_message()
        assert msg["params"]["diagnostics"] == [], msg["params"]

        params = {
            "textDocument": {"uri": valid_uri},
            "position": {"line": 0, "character": 0},
        }
        resp = client.request("textDocument/completion", params)
        result = resp["result"]
        assert isinstance(result, dict), resp
        assert result.get("isIncomplete") is False, result
        items = result["items"]
        assert isinstance(items, list) and items, result
        labels = [it["label"] for it in items]
        # Deterministically sorted and deduplicated.
        assert labels == sorted(labels), labels[:20]
        assert len(labels) == len(set(labels)), "duplicate completion labels"
        by_name = {it["label"]: it for it in items}
        assert "add" in by_name and by_name["add"]["kind"] == 3, by_name.get("add")
        assert "Point" in by_name and by_name["Point"]["kind"] == 22, by_name.get("Point")
        assert "Shape" in by_name and by_name["Shape"]["kind"] == 13, by_name.get("Shape")
        assert "LIMIT" in by_name and by_name["LIMIT"]["kind"] == 21, by_name.get("LIMIT")
        assert "fn" in by_name and by_name["fn"]["kind"] == 14, by_name.get("fn")
        assert "return" in by_name and by_name["return"]["kind"] == 14
        # Repeat gives identical deterministic output.
        resp2 = client.request("textDocument/completion", params)
        assert resp2["result"] == result, (resp2, resp)

        # Unknown document returns empty items, no error.
        resp = client.request(
            "textDocument/completion",
            {
                "textDocument": {"uri": "file:///unknown_completion.lore"},
                "position": {"line": 0, "character": 0},
            },
        )
        assert "error" not in resp, resp
        assert resp["result"] == {"isIncomplete": False, "items": []}, resp

        client.request("shutdown")
        client.notify("exit")
        assert client.wait() == 0
    finally:
        client.close()


def main():
    workdir = tempfile.mkdtemp(prefix="lang_lsp_", dir="/tmp/opencode"
                               if os.path.isdir("/tmp/opencode") else None)
    binary = os.path.join(workdir, "lsp_test")
    try:
        build_harness(binary)
        res = subprocess.run([binary, "--utf16-test"], capture_output=True,
                             text=True, timeout=10)
        assert res.returncode == 0, res.stderr
        tests = [
            test_full_session,
            test_formatting,
            test_completion,
            test_exit_without_shutdown,
            test_oversized_content_length,
            test_missing_content_length,
        ]
        for fn in tests:
            fn(binary)
            print("ok", fn.__name__)
        print("all LSP tests passed")
    finally:
        shutil.rmtree(workdir, ignore_errors=True)


if __name__ == "__main__":
    main()
