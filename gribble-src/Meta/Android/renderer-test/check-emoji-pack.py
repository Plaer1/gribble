"""Check the Android fallback pack in an integrated Gribble APK."""
from base64 import b64decode
from io import BytesIO
from json import loads
from pathlib import Path
from struct import unpack_from
from subprocess import run
from sys import argv, executable
from tempfile import TemporaryDirectory
from zipfile import ZipFile

root = Path("share/Lagom/ladybird/about-pages/newtab/emoji-assets")
name = (root / "notomoji.pack").as_posix()
with ZipFile(argv[1]) as apk:
    sprites = loads(apk.read("assets/sprites.json"))
    with ZipFile(BytesIO(apk.read("assets/share.zip"))) as resources:
        assert resources.namelist().count(name) == 1
        assert not any("/emoji-assets/kitchen/" in entry and entry.endswith(".webp") for entry in resources.namelist())
        assert resources.read(str(root / "ATTRIBUTION.md"))
        for module, extension in (("content","hosts"),("privacy","dashboard"),("privacy","engine"),("force-dark","finder")):
            script = Path(__file__).with_name(f"android-{extension}.js").read_bytes()
            assert script in resources.read(str(root.parent.parent / f"settings/{module}.js"))
        data = resources.read(name)
        for file, uri in sprites["twemoji"].items():
            assert resources.read(str(root / file)) == b64decode(uri.split(",", 1)[1])
magic, count = unpack_from("<8sI", data)
assert magic == b"GRBEMJ01" and count == len(sprites["kitchen"]) > 0
start = 0
base = 12 + count * 4
for i, uri in enumerate(sprites["kitchen"]):
    end, = unpack_from("<I", data, 12 + i * 4)
    assert 12 <= end - start <= 256 * 1024
    assert data[base+start:base+end] == b64decode(uri.split(",", 1)[1])
    start = end
assert base + start == len(data)

with TemporaryDirectory() as folder:
    fixture = Path(folder)
    (fixture / "bin").mkdir()
    (fixture / "lib").mkdir()
    for service in ("hub", "net", "image", "gpu", "probe", "render", "media", "audio", "video"):
        (fixture / "bin" / f"ladybird-{service}").touch()
    settings = fixture / root.parent.parent / "settings"
    settings.mkdir(parents=True)
    for module in ("content", "tabs", "blocking", "permissions", "privacy", "languages", "feedback", "advanced", "network", "force-dark", "appearance"):
        (settings / f"{module}.js").touch()
    pages = Path(__file__).resolve().parents[3] / "Base/res/ladybird/about-pages"
    for relative in ("settings.html", "settings/appearance.js", "settings/force-dark.js", "settings/search.js", "settings/startup.js", "settings/network.js"):
        (settings.parent / relative).write_bytes((pages / relative).read_bytes())
    (settings.parent / "compact-layout.css").touch()
    (fixture / root / "kitchen").mkdir(parents=True)
    (fixture / root / "kitchen/bad.webp").write_bytes(bytes(128))
    command = [executable, Path(__file__).with_name("bundle.py"), fixture, fixture / "out", "--browser"]
    bad = run(command, capture_output=True)
    assert bad.returncode and b"Invalid Kitchen WebP" in bad.stderr
    (fixture / name).write_bytes(data)
    missing = run(command, capture_output=True)
    assert missing.returncode and b"Missing Gribble PDF viewer" in missing.stderr
    viewer = fixture / "share/Lagom/ladybird/pdfjs/web/viewer.html"
    viewer.parent.mkdir(parents=True)
    viewer.touch()
    run(command, check=True)
    with ZipFile(fixture / "out/assets/share.zip") as resources:
        assert resources.read(name) == data
        search = resources.read(str(root.parent.parent / "settings/search.js"))
        assert b"engineForm.phoneReview" in search and b'raw.startsWith("https://")' in search
        assert b"phoneSettingsJump" in resources.read(str(root.parent.parent / "settings/force-dark.js"))
        assert b"dataset.phoneReveal" in resources.read(str(root.parent.parent / "settings/appearance.js"))
print(f"Verified {count} Kitchen entries and {len(sprites['twemoji'])} Twemoji, malformed input rejection and pack precedence")
