"""Compare the optional APK asset to the supplied desktop pack, including the build validator."""
from hashlib import sha256
from pathlib import Path
from struct import pack, unpack
from subprocess import run
from sys import argv, executable
from tempfile import TemporaryDirectory
from zipfile import ZIP_STORED, ZipFile


with ZipFile(argv[1]) as apk, open(argv[2], 'rb') as desktop:
    assert apk.getinfo("assets/kitchen.pack").compress_type == ZIP_STORED
    digest = sha256()
    with apk.open("assets/kitchen.pack") as asset:
        while block := asset.read(1024 * 1024):
            assert desktop.read(len(block)) == block
            digest.update(block)
    assert not desktop.read(1)
    assert digest.hexdigest() == apk.read("assets/kitchen.sha256").decode("ascii")
    desktop.seek(0)
    magic, count = unpack("<8sI", desktop.read(12))
    assert magic == b"GRBEMJ01" and count > 0
    assert apk.read("assets/emoji-assets-ATTRIBUTION.md")

with TemporaryDirectory() as tmp:
    file = Path(tmp) / "source.pack"
    stage = Path(__file__).with_name("stage-kitchen.py")
    header = pack("<8sII", b"GRBEMJ01", 1, 12)
    data = header + b"RIFF....WEBP"
    for sample in (data, b"", data[:-1], data+b"x", header+b"RIFF....FAKE",
                   header[:12]+pack("<I",262145), header[:12]+bytes(4)):
        file.write_bytes(sample)
        result = run([executable, stage, file, tmp], capture_output=True)
        assert (result.returncode == 0) == (sample == data)
        assert not (file.parent / "kitchen.tmp").exists()
print(f"Verified {count} images against desktop, stored asset, attribution and malformed input rejection")
