#!/usr/bin/env python3
#
# Copyright (c) 2026-present, the Ladybird developers.
#
# SPDX-License-Identifier: BSD-2-Clause

import os
import sqlite3
import subprocess
import sys
import tempfile
import threading
from collections import Counter
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path


FAVICON = "data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mP8z8DwHwAFBQIAX8jx0gAAAABJRU5ErkJggg=="


class ClearFailurePageHandler(BaseHTTPRequestHandler):
    def do_GET(self):
        self.server.requests.append(self.path)
        if self.path != "/clear":
            self.send_response(404)
            self.send_header("Content-Length", "0")
            self.end_headers()
            return
        body = f"<!doctype html><meta charset=utf-8><link rel=icon href='{FAVICON}'><title>Clear failure fixture</title><p>Regular fallback page</p>".encode()
        self.send_response(200)
        self.send_header("Content-Type", "text/html; charset=utf-8")
        self.send_header("Cache-Control", "no-store")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, format, *args):
        pass


def logical_database_state(path):
    with sqlite3.connect(path) as database:
        return (
            database.execute("SELECT store, version FROM SchemaVersions ORDER BY store").fetchall(),
            database.execute("SELECT key, value FROM FixtureSentinel ORDER BY key").fetchall(),
            database.execute("SELECT type, name, sql FROM sqlite_master WHERE name NOT LIKE 'sqlite_%' ORDER BY type, name").fetchall(),
        )


def main():
    if len(sys.argv) != 2:
        raise SystemExit(f"Usage: {Path(sys.argv[0]).name} TEST_BROWSER_WINDOW_HIBERNATION")

    server = ThreadingHTTPServer(("127.0.0.1", 0), ClearFailurePageHandler)
    server.daemon_threads = True
    server.requests = []
    threading.Thread(target=server.serve_forever, daemon=True).start()

    try:
        with tempfile.TemporaryDirectory(prefix="ladybird-clear-failure-") as temporary_directory:
            profile = Path(temporary_directory) / "profile"
            data_directory = profile / "data"
            data_directory.mkdir(parents=True)
            sessions_database = data_directory / "Sessions.db"
            with sqlite3.connect(sessions_database) as database:
                database.executescript("""
                    CREATE TABLE SchemaVersions (store TEXT PRIMARY KEY, version INTEGER NOT NULL);
                    INSERT INTO SchemaVersions (store, version) VALUES ('Sessions', 2147483647);
                    CREATE TABLE FixtureSentinel (key TEXT PRIMARY KEY, value TEXT NOT NULL);
                    INSERT INTO FixtureSentinel (key, value) VALUES ('keep', 'unsupported-session-store-preimage');
                """)
            original_database_state = logical_database_state(sessions_database)

            environment = os.environ.copy()
            environment["QT_QPA_PLATFORM"] = os.environ.get("LADYBIRD_CLEAR_FAILURE_QPA_PLATFORM", "offscreen")
            environment["LADYBIRD_HIBERNATION_BASE_URL"] = f"http://127.0.0.1:{server.server_port}"
            environment["LADYBIRD_HIBERNATION_SECONDARY_BASE_URL"] = f"http://localhost:{server.server_port}"
            environment["LADYBIRD_HIBERNATION_EXPECT_TRANSIENT_FALLBACK"] = "1"
            environment["LADYBIRD_HIBERNATION_EXPECT_CLEAR_FAILURE"] = "1"
            environment.pop("LADYBIRD_HIBERNATION_EXPECT_PENDING_FALLBACK", None)

            process = subprocess.run(
                [sys.argv[1], f"--profile-path={profile}"],
                env=environment,
                capture_output=True,
                text=True,
                timeout=60,
            )
            if process.stdout:
                print(process.stdout, end="")
            if process.stderr:
                print(process.stderr, file=sys.stderr, end="")
            assert process.returncode == 0, f"clear-failure Qt fixture exited {process.returncode}"
            assert "PASS: regular Qt transient fallback rejects site-data clear through the real settings UI, preserves live storage, and keeps one retry available." in process.stdout
            assert Counter(server.requests) == Counter({"/clear": 1}), f"live page reloaded or unexpected loopback requests occurred: {dict(Counter(server.requests))}"
            assert logical_database_state(sessions_database) == original_database_state, "clear-failure run modified the unsupported Sessions schema or fixture sentinel"
            print(f"PASS: rejected site-data clear preserved logical database contents on Qt platform {environment['QT_QPA_PLATFORM']}")
    finally:
        server.shutdown()
        server.server_close()


if __name__ == "__main__":
    main()
