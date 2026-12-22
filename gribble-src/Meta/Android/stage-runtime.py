"""Stage a local AArch64 Android service tree for emulator checks."""
import argparse
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

source = Path(__file__).resolve().parents[2]
build = source / "Build/android-renderer"
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--probe", action="store_true", help="Stage WebContent dependencies before its final link")
parser.add_argument("services", nargs="*", help="Names of linked services in bin, e.g. ladybird-render")
args = parser.parse_args()
if bool(args.services) == args.probe:
    parser.error("Choose --probe or provide linked service names")

cache = dict(re.findall(r"^(\w+):\w+=(.*)$", (build / "CMakeCache.txt").read_text(), re.M))
tools = Path(cache["CMAKE_READELF"]).parent
sysroot = tools.parent / "sysroot/usr/lib/aarch64-linux-android"
installed = Path(cache["VCPKG_INSTALLED_DIR"]) / cache["VCPKG_TARGET_TRIPLET"] / "lib"
if cache["ANDROID_PLATFORM"] != "android-35" or cache["ANDROID_ABI"] != "arm64-v8a":
    parser.error("Expected the Gribble API 35 arm64-v8a build")

def dynamic(path):
    data = subprocess.check_output([tools / "llvm-readelf", "-h", "-d", path], text=True)
    if not re.search(r"Machine:\s+AArch64", data) or not re.search(r"Type:\s+DYN", data):
        raise ValueError(f"Expected AArch64 ELF shared object or PIE at {path}")
    soname = re.search(r"\(SONAME\).*?\[(.*?)\]", data)
    return (soname[1] if soname else path.name), re.findall(r"\(NEEDED\).*?\[(.*?)\]", data)

services = []
libraries = {}
platform = set()
def include(name):
    if name in libraries or name in platform:
        return
    if Path(name).name != name:
        raise ValueError(f"Nonportable dependency: {name}")
    if (sysroot / "35" / name).is_file():
        platform.add(name)
        return
    path = (sysroot if name == "libc++_shared.so" else installed) / name
    soname, deps = dynamic(path)
    if soname != name:
        raise ValueError(f"{path} provides {soname}, expected {name}")
    libraries[name] = path
    for dep in deps:
        include(dep)

if args.probe:
    inputs = subprocess.check_output([cache["CMAKE_MAKE_PROGRAM"], "-C", build, "-t", "query", "bin/ladybird-render"], text=True)
    for line in inputs.splitlines():
        path = Path(line.strip().removeprefix("| "))
        if path.parent == installed and path.name.endswith(".so"):
            include(dynamic(path)[0])
    if not libraries:
        raise ValueError("Missing WebContent dynamic library inputs")
    include("libc++_shared.so")
else:
    for name in args.services:
        if not re.fullmatch("ladybird-[a-z0-9-]+", name):
            parser.error(f"Invalid service name {name}")
        service = build / "bin" / name
        for dep in dynamic(service)[1]:
            include(dep)
        services.append(service)

# Media can also open the bundled codecs lazily.
for codec in ("libavcodec-ladybird.so", "libswresample-ladybird.so"):
    include(codec)

# DocumentLoading.cpp opens the patched viewer unconditionally for PDF responses.
# Match UI/cmake/ResourceFiles.cmake, including the two Gribble transport modules.
pdf = Path(cache.get("PDFJS_DIR", "PDFJS_DIR-NOTFOUND"))
if not args.probe:
    for entry in ("build/pdf.mjs", "build/pdf.worker.mjs", "build/pdf.renderer.mjs",
                  "web/viewer.html", "web/viewer.css", "web/viewer.mjs",
                  "web/locale/locale.json", "web/locale/en-US/viewer.ftl"):
        if not (pdf / entry).is_file():
            parser.error(f"Missing patched PDF.js asset: {pdf / entry}")
    viewer = (pdf / "web/viewer.html").read_text()
    if "resource://ladybird/pdfjs/web/" not in viewer or "pdfjs-ladybird-transport.mjs" not in viewer:
        parser.error("PDFJS_DIR must contain the Gribble-patched viewer")
    if not any((pdf / "web/wasm").glob("*.wasm")) or not any((pdf / "web/images").glob("*.svg")):
        parser.error("Missing PDF.js codecs or images")

out = Path(tempfile.mkdtemp(prefix="android-runtime-", dir=source / "Build"))
(out / "lib").mkdir()
(out / "bin").mkdir()
for name, path in libraries.items():
    subprocess.run([tools / "llvm-strip", "--strip-debug", "-o", out / "lib" / name, path], check=True)
for path in services:
    subprocess.run([tools / "llvm-strip", "--strip-debug", "-o", out / "bin" / path.name, path], check=True)
    (out / "bin" / path.name).chmod(0o755)
# The renderer links mimalloc directly. Its initial-exec TLS requires process startup.
startup = [out / "lib/libmimalloc-secure.so"] if "libmimalloc-secure.so" in libraries else []
subprocess.run([tools / "aarch64-linux-android35-clang", "-Wall", "-Werror", "-O2",
                Path(__file__).with_name("loader-check.c"), "-Wl,--no-as-needed", *startup, "-ldl", "-o", out / "bin/loader-check"], check=True)
shutil.copytree(source / "Base/res", out / "share/Lagom")
if not args.probe:
    target = out / "share/Lagom/ladybird/pdfjs"
    for folder in ("build", "web"):
        shutil.copytree(pdf / folder, target / folder)
    for name in ("pdfjs-ladybird-storage.mjs", "pdfjs-ladybird-transport.mjs"):
        (target / name).replace(target / "web" / name)
    if (pdf / "copyright").is_file():
        shutil.copy2(pdf / "copyright", target / "copyright")
(out / "libraries.txt").write_text("".join(f"{name}\n" for name in sorted(libraries)))
print(out)
