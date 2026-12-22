"""Deploy or recheck an isolated shell runtime on the selected Android emulator."""
import argparse
import hashlib
import os
from pathlib import Path
import re
import subprocess
import tarfile

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("runtime", type=Path)
parser.add_argument("--verify-only", action="store_true")
args = parser.parse_args()
runtime = args.runtime.resolve()
if not re.fullmatch(r"android-runtime-[a-z0-9_]+", runtime.name) or not (runtime / "bin/loader-check").is_file():
    parser.error("Expected the path printed by stage-runtime.py")
adb = ["adb", "-s", os.environ["ANDROID_SERIAL"], "shell", "-T"]
root = "/data/local/tmp/" + runtime.name
files = sorted(p for p in runtime.rglob("*") if p.is_file())
checks = []
for path in files:
    name = path.relative_to(runtime).as_posix()
    if path.is_symlink() or "\n" in name:
        parser.error(f"Unexpected staged file {name!r}")
    with path.open("rb") as stream:
        checks.append(f"{hashlib.file_digest(stream, 'sha256').hexdigest()}  {name}\n")
if not args.verify_only:
    cmd = f"umask 077; mkdir -m 700 {root} && cd {root} && tar -xf - && sync"
    with subprocess.Popen([*adb, cmd], stdin=subprocess.PIPE) as proc:
        with tarfile.open(fileobj=proc.stdin, mode="w|", format=tarfile.GNU_FORMAT) as archive:
            for path in files:
                archive.add(path, arcname=path.relative_to(runtime).as_posix(), recursive=False)
        proc.stdin.close()
        if proc.wait():
            raise SystemExit("Runtime transfer failed")
subprocess.run([*adb, f"cd {root} && sha256sum -cs -"], input="".join(checks).encode(), check=True)
print(f"Verified {len(files)} files in {root}", flush=True)
subprocess.run([*adb, f"cd {root} && LD_LIBRARY_PATH={root}/lib ./bin/loader-check $(cat libraries.txt)"], check=True)
