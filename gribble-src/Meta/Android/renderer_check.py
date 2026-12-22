"""Run a staged Android Hub with an isolated profile for each check."""
import os
import re
import shlex
import subprocess

adb = ["adb", "-s", os.environ["ANDROID_SERIAL"]]


def remote_root(runtime):
    if not re.fullmatch(r"android-runtime-[a-z0-9_]+", runtime.name):
        raise SystemExit("Expected the output directory from stage-runtime.py")
    return "/data/local/tmp/" + runtime.name


def run(root, url, *flags):
    setup = f"""set -eu
umask 077
cd {root}
profile=$(mktemp -d ./check-XXXXXXXX)
profile=$PWD/${{profile#./}}
echo PROFILE="$profile"
mkdir "$profile/home" "$profile/cache" "$profile/data" "$profile/config" "$profile/run" "$profile/tmp"
export HOME="$profile/home" LD_LIBRARY_PATH="$PWD/lib" XDG_CACHE_HOME="$profile/cache"
export XDG_DATA_HOME="$profile/data" XDG_CONFIG_HOME="$profile/config" XDG_RUNTIME_DIR="$profile/run" TMPDIR="$profile/tmp"
"""
    # AK sends outln to Android's system log. Match only the process just launched.
    launch = 'echo HUB_PID=$$; exec "$@"'
    command = setup + shlex.join(["timeout", "40", "sh", "-c", launch, "hub",
                                  "./bin/ladybird-hub", *flags, url])
    result = subprocess.run([*adb, "shell", command], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=55)
    if "fdsan:" in result.stdout or "Sandbox violation" in result.stdout:
        raise SystemExit(result.stdout)
    profile = re.search(r"^PROFILE=(.+)$", result.stdout, re.M)
    if not profile or not re.fullmatch(re.escape(root) + r"/check-[a-zA-Z0-9]+", profile[1]):
        raise SystemExit("Missing check profile")
    reports = subprocess.check_output([*adb, "shell", f"find {profile[1]} -path '*/CrashReports/*'"], text=True)
    if reports.strip():
        raise SystemExit(f"Helper crash detected in {reports}")
    if result.returncode:
        raise SystemExit(f"Hub exited {result.returncode}. Inspect adb logcat -d -s Serenity:I")
    pid = re.search(r"^HUB_PID=(\d+)$", result.stdout, re.M)
    if not pid:
        raise SystemExit("Missing Hub process ID")
    log = subprocess.check_output([*adb, "logcat", "-d", "--pid=" + pid[1], "-v", "raw", "-s", "Serenity:I"],
                                  text=True)
    if "Could not prepare" in log and "crash reporting" in log:
        raise SystemExit(log)
    if "Unable to read the packaged content blocking catalogs" in log or "Unable to merge packaged" in log:
        raise SystemExit(log)
    return log
