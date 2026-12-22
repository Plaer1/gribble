"""Derive the Android cross-build manifest from the pinned Gribble sources."""
import json
from pathlib import Path
import sys
import subprocess
import shutil

source = Path(__file__).resolve().parents[2]
output = Path(sys.argv[1])
manifest = json.loads((source / "vcpkg.json").read_text())
# LibGfx links HarfBuzz on all targets. The upstream manifest currently
# selects it for desktop only and disables Skia's own text layout features.
harfbuzz = [dep for dep in manifest["dependencies"] if isinstance(dep, dict) and dep["name"] == "harfbuzz"]
if harfbuzz and not any("android" in dep.get("platform", "android") for dep in harfbuzz):
    manifest["dependencies"].append({"name": "harfbuzz", "platform": "android", "default-features": False, "features": ["freetype", "icu"]})
# FontSkia uses the FreeType stream loader for Gribble's in-memory font data.
for dep in manifest["dependencies"]:
    if isinstance(dep, dict) and dep["name"] == "skia" and dep.get("platform") == "android":
        features = dep.setdefault("features", [])
        if "freetype" not in features:
            features.append("freetype")
output.mkdir(exist_ok=True, parents=True)
(output / "vcpkg.json").write_text(json.dumps(manifest, indent=2) + "\n")

# The two autotools helpers infer the host from the compiler executable.
# NDK clang uses --target instead of a prefixed name. Override only these
# ports, avoiding an ABI change across the entire installed triplet.
vcpkg = Path(sys.argv[2])
baseline = manifest["builtin-baseline"]
for name in ("libunistring", "libidn2"):
    target = output / "ports" / name
    target.mkdir(exist_ok=True, parents=True)
    tree = f"{baseline}:ports/{name}"
    def git(*args):
        return subprocess.check_output(["git", "-C", str(vcpkg), *args])
    for path in git("ls-tree", "-r", "--name-only", tree).decode().splitlines():
        dest = target / path
        dest.parent.mkdir(exist_ok=True, parents=True)
        data = git("show", f"{tree}/{path}")
        if path == "portfile.cmake":
            data = b'if(VCPKG_TARGET_IS_ANDROID)\n    set(VCPKG_MAKE_BUILD_TRIPLET "--host=aarch64-linux-android")\nendif()\n' + data
        dest.write_bytes(data)

# libpsl runs a native C helper to generate its copyright date. The default
# vcpkg Meson cross environment intentionally replaces native cc with false.
psl = output / "ports" / "libpsl"
shutil.copytree(source / "Meta/CMake/vcpkg/overlay-ports/libpsl", psl, dirs_exist_ok=True)
(psl / "build-machine.ini").write_text("[binaries]\nc = ['cc']\nar = ['ar']\n")
port = psl / "portfile.cmake"
port.write_text('set(VCPKG_MESON_NATIVE_FILE "${CMAKE_CURRENT_LIST_DIR}/build-machine.ini")\n' + port.read_text())

# Skia selects the native image codecs on Android API 30+. The desktop
# fallback encoders would define the same symbols a second time.
skia = output / "ports" / "skia"
shutil.copytree(source / "Meta/CMake/vcpkg/overlay-ports/skia", skia, dirs_exist_ok=True)
port = skia / "portfile.cmake"
text = port.read_text()
for codec in ("jpeg", "png", "webp"):
    text = text.replace(f"skia_use_no_{codec}_encode=true", f"skia_use_no_{codec}_encode=false")
port.write_text(text)
