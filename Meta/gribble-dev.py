#!/usr/bin/env python3
"""Explicit dev-only, isolated graphical WebDriver session for Gribble."""
from __future__ import annotations

import argparse
import base64
import fcntl
import http.client
import json
import os
from pathlib import Path
import re
import shutil
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import time
import secrets
from typing import Any
import urllib.parse

STATE_ROOT = Path(os.environ.get("XDG_STATE_HOME", str(Path.home() / ".local/state"))) / "gribble"
STATE_FILE = STATE_ROOT / "dev-session.json"
START_TIMEOUT = 20.0
REQUEST_TIMEOUT = 60.0


def private_directory(path: Path) -> None:
    path.mkdir(mode=0o700, parents=True, exist_ok=True)
    if path.is_symlink() or not path.is_dir():
        raise RuntimeError(f"Refusing unsafe state directory: {path}")
    path.chmod(0o700)


def write_state(record: dict[str, Any]) -> None:
    private_directory(STATE_ROOT)
    temporary = STATE_ROOT / f".dev-session-{os.getpid()}.tmp"
    fd = os.open(temporary, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
    try:
        with os.fdopen(fd, "w", encoding="utf-8") as stream:
            json.dump(record, stream, indent=2)
            stream.write("\n")
            stream.flush()
            os.fsync(stream.fileno())
        os.replace(temporary, STATE_FILE)
        STATE_FILE.chmod(0o600)
    finally:
        temporary.unlink(missing_ok=True)


def read_state() -> dict[str, Any]:
    if STATE_FILE.is_symlink() or not STATE_FILE.is_file():
        raise RuntimeError("No owned Gribble dev session is recorded; run `gribble --dev-mode start` first")
    state_stat = STATE_FILE.stat()
    if state_stat.st_uid != os.getuid() or state_stat.st_mode & 0o077:
        raise RuntimeError("Refusing dev-session state file with unexpected owner or group/world permissions")
    record = json.loads(STATE_FILE.read_text(encoding="utf-8"))
    if record.get("format") != 1 or record.get("owner_uid") != os.getuid():
        raise RuntimeError("Dev-session state is invalid or belongs to another user")
    return record


def executable(name: str, prefix_fallback: Path | None = None) -> str:
    if prefix_fallback is not None and prefix_fallback.is_file() and os.access(prefix_fallback, os.X_OK):
        return str(prefix_fallback.resolve())
    found = shutil.which(name)
    if found:
        return str(Path(found).resolve())
    raise RuntimeError(f"Required dev-mode executable `{name}` was not found; install it or add it to PATH")


def proc_start_ticks(pid: int) -> int | None:
    try:
        stat = Path(f"/proc/{pid}/stat").read_text()
        fields_after_comm = stat[stat.rfind(")") + 1 :].split()
        return int(fields_after_comm[19])
    except (OSError, ValueError, IndexError):
        return None


def owned_group_alive(pid: int, start_ticks: int) -> bool:
    try:
        return proc_start_ticks(pid) == start_ticks and os.getpgid(pid) == pid
    except (ProcessLookupError, PermissionError):
        return False


def stop_owned_group(pid: int, start_ticks: int, timeout: float = 5.0) -> None:
    if not owned_group_alive(pid, start_ticks):
        return
    os.killpg(pid, signal.SIGTERM)
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if not owned_group_alive(pid, start_ticks):
            return
        time.sleep(0.05)
    if owned_group_alive(pid, start_ticks):
        os.killpg(pid, signal.SIGKILL)


def stop_spawned_process(process: subprocess.Popen[bytes] | None, start_ticks: int | None) -> None:
    if process is None or process.poll() is not None:
        return
    if start_ticks is not None:
        stop_owned_group(process.pid, start_ticks)
        return
    process.terminate()
    try:
        process.wait(timeout=5.0)
    except subprocess.TimeoutExpired:
        process.kill()
        process.wait()


def webdriver_request(record: dict[str, Any], method: str, route: str, body: Any = None) -> tuple[int, dict[str, Any]]:
    connection = http.client.HTTPConnection("127.0.0.1", record["port"], timeout=REQUEST_TIMEOUT)
    encoded = json.dumps(body).encode("utf-8") if body is not None else None
    headers = {"Content-Type": "application/json"} if body is not None else {}
    try:
        connection.request(method, route, encoded, headers)
        response = connection.getresponse()
        raw = response.read()
        payload = json.loads(raw.decode("utf-8")) if raw else {}
        return response.status, payload
    finally:
        connection.close()


def value_or_error(status: int, payload: dict[str, Any]) -> Any:
    value = payload.get("value")
    if status >= 400 or (isinstance(value, dict) and value.get("error")):
        raise RuntimeError(f"WebDriver returned HTTP {status}: {json.dumps(value, ensure_ascii=False)}")
    return value


def xauthority_field(value: bytes) -> bytes:
    return struct.pack(">H", len(value)) + value


def write_xauthority(path: Path, display_number: int) -> None:
    # Xauthority records use network-byte-order lengths and FamilyWild address matching.
    record = (
        struct.pack(">H", 65535)
        + xauthority_field(b"")
        + xauthority_field(str(display_number).encode("ascii"))
        + xauthority_field(b"MIT-MAGIC-COOKIE-1")
        + xauthority_field(secrets.token_bytes(16))
    )
    fd = os.open(path, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
    with os.fdopen(fd, "wb") as stream:
        stream.write(record)
        stream.flush()
        os.fsync(stream.fileno())


def start_owned_xvfb(temporary_root: Path, screen: str) -> tuple[subprocess.Popen[bytes], int, str, Path]:
    xvfb_path = executable("Xvfb", Path(__file__).resolve().parent / "devtools/Xvfb")
    candidates = secrets.SystemRandom().sample(range(100, 1000), 12)
    for display_number in candidates:
        auth_path = temporary_root / f"Xauthority-{display_number}"
        write_xauthority(auth_path, display_number)
        log = (temporary_root / f"xvfb-{display_number}.log").open("wb")
        process = subprocess.Popen(
            [xvfb_path, f":{display_number}", "-auth", str(auth_path), "-screen", "0", screen, "-nolisten", "tcp", "-s", "0"],
            stdin=subprocess.DEVNULL,
            stdout=log,
            stderr=subprocess.STDOUT,
            start_new_session=True,
        )
        log.close()
        start_ticks = proc_start_ticks(process.pid)
        if start_ticks is None:
            process.terminate()
            process.wait(timeout=5.0)
            continue
        socket_path = Path(f"/tmp/.X11-unix/X{display_number}")
        deadline = time.monotonic() + 1.0
        while time.monotonic() < deadline:
            if process.poll() is not None:
                break
            try:
                lock_path = Path(f"/tmp/.X{display_number}-lock")
                if int(lock_path.read_text().strip()) != process.pid:
                    raise OSError("Xvfb does not own the selected display lock")
                connection = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
                connection.settimeout(0.2)
                connection.connect(str(socket_path))
                connection.close()
                return process, start_ticks, f":{display_number}", auth_path
            except (OSError, ValueError):
                time.sleep(0.05)
        stop_owned_group(process.pid, start_ticks, timeout=1.0)
    raise RuntimeError("Unable to start an owned Xvfb display (all candidate display numbers were occupied or failed)")


def wait_for_webdriver(process: subprocess.Popen[bytes], log_path: Path) -> tuple[str, int]:
    pattern = re.compile(r"^Listening on (127\.0\.0\.1):(\d+)$", re.MULTILINE)
    deadline = time.monotonic() + START_TIMEOUT
    while time.monotonic() < deadline:
        if process.poll() is not None:
            raise RuntimeError(f"WebDriver exited during startup (status {process.returncode}); see {log_path}")
        try:
            match = pattern.search(log_path.read_text(encoding="utf-8", errors="replace"))
        except FileNotFoundError:
            match = None
        if match:
            port = int(match.group(2))
            if not (1 <= port <= 65535):
                raise RuntimeError(f"WebDriver selected invalid port {port}")
            return match.group(1), port
        time.sleep(0.05)
    raise RuntimeError(f"Timed out waiting for WebDriver port-0 readiness; see {log_path}")


def start(args: argparse.Namespace) -> dict[str, Any]:
    if STATE_FILE.exists() or STATE_FILE.is_symlink():
        raise RuntimeError("A Gribble dev session is already recorded; run `stop` before starting another")
    private_directory(STATE_ROOT)
    temporary_root = Path(tempfile.mkdtemp(prefix="gribble-dev-"))
    temporary_root.chmod(0o700)
    for name in ("profile", "config", "data", "cache", "runtime"):
        (temporary_root / name).mkdir(mode=0o700)

    display = args.display
    xvfb_process: subprocess.Popen[bytes] | None = None
    xvfb_start: int | None = None
    xvfb_authority: Path | None = None
    webdriver_process: subprocess.Popen[bytes] | None = None
    webdriver_start: int | None = None
    record: dict[str, Any] | None = None
    try:
        if display is None:
            xvfb_process, xvfb_start, display, xvfb_authority = start_owned_xvfb(temporary_root, args.screen)

        app_prefix = Path(args.app_prefix).expanduser().resolve() if args.app_prefix else Path(__file__).resolve().parents[2]
        webdriver_binary = app_prefix / "bin/WebDriver"
        if not webdriver_binary.is_file() or not os.access(webdriver_binary, os.X_OK):
            raise RuntimeError(f"The selected Ladybird prefix has no executable WebDriver: {webdriver_binary}")
        webdriver_path = str(webdriver_binary.resolve())
        webdriver_log = temporary_root / "webdriver.log"
        webdriver_output = webdriver_log.open("wb")
        environment = os.environ.copy()
        environment.update({
            "DISPLAY": display,
            "QT_QPA_PLATFORM": "xcb",
            "XDG_CONFIG_HOME": str(temporary_root / "config"),
            "XDG_DATA_HOME": str(temporary_root / "data"),
            "XDG_CACHE_HOME": str(temporary_root / "cache"),
            "XDG_RUNTIME_DIR": str(temporary_root / "runtime"),
        })
        environment.pop("WAYLAND_DISPLAY", None)
        for inherited_path in ("LADYBIRD_SOURCE_DIR", "SERENITY_SOURCE_DIR", "LD_LIBRARY_PATH"):
            environment.pop(inherited_path, None)
        if xvfb_authority is not None:
            environment["XAUTHORITY"] = str(xvfb_authority)
        webdriver_process = subprocess.Popen(
            [webdriver_path, "--listen-address", "127.0.0.1", "--port", "0", "--force-cpu-painting", "--profile-path", str(temporary_root / "profile")],
            stdin=subprocess.DEVNULL,
            stdout=webdriver_output,
            stderr=subprocess.STDOUT,
            env=environment,
            start_new_session=True,
        )
        webdriver_output.close()
        webdriver_start = proc_start_ticks(webdriver_process.pid)
        if webdriver_start is None:
            raise RuntimeError("Unable to record WebDriver process identity")
        listen_address, port = wait_for_webdriver(webdriver_process, webdriver_log)
        record = {
            "format": 1,
            "owner_uid": os.getuid(),
            "root": str(temporary_root),
            "temp_parent": str(temporary_root.parent),
            "display": display,
            "owns_display": xvfb_process is not None,
            "xvfb": None if xvfb_process is None else {"pid": xvfb_process.pid, "start_ticks": xvfb_start},
            "xauthority": str(xvfb_authority) if xvfb_authority is not None else None,
            "webdriver": {"pid": webdriver_process.pid, "start_ticks": webdriver_start, "path": webdriver_path},
            "listen_address": listen_address,
            "port": port,
            "session": None,
            "created": int(time.time()),
        }
        status, payload = webdriver_request(record, "POST", "/session", {"capabilities": {"alwaysMatch": {}}})
        value = value_or_error(status, payload)
        if not isinstance(value, dict) or not isinstance(value.get("sessionId"), str):
            raise RuntimeError("WebDriver created no usable session")
        record["session"] = value["sessionId"]
        write_state(record)
        return {"session": record["session"], "endpoint": f"http://127.0.0.1:{port}", "display": display, "profile": str(temporary_root / "profile")}
    except BaseException:
        if record is not None and record.get("session"):
            try:
                webdriver_request(record, "DELETE", f"/session/{record['session']}")
            except Exception:
                pass
        stop_spawned_process(webdriver_process, webdriver_start)
        stop_spawned_process(xvfb_process, xvfb_start)
        if record is not None and record.get("session") and STATE_FILE.is_file() and not STATE_FILE.is_symlink():
            try:
                saved_record = json.loads(STATE_FILE.read_text(encoding="utf-8"))
                if saved_record.get("session") == record["session"] and saved_record.get("root") == str(temporary_root):
                    STATE_FILE.unlink()
            except (OSError, ValueError):
                pass
        shutil.rmtree(temporary_root, ignore_errors=True)
        raise


def session_route(record: dict[str, Any], suffix: str) -> str:
    return f"/session/{urllib.parse.quote(record['session'], safe='')}/{suffix.lstrip('/')}"


def state(record: dict[str, Any]) -> dict[str, Any]:
    handles = value_or_error(*webdriver_request(record, "GET", session_route(record, "window/handles")))
    active = value_or_error(*webdriver_request(record, "GET", session_route(record, "window")))
    tabs = []
    for handle in handles:
        value_or_error(*webdriver_request(record, "POST", session_route(record, "window"), {"handle": handle}))
        url = value_or_error(*webdriver_request(record, "GET", session_route(record, "url")))
        title = value_or_error(*webdriver_request(record, "GET", session_route(record, "title")))
        tabs.append({"handle": handle, "url": url, "title": title})
    if active in handles:
        value_or_error(*webdriver_request(record, "POST", session_route(record, "window"), {"handle": active}))
    return {"active": active, "tabs": tabs}


def output_path(args: argparse.Namespace, suffix: str) -> Path:
    if args.output:
        path = args.output.expanduser().resolve()
        path.parent.mkdir(mode=0o700, parents=True, exist_ok=True)
        return path
    screenshots = STATE_ROOT / "screenshots"
    private_directory(screenshots)
    return screenshots / f"gribble-{int(time.time())}-{suffix}.png"


def run_command(args: argparse.Namespace) -> Any:
    record = read_state()
    if args.command in ("status", "tabs"):
        return {"session": record["session"], "endpoint": f"http://127.0.0.1:{record['port']}", "display": record["display"], **state(record)}
    if args.command == "open":
        created = value_or_error(*webdriver_request(record, "POST", session_route(record, "window/new"), {"type": "tab"}))
        handle = created.get("handle") if isinstance(created, dict) else None
        if not isinstance(handle, str):
            raise RuntimeError("WebDriver opened no tab handle")
        url = None
        value_or_error(*webdriver_request(record, "POST", session_route(record, "window"), {"handle": handle}))
        if args.url:
            value_or_error(*webdriver_request(record, "POST", session_route(record, "url"), {"url": args.url}))
            url = value_or_error(*webdriver_request(record, "GET", session_route(record, "url")))
        return {"handle": handle, "url": url}
    if args.command == "switch":
        value_or_error(*webdriver_request(record, "POST", session_route(record, "window"), {"handle": args.handle}))
        return {"active": args.handle}
    if args.command == "close":
        active_before = value_or_error(*webdriver_request(record, "GET", session_route(record, "window")))
        closing = args.handle if args.handle is not None else active_before
        if closing != active_before:
            value_or_error(*webdriver_request(record, "POST", session_route(record, "window"), {"handle": closing}))
        remaining = value_or_error(*webdriver_request(record, "DELETE", session_route(record, "window")))
        if not isinstance(remaining, list) or not remaining:
            return {"closed": closing, "remaining": [], "session_closed": True, "next": "stop"}
        active_after = active_before if active_before in remaining else remaining[0]
        value_or_error(*webdriver_request(record, "POST", session_route(record, "window"), {"handle": active_after}))
        return {"closed": closing, "active": active_after, "remaining": remaining, "session_closed": False}
    if args.command == "navigate":
        value_or_error(*webdriver_request(record, "POST", session_route(record, "url"), {"url": args.url}))
        return {"url": value_or_error(*webdriver_request(record, "GET", session_route(record, "url")))}
    if args.command == "eval":
        script_args = json.loads(args.arguments)
        return value_or_error(*webdriver_request(record, "POST", session_route(record, "execute/sync"), {"script": args.script, "args": script_args}))
    if args.command == "screenshot":
        encoded = value_or_error(*webdriver_request(record, "GET", session_route(record, "screenshot")))
        destination = output_path(args, "page")
        destination.write_bytes(base64.b64decode(encoded, validate=True))
        return {"kind": "page", "path": str(destination)}
    if args.command == "chrome-screenshot":
        try:
            from PIL import ImageGrab
        except ImportError as error:
            raise RuntimeError("Full-chrome capture requires Pillow; page screenshot works without it") from error
        previous_authority = os.environ.get("XAUTHORITY")
        if record.get("xauthority"):
            os.environ["XAUTHORITY"] = record["xauthority"]
        try:
            image = ImageGrab.grab(xdisplay=record["display"])
        finally:
            if previous_authority is None:
                os.environ.pop("XAUTHORITY", None)
            else:
                os.environ["XAUTHORITY"] = previous_authority
        destination = output_path(args, "chrome")
        image.save(destination, format="PNG")
        return {"kind": "chrome", "path": str(destination)}
    if args.command == "stop":
        try:
            session_id = urllib.parse.quote(record["session"], safe="")
            webdriver_request(record, "DELETE", f"/session/{session_id}")
        except Exception:
            pass
        webdriver = record.get("webdriver", {})
        stop_owned_group(webdriver.get("pid", -1), webdriver.get("start_ticks", -1))
        xvfb = record.get("xvfb")
        if record.get("owns_display") and isinstance(xvfb, dict):
            stop_owned_group(xvfb.get("pid", -1), xvfb.get("start_ticks", -1))
        root = Path(record["root"])
        if (
            root.name.startswith("gribble-dev-")
            and not root.is_symlink()
            and root.parent == Path(record.get("temp_parent", ""))
            and root.exists()
            and root.stat().st_uid == os.getuid()
        ):
            shutil.rmtree(root, ignore_errors=True)
        STATE_FILE.unlink(missing_ok=True)
        return {"stopped": True}
    raise RuntimeError(f"Unsupported command {args.command}")


def parser() -> argparse.ArgumentParser:
    result = argparse.ArgumentParser(description="Control an isolated Gribble dev session; unavailable without explicit --dev-mode")
    result.add_argument("--dev-mode", action="store_true", required=True, help="explicitly opt into the local dev controller")
    result.add_argument("--app-prefix", help="Ladybird install prefix (defaults to this CLI's release)")
    subparsers = result.add_subparsers(dest="command", required=True)
    start_parser = subparsers.add_parser("start")
    start_parser.add_argument("--display", help="use an already-owned X display; otherwise start a private Xvfb")
    start_parser.add_argument("--screen", default="1280x900x24")
    subparsers.add_parser("status", aliases=["tabs"])
    open_tab = subparsers.add_parser("open")
    open_tab.add_argument("url", nargs="?", help="optional URL to load in the new tab")
    switch = subparsers.add_parser("switch")
    switch.add_argument("handle")
    close = subparsers.add_parser("close")
    close.add_argument("handle", nargs="?", help="optional tab handle; defaults to the active tab")
    navigate = subparsers.add_parser("navigate")
    navigate.add_argument("url")
    evaluate = subparsers.add_parser("eval")
    evaluate.add_argument("script")
    evaluate.add_argument("--arguments", default="[]", help="JSON array passed as script arguments")
    for name in ("screenshot", "chrome-screenshot"):
        capture = subparsers.add_parser(name)
        capture.add_argument("--output", type=Path)
    subparsers.add_parser("stop")
    return result


def _interrupt_start(_signum: int, _frame: Any) -> None:
    raise KeyboardInterrupt


def main() -> int:
    try:
        args = parser().parse_args()
        private_directory(STATE_ROOT)
        lock_fd = os.open(STATE_ROOT / "dev-session.lock", os.O_CREAT | os.O_RDWR, 0o600)
        try:
            os.fchmod(lock_fd, 0o600)
            fcntl.flock(lock_fd, fcntl.LOCK_EX)
            if args.command == "start":
                previous_sigterm = signal.signal(signal.SIGTERM, _interrupt_start)
                try:
                    value = start(args)
                finally:
                    signal.signal(signal.SIGTERM, previous_sigterm)
            else:
                value = run_command(args)
        finally:
            fcntl.flock(lock_fd, fcntl.LOCK_UN)
            os.close(lock_fd)
        print(json.dumps(value, ensure_ascii=False, separators=(",", ":")))
        return 0
    except KeyboardInterrupt:
        print(json.dumps({"error": "interrupted"}), file=sys.stderr)
        return 130
    except (OSError, RuntimeError, ValueError, json.JSONDecodeError) as error:
        print(json.dumps({"error": str(error)}, ensure_ascii=False), file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
