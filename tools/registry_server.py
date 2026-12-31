#!/usr/bin/env python3
"""Reference hosted registry for Rime packages.

Serves:
  GET/HEAD <root>/<package>/index
  GET/HEAD <root>/<package>/<version>.tar.gz
  PUT      <root>/<package>/<version>.tar.gz  (requires Authorization: Bearer <token>)
  PUT      <root>/<package>/index             (requires Authorization: Bearer <token>)

Usage:
  python3 tools/registry_server.py <root_dir> [--host 127.0.0.1] [--port 8080] [--token TOKEN]
"""

import argparse
import os
import pathlib
import sys
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import unquote, urlsplit


def main() -> int:
    parser = argparse.ArgumentParser(description="Reference Rime package registry server")
    parser.add_argument("root", help="directory used to store packages")
    parser.add_argument("--host", default="127.0.0.1")
    parser.add_argument("--port", type=int, default=8080)
    parser.add_argument(
        "--token",
        default=os.environ.get("RIME_REGISTRY_TOKEN", ""),
        help="Bearer token required for PUT requests (default: RIME_REGISTRY_TOKEN)",
    )
    args = parser.parse_args()

    root = pathlib.Path(args.root).resolve()
    root.mkdir(parents=True, exist_ok=True)
    token = args.token

    class Handler(BaseHTTPRequestHandler):
        server_version = "RimeRegistry/1.0"

        def log_message(self, fmt, *margs):
            sys.stderr.write("registry: " + (fmt % margs) + "\n")

        def _target(self):
            path = unquote(urlsplit(self.path).path).lstrip("/")
            parts = [p for p in path.split("/") if p not in ("", ".")]
            if not parts or any(p == ".." for p in parts):
                return None
            return root.joinpath(*parts)

        def _check_auth(self) -> bool:
            if not token:
                return True
            return self.headers.get("Authorization", "") == "Bearer " + token

        def do_GET(self):
            target = self._target()
            if target is None or not target.is_file():
                self.send_error(404)
                return
            data = target.read_bytes()
            self.send_response(200)
            self.send_header("Content-Type", "application/octet-stream")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)

        def do_HEAD(self):
            target = self._target()
            if target is None or not target.is_file():
                self.send_error(404)
                return
            data_len = target.stat().st_size
            self.send_response(200)
            self.send_header("Content-Type", "application/octet-stream")
            self.send_header("Content-Length", str(data_len))
            self.end_headers()

        def do_PUT(self):
            if not self._check_auth():
                self.send_error(401, "unauthorized")
                return
            target = self._target()
            if target is None:
                self.send_error(400, "invalid path")
                return
            if not (target.name == "index" or target.name.endswith(".tar.gz")):
                self.send_error(400, "only package tarballs and index files may be published")
                return
            try:
                length = int(self.headers.get("Content-Length", "0"))
            except ValueError:
                self.send_error(400, "invalid Content-Length")
                return
            data = self.rfile.read(length)
            target.parent.mkdir(parents=True, exist_ok=True)
            tmp = target.with_name(target.name + ".tmp")
            tmp.write_bytes(data)
            os.replace(tmp, target)
            self.send_response(201)
            self.send_header("Content-Length", "0")
            self.end_headers()

    server = ThreadingHTTPServer((args.host, args.port), Handler)
    print(f"listening on {server.server_address[0]}:{server.server_address[1]}", flush=True)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        server.server_close()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
