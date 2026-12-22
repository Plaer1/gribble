"""Compare a browser APK with Gribble's patched PDF.js and local transport modules."""
from io import BytesIO
from pathlib import Path
from sys import argv
from zipfile import ZipFile

source = Path(__file__).resolve().parents[3]
cache = (source / "Build/android-renderer/CMakeCache.txt").read_text().splitlines()
pdf = Path(next(row.split("=", 1)[1] for row in cache if row.startswith("PDFJS_DIR:")))
files = {path.relative_to(pdf).as_posix(): path for folder in ("build", "web")
         for path in (pdf / folder).rglob("*") if path.is_file()}
for name in ("pdfjs-ladybird-transport.mjs", "pdfjs-ladybird-storage.mjs"):
    files["web/" + name] = source / "Base/res/ladybird/pdfjs" / name
if (pdf / "copyright").is_file():
    files["copyright"] = pdf / "copyright"
prefix = "share/Lagom/ladybird/pdfjs/"
with ZipFile(argv[1]) as apk:
    with ZipFile(BytesIO(apk.read("assets/share.zip"))) as resources:
        for key, path in files.items():
            if resources.read(prefix + key) != path.read_bytes():
                raise ValueError(f"Stale PDF asset: {key}")
        if sorted(name for name in resources.namelist() if name.startswith(prefix)) != sorted(prefix + k for k in files):
            raise ValueError("Unexpected viewer assets or duplicate entries")
print(f"Verified {len(files)} PDF viewer assets")
