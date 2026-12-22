"""Check HTML, CSS, JS and certificate validation through Android RequestServer."""
import argparse
from contextlib import contextmanager
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import os
from pathlib import Path
import re
import ssl
import subprocess
import tempfile
import threading

from renderer_check import adb, remote_root, run

resources = {
    "/": ("text/html", b'<!doctype html><link rel="stylesheet" href="/test.css"><main>Wait</main><script src="/test.js"></script>'),
    "/test.css": ("text/css", b"main {color: rgb(12, 34, 56)}"),
    "/test.js": ("text/javascript", b'const el=document.querySelector("main"); el.textContent="Gribble "+getComputedStyle(el).color'),
}
expected = "Gribble rgb(12, 34, 56)"


class Handler(BaseHTTPRequestHandler):
    def do_GET(self):
        if self.path not in resources:
            self.send_error(404)
            return
        mime, data = resources[self.path]
        self.send_response(200)
        self.send_header("Content-Type", mime)
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)


@contextmanager
def server(tls=None):
    with ThreadingHTTPServer(("127.0.0.1", 0), Handler) as http:
        if tls:
            http.socket = tls.wrap_socket(http.socket, server_side=True)
        port = subprocess.check_output([*adb, "reverse", "tcp:0", f"tcp:{http.server_port}"], text=True).strip()
        if not port.isdecimal():
            raise SystemExit("No emulator port allocated")
        worker = threading.Thread(target=http.serve_forever)
        worker.start()
        try:
            yield f"{'https' if tls else 'http'}://127.0.0.1:{port}/"
        finally:
            http.shutdown()
            worker.join()
            subprocess.run([*adb, "reverse", "--remove", f"tcp:{port}"], check=True)


def android_roots(temp, remote):
    sdk = Path(os.environ["ANDROID_SDK_ROOT"])
    java = Path(__file__).with_name("AndroidTestRoots.java")
    subprocess.run(["javac", "--release", "11", "-d", temp, java], check=True)
    jar = temp / "roots.jar"
    subprocess.run([sdk / "build-tools/35.0.0/d8", "--min-api", "34", "--lib",
                    sdk / "platforms/android-35/android.jar", "--output", jar, temp / "AndroidTestRoots.class"], check=True)
    subprocess.run([*adb, "push", jar, remote + "/roots.jar"], check=True)
    subprocess.run([*adb, "shell", f"cd {remote} && chmod 400 roots.jar && umask 077 && "
                    f"CLASSPATH={remote}/roots.jar app_process /system/bin AndroidTestRoots >roots.pem && "
                    "grep -c 'BEGIN CERTIFICATE' roots.pem"], check=True)
    return remote + "/roots.pem"


def check():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("runtime", type=Path)
    args = parser.parse_args()
    root = remote_root(args.runtime)
    remote = subprocess.check_output([*adb, "shell", f"mktemp -d {root}/tls-XXXXXXXX"], text=True).strip()
    if not re.fullmatch(re.escape(root) + r"/tls-[a-zA-Z0-9]+", remote):
        raise SystemExit("Missing TLS fixture directory")
    with tempfile.TemporaryDirectory() as workspace:
        temp = Path(workspace)
        roots = android_roots(temp, remote)
        cert, key = temp / "server.pem", temp / "key.pem"
        subprocess.run(["openssl", "req", "-x509", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:P-256",
                        "-nodes", "-days", "1", "-subj", "/CN=fixture.invalid", "-addext", "subjectAltName=IP:127.0.0.1",
                        "-out", cert, "-keyout", key], check=True)
        subprocess.run([*adb, "push", cert, remote + "/server.pem"], check=True)
        context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        context.load_cert_chain(cert, key)

        def load(url, bundle):
            return run(root, url, "--headless=text", "--certificate=" + bundle)

        with server() as url:
            for _ in range(5):
                if expected not in load(url, roots).splitlines():
                    raise SystemExit("HTTP subresource check failed")
        print("Five fresh HTTP profiles passed", flush=True)
        with server(context) as url:
            rejected = load(url, roots)
            if expected in rejected or "connect securely" not in rejected:
                raise SystemExit("Expected an untrusted certificate error")
            if expected not in load(url, remote + "/server.pem").splitlines():
                raise SystemExit("HTTPS subresource check failed")
            mismatch = load(url.replace("127.0.0.1", "localhost"), remote + "/server.pem")
            if expected in mismatch or "connect securely" not in mismatch:
                raise SystemExit("Expected certificate name mismatch")
        print("Untrusted and mismatched certificates rejected. Explicitly trusted local HTTPS page loaded.")


if __name__ == "__main__":
    check()
