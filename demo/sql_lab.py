#!/usr/bin/env python3
"""Serve the local web demo using only the Python standard library."""

import argparse
import json
import subprocess
from http.server import BaseHTTPRequestHandler, HTTPServer
from pathlib import Path
from urllib.parse import urlparse

STATIC = Path(__file__).resolve().parent / "web"
CONTENT_TYPES = {".html": "text/html", ".css": "text/css", ".js": "text/javascript",
                 ".sql": "text/plain"}
MAX_REQUEST_BYTES = 262144
MAX_SQL_BYTES = 65536


class Trace:
    """Run vrdb_sql_trace once per request; each run reopens the database from disk."""

    def __init__(self, executable, database):
        self.executable = executable
        self.database = database

    def catalog(self):
        return self._run(["--catalog"])

    def execute(self, sql):
        return self._run([], sql)

    def _run(self, options, sql=None):
        command = [str(self.executable), str(self.database), *options]
        process = subprocess.run(command, input=sql, text=True, capture_output=True, timeout=30)
        # Exit status 1 is a reported SQL failure that still carries a JSON trace.
        if process.returncode not in (0, 1):
            raise RuntimeError("The database process failed: " + process.stderr.strip())
        return json.loads(process.stdout)


class Handler(BaseHTTPRequestHandler):
    trace = None
    assets = {}

    def send_body(self, status, body, content_type):
        self.send_response(status)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.send_header("X-Content-Type-Options", "nosniff")
        self.end_headers()
        self.wfile.write(body)

    def send_json(self, status, value):
        self.send_body(status, json.dumps(value, ensure_ascii=True).encode(), "application/json")

    def do_GET(self):
        path = urlparse(self.path).path
        if path == "/api/catalog":
            try:
                self.send_json(200, {**self.trace.catalog(), "database": str(self.trace.database)})
            except (OSError, ValueError, RuntimeError, subprocess.TimeoutExpired) as error:
                self.send_json(500, {"ok": False, "error": str(error)})
        elif path in self.assets:
            asset = self.assets[path]
            self.send_body(200, asset.read_bytes(), CONTENT_TYPES[asset.suffix] + "; charset=utf-8")
        else:
            self.send_error(404)

    def do_POST(self):
        if self.path != "/api/execute":
            self.send_error(404)
            return
        # Accept writes only from this loopback page, never from another origin.
        origin = self.headers.get("Origin")
        if origin and origin != "http://" + self.headers.get("Host", ""):
            self.send_json(403, {"ok": False, "error": "Cross-origin requests are not supported"})
            return
        try:
            length = int(self.headers.get("Content-Length", "0"))
            if not 0 < length <= MAX_REQUEST_BYTES:
                raise ValueError(f"Request must be between 1 and {MAX_REQUEST_BYTES} bytes")
            body = json.loads(self.rfile.read(length))
            sql = body.get("sql") if isinstance(body, dict) else None
            if not isinstance(sql, str) or not sql.strip() or len(sql.encode()) > MAX_SQL_BYTES:
                raise ValueError("Provide one SQL statement of at most 64 KiB")
            self.send_json(200, self.trace.execute(sql))
        except (ValueError, UnicodeError) as error:
            self.send_json(400, {"ok": False, "error": str(error)})
        except (OSError, RuntimeError, subprocess.TimeoutExpired) as error:
            self.send_json(500, {"ok": False, "error": str(error)})


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--trace", type=Path, default=Path("build-demo/vrdb_sql_trace"))
    parser.add_argument("--database", type=Path, default=Path("data/sql_lab"))
    parser.add_argument("--port", type=int, default=8080)
    args = parser.parse_args()
    executable = args.trace.resolve()
    if not executable.is_file():
        parser.error("Build the demo first: cmake -S demo -B build-demo && cmake --build build-demo")

    Handler.trace = Trace(executable, args.database.resolve())
    Handler.assets = {"/" + asset.name: asset for asset in STATIC.iterdir()
                      if asset.suffix in CONTENT_TYPES}
    Handler.assets["/"] = STATIC / "index.html"

    # HTTPServer handles one request at a time, so file mutations never overlap.
    server = HTTPServer(("127.0.0.1", args.port), Handler)
    print(f"Demo: http://127.0.0.1:{server.server_port}", flush=True)
    print(f"Database: {Handler.trace.database}", flush=True)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        server.server_close()


if __name__ == "__main__":
    main()
