"""Exercise Gribble's actual headless Hub on a staged ARM64 Android emulator."""
import argparse
from pathlib import Path
import re
import struct
import subprocess
from urllib.parse import quote

from renderer_check import adb, remote_root, run

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("runtime", type=Path, help="Local runtime already pushed to /data/local/tmp/")
parser.add_argument("screenshot", type=Path, help="New local PNG for visual inspection")
args = parser.parse_args()
if args.screenshot.exists():
    parser.error("Select a new output file")
root = remote_root(args.runtime)
html = """<!doctype html><meta charset=utf-8>
<style>
body{margin:0;height:100vh;display:grid;place-items:center;background:#132536;color:#96efd3;font:28px sans-serif}
main{padding:20px;border:3px solid;border-radius:16px}
</style>
<main>Loading</main><script>document.querySelector('main').textContent='Gribble '+(6*7)</script>"""
url = "data:text/html," + quote(html, safe="")
if "Gribble 42" not in run(root, url, "--headless=text").splitlines():
    raise SystemExit("Missing JavaScript-generated text")
remote = subprocess.check_output([*adb, "shell", f"mktemp -d {root}/capture-XXXXXXXX"], text=True).strip()
if not re.fullmatch(re.escape(root) + r"/capture-[a-zA-Z0-9]+", remote):
    raise SystemExit("Unexpected capture directory")
png = remote + "/page.png"
run(root, url, "--headless=screenshot", "--screenshot-delay=3", "--window-width=360", "--window-height=240",
    "--screenshot-path=" + png)
subprocess.run([*adb, "pull", png, args.screenshot], check=True)
data = args.screenshot.read_bytes()
if data[:8] != b"\x89PNG\r\n\x1a\n" or struct.unpack(">II", data[16:24]) != (360, 240):
    raise SystemExit("Expected a 360 by 240 PNG")
print("Inspect the screenshot for mint text reading Gribble 42 in a rounded rectangle.")
