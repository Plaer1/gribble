#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Run with python3 Loopback.py path/to/libtest.so (GRIBBLE_TORRENT_LOOPBACK).
Requires python-libtorrent for its bencode codec only. No public peers or trackers.
"""
import ctypes as c
import json
import socket
import sys
import threading
import time
from contextlib import ExitStack, contextmanager
from hashlib import sha1, sha256
from http.server import BaseHTTPRequestHandler, HTTPServer
from pathlib import Path
from socketserver import StreamRequestHandler, ThreadingTCPServer
from struct import pack, unpack
from tempfile import TemporaryDirectory
from urllib.parse import quote, unquote_to_bytes, urlsplit

from libtorrent import bdecode, bencode


HOST = "127.0.0.1"
BLOCK = 16384
PIECE = BLOCK * 2
PAYLOAD = bytes(range(256)) * 1023 + b"Gribble short tail"
PREFS = {"torrentDHT": False, "torrentPEX": False, "torrentLSD": False, "torrentIPv4Only": True}


def hashes(data, block, digest):
    return b"".join(digest(data[i:i + block]).digest() for i in range(0, len(data), block))


# A full 16-leaf tree makes the complete piece layer verifiable without uncle hashes.
LAYER = hashes(hashes(PAYLOAD, BLOCK, sha256), 64, sha256)
ROOT = hashes(hashes(hashes(LAYER, 64, sha256), 64, sha256), 64, sha256)


class Seed(StreamRequestHandler):
    """Independent BEP 3/9/10/52 peer serving a single payload, including metadata."""
    def handle(self):
        self.connection.settimeout(6)
        try:
            self.serve()
        except (ConnectionError, TimeoutError):
            pass  # The preview session disconnects before starting the download.

    def send(self, kind, data=b""):
        self.wfile.write(pack(">IB", len(data) + 1, kind) + data)

    def serve(self):
        hello = self.rfile.read(68)
        if not hello.startswith(b"\x13BitTorrent protocol"):
            return  # Retry plaintext after a protocol encryption probe.
        info = self.server.info
        if hello[28:48] not in self.server.swarms:
            raise AssertionError("unexpected swarm")
        self.wfile.write(hello[:20] + bytes.fromhex("0000000000100000") + hello[28:48] + b"-GB0001-123456789012")
        self.send(5, self.server.bitfield)
        self.send(20, b"\0" + bencode({b"m": {b"ut_metadata": 1}, b"metadata_size": len(info)}))
        self.send(1)
        while header := self.rfile.read(4):
            size, = unpack(">I", header)
            if not size:
                continue
            assert size <= 65536
            message = self.rfile.read(size)
            if message[:2] == b"\x14\0":
                metadata_id = bdecode(message[2:])[b"m"][b"ut_metadata"]
            elif message[:2] == b"\x14\1":
                self.server.events.add("metadata")
                reply = {b"msg_type": 1, b"piece": 0, b"total_size": len(info)}
                self.send(20, bytes([metadata_id]) + bencode(reply) + info)
            elif message[0] == 21:
                self.server.events.add("hashes")
                assert message[1:33] == ROOT
                assert unpack(">IIII", message[33:])[:3] == (1, 0, 8)
                if self.server.fault == "reject":
                    self.send(23, message[1:])
                elif self.server.fault == "corrupt":
                    self.send(22, message[1:] + bytes(len(LAYER)))
                else:
                    self.send(22, message[1:] + LAYER)
            elif message[0] == 6:
                self.server.events.add("payload")
                piece, offset, length = unpack(">III", message[1:])
                pos = piece * PIECE + offset
                block = PAYLOAD[pos:pos + length]
                # A peer may recover from hash rejection by verifying the whole file.
                # Supply bad data too, so the root can never legitimately match.
                self.send(7, message[1:9] + (bytes(len(block)) if self.server.fault else block))


class Tracker(BaseHTTPRequestHandler):
    def do_GET(self):
        query = dict(s.split("=", 1) for s in urlsplit(self.path).query.split("&"))
        assert unquote_to_bytes(query["info_hash"].replace("+", " ")) in self.server.peer.swarms
        peer = socket.inet_aton(HOST) + pack(">H", self.server.peer.server_address[1])
        body = bencode({b"interval": 60, b"peers": peer})
        self.send_response(200)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, *_):
        pass


@contextmanager
def serving(server):
    with server:
        # socketserver normally just prints handler failures in the background.
        errors = []
        server.handle_error = lambda *_: errors.append(sys.exc_info()[1])
        thread = threading.Thread(target=server.serve_forever, args=(0.05,))
        thread.start()
        try:
            yield server
        finally:
            server.shutdown()
            thread.join()
    if errors:
        raise errors[0]


@contextmanager
def engine(lib):
    instance = lib.gribble_torrent_create()
    assert instance

    def call(op, **args):
        request = json.dumps(dict(op=op, id="fixture", **args)).encode()
        result = lib.gribble_torrent_request(instance, request)
        assert result
        try:
            response = json.loads(c.string_at(result))
        finally:
            lib.gribble_torrent_free(result)
        assert not response.get("error") or (op == "status" and response.get("state") == "failed"), (op, response)
        return response

    try:
        yield call
    finally:
        lib.gribble_torrent_destroy(instance)


def wait(call, state):
    deadline = time.monotonic() + 15
    while True:
        result = call("status", details=True)
        if result.get("state") == state:
            return result
        assert time.monotonic() < deadline and result.get("state") != "failed", (state, result)
        time.sleep(0.05)


def request_seed_block(port, identity, *, allowed=True):
    # A second peer must actually receive the data before ratio shutdown.
    with socket.create_connection((HOST, port), timeout=8) as peer:
        with peer.makefile("rb") as stream:
            peer.sendall(b"\x13BitTorrent protocol" + bytes(8) + identity + b"-GB0002-123456789012")
            assert stream.read(68)[28:48] == identity
            requested = False
            peer.sendall(pack(">IBB", 2, 5, 0) + pack(">IB", 1, 2))
            if not allowed:
                # Request a piece even while choked. The connection may close
                # or stay idle, but the engine must not send payload.
                peer.sendall(pack(">IBIII", 13, 6, 0, 0, BLOCK))
                peer.settimeout(2)
                try:
                    while header := stream.read(4):
                        size, = unpack(">I", header)
                        assert size <= 65536
                        assert stream.read(size)[:1] != b"\x07"
                except (ConnectionError, TimeoutError):
                    pass
                return
            while header := stream.read(4):
                size, = unpack(">I", header)
                assert size <= 65536
                message = stream.read(size)
                if message[:1] == b"\x01" and not requested:
                    requested = True
                    peer.sendall(pack(">IBIII", 13, 6, 0, 0, BLOCK))
                elif message[:1] == b"\x07":
                    assert message[1:] == bytes(8) + PAYLOAD[:BLOCK]
                    return
            raise AssertionError("seed disconnected before sending a block")


def exercise(lib, protocol, magnet=False, fault=None, seed=False):
    info = {b"name": b"example.bin", b"piece length": PIECE}
    metainfo = {b"info": info}
    partial = protocol == "v2" and not magnet
    if protocol != "v1":
        info[b"meta version"] = 2
        info[b"file tree"] = {info[b"name"]: {b"": {b"length": len(PAYLOAD), b"pieces root": ROOT}}}
        metainfo[b"piece layers"] = {ROOT: LAYER}
        if partial:
            info[b"name"] = b"selected"
            info[b"file tree"][b"skip.bin"] = {b"": {b"length": 4, b"pieces root": sha256(b"skip").digest()}}
    if protocol != "v2":
        info[b"pieces"] = hashes(PAYLOAD, PIECE, sha1)
        info[b"length"] = len(PAYLOAD)
        if fault == "layout":
            info[b"length"] -= 1  # Hybrid v1 size disagrees with the v2 file tree.
    with ExitStack() as stack:
        folder = stack.enter_context(TemporaryDirectory())
        peer = stack.enter_context(serving(ThreadingTCPServer((HOST, 0), Seed)))
        tracker = stack.enter_context(serving(HTTPServer((HOST, 0), Tracker)))
        peer.fault = fault
        peer.bitfield = b"\xff\x00" if partial else b"\xff"
        tracker.peer = peer
        peer.events = set()
        peer.info = bencode(info)
        expected = {}
        if protocol != "v1":
            expected["v2"] = sha256(peer.info).hexdigest()
        if protocol != "v2":
            expected["v1"] = sha1(peer.info).hexdigest()
        peer.swarms = {bytes.fromhex(h)[:20] for h in expected.values()}
        url = f"http://{HOST}:{tracker.server_port}/announce"
        torrent = Path(folder, "example.torrent")
        output = Path(folder, "download")
        output.mkdir()
        destination = output / "selected" if partial else output
        payload_path = destination / "example.bin"
        if magnet:
            identity = expected["v2"]
            if fault == "identity":
                # Same handshake prefix, different full v2 identifier.
                identity = identity[:-1] + ("0" if identity[-1] != "0" else "1")
            source = "magnet:?xt=urn:btmh:1220" + identity + "&tr=" + quote(url, safe="")
        else:
            metainfo[b"announce"] = url.encode()
            torrent.write_bytes(bencode(metainfo))
            source = str(torrent)
        prefs = PREFS.copy()
        if seed:
            with socket.socket() as probe:
                probe.bind((HOST, 0))
                port = probe.getsockname()[1]
            prefs.update(torrentPort=port, torrentUpload=True, torrentSeed=True, torrentRatio=0.05)
        with engine(lib) as call:
            call("preview", source=source, preferences=prefs)
            if fault == "layout":
                assert wait(call, "failed").get("error")
                assert not peer.events and not list(output.iterdir())
                print("Conflicting hybrid layout rejected", flush=True)
                return
            if fault == "identity":
                deadline = time.monotonic() + 10
                while "metadata" not in peer.events:
                    assert time.monotonic() < deadline
                    time.sleep(0.05)
                time.sleep(1)
                state = call("status")["state"]
                assert state in ("resolving", "failed"), state
                assert "payload" not in peer.events and not list(output.iterdir())
                call("remove")
                print(f"Wrong full v2 identity: {state}, cancelled OK", flush=True)
                return
            preview = wait(call, "ready")
            assert preview["protocol"] == protocol and all(preview[k] == v for k, v in expected.items())
            assert not list(output.iterdir()) and "payload" not in peer.events
            if magnet:
                assert "metadata" in peer.events and not torrent.exists() and not preview.get("v1")
            call("start", directory=str(output), files=[0], preferences=prefs, resume=False)
            if fault:
                # A rejected or unverified piece layer must never produce a successful download.
                deadline = time.monotonic() + 10
                while "hashes" not in peer.events:
                    assert time.monotonic() < deadline
                    time.sleep(0.05)
                time.sleep(1)
                state = call("status")["state"]
                assert state in ("running", "checking", "failed"), state
                assert "payload" in peer.events
                call("remove")
                print(f"v2 {fault} hash response: {state}, cancelled OK", flush=True)
                return
            if seed:
                wait(call, "seeding")
                request_seed_block(port, bytes.fromhex(expected["v1"]))
            final = wait(call, "complete")
            assert final["totalSize"] == final["downloadedSize"] == len(PAYLOAD)
            assert "payload" in peer.events
            if seed:
                assert final["uploadedSize"] >= BLOCK and final["ratio"] >= prefs["torrentRatio"], final
                print("opt-in seeding delivered a verified block and stopped at ratio OK", flush=True)
            else:
                assert not final.get("uploadedSize")
            if magnet:
                assert "hashes" in peer.events
            call("remove")
        assert payload_path.read_bytes() == PAYLOAD
        if seed:
            # Restart a completed selection with either sharing limit exhausted.
            for uploaded, seconds in ((BLOCK, 0), (0, 60)):
                with engine(lib) as call:
                    prefs.update(torrentMinutes=1)
                    call("preview", source=source, preferences=prefs)
                    wait(call, "ready")
                    call("start", directory=str(output), files=[0], preferences=prefs, resume=True,
                         uploadedSize=uploaded, seedSeconds=seconds)
                    restored = wait(call, "complete")
                    assert restored["uploadedSize"] == uploaded and restored["seedSeconds"] >= seconds
            print("restart retained ratio and time limits OK", flush=True)
            # Stationary partial download with piece 0 present and verified.
            payload_path.write_bytes(PAYLOAD[:PIECE] + bytes(len(PAYLOAD) - PIECE))
            metainfo.pop(b"announce")
            torrent.write_bytes(bencode(metainfo))
            with engine(lib) as call:
                prefs = dict(PREFS, torrentPort=port)
                call("preview", source=source, preferences=prefs)
                wait(call, "ready")
                call("start", directory=str(output), files=[0], preferences=prefs, resume=True)
                deadline = time.monotonic() + 8
                while call("status").get("downloadedSize") != PIECE:
                    assert time.monotonic() < deadline, call("status")
                    time.sleep(0.1)
                request_seed_block(port, bytes.fromhex(expected["v1"]), allowed=False)
                assert call("status")["uploadedSize"] == 0
            print("default denied payload request for a verified piece OK", flush=True)
        if partial:
            assert not (destination / "skip.bin").exists()
            assert preview["totalSize"] == len(PAYLOAD) + 4
            print("v2 partial selection, skipped file absent and accounting OK", flush=True)
            with payload_path.open("r+b") as payload:
                payload.write(b"corrupt")
            peer.events.clear()
            with engine(lib) as call:
                call("preview", source=source, preferences=PREFS)
                wait(call, "ready")
                call("start", directory=str(output), files=[0], preferences=PREFS, resume=True)
                call("pause")
                wait(call, "paused")
                call("resume")
                wait(call, "complete")
                assert "payload" in peer.events and payload_path.read_bytes() == PAYLOAD
                print("v2 fresh engine, pause/resume, repaired corrupted bytes OK", flush=True)
        print(protocol, "magnet" if magnet else "file", expected, peer.events, len(PAYLOAD), "bytes OK", flush=True)


def serve_android():
    """Serve only the v2-only fixture for DownloadBridgeChecks, via adb reverse."""
    info = {b"name": b"example.bin", b"piece length": PIECE, b"meta version": 2,
            b"file tree": {b"example.bin": {b"": {b"length": len(PAYLOAD), b"pieces root": ROOT}}}}
    with serving(ThreadingTCPServer((HOST, 38162), Seed)) as peer:
        peer.info = bencode(info)
        peer.events = set()
        peer.fault = None
        peer.bitfield = b"\xff"
        peer.swarms = {sha256(peer.info).digest()[:20]}
        with serving(HTTPServer((HOST, 38161), Tracker)) as tracker:
            tracker.peer = peer
            print("Waiting for Android", sha256(peer.info).hexdigest(), flush=True)
            deadline = time.monotonic() + 90
            while "payload" not in peer.events:
                assert time.monotonic() < deadline, peer.events
                time.sleep(0.1)
            time.sleep(3)
            assert {"metadata", "hashes", "payload"} <= peer.events, peer.events
            print("Android requested metadata, hashes and payload", flush=True)


if __name__ == "__main__":
    if not __debug__:
        sys.exit("Run without -O to enable assertions")
    if sys.argv[1:] == ["--android"]:
        serve_android()
        sys.exit(0)
    library = c.CDLL(sys.argv[1])
    library.gribble_torrent_create.restype = c.c_void_p
    library.gribble_torrent_request.argtypes = [c.c_void_p, c.c_char_p]
    library.gribble_torrent_request.restype = c.c_void_p
    for fn in (library.gribble_torrent_destroy, library.gribble_torrent_free):
        fn.argtypes = [c.c_void_p]
        fn.restype = None
    exercise(library, "hybrid", fault="layout")
    exercise(library, "v2", magnet=True, fault="identity")
    exercise(library, "v1", seed=True)
    exercise(library, "v2", magnet=True)
    for kind in ("v2", "hybrid", "v1"):
        exercise(library, kind)
    for fault in ("reject", "corrupt"):
        exercise(library, "v2", magnet=True, fault=fault)
