#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause

"""Convert the raster SQLite database supplied with Notomoji into Gribble's optional resource."""

import argparse
import sqlite3
import struct
import tempfile
from pathlib import Path

MAGIC = b"GRBEMJ01"
MAX_IMAGES = 200_000
MAX_IMAGE_BYTES = 256 * 1024
MAX_PAYLOAD_BYTES = 800 * 1024 * 1024


def write_pack(database: Path, output: Path, *, open_clank: bool = False) -> int:
    if database.resolve() == output.resolve():
        raise ValueError("Input database and output resource must be distinct")
    temporary = None
    try:
        with sqlite3.connect(database.resolve().as_uri() + "?mode=ro", uri=True) as connection:
            connection.execute("PRAGMA trusted_schema=OFF")
            connection.execute("BEGIN")
            source = "blobs WHERE format = 'webp' AND codec = 0" if open_clank else "image"
            image_count, = connection.execute(f"SELECT count(*) FROM {source}").fetchone()
            if not 0 < image_count <= MAX_IMAGES:
                raise ValueError(f"Invalid number of images: {image_count}")

            with tempfile.NamedTemporaryFile(dir=output.parent, prefix=output.name + "-", delete=False) as stream:
                temporary = Path(stream.name)
                stream.write(struct.pack("<8sI", MAGIC, image_count))
                stream.write(bytes(4 * image_count))
                ends = bytearray()
                payload_size = 0
                rows = connection.execute(
                    f"SELECT CASE WHEN length(data) BETWEEN 12 AND ? THEN data END FROM {source} ORDER BY id",
                    (MAX_IMAGE_BYTES,),
                )
                for data, in rows:
                    if not isinstance(data, bytes) or data[:4] != b"RIFF" or data[8:12] != b"WEBP":
                        raise ValueError("Invalid WebP entry in Notomoji database")
                    payload_size += len(data)
                    if payload_size > MAX_PAYLOAD_BYTES:
                        raise ValueError("Notomoji WebP data exceeds the browser resource limit")
                    stream.write(data)
                    ends.extend(struct.pack("<I", payload_size))
                stream.seek(12)
                stream.write(ends)
                if len(ends) != image_count * 4:
                    raise ValueError("Image count changed while writing the resource")

        temporary.chmod(0o644)
        temporary.replace(output)
        return image_count
    finally:
        if temporary is not None:
            temporary.unlink(missing_ok=True)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("database", type=Path, help="Notomoji dist/kitchen.sqlite3 or an Open Clank emoji pack")
    parser.add_argument("--open-clank", action="store_true", help="Read raster blobs from an Open Clank runtime pack")
    parser.add_argument("output", type=Path, help="Output resource named notomoji.pack")
    arguments = parser.parse_args()
    print(f"Wrote {write_pack(arguments.database, arguments.output, open_clank=arguments.open_clank)} images to {arguments.output}")


if __name__ == "__main__":
    main()
