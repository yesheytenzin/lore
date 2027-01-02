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
        os.path.join("src", "store", "sha256.c"),
        os.path.join("src", "store", "store.c"),
        os.path.join("src", "query", "qe.c"),
        os.path.join("src", "query", "source_graph.c"),
        os.path.join("src", "tools", "fmt.c"),
        os.path.join("src", "tools", "lint.c"),
        os.path.join("src", "tools", "fix.c"),
        os.path.join("tests", "lsp", "driver.c"),
    ]
    cmd = ["cc", *STRICT_FLAGS, "-pthread", *sources, "-o", out_path]
    san = os.environ.get("LSP_SANITIZE")
    if san:
        cmd[1:1] = [
            "-fsanitize=address,undefined",
            "-fno-omit-frame-pointer",
            "-g",
        ]
    tsan = os.environ.get("LSP_TSAN")
    if tsan:
        cmd[1:1] = [
            "-fsanitize=thread",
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


def frame_bytes(obj):
    body = json.dumps(obj, ensure_ascii=False, separators=(",", ":")).encode(
        "utf-8"
    )
    return (
        ("Content-Length: %d\r\n\r\n" % len(body)).encode("ascii") + body
    )


def send_batch(client, msgs):
    """Write several framed messages in one write so the server batches them."""
    data = b"".join(frame_bytes(m) for m in msgs)
    client.proc.stdin.write(data)
    client.proc.stdin.flush()


class Client:
    def __init__(self, argv, env=None):
        self.proc = subprocess.Popen(
            argv,
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            bufsize=0,
            env=env,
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
        assert caps["textDocumentSync"] == 2, caps
        assert caps["hoverProvider"] is True, caps
        assert caps["definitionProvider"] is True, caps
        assert caps["documentSymbolProvider"] is True, caps
        assert caps["documentFormattingProvider"] is True, caps
        assert caps["referencesProvider"] is True, caps
        assert caps["renameProvider"] == {"prepareProvider": True}, caps
        assert "completionProvider" in caps, caps
        sem = caps["semanticTokensProvider"]
        assert sem["full"] == {"delta": True}, sem
        for want in ("keyword", "function", "type", "struct", "enum",
                     "parameter", "variable", "property", "enumMember",
                     "string", "number", "operator", "comment"):
            assert want in sem["legend"]["tokenTypes"], sem["legend"]
        assert isinstance(sem["legend"]["tokenModifiers"], list), sem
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


def big_lore_source(n_funcs):
    return "".join(
        "fn f%d() -> i32 {\n    return %d;\n}\n" % (i, i)
        for i in range(n_funcs)
    )


def test_async_concurrent_requests(binary):
    client = Client([binary])
    uri = "file:///concurrent.lore"
    try:
        client.request("initialize", {"rootUri": None, "capabilities": {}})
        client.notify("initialized", {})
        text = read_fixture("valid.lore")
        client.notify(
            "textDocument/didOpen",
            {
                "textDocument": {
                    "uri": uri,
                    "languageId": "lore",
                    "version": 1,
                    "text": text,
                }
            },
        )
        msg = client.read_message()
        assert msg["method"] == "textDocument/publishDiagnostics", msg

        line, char = position_of(text, "add", 0)
        reqs = [
            (
                "textDocument/hover",
                {"textDocument": {"uri": uri},
                 "position": {"line": line, "character": char + 1}},
            ),
            (
                "textDocument/completion",
                {"textDocument": {"uri": uri},
                 "position": {"line": 0, "character": 0}},
            ),
            (
                "textDocument/semanticTokens/full",
                {"textDocument": {"uri": uri}},
            ),
            (
                "textDocument/documentSymbol",
                {"textDocument": {"uri": uri}},
            ),
        ]
        expected = []
        for method, params in reqs:
            expected.append(client.request(method, params)["result"])

        # Pipeline several interactive requests plus an unrelated cancellation
        # notification. Foreground messages stay FIFO/deterministic.
        msgs = []
        ids = []
        next_id = 500
        for method, params in reqs:
            ids.append(next_id)
            msgs.append(
                {
                    "jsonrpc": "2.0",
                    "id": next_id,
                    "method": method,
                    "params": params,
                }
            )
            if next_id == 501:
                msgs.append(
                    {
                        "jsonrpc": "2.0",
                        "method": "$/cancelRequest",
                        "params": {"id": 999999},
                    }
                )
            next_id += 1
        send_batch(client, msgs)
        got = [client.read_message() for _ in ids]
        assert [m.get("id") for m in got] == ids, got
        assert [m.get("result") for m in got] == expected, got
        assert all("error" not in m for m in got), got

        # Repeating the same concurrent batch yields deterministic output.
        send_batch(client, msgs)
        got2 = [client.read_message() for _ in ids]
        assert got2 == got, (got2, got)

        client.request("shutdown")
        client.notify("exit")
        assert client.wait() == 0
    finally:
        client.close()


def test_async_cancellation_race(binary):
    client = Client([binary])
    uri = "file:///cancel_big.lore"
    try:
        client.request("initialize", {"rootUri": None, "capabilities": {}})
        client.notify("initialized", {})
        client.notify(
            "textDocument/didOpen",
            {
                "textDocument": {
                    "uri": uri,
                    "languageId": "lore",
                    "version": 1,
                    "text": "fn main() -> i32 { return 0; }\n",
                }
            },
        )
        msg = client.read_message()
        assert msg["method"] == "textDocument/publishDiagnostics", msg

        # Request and its cancellation arrive in the same input batch: the
        # queued request is cancelled before it can run and emits no response.
        send_batch(
            client,
            [
                {
                    "jsonrpc": "2.0",
                    "id": 50,
                    "method": "textDocument/documentSymbol",
                    "params": {"textDocument": {"uri": uri}},
                },
                {
                    "jsonrpc": "2.0",
                    "method": "$/cancelRequest",
                    "params": {"id": 50},
                },
            ],
        )
        try:
            unexpected = client.read_message(timeout=0.2)
            raise AssertionError("cancelled request produced output: %r" %
                                 (unexpected,))
        except TimeoutError:
            pass

        # A later request reusing the cancelled id is not suppressed.
        send_batch(
            client,
            [
                {
                    "jsonrpc": "2.0",
                    "id": 50,
                    "method": "textDocument/documentSymbol",
                    "params": {"textDocument": {"uri": uri}},
                }
            ],
        )
        resp = client.read_message()
        assert resp.get("id") == 50, resp
        assert resp["result"], resp

        # Cancellation of a genuinely in-flight long request: idle-cancel an
        # earlier id first so ids stay aligned with client.next_id.
        big_text = big_lore_source(2000)
        big_uri = "file:///cancel_big2.lore"
        send_batch(
            client,
            [
                {
                    "jsonrpc": "2.0",
                    "method": "textDocument/didOpen",
                    "params": {
                        "textDocument": {
                            "uri": big_uri,
                            "languageId": "lore",
                            "version": 1,
                            "text": big_text,
                        }
                    },
                }
            ],
        )
        msg = client.read_message()
        assert msg["method"] == "textDocument/publishDiagnostics", msg
        long_id = client.next_id
        client.next_id += 1
        marker_id = client.next_id
        client.next_id += 1
        send_batch(
            client,
            [
                {
                    "jsonrpc": "2.0",
                    "id": long_id,
                    "method": "textDocument/semanticTokens/full",
                    "params": {"textDocument": {"uri": big_uri}},
                }
            ],
        )
        time.sleep(0.03)
        send_batch(
            client,
            [
                {
                    "jsonrpc": "2.0",
                    "method": "$/cancelRequest",
                    "params": {"id": long_id},
                },
                {
                    "jsonrpc": "2.0",
                    "id": marker_id,
                    "method": "textDocument/hover",
                    "params": {
                        "textDocument": {"uri": uri},
                        "position": {"line": 0, "character": 3},
                    },
                },
            ],
        )
        msg = client.read_message(timeout=10)
        assert msg.get("id") == marker_id, (
            "cancelled in-flight request was not suppressed", msg
        )
        assert msg.get("result") is not None, msg

        # Cancelled request and cancel followed by shutdown: no stray output
        # before shutdown response and clean exit.
        cancel_id = client.next_id
        client.next_id += 1
        shutdown_id = client.next_id
        client.next_id += 1
        send_batch(
            client,
            [
                {
                    "jsonrpc": "2.0",
                    "id": cancel_id,
                    "method": "textDocument/semanticTokens/full",
                    "params": {"textDocument": {"uri": big_uri}},
                },
                {
                    "jsonrpc": "2.0",
                    "method": "$/cancelRequest",
                    "params": {"id": cancel_id},
                },
                {
                    "jsonrpc": "2.0",
                    "id": shutdown_id,
                    "method": "shutdown",
                },
            ],
        )
        resp = client.read_message(timeout=10)
        assert resp.get("id") == shutdown_id, resp
        assert resp.get("result") is None, resp
        client.notify("exit")
        assert client.wait() == 0
    finally:
        client.close()


def test_background_priority_and_idle(binary):
    client = Client([binary])
    small_uri = "file:///priority_small.lore"
    big_uri = "file:///priority_big.lore"
    try:
        client.request("initialize", {"rootUri": None, "capabilities": {}})
        client.notify("initialized", {})
        small_text = "fn main() -> i32 {\n    return 0;\n}\n"
        client.notify(
            "textDocument/didOpen",
            {
                "textDocument": {
                    "uri": small_uri,
                    "languageId": "lore",
                    "version": 1,
                    "text": small_text,
                }
            },
        )
        msg = client.read_message()
        assert msg["method"] == "textDocument/publishDiagnostics", msg
        assert msg["params"]["diagnostics"] == [], msg

        # Large document whose diagnostics are expensive.
        big_lines = ["fn main() -> i32 {"]
        for i in range(2500):
            big_lines.append("    %d;" % i)
        big_lines.append("    return 0;")
        big_lines.append("}")
        big_text = "\n".join(big_lines) + "\n"
        client.notify(
            "textDocument/didOpen",
            {
                "textDocument": {
                    "uri": big_uri,
                    "languageId": "lore",
                    "version": 1,
                    "text": "fn main() -> i32 { return 0; }\n",
                }
            },
        )
        msg = client.read_message()
        assert msg["method"] == "textDocument/publishDiagnostics", msg

        # didChange of the big document schedules background diagnostics; an
        # interactive hover on the small document pipelined in the same batch
        # must be answered first (foreground priority).
        hover_id = 900
        send_batch(
            client,
            [
                {
                    "jsonrpc": "2.0",
                    "method": "textDocument/didChange",
                    "params": {
                        "textDocument": {"uri": big_uri, "version": 2},
                        "contentChanges": [{"text": big_text}],
                    },
                },
                {
                    "jsonrpc": "2.0",
                    "id": hover_id,
                    "method": "textDocument/hover",
                    "params": {
                        "textDocument": {"uri": small_uri},
                        "position": {"line": 0, "character": 3},
                    },
                },
            ],
        )
        first = client.read_message(timeout=10)
        assert first.get("id") == hover_id, (
            "interactive request did not precede background diagnostics",
            first,
        )
        assert first.get("result") is not None, first
        diag = client.read_message(timeout=20)
        assert diag["method"] == "textDocument/publishDiagnostics", diag
        assert diag["params"]["uri"] == big_uri, diag
        assert diag["params"]["version"] == 2, diag
        assert len(diag["params"]["diagnostics"]) == 2500, len(
            diag["params"]["diagnostics"]
        )

        # Once all work has settled the server is read-only and idle: no
        # unsolicited output and it stays alive until shutdown.
        try:
            unexpected = client.read_message(timeout=0.25)
            raise AssertionError("idle server emitted output: %r" %
                                 (unexpected,))
        except TimeoutError:
            pass
        assert client.proc.poll() is None

        client.request("shutdown")
        client.notify("exit")
        assert client.wait() == 0
    finally:
        client.close()


def test_workspace_resync_respects_overlays(binary):
    workdir = tempfile.mkdtemp(prefix="lang_lsp_resync_")
    client = Client([binary])
    try:
        lib_path = os.path.join(workdir, "lib.lore")
        with open(lib_path, "w", encoding="utf-8") as f:
            f.write("pub fn helper() -> i32 { return 1; }\n")
        lib_uri = "file://" + lib_path
        main_path = os.path.join(workdir, "main.lore")
        main_text = "import lib;\nfn local() -> i32 { return helper(); }\n"
        main_uri = "file://" + main_path
        with open(main_path, "w", encoding="utf-8") as f:
            f.write(main_text)
        client.request(
            "initialize",
            {"rootUri": "file://" + workdir, "capabilities": {}},
        )
        client.notify("initialized", {})
        client.notify(
            "textDocument/didOpen",
            {
                "textDocument": {
                    "uri": main_uri,
                    "languageId": "lore",
                    "version": 1,
                    "text": main_text,
                }
            },
        )
        msg = client.read_message()
        assert msg["method"] == "textDocument/publishDiagnostics", msg

        names = [
            s["name"]
            for s in client.request("workspace/symbol", {"query": "local"})[
                "result"
            ]
        ]
        assert "local" in names, names

        # Editing an imported file on disk is picked up on the next query.
        with open(lib_path, "w", encoding="utf-8") as f:
            f.write(
                "pub fn helper() -> i32 { return 1; }\n"
                "pub fn added() -> i32 { return 2; }\n"
            )
        names = [
            s["name"]
            for s in client.request("workspace/symbol", {"query": "added"})[
                "result"
            ]
        ]
        assert "added" in names, names

        # No disk writes from open-document resync/editing.
        with open(main_path, "r", encoding="utf-8") as f:
            assert f.read() == main_text

        client.notify(
            "textDocument/didChange",
            {
                "textDocument": {"uri": main_uri, "version": 2},
                "contentChanges": [
                    {
                        "text": "import lib;\n"
                        "fn renamed_local() -> i32 { return helper(); }\n"
                    }
                ],
            },
        )
        msg = client.read_message()
        assert msg["method"] == "textDocument/publishDiagnostics", msg
        names = [
            s["name"]
            for s in client.request("workspace/symbol", {"query": "renamed"})[
                "result"
            ]
        ]
        assert "renamed_local" in names, names
        names = [
            s["name"]
            for s in client.request("workspace/symbol", {"query": "local"})[
                "result"
            ]
        ]
        assert "local" not in names, names

        # Closing removes the open overlay from the workspace index and
        # still clears diagnostics without touching disk.
        client.notify("textDocument/didClose", {"textDocument": {"uri": main_uri}})
        msg = client.read_message()
        assert msg["method"] == "textDocument/publishDiagnostics", msg
        assert msg["params"]["diagnostics"] == [], msg
        names = [
            s["name"]
            for s in client.request("workspace/symbol", {"query": "renamed"})[
                "result"
            ]
        ]
        assert "renamed_local" not in names, names
        with open(main_path, "r", encoding="utf-8") as f:
            assert f.read() == main_text

        client.request("shutdown")
        client.notify("exit")
        assert client.wait() == 0
    finally:
        client.close()
        shutil.rmtree(workdir, ignore_errors=True)


def test_cache_invalidation_and_overlays(binary):
    workdir = tempfile.mkdtemp(prefix="lang_lsp_cache_")
    cache_dir = os.path.join(workdir, "cache")
    env = dict(os.environ)
    env["LANG_LSP_CACHE"] = cache_dir
    client = Client([binary], env=env)
    try:
        lib_path = os.path.join(workdir, "lib.lore")
        lib_disk = (
            "pub fn helper(x: i32) -> i32 {\n"
            "    return x + 1;\n"
            "}\n"
            "pub struct Widget {\n"
            "    w: i32,\n"
            "}\n"
        )
        with open(lib_path, "w", encoding="utf-8") as f:
            f.write(lib_disk)
        lib_uri = "file://" + lib_path
        main_uri = "file://" + os.path.join(workdir, "main.lore")
        main_text = (
            "import lib::*;\n"
            "fn local(v: i32) -> i32 {\n"
            "    return helper(v);\n"
            "}\n"
        )
        client.request(
            "initialize",
            {"rootUri": "file://" + workdir, "capabilities": {}},
        )
        client.notify("initialized", {})
        client.notify(
            "textDocument/didOpen",
            {
                "textDocument": {
                    "uri": main_uri,
                    "languageId": "lore",
                    "version": 1,
                    "text": main_text,
                }
            },
        )
        msg = client.read_message()
        assert msg["method"] == "textDocument/publishDiagnostics", msg
        assert msg["params"]["diagnostics"] == [], msg

        line, char = position_of(main_text, "helper")
        def_params = {
            "textDocument": {"uri": main_uri},
            "position": {"line": line, "character": char + 1},
        }
        first_def = client.request("textDocument/definition", def_params)
        first_comp = client.request(
            "textDocument/completion",
            {
                "textDocument": {"uri": main_uri},
                "position": {"line": 0, "character": 0},
            },
        )
        first_refs = client.request(
            "textDocument/references",
            {
                "textDocument": {"uri": main_uri},
                "position": {"line": line, "character": char + 1},
                "context": {"includeDeclaration": True},
            },
        )
        first_syms = client.request("workspace/symbol", {"query": "help"})
        assert first_def["result"]["uri"] == lib_uri, first_def

        # Repeated requests are cache hits and byte-for-byte deterministic.
        for _ in range(3):
            assert client.request(
                "textDocument/definition", def_params
            )["result"] == first_def["result"]
            assert client.request(
                "textDocument/completion",
                {
                    "textDocument": {"uri": main_uri},
                    "position": {"line": 0, "character": 0},
                },
            )["result"] == first_comp["result"]
            assert client.request(
                "textDocument/references",
                {
                    "textDocument": {"uri": main_uri},
                    "position": {"line": line, "character": char + 1},
                    "context": {"includeDeclaration": True},
                },
            )["result"] == first_refs["result"]
            assert client.request(
                "workspace/symbol", {"query": "help"}
            )["result"] == first_syms["result"]

        # Editing the overlay invalidates the local summary and parse cache.
        edited = (
            "import lib::*;\n"
            "fn renamed(v: i32) -> i32 {\n"
            "    return helper(v);\n"
            "}\n"
        )
        client.notify(
            "textDocument/didChange",
            {
                "textDocument": {"uri": main_uri, "version": 2},
                "contentChanges": [{"text": edited}],
            },
        )
        msg = client.read_message()
        assert msg["method"] == "textDocument/publishDiagnostics", msg
        assert msg["params"]["diagnostics"] == [], msg
        names = [
            s["name"]
            for s in client.request(
                "workspace/symbol", {"query": "renamed"}
            )["result"]
        ]
        assert "renamed" in names, names
        names = [
            s["name"]
            for s in client.request("workspace/symbol", {"query": "local"})[
                "result"
            ]
        ]
        assert "local" not in names, names
        eline, echar = position_of(edited, "helper")
        resp = client.request(
            "textDocument/definition",
            {
                "textDocument": {"uri": main_uri},
                "position": {"line": eline, "character": echar + 1},
            },
        )
        assert resp["result"]["uri"] == lib_uri, resp

        # Overlay edit of the imported file changes cross-file definition,
        # completion, references and diagnostics without touching disk.
        lib_overlay = (
            "pub fn helper(x: i32) -> i32 {\n"
            "    return x + 2;\n"
            "}\n"
            "pub fn extra(y: i32) -> i32 {\n"
            "    return y;\n"
            "}\n"
            "pub struct Widget {\n"
            "    w: i32,\n"
            "}\n"
        )
        client.notify(
            "textDocument/didOpen",
            {
                "textDocument": {
                    "uri": lib_uri,
                    "languageId": "lore",
                    "version": 1,
                    "text": lib_overlay,
                }
            },
        )
        msg = client.read_message()
        assert msg["method"] == "textDocument/publishDiagnostics", msg
        added = client.request("workspace/symbol", {"query": "extra"})[
            "result"
        ]
        assert any(
            s["name"] == "extra" and s["location"]["uri"] == lib_uri
            for s in added
        ), added
        ux, uc = position_of(edited, "helper")
        resp = client.request(
            "textDocument/definition",
            {
                "textDocument": {"uri": main_uri},
                "position": {"line": ux, "character": uc + 1},
            },
        )
        assert resp["result"]["uri"] == lib_uri, resp
        hover = client.request(
            "textDocument/hover",
            {
                "textDocument": {"uri": main_uri},
                "position": {"line": ux, "character": uc + 1},
            },
        )["result"]
        assert hover is not None, hover
        assert "fn helper" in hover["contents"]["value"], hover

        # Closing the imported overlay reverts cross-file results to disk.
        client.notify(
            "textDocument/didClose", {"textDocument": {"uri": lib_uri}}
        )
        msg = client.read_message()
        assert msg["method"] == "textDocument/publishDiagnostics", msg
        assert msg["params"]["diagnostics"] == [], msg
        added = client.request("workspace/symbol", {"query": "extra"})[
            "result"
        ]
        assert added == [], added
        with open(lib_path, "r", encoding="utf-8") as f:
            assert f.read() == lib_disk

        # No unsolicited protocol output while idle after cached requests.
        try:
            unexpected = client.read_message(timeout=0.2)
            raise AssertionError("idle server emitted output: %r" %
                                 (unexpected,))
        except TimeoutError:
            pass
        client.request("shutdown")
        client.notify("exit")
        assert client.wait() == 0
    finally:
        client.close()
        shutil.rmtree(workdir, ignore_errors=True)


def test_cache_disk_edits_rename_delete_restart(binary):
    workdir = tempfile.mkdtemp(prefix="lang_lsp_diskcache_")
    cache_dir = os.path.join(workdir, "cache")
    env = dict(os.environ)
    env["LANG_LSP_CACHE"] = cache_dir
    client = Client([binary], env=env)
    try:
        lib_path = os.path.join(workdir, "lib.lore")
        with open(lib_path, "w", encoding="utf-8") as f:
            f.write("pub fn alpha() -> i32 { return 1; }\n")
        lib_uri = "file://" + lib_path
        main_path = os.path.join(workdir, "main.lore")
        main_text = "import lib::*;\nfn main() -> i32 { return alpha(); }\n"
        main_uri = "file://" + main_path
        client.request(
            "initialize",
            {"rootUri": "file://" + workdir, "capabilities": {}},
        )
        client.notify("initialized", {})
        client.notify(
            "textDocument/didOpen",
            {
                "textDocument": {
                    "uri": main_uri,
                    "languageId": "lore",
                    "version": 1,
                    "text": main_text,
                }
            },
        )
        msg = client.read_message()
        assert msg["method"] == "textDocument/publishDiagnostics", msg
        assert msg["params"]["diagnostics"] == [], msg
        syms = client.request("workspace/symbol", {"query": "alpha"})["result"]
        assert any(s["name"] == "alpha" for s in syms), syms
        assert os.path.isdir(cache_dir)
        summaries = [
            f for f in os.listdir(cache_dir) if f.endswith(".summary")
        ]
        assert summaries, os.listdir(cache_dir)

        # Disk edit with same path invalidates by content hash.
        with open(lib_path, "w", encoding="utf-8") as f:
            f.write(
                "pub fn alpha() -> i32 { return 1; }\n"
                "pub fn beta() -> i32 { return 2; }\n"
            )
        syms = client.request("workspace/symbol", {"query": "beta"})["result"]
        assert any(s["name"] == "beta" for s in syms), syms

        # Cross-file diagnostics follow a disk edit on the next validation.
        with open(lib_path, "w", encoding="utf-8") as f:
            f.write("pub fn alpha() -> str { return \"x\"; }\n")
        client.notify(
            "textDocument/didChange",
            {
                "textDocument": {"uri": main_uri, "version": 3},
                "contentChanges": [{"text": main_text}],
            },
        )
        msg = client.read_message()
        assert msg["method"] == "textDocument/publishDiagnostics", msg
        errs = [
            d for d in msg["params"]["diagnostics"] if d["severity"] == 1
        ]
        assert errs and errs[0]["code"] == "E0200", msg["params"]
        with open(lib_path, "w", encoding="utf-8") as f:
            f.write(
                "pub fn alpha() -> i32 { return 1; }\n"
                "pub fn beta() -> i32 { return 2; }\n"
            )
        client.notify(
            "textDocument/didChange",
            {
                "textDocument": {"uri": main_uri, "version": 4},
                "contentChanges": [{"text": main_text}],
            },
        )
        msg = client.read_message()
        assert msg["method"] == "textDocument/publishDiagnostics", msg
        assert msg["params"]["diagnostics"] == [], msg

        # Disk rename + overlay import update: old file symbols disappear.
        lib2_path = os.path.join(workdir, "lib2.lore")
        os.rename(lib_path, lib2_path)
        client.notify(
            "textDocument/didChange",
            {
                "textDocument": {"uri": main_uri, "version": 2},
                "contentChanges": [
                    {
                        "text": "import lib2::*;\n"
                        "fn main() -> i32 { return alpha(); }\n"
                    }
                ],
            },
        )
        msg = client.read_message()
        assert msg["method"] == "textDocument/publishDiagnostics", msg
        syms = client.request("workspace/symbol", {"query": "alpha"})["result"]
        hits = [
            s
            for s in syms
            if s["location"]["uri"] == "file://" + lib2_path
        ]
        assert hits and all(
            s["location"]["uri"] != lib_uri for s in syms
        ), syms
        aline, achar = position_of(
            "import lib2::*;\nfn main() -> i32 { return alpha(); }\n",
            "alpha",
        )
        resp = client.request(
            "textDocument/definition",
            {
                "textDocument": {"uri": main_uri},
                "position": {"line": aline, "character": achar + 1},
            },
        )
        assert resp["result"]["uri"] == "file://" + lib2_path, resp

        # Disk delete: no stale cached symbol/definition remains.
        os.unlink(lib2_path)
        syms = client.request("workspace/symbol", {"query": "alpha"})["result"]
        assert all(
            s["location"]["uri"] != "file://" + lib2_path for s in syms
        ), syms
        resp = client.request(
            "textDocument/definition",
            {
                "textDocument": {"uri": main_uri},
                "position": {"line": aline, "character": achar + 1},
            },
        )
        assert resp["result"] is None, resp
        client.request("shutdown")
        client.notify("exit")
        assert client.wait() == 0
        stderr1 = client.proc.stderr.read().decode("utf-8", "replace")
        assert "corrupt" not in stderr1, stderr1
    finally:
        client.close()

    # Restart with the same disk cache directory.
    with open(os.path.join(workdir, "lib.lore"), "w", encoding="utf-8") as f:
        f.write("pub fn restart_fn() -> i32 { return 3; }\n")
    client2 = Client([binary], env=env)
    try:
        client2.request(
            "initialize",
            {"rootUri": "file://" + workdir, "capabilities": {}},
        )
        client2.notify("initialized", {})
        client2.notify(
            "textDocument/didOpen",
            {
                "textDocument": {
                    "uri": main_uri,
                    "languageId": "lore",
                    "version": 1,
                    "text": "import lib::*;\nfn main() -> i32 { return restart_fn(); }\n",
                }
            },
        )
        msg = client2.read_message()
        assert msg["method"] == "textDocument/publishDiagnostics", msg
        assert msg["params"]["diagnostics"] == [], msg
        syms = client2.request("workspace/symbol", {"query": "restart_fn"})[
            "result"
        ]
        assert any(s["name"] == "restart_fn" for s in syms), syms
        client2.request("shutdown")
        client2.notify("exit")
        assert client2.wait() == 0
        stderr2 = client2.proc.stderr.read().decode("utf-8", "replace")
        assert stderr2 == "", stderr2
    finally:
        client2.close()

    # Corrupt a persisted summary: server logs loudly on stderr, removes the
    # corrupt file, recomputes, and still serves correct deterministic output.
    summaries = [
        os.path.join(cache_dir, f)
        for f in os.listdir(cache_dir)
        if f.endswith(".summary")
    ]
    assert summaries, os.listdir(cache_dir)
    for summary in summaries:
        with open(summary, "wb") as f:
            f.write(b"not a summary at all")
    client3 = Client([binary], env=env)
    try:
        client3.request(
            "initialize",
            {"rootUri": "file://" + workdir, "capabilities": {}},
        )
        client3.notify("initialized", {})
        client3.notify(
            "textDocument/didOpen",
            {
                "textDocument": {
                    "uri": main_uri,
                    "languageId": "lore",
                    "version": 1,
                    "text": "import lib::*;\nfn main() -> i32 { return restart_fn(); }\n",
                }
            },
        )
        msg = client3.read_message()
        assert msg["method"] == "textDocument/publishDiagnostics", msg
        assert msg["params"]["diagnostics"] == [], msg
        syms = client3.request("workspace/symbol", {"query": "restart_fn"})[
            "result"
        ]
        assert any(s["name"] == "restart_fn" for s in syms), syms
        try:
            unexpected = client3.read_message(timeout=0.2)
            raise AssertionError("unsolicited output: %r" % (unexpected,))
        except TimeoutError:
            pass
        client3.request("shutdown")
        client3.notify("exit")
        assert client3.wait() == 0
        stderr3 = client3.proc.stderr.read().decode("utf-8", "replace")
        assert "corrupt summary" in stderr3, stderr3
        assert "removing and recomputing" in stderr3, stderr3
    finally:
        client3.close()
        shutil.rmtree(workdir, ignore_errors=True)



def test_query_graph_persistence_and_corruption(binary):
    workdir = tempfile.mkdtemp(prefix="lang_lsp_qgraph_")
    cache_dir = os.path.join(workdir, "cache")
    env = dict(os.environ)
    env["LANG_LSP_CACHE"] = cache_dir
    lib_path = os.path.join(workdir, "lib.lore")
    with open(lib_path, "w", encoding="utf-8") as f:
        f.write(
            "pub fn alpha() -> i32 { return 1; }\n"
            "pub fn beta(x: i32) -> i32 { return x; }\n"
        )
    main_path = os.path.join(workdir, "main.lore")
    main_text = (
        "import lib::*;\n"
        "fn main() -> i32 { return alpha(); }\n"
    )
    main_uri = "file://" + main_path
    lib_uri = "file://" + lib_path
    aline, achar = position_of(main_text, "alpha")
    def_params = {
        "textDocument": {"uri": main_uri},
        "position": {"line": aline, "character": achar + 1},
    }

    def graph_files():
        return sorted(
            os.path.join(cache_dir, f)
            for f in os.listdir(cache_dir)
            if f.startswith("qe-graph-") and f.endswith(".idx")
        )

    client = Client([binary], env=env)
    try:
        client.request(
            "initialize",
            {"rootUri": "file://" + workdir, "capabilities": {}},
        )
        client.notify("initialized", {})
        client.notify(
            "textDocument/didOpen",
            {
                "textDocument": {
                    "uri": main_uri,
                    "languageId": "lore",
                    "version": 1,
                    "text": main_text,
                }
            },
        )
        msg = client.read_message()
        assert msg["method"] == "textDocument/publishDiagnostics", msg
        assert msg["params"]["diagnostics"] == [], msg
        syms1 = client.request("workspace/symbol", {"query": "alpha"})["result"]
        assert any(
            s["name"] == "alpha" and s["location"]["uri"] == lib_uri
            for s in syms1
        ), syms1
        def1 = client.request("textDocument/definition", def_params)
        assert def1["result"]["uri"] == lib_uri, def1
        # Repeated requests reuse the persisted query/index path and remain
        # byte-for-byte deterministic.
        for _ in range(2):
            assert client.request(
                "workspace/symbol", {"query": "alpha"}
            )["result"] == syms1
            assert client.request(
                "textDocument/definition", def_params
            )["result"] == def1["result"]
        assert graph_files(), sorted(os.listdir(cache_dir))
        assert os.path.isfile(os.path.join(cache_dir, "store.log"))
        client.request("shutdown")
        client.notify("exit")
        assert client.wait() == 0
        stderr1 = client.proc.stderr.read().decode("utf-8", "replace")
        assert "corrupt query graph" not in stderr1, stderr1
        # Both the workspace-summary graph and the shared source-file graph
        # have persisted their namespace indexes in the same store.
        graphs = graph_files()
        assert len(graphs) >= 2, sorted(os.listdir(cache_dir))
    finally:
        client.close()

    # Corrupt the persisted query-graph index. A restart must log loudly, drop
    # the graph, recompute, and serve the same correct deterministic results.
    graphs = graph_files()
    assert graphs, os.listdir(cache_dir)
    for g in graphs:
        with open(g, "wb") as f:
            f.write(b"corrupt query graph index")
    client2 = Client([binary], env=env)
    try:
        client2.request(
            "initialize",
            {"rootUri": "file://" + workdir, "capabilities": {}},
        )
        client2.notify("initialized", {})
        client2.notify(
            "textDocument/didOpen",
            {
                "textDocument": {
                    "uri": main_uri,
                    "languageId": "lore",
                    "version": 1,
                    "text": main_text,
                }
            },
        )
        msg = client2.read_message()
        assert msg["method"] == "textDocument/publishDiagnostics", msg
        assert msg["params"]["diagnostics"] == [], msg
        syms2 = client2.request("workspace/symbol", {"query": "alpha"})["result"]
        assert syms2 == syms1, syms2
        def2 = client2.request("textDocument/definition", def_params)
        assert def2["result"] == def1["result"], def2
        client2.request("shutdown")
        client2.notify("exit")
        assert client2.wait() == 0
        stderr2 = client2.proc.stderr.read().decode("utf-8", "replace")
        assert "corrupt query graph" in stderr2, stderr2
        assert "removing and recomputing" in stderr2, stderr2
    finally:
        client2.close()

    # Restart again with the repaired graph: no corruption diagnostics.
    client3 = Client([binary], env=env)
    try:
        client3.request(
            "initialize",
            {"rootUri": "file://" + workdir, "capabilities": {}},
        )
        client3.notify("initialized", {})
        client3.notify(
            "textDocument/didOpen",
            {
                "textDocument": {
                    "uri": main_uri,
                    "languageId": "lore",
                    "version": 1,
                    "text": main_text,
                }
            },
        )
        msg = client3.read_message()
        assert msg["method"] == "textDocument/publishDiagnostics", msg
        assert msg["params"]["diagnostics"] == [], msg
        assert client3.request(
            "workspace/symbol", {"query": "alpha"}
        )["result"] == syms1
        client3.request("shutdown")
        client3.notify("exit")
        assert client3.wait() == 0
        stderr3 = client3.proc.stderr.read().decode("utf-8", "replace")
        assert "corrupt query graph" not in stderr3, stderr3
        assert "stale query graph" not in stderr3, stderr3
    finally:
        client3.close()

    # Corrupt a record payload inside the shared store. The store verifies
    # digests on open, drops the damaged record, and the query graph loader
    # reports the stale index entry and recomputes rather than serving stale
    # summary output.
    log_path = os.path.join(cache_dir, "store.log")
    with open(log_path, "r+b") as f:
        f.seek(0, os.SEEK_END)
        size = f.tell()
        assert size > 16
        f.seek(size - 1)
        b = f.read(1)
        f.seek(size - 1)
        f.write(bytes([b[0] ^ 0xFF]))
    client4 = Client([binary], env=env)
    try:
        client4.request(
            "initialize",
            {"rootUri": "file://" + workdir, "capabilities": {}},
        )
        client4.notify("initialized", {})
        client4.notify(
            "textDocument/didOpen",
            {
                "textDocument": {
                    "uri": main_uri,
                    "languageId": "lore",
                    "version": 1,
                    "text": main_text,
                }
            },
        )
        msg = client4.read_message()
        assert msg["method"] == "textDocument/publishDiagnostics", msg
        assert msg["params"]["diagnostics"] == [], msg
        syms4 = client4.request("workspace/symbol", {"query": "alpha"})["result"]
        assert syms4 == syms1, syms4
        client4.request("shutdown")
        client4.notify("exit")
        assert client4.wait() == 0
        stderr4 = client4.proc.stderr.read().decode("utf-8", "replace")
        assert "stale query graph" in stderr4, stderr4
    finally:
        client4.close()
        shutil.rmtree(workdir, ignore_errors=True)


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
    start = sum(len(l.encode("utf-8")) for l in lines[:line])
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


def test_incremental_sync(binary):
    client = Client([binary])
    uri = "file:///incremental.lore"
    try:
        client.request("initialize", {"capabilities": {}})
        client.notify("initialized", {})

        base = (
            "fn add(a: i32, b: i32) -> i32 {\n"
            "    return a + b;\n"
            "}\n"
        )
        client.notify(
            "textDocument/didOpen",
            {
                "textDocument": {
                    "uri": uri,
                    "languageId": "lore",
                    "version": 1,
                    "text": base,
                }
            },
        )
        msg = client.read_message()
        assert msg["params"]["diagnostics"] == [], msg["params"]

        # Ranged replacement of the function name (ASCII positions).
        line, char = position_of(base, "add")
        client.notify(
            "textDocument/didChange",
            {
                "textDocument": {"uri": uri, "version": 2},
                "contentChanges": [
                    {
                        "range": {
                            "start": {"line": line, "character": char},
                            "end": {"line": line, "character": char + 3},
                        },
                        "text": "sum",
                    }
                ],
            },
        )
        msg = client.read_message()
        assert msg["params"]["uri"] == uri, msg["params"]
        assert msg["params"].get("version") == 2, msg["params"]
        assert msg["params"]["diagnostics"] == [], msg["params"]
        resp = client.request(
            "textDocument/documentSymbol", {"textDocument": {"uri": uri}}
        )
        names = [s["name"] for s in resp["result"]]
        assert "sum" in names and "add" not in names, names

        # Multiple changes apply sequentially against the evolving buffer.
        seq = "fn f() -> i32 {\n    return 0;\n}\n"
        client.notify(
            "textDocument/didChange",
            {
                "textDocument": {"uri": uri, "version": 3},
                "contentChanges": [{"text": seq}],
            },
        )
        msg = client.read_message()
        assert msg["params"]["diagnostics"] == [], msg["params"]
        shifted = "\n" + seq
        zero_line, zero_char = position_of(shifted, "0")
        client.notify(
            "textDocument/didChange",
            {
                "textDocument": {"uri": uri, "version": 4},
                "contentChanges": [
                    {
                        "range": {
                            "start": {"line": 0, "character": 0},
                            "end": {"line": 0, "character": 0},
                        },
                        "text": "\n",
                    },
                    {
                        "range": {
                            "start": {
                                "line": zero_line,
                                "character": zero_char,
                            },
                            "end": {
                                "line": zero_line,
                                "character": zero_char + 1,
                            },
                        },
                        "text": "\"bad\"",
                    },
                ],
            },
        )
        msg = client.read_message()
        assert_diag(
            msg, uri, "E0200", zero_line, zero_char, zero_line, zero_char + 5,
            version=4,
        )

        # Full-change fallback (no range) still replaces the whole buffer.
        full = "fn ok() -> i32 { return 0; }\n"
        client.notify(
            "textDocument/didChange",
            {
                "textDocument": {"uri": uri, "version": 5},
                "contentChanges": [{"text": full}],
            },
        )
        msg = client.read_message()
        assert msg["params"]["diagnostics"] == [], msg["params"]
        resp = client.request(
            "textDocument/documentSymbol", {"textDocument": {"uri": uri}}
        )
        assert [s["name"] for s in resp["result"]] == ["ok"], resp

        # Ranged edit with UTF-16 columns after a supplementary scalar emoji.
        unicode = (
            "fn f() -> i32 {\n"
            "    /* \U0001F600 */ return 1;\n"
            "}\n"
        )
        client.notify(
            "textDocument/didChange",
            {
                "textDocument": {"uri": uri, "version": 6},
                "contentChanges": [{"text": unicode}],
            },
        )
        msg = client.read_message()
        assert msg["params"]["diagnostics"] == [], msg["params"]
        uline, uchar = position_of(unicode, "1")
        client.notify(
            "textDocument/didChange",
            {
                "textDocument": {"uri": uri, "version": 7},
                "contentChanges": [
                    {
                        "range": {
                            "start": {"line": uline, "character": uchar},
                            "end": {"line": uline, "character": uchar + 1},
                        },
                        "text": "\"bad\"",
                    }
                ],
            },
        )
        msg = client.read_message()
        assert_diag(
            msg, uri, "E0200", uline, uchar, uline, uchar + 5, version=7
        )

        client.request("shutdown")
        client.notify("exit")
        assert client.wait() == 0
    finally:
        client.close()


def test_diagnostics_warnings(binary):
    client = Client([binary])
    uri = "file:///warnings.lore"
    try:
        client.request("initialize", {"capabilities": {}})
        client.notify("initialized", {})
        text = "fn main() -> i32 {\n    1 + 2;\n    return 0;\n}\n"
        client.notify(
            "textDocument/didOpen",
            {
                "textDocument": {
                    "uri": uri,
                    "languageId": "lore",
                    "version": 1,
                    "text": text,
                }
            },
        )
        msg = client.read_message()
        assert msg["method"] == "textDocument/publishDiagnostics", msg
        assert msg["params"]["uri"] == uri, msg["params"]
        assert msg["params"].get("version") == 1, msg["params"]
        diags = msg["params"]["diagnostics"]
        assert len(diags) == 1, diags
        d = diags[0]
        assert d["code"] == "W0101", d
        assert d["severity"] == 2, d
        assert d["source"] == "lang", d
        line, char = position_of(text, "1 + 2")
        assert d["range"]["start"] == {"line": line, "character": char}, d
        assert d["range"]["end"] == {
            "line": line,
            "character": char + 5,
        }, d

        # Suppression directives silence lint warnings.
        suppressed = (
            "fn main() -> i32 {\n"
            "    // @allow(W0101)\n"
            "    1 + 2;\n"
            "    return 0;\n"
            "}\n"
        )
        client.notify(
            "textDocument/didChange",
            {
                "textDocument": {"uri": uri, "version": 2},
                "contentChanges": [{"text": suppressed}],
            },
        )
        msg = client.read_message()
        assert msg["params"]["diagnostics"] == [], msg["params"]

        client.request("shutdown")
        client.notify("exit")
        assert client.wait() == 0
    finally:
        client.close()


def test_cross_file_index(binary):
    workdir = tempfile.mkdtemp(prefix="lang_lsp_index_")
    client = Client([binary])
    try:
        lib_path = os.path.join(workdir, "lib.lore")
        lib_text = (
            "pub fn helper(x: i32) -> i32 {\n"
            "    return x + 1;\n"
            "}\n"
            "struct Widget {\n"
            "    w: i32,\n"
            "}\n"
        )
        with open(lib_path, "w", encoding="utf-8") as f:
            f.write(lib_text)
        lib_uri = "file://" + lib_path
        main_uri = "file://" + os.path.join(workdir, "main.lore")
        other_uri = "file://" + os.path.join(workdir, "other.lore")
        main_text = (
            "import lib;\n"
            "fn local() -> i32 {\n"
            "    return helper(41) + opened();\n"
            "}\n"
        )
        other_text = "pub fn opened() -> i32 { return 7; }\n"

        client.request(
            "initialize",
            {"rootUri": "file://" + workdir, "capabilities": {}},
        )
        client.notify("initialized", {})

        # Imported-but-not-open file is indexed from disk via `import lib;`.
        client.notify(
            "textDocument/didOpen",
            {
                "textDocument": {
                    "uri": main_uri,
                    "languageId": "lore",
                    "version": 1,
                    "text": main_text,
                }
            },
        )
        msg = client.read_message()
        assert msg["method"] == "textDocument/publishDiagnostics", msg

        line, char = position_of(main_text, "helper")
        resp = client.request(
            "textDocument/definition",
            {
                "textDocument": {"uri": main_uri},
                "position": {"line": line, "character": char + 1},
            },
        )
        loc = resp["result"]
        assert loc is not None and loc["uri"] == lib_uri, (loc, resp)
        lib_line, lib_char = position_of(lib_text, "helper")
        assert loc["range"]["start"] == {
            "line": lib_line,
            "character": lib_char,
        }, loc

        # Hover on a cross-file symbol resolves through the index.
        resp = client.request(
            "textDocument/hover",
            {
                "textDocument": {"uri": main_uri},
                "position": {"line": line, "character": char + 1},
            },
        )
        hover = resp["result"]
        assert hover is not None, resp
        assert "fn helper" in hover["contents"]["value"], hover
        assert "i32" in hover["contents"]["value"], hover

        # Another open file is indexed for cross-file definition/completion.
        client.notify(
            "textDocument/didOpen",
            {
                "textDocument": {
                    "uri": other_uri,
                    "languageId": "lore",
                    "version": 1,
                    "text": other_text,
                }
            },
        )
        msg = client.read_message()
        assert msg["method"] == "textDocument/publishDiagnostics", msg
        line, char = position_of(main_text, "opened")
        resp = client.request(
            "textDocument/definition",
            {
                "textDocument": {"uri": main_uri},
                "position": {"line": line, "character": char + 1},
            },
        )
        loc = resp["result"]
        assert loc is not None and loc["uri"] == other_uri, (loc, resp)
        assert loc["range"]["start"] == {"line": 0, "character": 7}, loc

        resp = client.request(
            "textDocument/completion",
            {
                "textDocument": {"uri": main_uri},
                "position": {"line": 0, "character": 0},
            },
        )
        items = {it["label"]: it for it in resp["result"]["items"]}
        assert "helper" in items and items["helper"]["kind"] == 3, items.get(
            "helper"
        )
        assert "Widget" in items and items["Widget"]["kind"] == 22, items.get(
            "Widget"
        )
        assert "opened" in items and items["opened"]["kind"] == 3, items.get(
            "opened"
        )

        # workspace/symbol searches the same open/imported index.
        resp = client.request("workspace/symbol", {"query": "help"})
        syms = resp["result"]
        assert any(
            s["name"] == "helper" and s["location"]["uri"] == lib_uri
            for s in syms
        ), syms

        client.request("shutdown")
        client.notify("exit")
        assert client.wait() == 0
    finally:
        client.close()
        shutil.rmtree(workdir, ignore_errors=True)


def test_import_forms_index(binary):
    workdir = tempfile.mkdtemp(prefix="lang_lsp_imports_")
    client = Client([binary])
    try:
        lib_path = os.path.join(workdir, "lib.lore")
        lib_text = "pub fn helper(x: i32) -> i32 {\n    return x + 1;\n}\n"
        with open(lib_path, "w", encoding="utf-8") as f:
            f.write(lib_text)
        lib_uri = "file://" + lib_path
        sub = os.path.join(workdir, "sub")
        os.makedirs(sub, exist_ok=True)
        main_path = os.path.join(sub, "main.lore")
        main_text = (
            "import super::lib;\n"
            "import self::super::lib as l;\n"
            "import super::lib::*;\n"
            "fn local() -> i32 {\n"
            "    return helper(1) + l::helper(2);\n"
            "}\n"
        )
        with open(main_path, "w", encoding="utf-8") as f:
            f.write(main_text)
        main_uri = "file://" + main_path

        client.request(
            "initialize",
            {"rootUri": "file://" + workdir, "capabilities": {}},
        )
        client.notify("initialized", {})
        client.notify(
            "textDocument/didOpen",
            {
                "textDocument": {
                    "uri": main_uri,
                    "languageId": "lore",
                    "version": 1,
                    "text": main_text,
                }
            },
        )
        msg = client.read_message()
        assert msg["method"] == "textDocument/publishDiagnostics", msg

        line, char = position_of(main_text, "helper")
        resp = client.request(
            "textDocument/definition",
            {
                "textDocument": {"uri": main_uri},
                "position": {"line": line, "character": char + 1},
            },
        )
        loc = resp["result"]
        assert loc is not None and loc["uri"] == lib_uri, (loc, resp)
        lib_line, lib_char = position_of(lib_text, "helper")
        assert loc["range"]["start"] == {
            "line": lib_line,
            "character": lib_char,
        }, loc

        resp = client.request("workspace/symbol", {"query": "helper"})
        syms = resp["result"]
        assert any(
            s["name"] == "helper" and s["location"]["uri"] == lib_uri
            for s in syms
        ), syms

        client.request("shutdown")
        client.notify("exit")
        assert client.wait() == 0
    finally:
        client.close()
        shutil.rmtree(workdir, ignore_errors=True)


def apply_workspace_edits(text, edits):
    ordered = sorted(
        edits,
        key=lambda e: (
            e["range"]["start"]["line"],
            e["range"]["start"]["character"],
        ),
        reverse=True,
    )
    for edit in ordered:
        text = apply_text_edit(text, edit)
    return text


def decode_semantic_tokens(data, token_types):
    assert isinstance(data, list), data
    assert len(data) % 5 == 0, len(data)
    out = []
    line = 0
    char = 0
    for i in range(0, len(data), 5):
        dl, dc, length, type_idx, mods = data[i:i + 5]
        for value in (dl, dc, length, type_idx, mods):
            assert isinstance(value, int) and not isinstance(value, bool), data
        assert dl >= 0 and dc >= 0 and length > 0, data[i:i + 5]
        assert 0 <= type_idx < len(token_types), (type_idx, token_types)
        line += dl
        char = dc if dl > 0 else char + dc
        out.append(
            {
                "line": line,
                "character": char,
                "length": length,
                "type": token_types[type_idx],
                "type_index": type_idx,
                "modifiers": mods,
            }
        )
    return out


def semantic_slice(text, tok):
    raw = text.encode("utf-8")
    start = lsp_offset(
        text, {"line": tok["line"], "character": tok["character"]}
    )
    end = lsp_offset(
        text,
        {"line": tok["line"], "character": tok["character"] + tok["length"]},
    )
    return raw[start:end].decode("utf-8")


def test_references_and_rename(binary):
    client = Client([binary])
    uri = "file:///rename.lore"
    try:
        client.request("initialize", {"capabilities": {}})
        client.notify("initialized", {})
        text = (
            "// a plain comment\n"
            "fn helper(a: i32) -> i32 {\n"
            "    return a + 1;\n"
            "}\n"
            "fn main() -> i32 {\n"
            "    i32 first = helper(1);\n"
            "    return first + helper(2);\n"
            "}\n"
        )
        client.notify(
            "textDocument/didOpen",
            {
                "textDocument": {
                    "uri": uri,
                    "languageId": "lore",
                    "version": 1,
                    "text": text,
                }
            },
        )
        msg = client.read_message()
        assert msg["params"]["diagnostics"] == [], msg["params"]

        helper_positions = [
            position_of(text, "helper", i) for i in range(3)
        ]
        decl_line, decl_char = helper_positions[0]
        call_line, call_char = helper_positions[1]

        params_inc = {
            "textDocument": {"uri": uri},
            "position": {"line": decl_line, "character": decl_char},
            "context": {"includeDeclaration": True},
        }
        resp = client.request("textDocument/references", params_inc)
        locs = resp["result"]
        assert isinstance(locs, list) and len(locs) == 3, resp
        # Stable deterministic order by URI then source offset.
        starts = [
            (loc["uri"], loc["range"]["start"]["line"],
             loc["range"]["start"]["character"])
            for loc in locs
        ]
        assert starts == [(uri, ln, ch) for ln, ch in helper_positions], starts
        for loc in locs:
            rng = loc["range"]
            assert rng["start"]["line"] == rng["end"]["line"], loc
            assert rng["end"]["character"] == rng["start"]["character"] + 6, loc
        resp_repeat = client.request("textDocument/references", params_inc)
        assert resp_repeat["result"] == locs, (resp_repeat, resp)

        resp = client.request(
            "textDocument/references",
            {
                "textDocument": {"uri": uri},
                "position": {"line": call_line, "character": call_char},
                "context": {"includeDeclaration": False},
            },
        )
        locs_no_decl = resp["result"]
        assert len(locs_no_decl) == 2, resp
        assert [
            (l["range"]["start"]["line"], l["range"]["start"]["character"])
            for l in locs_no_decl
        ] == helper_positions[1:], locs_no_decl

        # Malformed context and non-identifier/unknown positions.
        resp = client.request(
            "textDocument/references",
            {
                "textDocument": {"uri": uri},
                "position": {"line": decl_line, "character": decl_char},
                "context": {"includeDeclaration": "yes"},
            },
        )
        assert resp["error"]["code"] == -32602, resp
        resp = client.request(
            "textDocument/references",
            {
                "textDocument": {"uri": uri},
                "position": {"line": 0, "character": 0},
                "context": {"includeDeclaration": True},
            },
        )
        assert resp["result"] is None, resp
        resp = client.request(
            "textDocument/references",
            {
                "textDocument": {"uri": "file:///missing.lore"},
                "position": {"line": 0, "character": 0},
                "context": {"includeDeclaration": True},
            },
        )
        assert resp["result"] is None, resp
        resp = client.request("textDocument/references", {})
        assert resp["error"]["code"] == -32602, resp

        # prepareRename returns the identifier range; keywords/comments reject.
        prep = client.request(
            "textDocument/prepareRename",
            {
                "textDocument": {"uri": uri},
                "position": {"line": decl_line, "character": decl_char + 1},
            },
        )
        assert prep["result"] == {
            "start": {"line": decl_line, "character": decl_char},
            "end": {"line": decl_line, "character": decl_char + 6},
        }, prep
        line0, char0 = position_of(text, "//")
        resp = client.request(
            "textDocument/prepareRename",
            {
                "textDocument": {"uri": uri},
                "position": {"line": line0, "character": char0},
            },
        )
        assert resp["result"] is None, resp
        fn_line, fn_char = position_of(text, "fn")
        resp = client.request(
            "textDocument/prepareRename",
            {
                "textDocument": {"uri": uri},
                "position": {"line": fn_line, "character": fn_char},
            },
        )
        assert resp["result"] is None, resp
        resp = client.request(
            "textDocument/prepareRename",
            {
                "textDocument": {"uri": "file:///missing.lore"},
                "position": {"line": 0, "character": 0},
            },
        )
        assert resp["result"] is None, resp

        # Rename the top-level function across its declaration and uses.
        rename_params = {
            "textDocument": {"uri": uri},
            "position": {"line": decl_line, "character": decl_char},
            "newName": "sum",
        }
        resp = client.request("textDocument/rename", rename_params)
        edit = resp["result"]
        assert set(edit["changes"].keys()) == {uri}, edit
        edits = edit["changes"][uri]
        assert len(edits) == 3, edits
        assert [e["newText"] for e in edits] == ["sum", "sum", "sum"], edits
        starts = [
            (e["range"]["start"]["line"], e["range"]["start"]["character"])
            for e in edits
        ]
        assert starts == helper_positions, starts
        assert apply_workspace_edits(text, edits) == text.replace(
            "helper", "sum"
        )
        resp_repeat = client.request("textDocument/rename", rename_params)
        assert resp_repeat["result"] == edit, (resp_repeat, resp)
        # Rename also works from a call site.
        resp = client.request(
            "textDocument/rename",
            {
                "textDocument": {"uri": uri},
                "position": {"line": call_line, "character": call_char},
                "newName": "sum",
            },
        )
        assert resp["result"] == edit, resp

        # Unsafe/unsupported renames fail with a JSON-RPC error.
        for bad_name in ("", "9bad", "has space", "fn", "i32", "main"):
            resp = client.request(
                "textDocument/rename",
                {
                    "textDocument": {"uri": uri},
                    "position": {"line": decl_line, "character": decl_char},
                    "newName": bad_name,
                },
            )
            assert "error" in resp and resp["error"]["code"] == -32602, (
                bad_name,
                resp,
            )
        resp = client.request(
            "textDocument/rename",
            {
                "textDocument": {"uri": uri},
                "position": {"line": fn_line, "character": fn_char},
                "newName": "renamed",
            },
        )
        assert resp["error"]["code"] == -32602, resp
        resp = client.request(
            "textDocument/rename",
            {
                "textDocument": {"uri": uri},
                "position": {"line": decl_line, "character": decl_char},
            },
        )
        assert resp["error"]["code"] == -32602, resp
        resp = client.request(
            "textDocument/rename",
            {
                "textDocument": {"uri": "file:///missing.lore"},
                "position": {"line": 0, "character": 0},
                "newName": "ok_name",
            },
        )
        assert resp["error"]["code"] == -32602, resp

        # Local parameter rename stays inside the enclosing function.
        a_line, a_char = position_of(text, "a: i32")
        prep = client.request(
            "textDocument/prepareRename",
            {
                "textDocument": {"uri": uri},
                "position": {"line": a_line, "character": a_char},
            },
        )
        assert prep["result"] == {
            "start": {"line": a_line, "character": a_char},
            "end": {"line": a_line, "character": a_char + 1},
        }, prep
        resp = client.request(
            "textDocument/rename",
            {
                "textDocument": {"uri": uri},
                "position": {"line": a_line, "character": a_char},
                "newName": "value",
            },
        )
        local_edits = resp["result"]["changes"][uri]
        assert len(local_edits) == 2, local_edits
        renamed = apply_workspace_edits(text, local_edits)
        assert "fn helper(value: i32)" in renamed, renamed
        assert "return value + 1;" in renamed, renamed
        assert renamed == text.replace("a: i32", "value: i32", 1).replace(
            "return a + 1;", "return value + 1;", 1
        ), renamed

        client.request("shutdown")
        client.notify("exit")
        assert client.wait() == 0
    finally:
        client.close()


def test_cross_file_references_rename(binary):
    workdir = tempfile.mkdtemp(prefix="lang_lsp_refs_")
    client = Client([binary])
    try:
        lib_path = os.path.join(workdir, "lib.lore")
        lib_text = (
            "pub fn helper(x: i32) -> i32 {\n"
            "    return x + 1;\n"
            "}\n"
        )
        with open(lib_path, "w", encoding="utf-8") as f:
            f.write(lib_text)
        lib_uri = "file://" + lib_path
        main_path = os.path.join(workdir, "main.lore")
        main_text = (
            "import lib;\n"
            "fn run() -> i32 {\n"
            "    return helper(1) + helper(2);\n"
            "}\n"
        )
        main_uri = "file://" + main_path

        client.request(
            "initialize",
            {"rootUri": "file://" + workdir, "capabilities": {}},
        )
        client.notify("initialized", {})
        client.notify(
            "textDocument/didOpen",
            {
                "textDocument": {
                    "uri": main_uri,
                    "languageId": "lore",
                    "version": 1,
                    "text": main_text,
                }
            },
        )
        msg = client.read_message()
        assert msg["method"] == "textDocument/publishDiagnostics", msg

        call_line, call_char = position_of(main_text, "helper", 0)
        ref_params = {
            "textDocument": {"uri": main_uri},
            "position": {"line": call_line, "character": call_char + 1},
            "context": {"includeDeclaration": True},
        }
        resp = client.request("textDocument/references", ref_params)
        locs = resp["result"]
        assert len(locs) == 3, locs
        by_uri = {}
        for loc in locs:
            by_uri.setdefault(loc["uri"], []).append(loc["range"]["start"])
        assert set(by_uri.keys()) == {lib_uri, main_uri}, by_uri
        lib_line, lib_char = position_of(lib_text, "helper")
        assert by_uri[lib_uri] == [
            {"line": lib_line, "character": lib_char}
        ], by_uri
        main_positions = [position_of(main_text, "helper", i) for i in range(2)]
        assert by_uri[main_uri] == [
            {"line": ln, "character": ch} for ln, ch in main_positions
        ], by_uri
        # Deterministic URI ordering: lib.lore sorts before main.lore.
        assert [loc["uri"] for loc in locs] == [
            lib_uri,
            main_uri,
            main_uri,
        ], locs

        resp = client.request(
            "textDocument/references",
            {
                "textDocument": {"uri": main_uri},
                "position": {"line": call_line, "character": call_char + 1},
                "context": {"includeDeclaration": False},
            },
        )
        locs = resp["result"]
        assert len(locs) == 2 and all(
            loc["uri"] == main_uri for loc in locs
        ), locs

        prep = client.request(
            "textDocument/prepareRename",
            {
                "textDocument": {"uri": main_uri},
                "position": {"line": call_line, "character": call_char + 1},
            },
        )
        assert prep["result"] == {
            "start": {"line": call_line, "character": call_char},
            "end": {"line": call_line, "character": call_char + 6},
        }, prep

        resp = client.request(
            "textDocument/rename",
            {
                "textDocument": {"uri": main_uri},
                "position": {"line": call_line, "character": call_char + 1},
                "newName": "compute",
            },
        )
        changes = resp["result"]["changes"]
        assert set(changes.keys()) == {lib_uri, main_uri}, changes
        assert len(changes[lib_uri]) == 1, changes
        assert len(changes[main_uri]) == 2, changes
        assert apply_workspace_edits(lib_text, changes[lib_uri]) == (
            lib_text.replace("helper", "compute")
        )
        assert apply_workspace_edits(main_text, changes[main_uri]) == (
            main_text.replace("helper", "compute")
        )

        client.request("shutdown")
        client.notify("exit")
        assert client.wait() == 0
    finally:
        client.close()
        shutil.rmtree(workdir, ignore_errors=True)


def test_semantic_tokens(binary):
    client = Client([binary])
    uri = "file:///semantic.lore"
    bad_uri = "file:///semantic_bad.lore"
    try:
        resp = client.request("initialize", {"capabilities": {}})
        legend = resp["result"]["capabilities"]["semanticTokensProvider"]["legend"]
        token_types = legend["tokenTypes"]
        modifiers = legend["tokenModifiers"]
        assert "declaration" in modifiers, modifiers
        client.notify("initialized", {})

        text = (
            "/* \U0001F600 */ fn f(x: i32) -> i32 { return x + 1; }\n"
            "struct Pair { a: i32, b: i32 }\n"
            "@derive(Eq)\n"
            "enum Color { Red, Green(i32) }\n"
            "// line \U0001F600 note\n"
            "fn use_pair(p: Pair) -> i32 {\n"
            "    Color c = Color::Red;\n"
            "    str s = \"hi\";\n"
            "    if s[0] == 104 || c == Color::Red {\n"
            "        return p.a + f(2);\n"
            "    }\n"
            "    return 0;\n"
            "}\n"
        )
        client.notify(
            "textDocument/didOpen",
            {
                "textDocument": {
                    "uri": uri,
                    "languageId": "lore",
                    "version": 1,
                    "text": text,
                }
            },
        )
        msg = client.read_message()
        assert msg["params"]["diagnostics"] == [], msg["params"]

        resp = client.request(
            "textDocument/semanticTokens/full",
            {"textDocument": {"uri": uri}},
        )
        result = resp["result"]
        assert isinstance(result, dict), resp
        data = result["data"]
        tokens = decode_semantic_tokens(data, token_types)

        # Decoded tokens are sorted, single-line, non-overlapping, and slice
        # back to the source using UTF-16 columns.
        last = (-1, -1)
        for i, tok in enumerate(tokens):
            key = (tok["line"], tok["character"])
            assert key >= last, (i, last, tok)
            assert tok["character"] > last[1] or tok["line"] > last[0], (
                i,
                last,
                tok,
            )
            if i > 0 and tokens[i - 1]["line"] == tok["line"]:
                prev = tokens[i - 1]
                assert prev["character"] + prev["length"] <= tok["character"], (
                    prev,
                    tok,
                )
            last = key
            piece = semantic_slice(text, tok)
            assert piece, (tok, text)
            assert 0 <= tok["modifiers"] < (1 << len(modifiers)), tok
        assert any(t["modifiers"] & 1 for t in tokens), tokens

        by_text = {}
        for tok in tokens:
            by_text.setdefault(semantic_slice(text, tok), []).append(tok)

        def has(piece, typ):
            return any(
                tok["type"] == typ
                for tok in by_text.get(piece, [])
            )

        assert has("/* \U0001F600 */", "comment"), by_text.get(
            "/* \U0001F600 */"
        )
        assert has("fn", "keyword"), by_text.get("fn")
        assert has("f", "function"), by_text.get("f")
        assert has("x", "parameter"), by_text.get("x")
        assert has("i32", "type"), by_text.get("i32")
        assert has("Pair", "struct"), by_text.get("Pair")
        assert has("a", "property"), by_text.get("a")
        assert has("Color", "enum"), by_text.get("Color")
        assert has("Red", "enumMember"), by_text.get("Red")
        assert has("c", "variable"), by_text.get("c")
        assert has("s", "variable"), by_text.get("s")
        assert has("\"hi\"", "string"), by_text.get("\"hi\"")
        assert has("2", "number"), by_text.get("2")
        assert has("+", "operator"), by_text.get("+")
        assert has("// line \U0001F600 note", "comment"), by_text.get(
            "// line \U0001F600 note"
        )

        # The keyword after the emoji block comment uses a UTF-16 column
        # (the emoji counts as two units).
        fn_line, fn_char = position_of(text, "fn")
        assert any(
            t["line"] == fn_line
            and t["character"] == fn_char
            and t["type"] == "keyword"
            and semantic_slice(text, t) == "fn"
            for t in tokens
        ), (fn_line, fn_char, by_text.get("fn"))

        # Repeated requests are byte-for-byte deterministic.
        resp2 = client.request(
            "textDocument/semanticTokens/full",
            {"textDocument": {"uri": uri}},
        )
        assert resp2["result"] == result, (resp2, resp)

        # didChange updates the token stream.
        updated = "fn g() -> i32 { return 0; }\n"
        client.notify(
            "textDocument/didChange",
            {
                "textDocument": {"uri": uri, "version": 2},
                "contentChanges": [{"text": updated}],
            },
        )
        msg = client.read_message()
        assert msg["params"]["diagnostics"] == [], msg["params"]
        resp = client.request(
            "textDocument/semanticTokens/full",
            {"textDocument": {"uri": uri}},
        )
        up_tokens = decode_semantic_tokens(resp["result"]["data"], token_types)
        up_pieces = {semantic_slice(updated, t) for t in up_tokens}
        assert "g" in up_pieces and "f" not in up_pieces, up_pieces

        # Syntax-error documents still produce tokens from the lexer.
        bad_text = "fn broken( { return ;\n"
        client.notify(
            "textDocument/didOpen",
            {
                "textDocument": {
                    "uri": bad_uri,
                    "languageId": "lore",
                    "version": 1,
                    "text": bad_text,
                }
            },
        )
        msg = client.read_message()
        assert msg["method"] == "textDocument/publishDiagnostics", msg
        resp = client.request(
            "textDocument/semanticTokens/full",
            {"textDocument": {"uri": bad_uri}},
        )
        assert isinstance(resp["result"]["data"], list), resp
        decode_semantic_tokens(resp["result"]["data"], token_types)

        # Unknown document returns null; missing uri is invalid params.
        resp = client.request(
            "textDocument/semanticTokens/full",
            {"textDocument": {"uri": "file:///no_such_semantic.lore"}},
        )
        assert resp["result"] is None, resp
        resp = client.request("textDocument/semanticTokens/full", {})
        assert resp["error"]["code"] == -32602, resp

        client.request("shutdown")
        client.notify("exit")
        assert client.wait() == 0
    finally:
        client.close()


def test_signature_help(binary):
    client = Client([binary])
    uri = "file:///signature.lore"
    try:
        client.request("initialize", {"capabilities": {}})
        client.notify("initialized", {})
        text = (
            "fn add(a: i32, b: i32) -> i32 {\n"
            "    return a + b;\n"
            "}\n"
            "fn ping() -> i32 {\n"
            "    return 0;\n"
            "}\n"
            "fn main() -> i32 {\n"
            "    i32 x = add(1, 2);\n"
            "    i32 y = add(add(1, 2), 3);\n"
            "    i32 z = ping();\n"
            "    return x + y + z;\n"
            "}\n"
        )
        client.notify(
            "textDocument/didOpen",
            {
                "textDocument": {
                    "uri": uri,
                    "languageId": "lore",
                    "version": 1,
                    "text": text,
                }
            },
        )
        msg = client.read_message()
        assert msg["params"]["diagnostics"] == [], msg["params"]

        line, char = position_of(text, "1, 2")
        resp = client.request(
            "textDocument/signatureHelp",
            {"textDocument": {"uri": uri},
             "position": {"line": line, "character": char}},
        )
        result = resp["result"]
        assert result is not None, resp
        assert result["activeSignature"] == 0, result
        assert result["activeParameter"] == 0, result
        sig = result["signatures"][0]
        assert sig["label"] == "fn add(a: i32, b: i32) -> i32", sig
        assert [p["label"] for p in sig["parameters"]] == [
            "a: i32", "b: i32"
        ], sig
        # Repeated request is deterministic.
        resp2 = client.request(
            "textDocument/signatureHelp",
            {"textDocument": {"uri": uri},
             "position": {"line": line, "character": char}},
        )
        assert resp2["result"] == result, (resp2, resp)

        line2, char2 = position_of(text, "2);")
        resp = client.request(
            "textDocument/signatureHelp",
            {"textDocument": {"uri": uri},
             "position": {"line": line2, "character": char2}},
        )
        result2 = resp["result"]
        assert result2 is not None and result2["activeParameter"] == 1, result2
        assert result2["signatures"] == result["signatures"], result2

        # Innermost call wins: cursor inside the inner add(1, 2).
        nested_line, nested_char = position_of(text, "2), 3")
        resp = client.request(
            "textDocument/signatureHelp",
            {"textDocument": {"uri": uri},
             "position": {"line": nested_line, "character": nested_char}},
        )
        assert resp["result"]["activeParameter"] == 1, resp

        # Zero-parameter call reports no parameter labels.
        zline, zchar = position_of(text, "ping();")
        resp = client.request(
            "textDocument/signatureHelp",
            {"textDocument": {"uri": uri},
             "position": {"line": zline, "character": zchar + 5}},
        )
        zres = resp["result"]
        assert zres is not None, resp
        assert zres["signatures"][0]["label"] == "fn ping() -> i32", zres
        assert zres["signatures"][0]["parameters"] == [], zres
        assert zres["activeParameter"] == 0, zres

        # Outside calls, unknown documents, syntax errors, and missing
        # parameters produce null or a JSON-RPC error.
        line0, char0 = position_of(text, "return")
        resp = client.request(
            "textDocument/signatureHelp",
            {"textDocument": {"uri": uri},
             "position": {"line": line0, "character": char0}},
        )
        assert resp["result"] is None, resp
        resp = client.request(
            "textDocument/signatureHelp",
            {"textDocument": {"uri": "file:///no_such_signature.lore"},
             "position": {"line": 0, "character": 0}},
        )
        assert "error" not in resp and resp["result"] is None, resp
        resp = client.request("textDocument/signatureHelp", {})
        assert resp["error"]["code"] == -32602, resp
        resp = client.request(
            "textDocument/signatureHelp",
            {"textDocument": {"uri": uri},
             "position": {"line": "0", "character": 0}},
        )
        assert resp["error"]["code"] == -32602, resp
        resp = client.request(
            "textDocument/signatureHelp",
            {"textDocument": {"uri": uri},
             "position": {"line": 0, "character": -1}},
        )
        assert resp["error"]["code"] == -32602, resp

        bad_uri = "file:///signature_bad.lore"
        client.notify(
            "textDocument/didOpen",
            {
                "textDocument": {
                    "uri": bad_uri,
                    "languageId": "lore",
                    "version": 1,
                    "text": "fn broken( {\n",
                }
            },
        )
        msg = client.read_message()
        assert msg["method"] == "textDocument/publishDiagnostics", msg
        resp = client.request(
            "textDocument/signatureHelp",
            {"textDocument": {"uri": bad_uri},
             "position": {"line": 0, "character": 10}},
        )
        assert resp["result"] is None, resp

        # Cancellation notifications are accepted without output or mutation.
        client.notify("$/cancelRequest", {"id": 99999})
        resp = client.request(
            "textDocument/signatureHelp",
            {"textDocument": {"uri": uri},
             "position": {"line": line, "character": char}},
        )
        assert resp["result"] == result, resp

        client.request("shutdown")
        client.notify("exit")
        assert client.wait() == 0
    finally:
        client.close()


def test_signature_help_cross_file(binary):
    workdir = tempfile.mkdtemp(prefix="lang_lsp_sig_")
    client = Client([binary])
    try:
        lib_path = os.path.join(workdir, "lib.lore")
        lib_text = (
            "pub fn combine(x: i32, y: str) -> i32 {\n"
            "    return x;\n"
            "}\n"
        )
        with open(lib_path, "w", encoding="utf-8") as f:
            f.write(lib_text)
        main_path = os.path.join(workdir, "main.lore")
        main_text = (
            "import lib;\n"
            "fn run() -> i32 {\n"
            "    return combine(1, \"x\");\n"
            "}\n"
        )
        main_uri = "file://" + main_path
        client.request(
            "initialize",
            {"rootUri": "file://" + workdir, "capabilities": {}},
        )
        client.notify("initialized", {})
        client.notify(
            "textDocument/didOpen",
            {
                "textDocument": {
                    "uri": main_uri,
                    "languageId": "lore",
                    "version": 1,
                    "text": main_text,
                }
            },
        )
        msg = client.read_message()
        assert msg["method"] == "textDocument/publishDiagnostics", msg
        line, char = position_of(main_text, "\"x\"")
        resp = client.request(
            "textDocument/signatureHelp",
            {"textDocument": {"uri": main_uri},
             "position": {"line": line, "character": char}},
        )
        result = resp["result"]
        assert result is not None, resp
        sig = result["signatures"][0]
        assert sig["label"] == "pub fn combine(x: i32, y: str) -> i32", sig
        assert [p["label"] for p in sig["parameters"]] == [
            "x: i32", "y: str"
        ], sig
        assert result["activeParameter"] == 1, result
        # Imported file on disk is read-only.
        with open(lib_path, "r", encoding="utf-8") as f:
            assert f.read() == lib_text
        client.request("shutdown")
        client.notify("exit")
        assert client.wait() == 0
    finally:
        client.close()
        shutil.rmtree(workdir, ignore_errors=True)


def test_code_actions(binary):
    client = Client([binary])
    uri = "file:///actions.lore"
    bad_uri = "file:///actions_bad.lore"
    try:
        client.request("initialize", {"capabilities": {}})
        client.notify("initialized", {})
        text = (
            "fn  main()->i32{\n"
            "    1 + 2;\n"
            "    return 0;\n"
            "}\n"
        )
        client.notify(
            "textDocument/didOpen",
            {
                "textDocument": {
                    "uri": uri,
                    "languageId": "lore",
                    "version": 1,
                    "text": text,
                }
            },
        )
        msg = client.read_message()
        diags = msg["params"]["diagnostics"]
        assert [d["code"] for d in diags] == ["W0101"], diags
        wline, wchar = position_of(text, "1 + 2")
        params = {
            "textDocument": {"uri": uri},
            "range": {
                "start": {"line": wline, "character": wchar},
                "end": {"line": wline, "character": wchar + 5},
            },
            "context": {"diagnostics": diags},
        }
        resp = client.request("textDocument/codeAction", params)
        actions = resp["result"]
        assert isinstance(actions, list) and len(actions) == 2, actions
        quickfixes = [a for a in actions if a["kind"] == "quickfix"]
        assert len(quickfixes) == 1, actions
        qf = quickfixes[0]
        assert qf["title"] == "Remove unused value", qf
        assert qf["isPreferred"] is True, qf
        assert qf["diagnostics"][0]["code"] == "W0101", qf
        edits = qf["edit"]["changes"][uri]
        assert len(edits) == 1 and edits[0]["newText"] == "", edits
        fixed = apply_text_edit(text, edits[0])
        assert "1 + 2;" not in fixed and "return 0;" in fixed, fixed
        assert "fn  main()->i32{" in fixed, fixed

        formats = [a for a in actions if a["kind"] == "source.formatDocument"]
        assert len(formats) == 1, actions
        fmt_edit = formats[0]["edit"]["changes"][uri][0]
        formatted = apply_text_edit(text, fmt_edit)
        assert formatted != text, formatted
        # The code action format edit matches textDocument/formatting.
        fresp = client.request(
            "textDocument/formatting", {"textDocument": {"uri": uri}}
        )
        assert fresp["result"][0]["newText"] == fmt_edit["newText"], fresp

        # Deterministic repeat and no side effects on the in-memory document.
        resp2 = client.request("textDocument/codeAction", params)
        assert resp2["result"] == actions, (resp2, resp)
        tokens_before = client.request(
            "textDocument/semanticTokens/full", {"textDocument": {"uri": uri}}
        )["result"]
        client.notify("$/cancelRequest", {"id": 424242})
        resp3 = client.request("textDocument/codeAction", params)
        assert resp3["result"] == actions, resp3["result"]
        tokens_after = client.request(
            "textDocument/semanticTokens/full", {"textDocument": {"uri": uri}}
        )["result"]
        assert tokens_after == tokens_before, (tokens_after, tokens_before)
        # Diagnostics remain W0101 because no edit was applied by the server.
        check = subprocess.run(
            [binary, "--utf16-test"], capture_output=True, text=True,
            timeout=10,
        )
        assert check.returncode == 0, check.stderr

        # Context.only filters by kind and prefix.
        quick_only = dict(params)
        quick_only["context"] = {"only": ["quickfix"]}
        resp = client.request("textDocument/codeAction", quick_only)
        assert [a["kind"] for a in resp["result"]] == ["quickfix"], resp
        fmt_only = dict(params)
        fmt_only["context"] = {"only": ["source.formatDocument"]}
        resp = client.request("textDocument/codeAction", fmt_only)
        assert [a["kind"] for a in resp["result"]] == [
            "source.formatDocument"
        ], resp
        source_only = dict(params)
        source_only["context"] = {"only": ["source"]}
        resp = client.request("textDocument/codeAction", source_only)
        assert [a["kind"] for a in resp["result"]] == [
            "source.formatDocument"
        ], resp
        none_only = dict(params)
        none_only["context"] = {"only": ["refactor"]}
        resp = client.request("textDocument/codeAction", none_only)
        assert resp["result"] == [], resp

        # Range away from the warning yields only the format action.
        away = {
            "textDocument": {"uri": uri},
            "range": {
                "start": {"line": 0, "character": 0},
                "end": {"line": 0, "character": 4},
            },
        }
        resp = client.request("textDocument/codeAction", away)
        assert [a["kind"] for a in resp["result"]] == [
            "source.formatDocument"
        ], resp

        # Suppressed warnings emit no quickfix.
        suppressed = (
            "fn main() -> i32 {\n"
            "    // @allow(W0101)\n"
            "    1 + 2;\n"
            "    return 0;\n"
            "}\n"
        )
        client.notify(
            "textDocument/didChange",
            {
                "textDocument": {"uri": uri, "version": 2},
                "contentChanges": [{"text": suppressed}],
            },
        )
        msg = client.read_message()
        assert msg["params"]["diagnostics"] == [], msg["params"]
        sline, schar = position_of(suppressed, "1 + 2")
        resp = client.request(
            "textDocument/codeAction",
            {
                "textDocument": {"uri": uri},
                "range": {
                    "start": {"line": sline, "character": schar},
                    "end": {"line": sline, "character": schar + 5},
                },
                "context": {"only": ["quickfix"]},
            },
        )
        assert resp["result"] == [], resp

        # Unknown and unparsable documents return [] without error.
        resp = client.request(
            "textDocument/codeAction",
            {
                "textDocument": {"uri": "file:///missing_actions.lore"},
                "range": {
                    "start": {"line": 0, "character": 0},
                    "end": {"line": 0, "character": 0},
                },
            },
        )
        assert "error" not in resp and resp["result"] == [], resp
        client.notify(
            "textDocument/didOpen",
            {
                "textDocument": {
                    "uri": bad_uri,
                    "languageId": "lore",
                    "version": 1,
                    "text": "fn broken( {\n",
                }
            },
        )
        msg = client.read_message()
        assert msg["method"] == "textDocument/publishDiagnostics", msg
        resp = client.request(
            "textDocument/codeAction",
            {
                "textDocument": {"uri": bad_uri},
                "range": {
                    "start": {"line": 0, "character": 0},
                    "end": {"line": 0, "character": 4},
                },
            },
        )
        assert "error" not in resp and resp["result"] == [], resp

        # Malformed parameters fail with -32602.
        resp = client.request("textDocument/codeAction", {})
        assert resp["error"]["code"] == -32602, resp
        resp = client.request(
            "textDocument/codeAction",
            {"textDocument": {"uri": uri}, "range": {}},
        )
        assert resp["error"]["code"] == -32602, resp
        resp = client.request(
            "textDocument/codeAction",
            {
                "textDocument": {"uri": uri},
                "range": {
                    "start": {"line": 2, "character": 0},
                    "end": {"line": 1, "character": 0},
                },
            },
        )
        assert resp["error"]["code"] == -32602, resp
        resp = client.request(
            "textDocument/codeAction",
            {
                "textDocument": {"uri": uri},
                "range": {
                    "start": {"line": 0, "character": 0},
                    "end": {"line": 0, "character": 1},
                },
                "context": {"only": "quickfix"},
            },
        )
        assert resp["error"]["code"] == -32602, resp
        resp = client.request(
            "textDocument/codeAction",
            {
                "textDocument": {"uri": uri},
                "range": {
                    "start": {"line": 0, "character": 0},
                    "end": {"line": 0, "character": 1},
                },
                "context": {"only": [1]},
            },
        )
        assert resp["error"]["code"] == -32602, resp

        client.request("shutdown")
        client.notify("exit")
        assert client.wait() == 0
    finally:
        client.close()


def test_lint_cross_module_code_actions(binary):
    workdir = tempfile.mkdtemp(prefix="lang_lsp_lint_")
    client = Client([binary])
    try:
        lib_path = os.path.join(workdir, "lib.lore")
        lib_text = (
            "@deprecated(new_api)\n"
            "pub fn old_api() -> i32 { return 1; }\n"
            "pub fn new_api() -> i32 { return 2; }\n"
        )
        with open(lib_path, "w", encoding="utf-8") as f:
            f.write(lib_text)
        main_uri = "file://" + os.path.join(workdir, "main.lore")
        text = (
            "import lib as dep;\n"
            "fn main() -> i32 {\n"
            "    return dep::old_api();\n"
            "}\n"
        )
        client.request(
            "initialize",
            {"rootUri": "file://" + workdir, "capabilities": {}},
        )
        client.notify("initialized", {})
        client.notify(
            "textDocument/didOpen",
            {
                "textDocument": {
                    "uri": main_uri,
                    "languageId": "lore",
                    "version": 1,
                    "text": text,
                }
            },
        )
        msg = client.read_message()
        assert msg["method"] == "textDocument/publishDiagnostics", msg
        diags = msg["params"]["diagnostics"]
        w0200 = [d for d in diags if d["code"] == "W0200"]
        assert len(w0200) == 1, diags
        assert w0200[0]["severity"] == 2, w0200
        assert "deprecated function 'old_api'" in w0200[0]["message"], w0200
        assert "new_api" in w0200[0]["message"], w0200

        line, char = position_of(text, "dep::old_api")
        resp = client.request(
            "textDocument/codeAction",
            {
                "textDocument": {"uri": main_uri},
                "range": {
                    "start": {"line": line, "character": char},
                    "end": {"line": line, "character": char + len("dep::old_api")},
                },
                "context": {"only": ["quickfix"]},
            },
        )
        actions = resp["result"]
        assert len(actions) == 1, actions
        qf = actions[0]
        assert qf["title"] == "Apply deprecated replacement", qf
        assert qf["diagnostics"][0]["code"] == "W0200", qf
        edits = qf["edit"]["changes"][main_uri]
        assert len(edits) == 1, edits
        assert edits[0]["newText"] == "new_api", edits
        fixed_old = apply_text_edit(text, edits[0])
        assert "dep::new_api()" in fixed_old, fixed_old
        # The server never edits its open buffer or files on disk.
        with open(lib_path, "r", encoding="utf-8") as f:
            assert f.read() == lib_text

        client.notify(
            "textDocument/didChange",
            {
                "textDocument": {"uri": main_uri, "version": 2},
                "contentChanges": [{"text": fixed_old}],
            },
        )
        msg = client.read_message()
        assert [
            d for d in msg["params"]["diagnostics"] if d["code"] == "W0200"
        ] == [], msg["params"]

        # Unused alias import warning and removal quickfix.
        unused_text = (
            "import lib as unused_alias;\n"
            "fn main() -> i32 { return 0; }\n"
        )
        client.notify(
            "textDocument/didChange",
            {
                "textDocument": {"uri": main_uri, "version": 3},
                "contentChanges": [{"text": unused_text}],
            },
        )
        msg = client.read_message()
        diags = msg["params"]["diagnostics"]
        w0105 = [d for d in diags if d["code"] == "W0105"]
        assert len(w0105) == 1, diags
        assert "unused import alias 'unused_alias'" in w0105[0]["message"], (
            w0105
        )
        uline, uchar = position_of(unused_text, "import lib as unused_alias;")
        resp = client.request(
            "textDocument/codeAction",
            {
                "textDocument": {"uri": main_uri},
                "range": {
                    "start": {"line": uline, "character": uchar},
                    "end": {"line": uline,
                            "character": uchar + len("import lib as unused_alias;")},
                },
                "context": {"only": ["quickfix"]},
            },
        )
        actions = resp["result"]
        assert len(actions) == 1, actions
        qf = actions[0]
        assert qf["title"] == "Remove unused import", qf
        edits = qf["edit"]["changes"][main_uri]
        assert len(edits) == 1 and edits[0]["newText"] == "", edits
        fixed_unused = apply_text_edit(unused_text, edits[0])
        assert "import lib" not in fixed_unused, fixed_unused
        assert "fn main()" in fixed_unused, fixed_unused

        # Suppressed cross-module warning emits no diagnostic or quickfix.
        suppressed = (
            "import lib as dep;\n"
            "fn main() -> i32 {\n"
            "    // @allow(W0200)\n"
            "    return dep::old_api();\n"
            "}\n"
        )
        client.notify(
            "textDocument/didChange",
            {
                "textDocument": {"uri": main_uri, "version": 4},
                "contentChanges": [{"text": suppressed}],
            },
        )
        msg = client.read_message()
        assert [
            d for d in msg["params"]["diagnostics"] if d["code"] == "W0200"
        ] == [], msg["params"]
        sline, schar = position_of(suppressed, "dep::old_api")
        resp = client.request(
            "textDocument/codeAction",
            {
                "textDocument": {"uri": main_uri},
                "range": {
                    "start": {"line": sline, "character": schar},
                    "end": {"line": sline,
                            "character": schar + len("dep::old_api")},
                },
                "context": {"only": ["quickfix"]},
            },
        )
        assert resp["result"] == [], resp

        client.request("shutdown")
        client.notify("exit")
        assert client.wait() == 0
    finally:
        client.close()
        shutil.rmtree(workdir, ignore_errors=True)


def test_lint_imported_overlay_and_cast(binary):
    workdir = tempfile.mkdtemp(prefix="lang_lsp_overlay_lint_")
    client = Client([binary])
    try:
        lib_path = os.path.join(workdir, "lib.lore")
        lib_disk = (
            "pub fn old_api() -> i32 { return 1; }\n"
            "pub fn new_api() -> i32 { return 2; }\n"
        )
        with open(lib_path, "w", encoding="utf-8") as f:
            f.write(lib_disk)
        lib_uri = "file://" + lib_path
        main_uri = "file://" + os.path.join(workdir, "main.lore")
        main_text = (
            "import lib as dep;\n"
            "fn main() -> i32 {\n"
            "    return dep::old_api();\n"
            "}\n"
        )

        def wait_main_diags(version):
            while True:
                msg = client.read_message()
                if (msg.get("method") == "textDocument/publishDiagnostics"
                        and msg["params"]["uri"] == main_uri
                        and msg["params"].get("version") == version):
                    return msg["params"]["diagnostics"]

        def send_change(uri, version, text):
            client.notify(
                "textDocument/didChange",
                {
                    "textDocument": {"uri": uri, "version": version},
                    "contentChanges": [{"text": text}],
                },
            )

        client.request(
            "initialize",
            {"rootUri": "file://" + workdir, "capabilities": {}},
        )
        client.notify("initialized", {})
        client.notify(
            "textDocument/didOpen",
            {
                "textDocument": {
                    "uri": main_uri,
                    "languageId": "lore",
                    "version": 1,
                    "text": main_text,
                }
            },
        )
        diags = wait_main_diags(1)
        assert [d for d in diags if d["code"] == "W0200"] == [], diags

        # Unsaved lib overlay adds @deprecated; main diagnostics follow it
        # although disk lib is unchanged.
        lib_overlay = (
            "@deprecated(new_api)\n"
            "pub fn old_api() -> i32 { return 1; }\n"
            "pub fn new_api() -> i32 { return 2; }\n"
        )
        client.notify(
            "textDocument/didOpen",
            {
                "textDocument": {
                    "uri": lib_uri,
                    "languageId": "lore",
                    "version": 1,
                    "text": lib_overlay,
                }
            },
        )
        send_change(main_uri, 2, main_text)
        diags = wait_main_diags(2)
        w0200 = [d for d in diags if d["code"] == "W0200"]
        assert len(w0200) == 1, diags
        assert "new_api" in w0200[0]["message"], w0200

        # W0106 redundant-cast quickfix uses semantic type resolution.
        cast_text = (
            "import lib as dep;\n"
            "fn main() -> i32 {\n"
            "    i32 x = 1;\n"
            "    return (x as i32) + 0;\n"
            "}\n"
        )
        send_change(main_uri, 3, cast_text)
        diags = wait_main_diags(3)
        w0106 = [d for d in diags if d["code"] == "W0106"]
        assert len(w0106) == 1, diags
        assert "redundant cast" in w0106[0]["message"], w0106
        cline, cchar = position_of(cast_text, "x as i32")
        resp = client.request(
            "textDocument/codeAction",
            {
                "textDocument": {"uri": main_uri},
                "range": {
                    "start": {"line": cline, "character": cchar},
                    "end": {"line": cline, "character": cchar + len("x as i32")},
                },
                "context": {"only": ["quickfix"]},
            },
        )
        actions = [a for a in resp["result"]
                   if a["title"] == "Remove redundant cast"]
        assert len(actions) == 1, resp["result"]
        edits = actions[0]["edit"]["changes"][main_uri]
        assert len(edits) == 1 and edits[0]["newText"] == "", edits
        fixed_cast = apply_text_edit(cast_text, edits[0])
        assert "(x as i32)" not in fixed_cast, fixed_cast
        assert "(x) + 0" in fixed_cast, fixed_cast

        # Removing the overlay deprecation flips main diagnostics back.
        lib_plain = (
            "pub fn old_api() -> i32 { return 1; }\n"
            "pub fn new_api() -> i32 { return 2; }\n"
        )
        send_change(lib_uri, 2, lib_plain)
        send_change(main_uri, 4, main_text)
        diags = wait_main_diags(4)
        assert [d for d in diags if d["code"] == "W0200"] == [], diags

        # Closing lib reverts to the (also clean) disk contents.
        client.notify(
            "textDocument/didClose",
            {"textDocument": {"uri": lib_uri}},
        )
        send_change(main_uri, 5, main_text)
        diags = wait_main_diags(5)
        assert [d for d in diags if d["code"] == "W0200"] == [], diags

        with open(lib_path, "r", encoding="utf-8") as f:
            assert f.read() == lib_disk

        client.request("shutdown")
        client.notify("exit")
        assert client.wait() == 0
    finally:
        client.close()
        shutil.rmtree(workdir, ignore_errors=True)


def test_semantic_tokens_range(binary):
    client = Client([binary])
    uri = "file:///range_semantic.lore"
    try:
        resp = client.request("initialize", {"capabilities": {}})
        sem_caps = resp["result"]["capabilities"]["semanticTokensProvider"]
        assert sem_caps["full"] == {"delta": True} and sem_caps["range"] is True, sem_caps
        token_types = sem_caps["legend"]["tokenTypes"]
        client.notify("initialized", {})
        text = (
            "/* head */ fn f(x: i32) -> i32 {\n"
            "    /*\n"
            "      mid\n"
            "    */\n"
            "    i32 y = x + 1;\n"
            "    return y;\n"
            "}\n"
        )
        client.notify(
            "textDocument/didOpen",
            {
                "textDocument": {
                    "uri": uri,
                    "languageId": "lore",
                    "version": 1,
                    "text": text,
                }
            },
        )
        msg = client.read_message()
        assert msg["params"]["diagnostics"] == [], msg["params"]

        full = client.request(
            "textDocument/semanticTokens/full", {"textDocument": {"uri": uri}}
        )["result"]
        full_tokens = decode_semantic_tokens(full["data"], token_types)
        line_count = text.count("\n")
        whole_range = {
            "textDocument": {"uri": uri},
            "range": {
                "start": {"line": 0, "character": 0},
                "end": {"line": line_count, "character": 0},
            },
        }
        resp = client.request("textDocument/semanticTokens/range", whole_range)
        assert resp["result"]["data"] == full["data"], (resp, full)
        assert "resultId" not in resp["result"], resp

        # Complete-line subset matches the corresponding full tokens.
        sub_range = {
            "textDocument": {"uri": uri},
            "range": {
                "start": {"line": 4, "character": 0},
                "end": {"line": 6, "character": 0},
            },
        }
        resp = client.request("textDocument/semanticTokens/range", sub_range)
        sub_tokens = decode_semantic_tokens(
            resp["result"]["data"], token_types
        )
        expected = [t for t in full_tokens if t["line"] in (4, 5)]
        assert sub_tokens == expected, (sub_tokens, expected)
        assert all(4 <= t["line"] < 6 for t in sub_tokens), sub_tokens

        # Range inside a multiline comment clips segments to the range.
        mid_range = {
            "textDocument": {"uri": uri},
            "range": {
                "start": {"line": 2, "character": 0},
                "end": {"line": 2, "character": 9},
            },
        }
        resp = client.request("textDocument/semanticTokens/range", mid_range)
        mid_tokens = decode_semantic_tokens(
            resp["result"]["data"], token_types
        )
        assert mid_tokens, resp
        assert all(t["line"] == 2 for t in mid_tokens), mid_tokens
        assert any(
            t["type"] == "comment"
            and semantic_slice(text, t) == "      mid"
            for t in mid_tokens
        ), mid_tokens
        # Deterministic repeat plus ignored cancellation notification.
        resp2 = client.request("textDocument/semanticTokens/range", mid_range)
        assert resp2["result"] == resp["result"], (resp2, resp)
        client.notify("$/cancelRequest", {"id": 777})
        resp3 = client.request("textDocument/semanticTokens/range", mid_range)
        assert resp3["result"] == resp["result"], resp3
        # Requesting ranges has no side effects on the full stream.
        full_after = client.request(
            "textDocument/semanticTokens/full", {"textDocument": {"uri": uri}}
        )["result"]
        assert full_after == full, (full_after, full)

        # Unknown document -> null; malformed params -> -32602.
        resp = client.request(
            "textDocument/semanticTokens/range",
            {
                "textDocument": {"uri": "file:///no_such_range.lore"},
                "range": {
                    "start": {"line": 0, "character": 0},
                    "end": {"line": 0, "character": 1},
                },
            },
        )
        assert "error" not in resp and resp["result"] is None, resp
        resp = client.request(
            "textDocument/semanticTokens/range", {"textDocument": {"uri": uri}}
        )
        assert resp["error"]["code"] == -32602, resp
        resp = client.request("textDocument/semanticTokens/range", {})
        assert resp["error"]["code"] == -32602, resp
        resp = client.request(
            "textDocument/semanticTokens/range",
            {
                "textDocument": {"uri": uri},
                "range": {
                    "start": {"line": 2, "character": 0},
                    "end": {"line": 1, "character": 0},
                },
            },
        )
        assert resp["error"]["code"] == -32602, resp

        # Syntax-error document still yields lexer-based range tokens.
        bad_uri = "file:///range_semantic_bad.lore"
        bad_text = "fn broken( { return ;\n"
        client.notify(
            "textDocument/didOpen",
            {
                "textDocument": {
                    "uri": bad_uri,
                    "languageId": "lore",
                    "version": 1,
                    "text": bad_text,
                }
            },
        )
        msg = client.read_message()
        assert msg["method"] == "textDocument/publishDiagnostics", msg
        resp = client.request(
            "textDocument/semanticTokens/range",
            {
                "textDocument": {"uri": bad_uri},
                "range": {
                    "start": {"line": 0, "character": 0},
                    "end": {"line": 0, "character": 10},
                },
            },
        )
        bad_tokens = decode_semantic_tokens(
            resp["result"]["data"], token_types
        )
        assert any(
            semantic_slice(bad_text, t) == "fn" for t in bad_tokens
        ), bad_tokens

        client.request("shutdown")
        client.notify("exit")
        assert client.wait() == 0
    finally:
        client.close()


def test_completion_resolve(binary):
    client = Client([binary])
    uri = "file:///resolve_completion.lore"
    try:
        resp = client.request("initialize", {"capabilities": {}})
        comp_caps = resp["result"]["capabilities"]["completionProvider"]
        assert comp_caps["resolveProvider"] is True, comp_caps
        client.notify("initialized", {})
        text = read_fixture("valid.lore")
        client.notify(
            "textDocument/didOpen",
            {
                "textDocument": {
                    "uri": uri,
                    "languageId": "lore",
                    "version": 1,
                    "text": text,
                }
            },
        )
        msg = client.read_message()
        assert msg["params"]["diagnostics"] == [], msg["params"]
        resp = client.request(
            "textDocument/completion",
            {"textDocument": {"uri": uri},
             "position": {"line": 0, "character": 0}},
        )
        items = resp["result"]["items"]
        by_label = {it["label"]: it for it in items}
        add_item = by_label["add"]
        assert add_item["data"]["uri"] == uri, add_item
        assert add_item["data"]["label"] == "add", add_item
        resolved = client.request("completionItem/resolve", add_item)
        item = resolved["result"]
        assert item["label"] == "add" and item["kind"] == 3, item
        assert item["detail"] == add_item["detail"], item
        assert item["data"] == add_item["data"], item
        docs = item["documentation"]
        assert docs["kind"] == "markdown", docs
        assert "```lang\nfn add(" in docs["value"], docs
        # Deterministic resolve.
        resolved2 = client.request("completionItem/resolve", add_item)
        assert resolved2["result"] == item, (resolved2, resolved)
        # Resolve is pure: the completion list is unchanged afterwards.
        resp_again = client.request(
            "textDocument/completion",
            {"textDocument": {"uri": uri},
             "position": {"line": 0, "character": 0}},
        )
        assert resp_again["result"]["items"] == items
        # Existing documentation is preserved.
        with_doc = dict(add_item)
        with_doc["documentation"] = {"kind": "plaintext", "value": "kept"}
        resolved = client.request("completionItem/resolve", with_doc)
        assert resolved["result"] == with_doc, resolved
        # Keyword and local items resolve unchanged (no documentation added).
        kw_item = by_label["fn"]
        resolved = client.request("completionItem/resolve", kw_item)
        assert resolved["result"] == kw_item, resolved
        local_item = None
        for it in items:
            if it.get("detail") == "local":
                local_item = it
                break
        assert local_item is not None, "expected a local completion item"
        resolved = client.request("completionItem/resolve", local_item)
        assert resolved["result"] == local_item, resolved
        # Cancellation and malformed requests.
        client.notify("$/cancelRequest", {"id": 123456})
        resolved = client.request("completionItem/resolve", add_item)
        assert resolved["result"] == item, resolved
        resp = client.request("completionItem/resolve", {})
        assert resp["error"]["code"] == -32602, resp
        resp = client.request("completionItem/resolve", [])
        assert resp["error"]["code"] == -32602, resp
        resp = client.request("completionItem/resolve", {"label": 1})
        assert resp["error"]["code"] == -32602, resp

        client.request("shutdown")
        client.notify("exit")
        assert client.wait() == 0
    finally:
        client.close()


def test_completion_resolve_cross_file(binary):
    workdir = tempfile.mkdtemp(prefix="lang_lsp_resolve_")
    client = Client([binary])
    try:
        lib_path = os.path.join(workdir, "lib.lore")
        lib_text = (
            "pub fn helper(x: i32) -> i32 {\n"
            "    return x + 1;\n"
            "}\n"
        )
        with open(lib_path, "w", encoding="utf-8") as f:
            f.write(lib_text)
        main_path = os.path.join(workdir, "main.lore")
        main_text = (
            "import lib;\n"
            "fn run() -> i32 { return helper(1); }\n"
        )
        main_uri = "file://" + main_path
        lib_uri = "file://" + lib_path
        client.request(
            "initialize",
            {"rootUri": "file://" + workdir, "capabilities": {}},
        )
        client.notify("initialized", {})
        client.notify(
            "textDocument/didOpen",
            {
                "textDocument": {
                    "uri": main_uri,
                    "languageId": "lore",
                    "version": 1,
                    "text": main_text,
                }
            },
        )
        msg = client.read_message()
        assert msg["method"] == "textDocument/publishDiagnostics", msg
        resp = client.request(
            "textDocument/completion",
            {"textDocument": {"uri": main_uri},
             "position": {"line": 0, "character": 0}},
        )
        items = {it["label"]: it for it in resp["result"]["items"]}
        helper = items["helper"]
        assert helper["data"]["uri"] == lib_uri, helper
        resp = client.request("completionItem/resolve", helper)
        item = resp["result"]
        assert "```lang\npub fn helper(x: i32) -> i32" in (
            item["documentation"]["value"]
        ), item
        with open(lib_path, "r", encoding="utf-8") as f:
            assert f.read() == lib_text
        client.request("shutdown")
        client.notify("exit")
        assert client.wait() == 0
    finally:
        client.close()
        shutil.rmtree(workdir, ignore_errors=True)



def apply_semantic_delta(data, edits):
    """Apply SemanticTokensDelta edits (start/deleteCount over int arrays)."""
    out = list(data)
    cursor = 0
    for edit in edits:
        start = edit["start"]
        delete_count = edit["deleteCount"]
        new_data = edit.get("data", [])
        assert isinstance(start, int) and isinstance(delete_count, int), edit
        assert 0 <= start <= len(out), edit
        assert 0 <= delete_count <= len(out) - start, edit
        assert start >= cursor, (edit, edits)
        out[start:start + delete_count] = new_data
        cursor = start + len(new_data)
    return out


def test_semantic_tokens_delta(binary):
    client = Client([binary])
    uri = "file:///delta_semantic.lore"
    uri2 = "file:///delta_semantic_copy.lore"
    bad_uri = "file:///delta_semantic_bad.lore"
    try:
        resp = client.request("initialize", {"capabilities": {}})
        sem_caps = resp["result"]["capabilities"]["semanticTokensProvider"]
        assert sem_caps["full"] == {"delta": True}, sem_caps
        assert sem_caps["range"] is True, sem_caps
        token_types = sem_caps["legend"]["tokenTypes"]
        client.notify("initialized", {})
        text_a = (
            "/* \U0001F600 */ fn f(x: i32) -> i32 {\n"
            "    return x + 1;\n"
            "}\n"
        )
        text_b = (
            "fn g(y: i32) -> i32 {\n"
            "    /* \U0001F600 */ return y * 2;\n"
            "}\n"
        )
        client.notify(
            "textDocument/didOpen",
            {
                "textDocument": {
                    "uri": uri,
                    "languageId": "lore",
                    "version": 1,
                    "text": text_a,
                }
            },
        )
        msg = client.read_message()
        assert msg["params"]["diagnostics"] == [], msg["params"]
        params = {"textDocument": {"uri": uri}}
        resp = client.request("textDocument/semanticTokens/full", params)
        full_a = resp["result"]
        assert isinstance(full_a["resultId"], str) and full_a["resultId"], full_a
        assert isinstance(full_a["data"], list) and full_a["data"], full_a
        decode_semantic_tokens(full_a["data"], token_types)
        # Repeated full requests are deterministic, including resultId.
        resp2 = client.request("textDocument/semanticTokens/full", params)
        assert resp2["result"] == full_a, (resp2, full_a)

        # Delta from the current resultId has no edits and keeps the resultId.
        delta_params = {
            "textDocument": {"uri": uri},
            "previousResultId": full_a["resultId"],
        }
        resp = client.request(
            "textDocument/semanticTokens/full/delta", delta_params
        )
        delta_empty = resp["result"]
        assert delta_empty == {
            "resultId": full_a["resultId"],
            "edits": [],
        }, delta_empty

        # Range requests are still resultId-free and do not disturb the delta
        # baseline.
        whole_range = {
            "textDocument": {"uri": uri},
            "range": {
                "start": {"line": 0, "character": 0},
                "end": {"line": text_a.count("\n"), "character": 0},
            },
        }
        rresp = client.request("textDocument/semanticTokens/range", whole_range)
        assert rresp["result"]["data"] == full_a["data"], rresp
        assert "resultId" not in rresp["result"], rresp
        resp = client.request(
            "textDocument/semanticTokens/full/delta", delta_params
        )
        assert resp["result"] == delta_empty, resp

        # didChange produces deterministic edits that transform old -> new.
        client.notify(
            "textDocument/didChange",
            {
                "textDocument": {"uri": uri, "version": 2},
                "contentChanges": [{"text": text_b}],
            },
        )
        msg = client.read_message()
        assert msg["params"]["diagnostics"] == [], msg["params"]
        resp = client.request(
            "textDocument/semanticTokens/full/delta", delta_params
        )
        delta_b = resp["result"]
        assert isinstance(delta_b["resultId"], str), delta_b
        assert delta_b["resultId"] != full_a["resultId"], delta_b
        assert isinstance(delta_b["edits"], list), delta_b
        new_full_resp = client.request(
            "textDocument/semanticTokens/full", params
        )
        new_full = new_full_resp["result"]
        assert new_full["resultId"] == delta_b["resultId"], (new_full, delta_b)
        assert new_full["resultId"] != full_a["resultId"], (new_full, full_a)
        transformed = apply_semantic_delta(full_a["data"], delta_b["edits"])
        assert transformed == new_full["data"], (transformed, new_full["data"])
        decode_semantic_tokens(new_full["data"], token_types)

        # Same content in another document yields the same resultId and delta
        # edit stream (deterministic across documents and sessions).
        client.notify(
            "textDocument/didOpen",
            {
                "textDocument": {
                    "uri": uri2,
                    "languageId": "lore",
                    "version": 1,
                    "text": text_a,
                }
            },
        )
        msg = client.read_message()
        assert msg["params"]["diagnostics"] == [], msg["params"]
        resp = client.request(
            "textDocument/semanticTokens/full",
            {"textDocument": {"uri": uri2}},
        )
        full_a2 = resp["result"]
        assert full_a2 == full_a, (full_a2, full_a)
        client.notify(
            "textDocument/didChange",
            {
                "textDocument": {"uri": uri2, "version": 2},
                "contentChanges": [{"text": text_b}],
            },
        )
        msg = client.read_message()
        assert msg["params"]["diagnostics"] == [], msg["params"]
        resp = client.request(
            "textDocument/semanticTokens/full/delta",
            {
                "textDocument": {"uri": uri2},
                "previousResultId": full_a2["resultId"],
            },
        )
        assert resp["result"] == delta_b, (resp["result"], delta_b)

        # Unknown/stale previousResultId falls back to a full token stream.
        resp = client.request(
            "textDocument/semanticTokens/full/delta",
            {
                "textDocument": {"uri": uri},
                "previousResultId": "stale-id",
            },
        )
        assert resp["result"] == new_full, (resp["result"], new_full)

        # Syntax-error documents still support full/delta lexer streams.
        client.notify(
            "textDocument/didOpen",
            {
                "textDocument": {
                    "uri": bad_uri,
                    "languageId": "lore",
                    "version": 1,
                    "text": "fn broken( { return ;\n",
                }
            },
        )
        msg = client.read_message()
        assert msg["method"] == "textDocument/publishDiagnostics", msg
        bparams = {"textDocument": {"uri": bad_uri}}
        bfull = client.request("textDocument/semanticTokens/full", bparams)[
            "result"
        ]
        assert isinstance(bfull["data"], list), bfull
        client.notify(
            "textDocument/didChange",
            {
                "textDocument": {"uri": bad_uri, "version": 2},
                "contentChanges": [{"text": "fn other( { let ;\n"}],
            },
        )
        msg = client.read_message()
        assert msg["method"] == "textDocument/publishDiagnostics", msg
        bdelta = client.request(
            "textDocument/semanticTokens/full/delta",
            {
                "textDocument": {"uri": bad_uri},
                "previousResultId": bfull["resultId"],
            },
        )["result"]
        bnew = client.request("textDocument/semanticTokens/full", bparams)[
            "result"
        ]
        assert bdelta["resultId"] == bnew["resultId"], (bdelta, bnew)
        assert apply_semantic_delta(bfull["data"], bdelta["edits"]) == bnew[
            "data"
        ]

        # Unknown document -> null; malformed params -> -32602.
        resp = client.request(
            "textDocument/semanticTokens/full/delta",
            {
                "textDocument": {"uri": "file:///no_such_delta.lore"},
                "previousResultId": "x",
            },
        )
        assert "error" not in resp and resp["result"] is None, resp
        for bad_params in (
            {},
            {"textDocument": {"uri": uri}},
            {"previousResultId": full_a["resultId"]},
            {"textDocument": {"uri": uri}, "previousResultId": 1},
            {"textDocument": {"uri": uri}, "previousResultId": ""},
        ):
            resp = client.request(
                "textDocument/semanticTokens/full/delta", bad_params
            )
            assert resp["error"]["code"] == -32602, (bad_params, resp)

        # No side effects on the document buffer.
        resp = client.request(
            "textDocument/semanticTokens/full",
            {"textDocument": {"uri": uri}},
        )
        assert resp["result"] == new_full, (resp, new_full)
        client.request("shutdown")
        client.notify("exit")
        assert client.wait() == 0
    finally:
        client.close()


def test_completion_context(binary):
    workdir = tempfile.mkdtemp(prefix="lang_lsp_context_")
    client = Client([binary])
    uri = "file:///context_completion.lore"
    try:
        resp = client.request("initialize", {"capabilities": {}})
        assert resp["result"]["capabilities"]["completionProvider"][
            "resolveProvider"
        ] is True
        client.notify("initialized", {})
        text = (
            "struct Point { x: i32, y: i32 }\n"
            "trait Named { fn name() -> i32; }\n"
            "impl Named for Point {\n"
            "    fn name() -> i32 { return self.x; }\n"
            "}\n"
            "enum Shape { Empty, Circle(i32), Rect(i32, i32) }\n"
            "fn helper(alpha: i32) -> i32 { return alpha; }\n"
            "fn main(p: Point, s: Shape) -> i32 {\n"
            "    i32 added = 1;\n"
            "    Shape t = Shape::Empty;\n"
            "    if t == Shape::Empty { return 0; }\n"
            "    /* \U0001F600 */ return helper(p.x) + added;\n"
            "}\n"
        )
        client.notify(
            "textDocument/didOpen",
            {
                "textDocument": {
                    "uri": uri,
                    "languageId": "lore",
                    "version": 1,
                    "text": text,
                }
            },
        )
        msg = client.read_message()
        assert msg["method"] == "textDocument/publishDiagnostics", msg

        def complete(line, char):
            return client.request(
                "textDocument/completion",
                {
                    "textDocument": {"uri": uri},
                    "position": {"line": line, "character": char},
                },
            )

        # Top-level context stays complete and prefix-free.
        resp = complete(0, 0)
        assert resp["result"]["isIncomplete"] is False, resp
        top_items = {it["label"]: it for it in resp["result"]["items"]}
        for label in ("Point", "Shape", "helper", "main", "fn"):
            assert label in top_items, label

        # Typed prefix filters labels and marks the list incomplete.
        line, char = position_of(text, "added", occurrence=1)
        resp = complete(line, char + 2)
        result = resp["result"]
        assert result["isIncomplete"] is True, result
        labels = [it["label"] for it in result["items"]]
        assert labels, labels
        assert all(lab.startswith("ad") for lab in labels), labels
        assert "added" in labels, labels
        assert "ad" not in labels, labels
        assert labels == sorted(labels) and len(labels) == len(set(labels))

        # Prefix matching uses UTF-16 columns after an emoji comment.
        line, char = position_of(text, "helper(p.x)")
        resp = complete(line, char + 3)
        result = resp["result"]
        labels = [it["label"] for it in result["items"]]
        assert labels and all(lab.startswith("hel") for lab in labels), labels
        assert "helper" in labels, labels

        # Type positions prefer type names and builtin types, not values or
        # keywords unrelated to types.
        line, char = position_of(text, "alpha: i32")
        char += len("alpha: ")
        resp = complete(line, char)
        result = resp["result"]
        assert result["isIncomplete"] is True, result
        tlabels = {it["label"] for it in result["items"]}
        for label in ("Point", "Shape", "Named", "i32", "fn", "mut"):
            assert label in tlabels, (label, sorted(tlabels))
        for label in ("helper", "main", "alpha", "added", "return"):
            assert label not in tlabels, (label, sorted(tlabels))

        # Member access after `.` resolves the receiver's struct type and
        # includes fields and impl methods, plus resolve documentation.
        line, char = position_of(text, "p.x")
        resp = complete(line, char + 2)
        result = resp["result"]
        mitems = {it["label"]: it for it in result["items"]}
        assert set(mitems) == {"x", "y", "name"}, mitems
        assert mitems["x"]["kind"] == 5, mitems["x"]
        assert "x: i32" in mitems["x"]["detail"], mitems["x"]
        assert mitems["name"]["kind"] == 2, mitems["name"]
        resolved = client.request("completionItem/resolve", mitems["x"])
        doc_item = resolved["result"]
        assert doc_item["documentation"]["kind"] == "markdown", doc_item
        assert "field x: i32" in doc_item["documentation"]["value"], doc_item
        resolved_name = client.request(
            "completionItem/resolve", mitems["name"]
        )["result"]
        assert "fn name" in resolved_name["documentation"]["value"], (
            resolved_name
        )
        # Resolve is deterministic and read-only.
        assert client.request("completionItem/resolve", mitems["x"])[
            "result"
        ] == doc_item
        resp = complete(line, char + 2)
        assert {it["label"] for it in resp["result"]["items"]} == {
            "x",
            "y",
            "name",
        }

        # Enum path completion after `::` offers variants, filtered by prefix.
        line, char = position_of(text, "Shape::Empty", occurrence=1)
        resp = complete(line, char + len("Shape::"))
        vitems = {it["label"]: it for it in resp["result"]["items"]}
        assert set(vitems) == {"Empty", "Circle", "Rect"}, vitems
        assert all(it["kind"] == 20 for it in vitems.values()), vitems
        assert "Shape::Circle(i32)" in vitems["Circle"]["detail"], vitems
        resolved_v = client.request(
            "completionItem/resolve", vitems["Circle"]
        )["result"]
        assert "Shape::Circle(i32)" in resolved_v["documentation"]["value"], (
            resolved_v
        )
        resp = complete(line, char + len("Shape::E"))
        vlabels = [it["label"] for it in resp["result"]["items"]]
        assert vlabels == ["Empty"], vlabels

        # Import paths offer module names from indexed files only.
        lib_path = os.path.join(workdir, "libmod.lore")
        with open(lib_path, "w", encoding="utf-8") as f:
            f.write(
                "pub fn exported() -> i32 { return 1; }\n"
                "pub struct Widget { w: i32 }\n"
            )
        lib_uri = "file://" + lib_path
        main_uri = "file://" + os.path.join(workdir, "mainmod.lore")
        main_text = (
            "import libmod;\n"
            "fn run(w: Widget) -> i32 {\n"
            "    return w.w + exported();\n"
            "}\n"
        )
        client.notify(
            "textDocument/didOpen",
            {
                "textDocument": {
                    "uri": main_uri,
                    "languageId": "lore",
                    "version": 1,
                    "text": main_text,
                }
            },
        )
        msg = client.read_message()
        assert msg["method"] == "textDocument/publishDiagnostics", msg
        resp = client.request(
            "textDocument/completion",
            {
                "textDocument": {"uri": main_uri},
                "position": {"line": 0, "character": len("import ")},
            },
        )
        iresult = resp["result"]
        assert iresult["isIncomplete"] is True, iresult
        iitems = {it["label"]: it for it in iresult["items"]}
        assert "libmod" in iitems and iitems["libmod"]["kind"] == 9, iitems
        assert iitems["libmod"]["detail"] == "module", iitems["libmod"]
        assert "fn" not in iitems, iitems

        # Cross-file struct members and resolve work with the declaring URI.
        wline, wchar = position_of(main_text, "w.w")
        resp = client.request(
            "textDocument/completion",
            {
                "textDocument": {"uri": main_uri},
                "position": {"line": wline, "character": wchar + 2},
            },
        )["result"]
        witems = {it["label"]: it for it in resp["items"]}
        assert set(witems) == {"w"}, witems
        assert witems["w"]["data"]["uri"] == lib_uri, witems["w"]
        resolved_w = client.request(
            "completionItem/resolve", witems["w"]
        )["result"]
        assert "field w: i32" in resolved_w["documentation"]["value"], (
            resolved_w
        )

        # Resolution updates from current open-buffer content.
        updated = text.replace("fn name() -> i32 { return self.x; }",
                               "fn name() -> i32 { return self.y; }")
        client.notify(
            "textDocument/didChange",
            {
                "textDocument": {"uri": uri, "version": 2},
                "contentChanges": [{"text": updated}],
            },
        )
        msg = client.read_message()
        assert msg["method"] == "textDocument/publishDiagnostics", msg
        resolved_name2 = client.request(
            "completionItem/resolve", mitems["name"]
        )["result"]
        assert resolved_name2["documentation"]["value"] == (
            resolved_name["documentation"]["value"]
        ), resolved_name2

        # Malformed params fail with -32602; unknown docs stay empty.
        for bad_params in (
            {},
            {"textDocument": {"uri": uri}},
            {"position": {"line": 0, "character": 0}},
            {"textDocument": {"uri": uri}, "position": {"line": -1,
                                                        "character": 0}},
            {"textDocument": {"uri": uri}, "position": {"line": 0}},
        ):
            resp = client.request("textDocument/completion", bad_params)
            assert resp["error"]["code"] == -32602, (bad_params, resp)
        resp = client.request(
            "textDocument/completion",
            {
                "textDocument": {"uri": "file:///missing_ctx.lore"},
                "position": {"line": 0, "character": 0},
            },
        )
        assert resp["result"] == {"isIncomplete": False, "items": []}, resp

        client.request("shutdown")
        client.notify("exit")
        assert client.wait() == 0
    finally:
        client.close()
        shutil.rmtree(workdir, ignore_errors=True)


def test_cancellation_tracing_config(binary):
    client = Client([binary])
    uri = "file:///trace.lore"
    try:
        resp = client.request(
            "initialize",
            {"rootUri": None, "capabilities": {}},
        )
        assert "error" not in resp, resp
        client.notify("initialized", {})
        text = "fn main() -> i32 {\n    return 0;\n}\n"
        client.notify(
            "textDocument/didOpen",
            {
                "textDocument": {
                    "uri": uri,
                    "languageId": "lore",
                    "version": 1,
                    "text": text,
                }
            },
        )
        msg = client.read_message()
        assert msg["method"] == "textDocument/publishDiagnostics", msg

        # Cancellation notifications are silent, including malformed params,
        # and never alter subsequent results.
        params = {"textDocument": {"uri": uri}}
        before = client.request(
            "textDocument/semanticTokens/full", params
        )["result"]
        for cancel in (
            {"id": 12345},
            {"id": "req-1"},
            {},
            None,
            {"id": {"bad": True}},
            {"id": None},
        ):
            if cancel is None:
                client.notify("$/cancelRequest")
            else:
                client.notify("$/cancelRequest", cancel)
        after = client.request(
            "textDocument/semanticTokens/full", params
        )["result"]
        assert after == before, (after, before)
        resp = client.request("$/cancelRequest", {"id": 9})
        assert resp["error"]["code"] == -32601, resp

        def traced_request(method, rparams, want_verbose):
            rid = client.next_id
            client.next_id += 1
            client.send(
                {
                    "jsonrpc": "2.0",
                    "id": rid,
                    "method": method,
                    "params": rparams,
                }
            )
            log = client.read_message()
            assert log.get("method") == "$/logTrace", log
            assert log["params"]["message"].startswith("lsp request "), log
            assert method in log["params"]["message"], log
            if want_verbose:
                assert "verbose" in log["params"], log
                assert isinstance(log["params"]["verbose"], str), log
            else:
                assert "verbose" not in log["params"], log
            response = client.read_message()
            assert response.get("id") == rid, response
            return log, response

        # $/setTrace messages: one deterministic logTrace before the response.
        client.notify("$/setTrace", {"value": "messages"})
        log, response = traced_request(
            "textDocument/semanticTokens/full", params, False
        )
        assert response["result"] == before, response
        log2, _ = traced_request(
            "textDocument/semanticTokens/full", params, False
        )
        assert log2 == log, (log2, log)

        # Switching to verbose traces the setTrace notification itself with
        # the old level, then subsequent requests include params.
        client.notify("$/setTrace", {"value": "verbose"})
        set_log = client.read_message()
        assert set_log["method"] == "$/logTrace", set_log
        assert "notification $/setTrace" in set_log["params"]["message"], set_log
        log_v, _ = traced_request(
            "workspace/symbol", {"query": "main"}, True
        )
        assert log_v["params"]["verbose"].find("main") >= 0, log_v

        # Turning trace off logs the request using the previous verbose level
        # and then suppresses all further trace notifications.
        client.notify("$/setTrace", {"value": "off"})
        off_log = client.read_message()
        assert off_log["method"] == "$/logTrace", off_log
        resp = client.request("workspace/symbol", {"query": "main"})
        assert resp["result"], resp

        # Malformed $/setTrace values are ignored without output or errors.
        client.notify("$/setTrace", {"value": "bogus"})
        client.notify("$/setTrace", {"value": 1})
        client.notify("$/setTrace", {})
        resp = client.request("workspace/symbol", {"query": "main"})
        assert resp["result"], resp

        # workspace/didChangeConfiguration supports settings.lang.trace and
        # settings.trace deterministically.
        client.notify(
            "workspace/didChangeConfiguration",
            {"settings": {"lang": {"trace": "messages"}}},
        )
        log_c, _ = traced_request("workspace/symbol", {"query": "main"}, False)
        assert "request workspace/symbol" in log_c["params"]["message"], log_c
        client.notify(
            "workspace/didChangeConfiguration",
            {"settings": {"lang": {"trace": "off"}}},
        )
        cfg_off = client.read_message()
        assert cfg_off["method"] == "$/logTrace", cfg_off
        resp = client.request("workspace/symbol", {"query": "main"})
        assert resp["result"], resp
        client.notify(
            "workspace/didChangeConfiguration",
            {"settings": {"trace": "messages"}},
        )
        log_s, _ = traced_request("workspace/symbol", {"query": "main"}, False)
        assert "workspace/symbol" in log_s["params"]["message"], log_s
        client.notify(
            "workspace/didChangeConfiguration",
            {"settings": {"trace": "off"}},
        )
        cfg_off2 = client.read_message()
        assert cfg_off2["method"] == "$/logTrace", cfg_off2
        resp = client.request("workspace/symbol", {"query": "main"})
        assert resp["result"], resp
        # Malformed configuration leaves trace off and emits no response.
        client.notify("workspace/didChangeConfiguration", {})
        client.notify(
            "workspace/didChangeConfiguration",
            {"settings": {"lang": {"trace": 4}}},
        )
        resp = client.request("workspace/symbol", {"query": "main"})
        assert resp["result"], resp

        client.request("shutdown")
        client.notify("exit")
        assert client.wait() == 0
    finally:
        client.close()

    # initialize trace setting affects subsequent messages.
    client2 = Client([binary])
    try:
        resp = client2.request(
            "initialize",
            {"capabilities": {}, "trace": "verbose"},
        )
        assert "error" not in resp, resp
        client2.notify("initialized", {})
        log = client2.read_message()
        assert log["method"] == "$/logTrace", log
        assert "notification initialized" in log["params"]["message"], log
        assert "verbose" in log["params"], log
        rid = client2.next_id
        client2.next_id += 1
        client2.send(
            {
                "jsonrpc": "2.0",
                "id": rid,
                "method": "workspace/symbol",
                "params": {"query": ""},
            }
        )
        log2 = client2.read_message()
        assert log2["method"] == "$/logTrace", log2
        resp2 = client2.read_message()
        assert resp2["id"] == rid and resp2["result"] == [], resp2
        client2.notify("$/setTrace", {"value": "off"})
        off_log = client2.read_message()
        assert off_log["method"] == "$/logTrace", off_log
        client2.request("shutdown")
        client2.notify("exit")
        assert client2.wait() == 0
    finally:
        client2.close()



def test_self_assignment_code_action_and_cache_budget(binary):
    workdir = tempfile.mkdtemp(prefix="lang_lsp_budget_")
    cache_dir = os.path.join(workdir, "cache")
    env = dict(os.environ)
    env["LANG_LSP_CACHE"] = cache_dir
    env["LANG_CACHE_MAX_BYTES"] = "1"
    uri = "file:///self_action.lore"
    text = (
        "fn main() -> i32 {\n"
        "    i32 x = 5;\n"
        "    x = x;\n"
        "    return x;\n"
        "}\n"
    )
    client = Client([binary], env=env)
    try:
        client.request(
            "initialize",
            {"rootUri": "file://" + workdir, "capabilities": {}},
        )
        client.notify("initialized", {})
        client.notify(
            "textDocument/didOpen",
            {
                "textDocument": {
                    "uri": uri,
                    "languageId": "lore",
                    "version": 1,
                    "text": text,
                }
            },
        )
        msg = client.read_message()
        diags = msg["params"]["diagnostics"]
        assert [d["code"] for d in diags] == ["W0107"], diags
        line, char = position_of(text, "x = x")
        resp = client.request(
            "textDocument/codeAction",
            {
                "textDocument": {"uri": uri},
                "range": {
                    "start": {"line": line, "character": char},
                    "end": {"line": line, "character": char + 5},
                },
                "context": {"diagnostics": diags, "only": ["quickfix"]},
            },
        )
        actions = resp["result"]
        assert len(actions) == 1 and actions[0]["kind"] == "quickfix", actions
        assert actions[0]["title"] == "Remove self-assignment", actions
        edit = actions[0]["edit"]["changes"][uri][0]
        fixed = apply_text_edit(text, edit)
        assert "x = x;" not in fixed and "return x;" in fixed, fixed
        # Open two disk-backed workspace files; tiny cache budget evicts the
        # older summary file while results stay correct and deterministic.
        paths = []
        for name, fn in (("liba", "alpha"), ("libb", "beta")):
            path = os.path.join(workdir, name + ".lore")
            with open(path, "w", encoding="utf-8") as f:
                f.write("pub fn %s() -> i32 { return 1; }\n" % fn)
            paths.append(path)
        for path, fn in ((paths[0], "alpha"), (paths[1], "beta")):
            lib_uri = "file://" + path
            client.notify(
                "textDocument/didOpen",
                {
                    "textDocument": {
                        "uri": lib_uri,
                        "languageId": "lore",
                        "version": 1,
                        "text": "pub fn %s() -> i32 { return 1; }\n" % fn,
                    }
                },
            )
            msg = client.read_message()
            assert msg["method"] == "textDocument/publishDiagnostics", msg
        sym_a = client.request("workspace/symbol", {"query": "alpha"})["result"]
        sym_b = client.request("workspace/symbol", {"query": "beta"})["result"]
        assert any(s["name"] == "alpha" for s in sym_a), sym_a
        assert any(s["name"] == "beta" for s in sym_b), sym_b
        # Repeated requests remain deterministic after budget eviction.
        assert client.request(
            "workspace/symbol", {"query": "alpha"}
        )["result"] == sym_a
        assert client.request(
            "workspace/symbol", {"query": "beta"}
        )["result"] == sym_b
        summaries = [
            f for f in os.listdir(cache_dir) if f.endswith(".summary")
        ]
        assert len(summaries) <= 1, summaries
        client.request("shutdown")
        client.notify("exit")
        assert client.wait() == 0
    finally:
        client.close()
        shutil.rmtree(workdir, ignore_errors=True)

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
            test_incremental_sync,
            test_diagnostics_warnings,
            test_cross_file_index,
            test_import_forms_index,
            test_references_and_rename,
            test_cross_file_references_rename,
            test_semantic_tokens,
            test_semantic_tokens_delta,
            test_completion_context,
            test_cancellation_tracing_config,
            test_signature_help,
            test_signature_help_cross_file,
            test_code_actions,
            test_lint_cross_module_code_actions,
            test_lint_imported_overlay_and_cast,
            test_semantic_tokens_range,
            test_completion_resolve,
            test_completion_resolve_cross_file,
            test_async_concurrent_requests,
            test_async_cancellation_race,
            test_background_priority_and_idle,
            test_workspace_resync_respects_overlays,
            test_cache_invalidation_and_overlays,
            test_cache_disk_edits_rename_delete_restart,
            test_query_graph_persistence_and_corruption,
            test_self_assignment_code_action_and_cache_budget,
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
