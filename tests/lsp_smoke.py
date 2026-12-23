#!/usr/bin/env python3
"""Standalone LSP smoke test for the Rime language server.

Speaks LSP's framed protocol (Content-Length header + JSON body) over the
server's stdin/stdout: initialize, initialized, didOpen (a file with a
deliberate error), documentSymbol, shutdown and exit.

Usage: python3 tests/lsp_smoke.py [path-to-rime]
"""
import json
import subprocess
import sys

RIME = sys.argv[1] if len(sys.argv) > 1 else "./build/rime"

SRC = """fn main() -> i32 {
    let x: i32 = 1;
    return undefined_var;
}
"""


class Lsp:
    def __init__(self, cmd):
        self.proc = subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE)
        self.next_id = 1

    def send(self, payload):
        data = json.dumps(payload).encode()
        self.proc.stdin.write(b"Content-Length: %d\r\n\r\n" % len(data) + data)
        self.proc.stdin.flush()

    def request(self, method, params):
        rid = self.next_id
        self.next_id += 1
        self.send({"jsonrpc": "2.0", "id": rid, "method": method, "params": params})
        return rid

    def notify(self, method, params):
        self.send({"jsonrpc": "2.0", "method": method, "params": params})

    def recv(self):
        length = None
        while True:
            line = self.proc.stdout.readline()
            if not line:
                return None
            line = line.rstrip(b"\r\n")
            if not line:
                break
            if line.lower().startswith(b"content-length:"):
                length = int(line.split(b":", 1)[1])
        if length is None:
            return None
        return json.loads(self.proc.stdout.read(length))

    def wait_response(self, rid):
        while True:
            msg = self.recv()
            if msg is None or ("id" in msg and msg["id"] == rid):
                return msg

    def wait_diagnostics(self):
        while True:
            msg = self.recv()
            if msg is None:
                return None
            if msg.get("method") == "textDocument/publishDiagnostics":
                return msg


def main():
    lsp = Lsp([RIME, "lsp"])
    failures = []

    rid = lsp.request("initialize", {"processId": None, "rootUri": None, "capabilities": {}})
    init = lsp.wait_response(rid)
    caps = (init or {}).get("result", {}).get("capabilities", {})
    if not caps:
        failures.append("initialize returned no capabilities")
    lsp.notify("initialized", {})

    uri = "file:///tmp/smoke.rime"
    lsp.notify("textDocument/didOpen", {
        "textDocument": {"uri": uri, "languageId": "rime", "version": 1, "text": SRC}
    })
    diags = lsp.wait_diagnostics()
    problems = (diags or {}).get("params", {}).get("diagnostics", [])
    if not problems:
        failures.append("didOpen produced no diagnostics for undefined_var")

    rid = lsp.request("textDocument/documentSymbol", {"textDocument": {"uri": uri}})
    syms = lsp.wait_response(rid)
    if not (syms or {}).get("result"):
        failures.append("documentSymbol returned no symbols")

    rid = lsp.request("shutdown", None)
    lsp.wait_response(rid)
    lsp.notify("exit", None)
    try:
        lsp.proc.wait(timeout=5)
    except subprocess.TimeoutExpired:
        failures.append("server did not exit after exit notification")
        lsp.proc.kill()

    if failures:
        for f in failures:
            print("FAIL:", f)
        return 1
    print("OK: LSP smoke test passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
