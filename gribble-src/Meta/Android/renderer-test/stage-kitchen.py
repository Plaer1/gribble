"""Validate an optional local Gribble desktop pack before staging it for Android."""
from hashlib import sha256
from pathlib import Path
from struct import iter_unpack, unpack
from sys import argv


def stage(source, output):
    output.mkdir(parents=True, exist_ok=True)
    target = output / "kitchen.pack"
    temporary = target.with_suffix(".tmp")
    digest = sha256()
    try:
        with source.open("rb") as stream, temporary.open("wb") as out:
            def take(size):
                block = stream.read(size)
                if len(block) != size:
                    raise ValueError("Truncated Kitchen pack")
                digest.update(block)
                out.write(block)
                return block

            magic, count = unpack("<8sI", take(12))
            if magic != b"GRBEMJ01" or not 1 <= count <= 200_000:
                raise ValueError("Invalid Kitchen header")
            start = 0
            for end, in iter_unpack("<I", take(count * 4)):
                if not 12 <= end - start <= 256 * 1024 or end > 800 * 1024 * 1024:
                    raise ValueError("Invalid Kitchen offsets")
                image = take(end - start)
                if image[:4] != b"RIFF" or image[8:12] != b"WEBP":
                    raise ValueError("Invalid Kitchen WebP")
                start = end
            if stream.read(1):
                raise ValueError("Trailing Kitchen data")
        temporary.replace(target)
        (output / "kitchen.sha256").write_text(digest.hexdigest(), encoding="ascii")
        print(f"Verified {count} Kitchen images")
    finally:
        temporary.unlink(missing_ok=True)


if __name__ == "__main__":
    stage(Path(argv[1]), Path(argv[2]))
